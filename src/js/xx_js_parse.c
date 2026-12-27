/* Copyright (c) 2026 hors<horsicq@gmail.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/* js_parse.c - recursive descent parser producing the AST of js_ast.h. */

#include "xx_js_code.h"
#include "xxfclib/threads/xx_threads.h"
#include "xx_js_lex.h"

/* Bound on the recursive descent. Nesting this deep does not occur in a
 * signature script, while the C stack of a 1 MB thread does not survive
 * much more.                                                           */
#define JS_MAX_PARSE_DEPTH 200

typedef struct {
    JSLexer lexer;
    JSNode *pRoot;
    size_t nPos;
    char *pError;
    const char *pName;
    int bError; /* set once; every accessor then reports end of input */
    int nDepth; /* recursive descent depth, capped at JS_MAX_PARSE_DEPTH */
} JSParser;

static JSNode *parse_statement(JSParser *pParser);
static JSNode *parse_expression(JSParser *pParser, int bNoIn);
static JSNode *parse_assignment(JSParser *pParser, int bNoIn);
static JSNode *parse_unary(JSParser *pParser);
static JSNode *parse_function(JSParser *pParser, int bExpression);

/* ------------------------------------------------------------------ util  */

/* Source trees, and trees read from files of format 4, are released as a unit,
 * including a partial parse. The reader of older files can discard individual
 * subtrees and keeps separate allocations. */
typedef union JSArenaBlock {
    union JSArenaBlock *pNext;
    double alignDouble;
    uint64_t alignInt;
} JSArenaBlock;

typedef struct JSLiteralRef {
    JSRegExp *pRegExp;
    struct JSLiteralRef *pNext;
} JSLiteralRef;

typedef struct {
    JSNode root;
    JSArenaBlock *pBlocks;
    char *pNext;
    size_t nRemaining;
    size_t nBytes;
    JSLiteralRef *pLiterals;
    JSCode *volatile pCodes; /* made while the program runs, by any thread */
} JSSourceProgram;

#define JS_ARENA_BYTES 4096U

/* Put the first block after the root. Short scripts need considerably
 * less than a full block, especially when retained by a small cache. */
JSNode *js_program_new_sized(size_t nBytes)
{
    JSSourceProgram *pProgram;
    nBytes += sizeof(*pProgram);
    pProgram = (JSSourceProgram *)xx_js_calloc(1, nBytes);
    pProgram->pNext = (char *)pProgram + sizeof(*pProgram);
    pProgram->nRemaining = (nBytes - sizeof(*pProgram)) / sizeof(JSArenaBlock);
    pProgram->nBytes = nBytes;
    pProgram->root.bInArena = 1;
    pProgram->root.type = N_PROGRAM;
    pProgram->root.nLine = pProgram->root.nColumn = 1;
    return &pProgram->root;
}

static void *source_alloc(JSNode *pRoot, size_t nBytes)
{
    JSSourceProgram *pProgram = (JSSourceProgram *)pRoot;
    size_t nUnits = nBytes / sizeof(JSArenaBlock) + (nBytes % sizeof(JSArenaBlock) != 0);
    char *pResult;
    if (nUnits > pProgram->nRemaining) {
        /* Bound speculative growth well below the soft OOM reserve. calloc
         * checks the product and gives each node its original zero state. */
        size_t nCount = JS_ARENA_BYTES / sizeof(JSArenaBlock);
        JSArenaBlock *pBlock;
        if (nCount <= nUnits) nCount = nUnits + 1;
        pBlock = (JSArenaBlock *)xx_js_calloc(nCount, sizeof(JSArenaBlock));
        pBlock->pNext = pProgram->pBlocks;
        pProgram->pBlocks = pBlock;
        pProgram->pNext = (char *)pBlock + sizeof(JSArenaBlock);
        pProgram->nRemaining = nCount - 1;
        pProgram->nBytes += nCount * sizeof(JSArenaBlock);
    }
    pResult = pProgram->pNext;
    pProgram->pNext += nUnits * sizeof(JSArenaBlock);
    pProgram->nRemaining -= nUnits;
    return pResult;
}

JSNode *js_program_new(size_t nNodes)
{
    size_t nBytes = JS_ARENA_BYTES - sizeof(JSSourceProgram);
    if (nNodes < nBytes / sizeof(JSNode)) nBytes = (nNodes + 1) * sizeof(JSNode);
    return js_program_new_sized(nBytes);
}

void *js_program_alloc(JSNode *pRoot, size_t nBytes)
{
    return source_alloc(pRoot, nBytes);
}

/* Charge the cache for entire blocks, including alignment and unused space.
 * The source name can be replaced, and regexps have separate references. */
size_t js_source_program_size(const JSNode *pRoot)
{
    const JSSourceProgram *pProgram = (const JSSourceProgram *)pRoot;
    const JSLiteralRef *pRef;
    size_t nSize = pProgram->nBytes + xx_rt_strlen(pRoot->pSourceName) + 1;
    for (pRef = pProgram->pLiterals; pRef; pRef = pRef->pNext) {
        size_t nLiteral = xx_regex_memory_size(pRef->pRegExp);
        if (nLiteral > SIZE_MAX - nSize) return SIZE_MAX;
        nSize += nLiteral;
    }
    return nSize;
}

void js_code_own(JSNode *pRoot, JSCode *pCode)
{
    void *volatile *ppHead = (void *volatile *)&((JSSourceProgram *)pRoot)->pCodes;
    void *pHead = xx_atomic_load_ptr(ppHead);
    for (;;) {
        void *pSeen;
        pCode->pNext = (JSCode *)pHead;
        pSeen = xx_atomic_compare_exchange_ptr(ppHead, pHead, pCode);
        if (pSeen == pHead) return;
        pHead = pSeen;
    }
}

static void source_free(JSNode *pRoot)
{
    JSSourceProgram *pProgram = (JSSourceProgram *)pRoot;
    JSLiteralRef *pRef;
    JSCode *pCode = pProgram->pCodes;
    while (pCode) {
        JSCode *pNext = pCode->pNext;
        js_code_free(pCode);
        pCode = pNext;
    }
    for (pRef = pProgram->pLiterals; pRef; pRef = pRef->pNext) xx_regex_free(pRef->pRegExp);
    while (pProgram->pBlocks) {
        JSArenaBlock *pBlock = pProgram->pBlocks;
        pProgram->pBlocks = pBlock->pNext;
        xx_js_free(pBlock);
    }
    xx_js_free(pRoot->pSourceName);
    xx_js_free(pProgram);
}

JSNode *js_node_new(JSNodeType type, int nLine)
{
    JSNode *pNode = (JSNode *)xx_js_calloc(1, sizeof(JSNode));

    pNode->type = type;
    pNode->nLine = nLine;

    return pNode;
}

static JSNode *parser_node_new(JSParser *pParser, JSNodeType type, int nLine)
{
    JSNode *pNode = (JSNode *)source_alloc(pParser->pRoot, sizeof(JSNode));
    size_t nPos = pParser->bError || pParser->nPos >= pParser->lexer.nCount ? pParser->lexer.nCount - 1 : pParser->nPos;
    pNode->bInArena = 1;
    pNode->type = type;
    pNode->nLine = nLine;
    pNode->nColumn = pParser->lexer.pTokens[nPos].nColumn;
    pNode->pSourceRoot = pParser->pRoot;
    return pNode;
}
#define node_new(type, line) parser_node_new(pParser, type, line)

/* Both readers install the root link when allocating a node. A bytecode
 * caller may replace the root name without visiting the tree again. */
void js_node_set_source(JSNode *pRoot, const char *pName)
{
    if (!pRoot) return;
    if (pName || !pRoot->pSourceName) {
        xx_js_free(pRoot->pSourceName);
        pRoot->pSourceName = xx_js_strdup(pName ? pName : "");
    }
    pRoot->pSourceRoot = pRoot;
}

static void node_add(JSNode *pNode, JSNode *pChild)
{
    /* Lists start at two and grow at powers of two. Capacity would
     * otherwise cost a word on every node, including leaves. */
    size_t n = pNode->nList;
    if (!n || (n >= 2 && !(n & (n - 1)))) {
        size_t nCapacity = n ? n * 2 : 2;
        JSNode **ppNew = (JSNode **)source_alloc(pNode->pSourceRoot, nCapacity * sizeof(JSNode *));
        if (pNode->nList) xx_rt_memcpy(ppNew, pNode->ppList, pNode->nList * sizeof(JSNode *));
        pNode->ppList = ppNew;
    }
    pNode->ppList[pNode->nList++] = pChild;
}

/* The parser folds left-associative chains iteratively, so 'a+a+a+...' is a
 * shallow parse but an arbitrarily long ->a spine. That spine is therefore
 * unrolled here instead of recursed over.                                  */
void js_free_node(JSNode *pNode)
{
    if (pNode && pNode->bInArena) {
        if (pNode == pNode->pSourceRoot) source_free(pNode);
        return;
    }
    while (pNode != NULL) {
        JSNode *pLeft = pNode->a;
        size_t i = 0;

        if (pNode->b) js_free_node(pNode->b);
        if (pNode->c) js_free_node(pNode->c);
        if (pNode->d) js_free_node(pNode->d);

        for (i = 0; i < pNode->nList; i++) {
            js_free_node(pNode->ppList[i]);
        }

        if (pNode->type == N_REGEXP) {
            if (pNode->u2.pRegExpLiteral) xx_regex_free(pNode->u2.pRegExpLiteral);
            xx_js_free(pNode->u1.pStr2);
        } else if (js_node_has_code(pNode)) {
            if (pNode->u2.pCode) js_code_free(pNode->u2.pCode);
            xx_js_free(pNode->u1.pHoistPlan);
        }
        if (pNode->type == N_FUNCTION) xx_js_free(pNode->pLayout);
        if (pNode->ppList) xx_js_free(pNode->ppList);
        if (pNode->pStr) xx_js_free(pNode->pStr);
        if (pNode->pSourceName) xx_js_free(pNode->pSourceName);
        xx_js_free(pNode);

        pNode = pLeft;
    }
}

typedef struct {
    JSHoistPlan *pPlan;
    size_t nSteps;
    size_t nVars;
    unsigned nCheckDepth;
} HoistBuilder;

static void hoist_plan_add(HoistBuilder *pBuilder, JSNode *pNode, unsigned nDepth)
{
    if (pBuilder->pPlan) {
        JSHoistStep *pStep = &pBuilder->pPlan->steps[pBuilder->nSteps];
        pStep->pNode = pNode;
        pStep->nDepth = nDepth;
        pStep->nCheckDepth = pBuilder->nCheckDepth;
    }
    if (pNode && pNode->type == N_VARDECL) pBuilder->nVars++;
    pBuilder->nSteps++;
    pBuilder->nCheckDepth = 0;
}

/* Match hoist_declarations_node's order exactly, including declarations in
 * both conditional branches, loop initializers, catches and finally blocks.
 * Initializers/expressions and nested function bodies belong to other scopes.
 * A checkpoint includes empty/NULL branches because the old walker applied
 * its nesting guard before checking whether the node was NULL. */
static void hoist_plan_walk(HoistBuilder *pBuilder, JSNode *pNode, unsigned nDepth)
{
    size_t i;
    if (nDepth > pBuilder->nCheckDepth) pBuilder->nCheckDepth = nDepth;
    if (!pNode) return;
    switch (pNode->type) {
        case N_FUNCTION:
            if (pNode->nNum == 0 && pNode->pStr) hoist_plan_add(pBuilder, pNode, nDepth);
            return;
        case N_VAR:
            for (i = 0; i < pNode->nList; i++) {
                if (nDepth > pBuilder->nCheckDepth) pBuilder->nCheckDepth = nDepth;
                hoist_plan_add(pBuilder, pNode->ppList[i], nDepth);
            }
            return;
        case N_PROGRAM:
        case N_BLOCK:
        case N_CASE:
        case N_SWITCH:
            for (i = 0; i < pNode->nList; i++) hoist_plan_walk(pBuilder, pNode->ppList[i], nDepth + 1);
            return;
        case N_IF:
            hoist_plan_walk(pBuilder, pNode->b, nDepth + 1);
            hoist_plan_walk(pBuilder, pNode->c, nDepth + 1);
            return;
        case N_FOR:
        case N_FORIN:
            hoist_plan_walk(pBuilder, pNode->a, nDepth + 1);
            hoist_plan_walk(pBuilder, pNode->d, nDepth + 1);
            return;
        case N_WHILE:
        case N_DOWHILE: hoist_plan_walk(pBuilder, pNode->d, nDepth + 1); return;
        case N_TRY:
            hoist_plan_walk(pBuilder, pNode->a, nDepth + 1);
            hoist_plan_walk(pBuilder, pNode->b, nDepth + 1);
            hoist_plan_walk(pBuilder, pNode->c, nDepth + 1);
            return;
        case N_LABELED: hoist_plan_walk(pBuilder, pNode->a, nDepth + 1); return;
        default: return;
    }
}

/* Repeated var declarations cannot change a binding already created at a
 * shallower (or equal) depth. Keep shallower repetitions: a low runtime depth
 * budget may reject the first declaration and still accept a later sibling.
 * Function declarations always run in order because each replaces the value.
 * Merge skipped guards into the next step so rejected empty/deep branches
 * still raise the same exception before the next observable binding. */
static void hoist_plan_compact(JSHoistPlan *pPlan)
{
    size_t nIndexSize = 8, i, nUsed = 0;
    size_t *pIndex;
    unsigned nCheckDepth = 0;
    if (pPlan->nSteps < 3) return;
    while (nIndexSize / 2 < pPlan->nSteps) {
        if (nIndexSize > SIZE_MAX / 2) return;
        nIndexSize *= 2;
    }
    if (nIndexSize > SIZE_MAX / sizeof(*pIndex)) return;
    pIndex = (size_t *)xx_js_calloc(nIndexSize, sizeof(*pIndex));
    for (i = 0; i < pPlan->nSteps; i++) {
        JSHoistStep step = pPlan->steps[i];
        JSNode *pNode = step.pNode;
        size_t nSlot = 0;
        if (step.nCheckDepth > nCheckDepth) nCheckDepth = step.nCheckDepth;
        if (pNode) {
            nSlot = (size_t)pNode->nStrHash & (nIndexSize - 1);
            while (pIndex[nSlot]) {
                JSHoistStep *pPrevious = &pPlan->steps[pIndex[nSlot] - 1];
                JSNode *pPreviousNode = pPrevious->pNode;
                if (pPreviousNode->nStrHash == pNode->nStrHash && pPreviousNode->nStrSize == pNode->nStrSize &&
                    !xx_rt_memcmp(pPreviousNode->pStr, pNode->pStr, pNode->nStrSize))
                    break;
                nSlot = (nSlot + 1) & (nIndexSize - 1);
            }
            if (pNode->type == N_VARDECL && pIndex[nSlot] && pPlan->steps[pIndex[nSlot] - 1].nDepth <= step.nDepth) continue;
        }
        step.nCheckDepth = nCheckDepth;
        nCheckDepth = 0;
        pPlan->steps[nUsed] = step;
        if (pNode && (!pIndex[nSlot] || step.nDepth < pPlan->steps[pIndex[nSlot] - 1].nDepth)) pIndex[nSlot] = nUsed + 1;
        nUsed++;
    }
    pPlan->nSteps = nUsed;
    xx_js_free(pIndex);
}

static JSHoistPlan *prepare_hoist_plan(JSNode *pBody)
{
    HoistBuilder builder = {0};
    JSHoistPlan *pPlan;
    size_t nBytes;
    hoist_plan_walk(&builder, pBody, 0);
    hoist_plan_add(&builder, NULL, 0);
    if (builder.nSteps > (SIZE_MAX - sizeof(*pPlan)) / sizeof(JSHoistStep)) return NULL;
    nBytes = sizeof(*pPlan) + builder.nSteps * sizeof(JSHoistStep);
    pPlan = (JSHoistPlan *)(pBody && pBody->bInArena ? source_alloc(pBody->pSourceRoot, nBytes) : xx_js_malloc(nBytes));
    pPlan->nSteps = builder.nSteps;
    builder.pPlan = pPlan;
    builder.nSteps = 0;
    builder.nVars = 0;
    builder.nCheckDepth = 0;
    hoist_plan_walk(&builder, pBody, 0);
    hoist_plan_add(&builder, NULL, 0);
    if (builder.nVars > 1) hoist_plan_compact(pPlan);
    if (pPlan->nSteps < builder.nSteps && !(pBody && pBody->bInArena)) {
        pPlan = (JSHoistPlan *)xx_js_realloc(pPlan, sizeof(*pPlan) + pPlan->nSteps * sizeof(JSHoistStep));
    }
    return pPlan;
}

/* ---------------------------------------------------------- scope layout  */

/* Functions with more bindings keep the incremental call sequence. */
#define JS_LAYOUT_MAX_BINDINGS 4096u

static int32_t layout_find(const JSScopeLayout *pLayout, const char *pKey, size_t nKeySize, uint32_t nHash)
{
    size_t nSlot;
    if (!pLayout->nIndexSize) return -1;
    nSlot = nHash & (pLayout->nIndexSize - 1);
    for (;;) {
        int32_t nIndex = pLayout->pIndex[nSlot];
        const JSProp *pProp;
        if (nIndex < 0) return -1;
        pProp = &pLayout->pEntries[nIndex];
        if (pProp->nHash == nHash && pProp->nKeySize == nKeySize && jskey_equal(pProp->pKey, pKey, nKeySize)) return nIndex;
        nSlot = (nSlot + 1) & (pLayout->nIndexSize - 1);
    }
}

/* What jsobj_put does to a scope record: an existing name keeps its entry, a
 * new one is appended. The index always has free slots (see nIndexSize). */
static int32_t layout_add(JSScopeLayout *pLayout, const char *pKey, size_t nKeySize, uint32_t nHash)
{
    int32_t nIndex = layout_find(pLayout, pKey, nKeySize, nHash);
    JSProp *pProp;
    size_t nSlot;
    if (nIndex >= 0) return nIndex;
    nIndex = (int32_t)pLayout->nCount++;
    pProp = &pLayout->pEntries[nIndex];
    pProp->pKey = (char *)pKey;
    pProp->nKeySize = nKeySize;
    pProp->nHash = nHash;
    pProp->value = js_undefined();
    pProp->bBorrowedKey = 1;
    nSlot = nHash & (pLayout->nIndexSize - 1);
    while (pLayout->pIndex[nSlot] != -1) nSlot = (nSlot + 1) & (pLayout->nIndexSize - 1);
    pLayout->pIndex[nSlot] = nIndex;
    return nIndex;
}

/* Mirrors the binding order of js_call_function followed by hoist_prepared
 * with every step accepted. NULL keeps the incremental sequence. */
static JSScopeLayout *prepare_scope_layout(JSNode *pFn)
{
    /* A JSProp can require stricter alignment than a pointer on 32-bit ARM. */
    typedef struct {
        JSScopeLayout header;
        JSProp firstEntry;
    } LayoutBlock;
    const size_t nHeader = offsetof(LayoutBlock, firstEntry);
    static const char sArguments[] = "arguments";
    JSNode *pParams = pFn->a;
    JSHoistPlan *pPlan = pFn->bNeedsHoist ? pFn->u1.pHoistPlan : NULL;
    JSScopeLayout *pLayout;
    size_t nParams, nSteps, nMax, nIndexSize = 16, nBytes, i;
    char *pBlock;
    if (!pParams || (pFn->bNeedsHoist && !pPlan)) return NULL;
    nParams = pParams->nList;
    nSteps = pPlan ? pPlan->nSteps : 0;
    if (nParams > JS_LAYOUT_MAX_BINDINGS || nSteps > JS_LAYOUT_MAX_BINDINGS) return NULL;
    for (i = 0; i < nParams; i++) {
        JSNode *pParam = pParams->ppList[i];
        if (!pParam || !pParam->pStr || !pParam->bStrKey) return NULL;
    }
    for (i = 0; i < nSteps; i++) {
        JSNode *pNode = pPlan->steps[i].pNode;
        if (pNode && (!pNode->pStr || !pNode->bStrKey || (pNode->type != N_FUNCTION && pNode->type != N_VARDECL))) return NULL;
    }
    nMax = 2 + nParams + nSteps;
    while (nIndexSize < (nMax + 1) * 2) nIndexSize *= 2;
    nBytes = nHeader + nMax * sizeof(JSProp) + (nIndexSize + nParams + nSteps) * sizeof(int32_t);
    pBlock = (char *)(pFn->bInArena ? source_alloc(pFn->pSourceRoot, nBytes) : xx_js_calloc(1, nBytes));
    pLayout = (JSScopeLayout *)pBlock;
    pLayout->nBytes = nBytes;
    pLayout->pEntries = (JSProp *)(pBlock + nHeader);
    pLayout->pIndex = (int32_t *)(pBlock + nHeader + nMax * sizeof(JSProp));
    pLayout->pParamSlots = pLayout->pIndex + nIndexSize;
    pLayout->pStepSlots = pLayout->pParamSlots + nParams;
    pLayout->nIndexSize = (uint32_t)nIndexSize;
    for (i = 0; i < nIndexSize; i++) pLayout->pIndex[i] = -1;
    pLayout->nArgumentsSlot = pLayout->nSelfSlot = -1;
    if (pFn->bNeedsArguments) pLayout->nArgumentsSlot = layout_add(pLayout, sArguments, sizeof(sArguments) - 1, xx_js_hash_str(sArguments, sizeof(sArguments) - 1));
    if (pFn->pStr && pFn->pStr[0] && pFn->nNum != 0 && pFn->bStrKey) pLayout->nSelfSlot = layout_add(pLayout, pFn->pStr, pFn->nStrSize, pFn->nStrHash);
    /* The function name is outside its activation. A parameter, arguments
     * binding or hoisted declaration of that name shadows it. */
    if (pLayout->nSelfSlot >= 0 && pLayout->nSelfSlot != pLayout->nArgumentsSlot) pLayout->pEntries[pLayout->nSelfSlot].bSelf = 1;
    for (i = 0; i < nParams; i++) {
        JSNode *pParam = pParams->ppList[i];
        pLayout->pParamSlots[i] = layout_add(pLayout, pParam->pStr, pParam->nStrSize, pParam->nStrHash);
        pLayout->pEntries[pLayout->pParamSlots[i]].bSelf = 0;
    }
    for (i = 0; i < nSteps; i++) {
        JSHoistStep *pStep = &pPlan->steps[i];
        JSNode *pNode = pStep->pNode;
        int32_t nSlot = -1;
        if (pStep->nCheckDepth > pLayout->nMaxDepth) pLayout->nMaxDepth = pStep->nCheckDepth;
        if (pNode) {
            if (pStep->nDepth > pLayout->nMaxDepth) pLayout->nMaxDepth = pStep->nDepth;
            nSlot = layout_add(pLayout, pNode->pStr, pNode->nStrSize, pNode->nStrHash);
            pLayout->pEntries[nSlot].bSelf = 0;
            if (pNode->type != N_FUNCTION) nSlot = -1;
        }
        pLayout->pStepSlots[i] = nSlot;
    }
    /* A fresh record gets the sizes that inserting the bindings one by one
     * would at least have reached; none at all for an empty record. */
    if (pLayout->nCount) {
        uint32_t nCapacity = JS_PROPS_INITIAL, nIndex = JS_PROPS_INITIAL_INDEX;
        while (nCapacity < pLayout->nCount) nCapacity *= 2;
        while (nIndex < (pLayout->nCount + 1) * 2) nIndex *= 2;
        pLayout->nCapacity = nCapacity;
        if (nIndex != pLayout->nIndexSize) {
            /* Rebuild the (oversized) working index at its final size. */
            pLayout->nIndexSize = nIndex;
            for (i = 0; i < nIndex; i++) pLayout->pIndex[i] = -1;
            for (i = 0; i < pLayout->nCount; i++) {
                size_t nSlot = pLayout->pEntries[i].nHash & (nIndex - 1);
                while (pLayout->pIndex[nSlot] != -1) nSlot = (nSlot + 1) & (nIndex - 1);
                pLayout->pIndex[nSlot] = (int32_t)i;
            }
        }
    } else {
        pLayout->nCapacity = 0;
        pLayout->nIndexSize = 0;
    }
    return pLayout;
}

static inline void layout_assign_slot(JSNode *pNode, JSScopeLayout *pLayout)
{
    pNode->nSlot = layout_find(pLayout, pNode->pStr, pNode->nStrSize, pNode->nStrHash);
    pNode->pLayout = pLayout;
}

/* Tells every identifier evaluated in the function's own activation (nested
 * functions have their own layout) where the layout binds its name. The ->a
 * spine is walked iteratively, as everywhere else. */
static void layout_assign_slots(JSNode *pNode, JSScopeLayout *pLayout)
{
    while (pNode) {
        size_t i;
        if (pNode->type == N_FUNCTION) return;
        if ((pNode->type == N_IDENT || pNode->type == N_VARDECL) && pNode->pStr && pNode->bStrKey) layout_assign_slot(pNode, pLayout);
        if (pNode->b) layout_assign_slots(pNode->b, pLayout);
        if (pNode->c) layout_assign_slots(pNode->c, pLayout);
        if (pNode->d) layout_assign_slots(pNode->d, pLayout);
        for (i = 0; i < pNode->nList; i++) layout_assign_slots(pNode->ppList[i], pLayout);
        pNode = pNode->a;
    }
}

/* What a node needs besides its children: hashes, the form of an assignment,
 * a compiled literal. */
void js_prepare_node(JSNode *pNode)
{
    /* Source identifiers already carry the hash of their token span.
     * Bytecode names still use their first NUL as the end. */
    if (pNode->pStr && !pNode->bStrKey && (pNode->type == N_IDENT || pNode->type == N_VARDECL || pNode->type == N_FUNCTION || pNode->type == N_MEMBER)) {
        pNode->nStrSize = xx_rt_strlen(pNode->pStr);
        pNode->nStrHash = xx_js_hash_str(pNode->pStr, pNode->nStrSize);
        pNode->bStrKey = 1;
    }
    /* An object-literal key carries its byte count in nNum (it may hold
     * NUL bytes); the literal's entries borrow the spelling. */
    if (pNode->type == N_PROP && pNode->pStr && pNode->nNum >= 0 && pNode->nNum <= 2147483647.0) {
        pNode->nStrSize = (size_t)pNode->nNum;
        pNode->nStrHash = xx_js_hash_str(pNode->pStr, pNode->nStrSize);
        pNode->bStrKey = 1;
    }
    /* The two self-append forms eval_assign looks for; see there. */
    if (pNode->type == N_ASSIGN && pNode->op == OP_ASSIGN && pNode->a && pNode->b) {
        JSNode *pTarget = pNode->a, *pValue = pNode->b;
        uint8_t nKind = JS_ASSIGN_PLAIN;
        if (pTarget->type == N_IDENT && pValue->type == N_BINARY && pValue->op == OP_ADD) {
            if (!pValue->a || (pValue->a->type == N_IDENT && (!pTarget->pStr || !pValue->a->pStr))) nKind = 0;
            else if (pValue->a->type == N_IDENT && !xx_rt_strcmp(pTarget->pStr, pValue->a->pStr)) nKind = JS_ASSIGN_ADD;
        } else if (pTarget->type == N_IDENT && pValue->type == N_CALL && pValue->nList == 1) {
            JSNode *pCallee = pValue->a;
            if (!pCallee || (pCallee->type == N_MEMBER && (!pCallee->pStr || !pCallee->a || !pTarget->pStr || (pCallee->a->type == N_IDENT && !pCallee->a->pStr)))) nKind = 0;
            else if (pCallee->type == N_MEMBER && !xx_rt_strcmp(pCallee->pStr, "concat") && pCallee->a->type == N_IDENT && !xx_rt_strcmp(pTarget->pStr, pCallee->a->pStr))
                nKind = JS_ASSIGN_CONCAT;
        }
        pNode->nAssignKind = nKind;
    }
    if (pNode->type == N_REGEXP && !pNode->u2.pRegExpLiteral) {
        char *pError = NULL;
        pNode->u2.pRegExpLiteral = js_compile_regexp(pNode->pStr ? pNode->pStr : "", pNode->u1.pStr2 ? pNode->u1.pStr2 : "", &pError);
        if (pNode->bInArena && pNode->u2.pRegExpLiteral) {
            JSSourceProgram *pProgram = (JSSourceProgram *)pNode->pSourceRoot;
            JSLiteralRef *pRef = (JSLiteralRef *)source_alloc(pNode->pSourceRoot, sizeof(*pRef));
            pRef->pRegExp = pNode->u2.pRegExpLiteral;
            pRef->pNext = pProgram->pLiterals;
            pProgram->pLiterals = pRef;
        }
        /* Preserve evaluation-time errors for invalid, unreachable literals. */
        xx_js_free(pError);
    }
}

/* Only a variable reference can observe the arguments binding or obtain eval.
 * Literal strings, object keys and member spellings do not read a variable.
 * Identifier references propagate from nested functions because closures can
 * observe enclosing scopes. */
unsigned js_prepare_info(const JSNode *pNode)
{
    if (pNode->type == N_IDENT) {
        if (pNode->pStr &&
            ((pNode->nStrSize == 9 && !xx_rt_memcmp(pNode->pStr, "arguments", 9)) || (pNode->nStrSize == 4 && !xx_rt_memcmp(pNode->pStr, "eval", 4))))
            return JS_PREPARE_ARGUMENTS;
        return 0;
    }
    if (pNode->type == N_VAR || (pNode->type == N_FUNCTION && pNode->nNum == 0 && pNode->pStr)) return JS_PREPARE_HOIST;
    return 0;
}

static void prepare_function(JSNode *pNode, unsigned nInfo)
{
    pNode->bNeedsArguments = (nInfo & JS_PREPARE_ARGUMENTS) != 0;
    pNode->bNeedsHoist = (nInfo & JS_PREPARE_HOIST) != 0;
    if (pNode->bNeedsHoist && !pNode->u1.pHoistPlan) pNode->u1.pHoistPlan = prepare_hoist_plan(pNode->b);
    if (!pNode->pLayout) pNode->pLayout = prepare_scope_layout(pNode);
}

void js_prepare_function(JSNodePrepare *pPrepare, JSNode *pNode, unsigned nInfo, size_t nMark)
{
    size_t i;
    prepare_function(pNode, nInfo);
    if (pNode->pLayout) {
        for (i = nMark; i < pPrepare->nNames; i++) layout_assign_slot(pPrepare->ppNames[i], pNode->pLayout);
    }
    pPrepare->nNames = nMark;
}

/* Returns conservative function-call metadata to the enclosing function. One
 * traversal replaces a separate scan of every function body (including
 * repeated scans of nested bodies). */
static unsigned prepare_program_node(JSNode *pNode, unsigned nDepth)
{
    unsigned nInfo = 0;
    /* Beyond the analysis ceiling retain the original allocations. We still
     * prepare hashes/literals so that even deeply nested ASTs stay immutable.
     * The parser's own recursion limit bounds this traversal; left-associated
     * expression chains are walked iteratively below. */
    if (pNode && nDepth >= JS_PREPARE_MAX_DEPTH) nInfo = JS_PREPARE_ARGUMENTS | JS_PREPARE_HOIST;
    while (pNode) {
        size_t i;
        unsigned nChildren = 0;
        JSNode *pLeft = pNode->a;
        js_prepare_node(pNode);
        if (pNode->b) nChildren |= prepare_program_node(pNode->b, nDepth + 1);
        if (pNode->c) nChildren |= prepare_program_node(pNode->c, nDepth + 1);
        if (pNode->d) nChildren |= prepare_program_node(pNode->d, nDepth + 1);
        for (i = 0; i < pNode->nList; i++) nChildren |= prepare_program_node(pNode->ppList[i], nDepth + 1);
        if (pNode->type == N_FUNCTION) {
            int bFirst = !pNode->pLayout;
            /* Parameters use N_IDENT nodes too, but their spellings declare
             * bindings rather than reading arguments or obtaining eval. */
            (void)prepare_program_node(pLeft, nDepth + 1);
            prepare_function(pNode, nChildren);
            if (bFirst && pNode->pLayout) layout_assign_slots(pNode->b, pNode->pLayout);
            pLeft = NULL; /* parameter list was prepared above */
        }
        nInfo |= nChildren | js_prepare_info(pNode);
        pNode = pLeft;
    }
    return nInfo;
}

void js_prepare_root(JSNode *pNode)
{
    if (pNode && pNode->type == N_PROGRAM && !pNode->u1.pHoistPlan) pNode->u1.pHoistPlan = prepare_hoist_plan(pNode);
}

void js_prepare_program(JSNode *pNode)
{
    (void)prepare_program_node(pNode, 0);
    js_prepare_root(pNode);
}

/* After an error the stream reports end of input, so every loop and every
 * recursive descent unwinds on its own without a non-local jump.          */
static JSToken *tok(JSParser *pParser)
{
    /* A label at the very end of the input steps past the EOF token; the
     * EOF token answers every read beyond the stream. */
    if (pParser->bError || (pParser->nPos >= pParser->lexer.nCount)) {
        return &pParser->lexer.pTokens[pParser->lexer.nCount - 1];
    }

    return &pParser->lexer.pTokens[pParser->nPos];
}

static JSToken *tok_at(JSParser *pParser, size_t nOffset)
{
    size_t nIndex = pParser->nPos + nOffset;

    if (nIndex >= pParser->lexer.nCount) {
        nIndex = pParser->lexer.nCount - 1;
    }

    return &pParser->lexer.pTokens[nIndex];
}

static void parse_error(JSParser *pParser, const char *pMessage)
{
    char sBuf[512];

    if (pParser->bError) {
        return; /* keep the first diagnostic */
    }

    xx_rt_snprintf(sBuf, sizeof(sBuf), "SyntaxError: %s (line %d)", pMessage, tok(pParser)->nLine);
    xx_js_free(pParser->pError);
    pParser->pError = xx_js_strdup(sBuf);
    pParser->bError = 1;
}

/* Guards one level of the descent. A refused level reports the error and
 * returns 0, which unwinds through the existing bError plumbing.        */
static int enter_recursion(JSParser *pParser)
{
    if (pParser->nDepth >= JS_MAX_PARSE_DEPTH) {
        parse_error(pParser, "too much recursion");

        return 0;
    }

    pParser->nDepth++;

    return 1;
}

static int accept(JSParser *pParser, JSTokType type)
{
    if (tok(pParser)->type == type) {
        pParser->nPos++;
        return 1;
    }

    return 0;
}

static void expect(JSParser *pParser, JSTokType type, const char *pWhat)
{
    if (!accept(pParser, type)) {
        char sBuf[128];

        xx_rt_snprintf(sBuf, sizeof(sBuf), "expected %s", pWhat);
        parse_error(pParser, sBuf);
    }
}

/* Automatic semicolon insertion. */
static void consume_semicolon(JSParser *pParser)
{
    if (accept(pParser, T_SEMI)) {
        return;
    }

    if ((tok(pParser)->type == T_RBRACE) || (tok(pParser)->type == T_EOF) || tok(pParser)->bNewLineBefore) {
        return;
    }

    parse_error(pParser, "expected ';'");
}

/* Source text can be modified as soon as evaluation returns. Copy counted
 * spans, including embedded NULs in string literals, before publishing. */
static char *parser_text(JSParser *pParser, const char *pText, size_t nSize)
{
    char *pResult;
    if (!pText) return NULL;
    pResult = (char *)source_alloc(pParser->pRoot, nSize + 1);
    if (nSize) xx_rt_memcpy(pResult, pText, nSize);
    pResult[nSize] = '\0';
    return pResult;
}

static char *token_text(JSParser *pParser, const JSToken *pToken)
{
    return parser_text(pParser, pToken->pText, pToken->value.nTextSize);
}

static char *token_key(JSParser *pParser, JSNode *pNode, const JSToken *pToken)
{
    if (pToken->pText) {
        pNode->nStrSize = pToken->value.nTextSize;
        pNode->nStrHash = xx_js_hash_str(pToken->pText, pNode->nStrSize);
        pNode->bStrKey = 1;
    }
    return token_text(pParser, pToken);
}

/* Identifier-like tokens usable as property names. */
static char *property_name(JSParser *pParser, JSNode *pNode)
{
    JSToken *pTok = tok(pParser);

    if ((pTok->type == T_IDENT) || ((pTok->type >= T_BREAK) && (pTok->type <= T_FALSE))) {
        char *pResult = pNode->type == N_MEMBER ? token_key(pParser, pNode, pTok) : token_text(pParser, pTok);
        pParser->nPos++;

        return pResult;
    }

    parse_error(pParser, "expected property name");

    return NULL;
}

/* -------------------------------------------------------------- literals  */

static JSNode *parse_object_literal(JSParser *pParser)
{
    JSNode *pNode = node_new(N_OBJECT, tok(pParser)->nLine);

    expect(pParser, T_LBRACE, "'{'");

    while ((tok(pParser)->type != T_RBRACE) && (tok(pParser)->type != T_EOF)) {
        JSNode *pProp = node_new(N_PROP, tok(pParser)->nLine);

        if (tok(pParser)->type == T_STRING) {
            /* The lexer keeps embedded NULs, so the key carries its byte
             * count the same way N_STR does.                            */
            pProp->pStr = token_text(pParser, tok(pParser));
            pProp->nNum = (double)tok(pParser)->value.nTextSize;
            pParser->nPos++;
        } else if (tok(pParser)->type == T_NUMBER) {
            char sBuf[64];

            /* ECMAScript ToString(Number), so the literal key and a computed
             * lookup of the same number agree.                              */
            xx_rt_dtoa_shortest(tok(pParser)->value.nNum, sBuf, sizeof(sBuf));
            pProp->pStr = parser_text(pParser, sBuf, xx_rt_strlen(sBuf));
            pProp->nNum = (double)xx_rt_strlen(sBuf);
            pParser->nPos++;
        } else {
            pProp->pStr = property_name(pParser, pProp);
            pProp->nNum = (pProp->pStr != NULL) ? (double)xx_rt_strlen(pProp->pStr) : 0;
        }

        expect(pParser, T_COLON, "':'");
        pProp->a = parse_assignment(pParser, 0);
        node_add(pNode, pProp);

        if (!accept(pParser, T_COMMA)) {
            break;
        }
    }

    expect(pParser, T_RBRACE, "'}'");

    return pNode;
}

static JSNode *parse_array_literal(JSParser *pParser)
{
    JSNode *pNode = node_new(N_ARRAY, tok(pParser)->nLine);

    expect(pParser, T_LBRACKET, "'['");

    while ((tok(pParser)->type != T_RBRACKET) && (tok(pParser)->type != T_EOF)) {
        if (tok(pParser)->type == T_COMMA) {
            node_add(pNode, node_new(N_EMPTY, tok(pParser)->nLine));
            pParser->nPos++;
            continue;
        }

        node_add(pNode, parse_assignment(pParser, 0));

        if (!accept(pParser, T_COMMA)) {
            break;
        }
    }

    expect(pParser, T_RBRACKET, "']'");

    return pNode;
}

/* ------------------------------------------------------------ expression  */

static JSNode *parse_primary(JSParser *pParser)
{
    JSToken *pTok = tok(pParser);
    JSNode *pNode = NULL;

    switch (pTok->type) {
        case T_NUMBER:
            pNode = node_new(N_NUM, pTok->nLine);
            pNode->nNum = pTok->value.nNum;
            pParser->nPos++;
            return pNode;

        case T_STRING:
            pNode = node_new(N_STR, pTok->nLine);
            pNode->pStr = token_text(pParser, pTok);
            pNode->nNum = (double)pTok->value.nTextSize;
            pParser->nPos++;
            return pNode;

        case T_REGEXP:
            pNode = node_new(N_REGEXP, pTok->nLine);
            pNode->pStr = parser_text(pParser, pTok->pText, xx_rt_strlen(pTok->pText));
            pNode->u1.pStr2 = parser_text(pParser, pTok->value.pFlags, xx_rt_strlen(pTok->value.pFlags));
            pParser->nPos++;
            return pNode;

        case T_IDENT:
            pNode = node_new(N_IDENT, pTok->nLine);
            pNode->pStr = token_key(pParser, pNode, pTok);
            pParser->nPos++;
            return pNode;

        case T_THIS: pParser->nPos++; return node_new(N_THIS, pTok->nLine);

        case T_NULL: pParser->nPos++; return node_new(N_NULL, pTok->nLine);

        case T_TRUE:
        case T_FALSE:
            pNode = node_new(N_BOOL, pTok->nLine);
            pNode->nNum = (pTok->type == T_TRUE) ? 1 : 0;
            pParser->nPos++;
            return pNode;

        case T_LBRACKET: return parse_array_literal(pParser);
        case T_LBRACE: return parse_object_literal(pParser);
        case T_FUNCTION: return parse_function(pParser, 1);

        case T_LPAREN: {
            JSNode *pInner = NULL;

            pParser->nPos++;
            pInner = parse_expression(pParser, 0);
            expect(pParser, T_RPAREN, "')'");

            return pInner;
        }

        default: break;
    }

    parse_error(pParser, "unexpected token in expression");

    return NULL;
}

static void parse_arguments(JSParser *pParser, JSNode *pNode)
{
    expect(pParser, T_LPAREN, "'('");

    while ((tok(pParser)->type != T_RPAREN) && (tok(pParser)->type != T_EOF)) {
        node_add(pNode, parse_assignment(pParser, 0));

        if (!accept(pParser, T_COMMA)) {
            break;
        }
    }

    expect(pParser, T_RPAREN, "')'");
}

static JSNode *parse_member_tail(JSParser *pParser, JSNode *pBase, int bAllowCall)
{
    for (;;) {
        if (tok(pParser)->type == T_DOT) {
            JSNode *pNode = node_new(N_MEMBER, tok(pParser)->nLine);

            pParser->nPos++;
            pNode->a = pBase;
            pNode->pStr = property_name(pParser, pNode);
            pBase = pNode;
        } else if (tok(pParser)->type == T_LBRACKET) {
            JSNode *pNode = node_new(N_INDEX, tok(pParser)->nLine);

            pParser->nPos++;
            pNode->a = pBase;
            pNode->b = parse_expression(pParser, 0);
            expect(pParser, T_RBRACKET, "']'");
            pBase = pNode;
        } else if (bAllowCall && (tok(pParser)->type == T_LPAREN)) {
            JSNode *pNode = node_new(N_CALL, tok(pParser)->nLine);

            pNode->a = pBase;
            parse_arguments(pParser, pNode);
            pBase = pNode;
        } else {
            break;
        }
    }

    return pBase;
}

static JSNode *parse_new(JSParser *pParser)
{
    JSNode *pNode = NULL;
    JSNode *pCallee = NULL;

    if (!enter_recursion(pParser)) {
        return NULL;
    }

    pNode = node_new(N_NEW, tok(pParser)->nLine);

    expect(pParser, T_NEW, "'new'");

    if (tok(pParser)->type == T_NEW) {
        pCallee = parse_new(pParser);
    } else {
        pCallee = parse_primary(pParser);
        pCallee = parse_member_tail(pParser, pCallee, 0);
    }

    pNode->a = pCallee;

    if (tok(pParser)->type == T_LPAREN) {
        parse_arguments(pParser, pNode);
    }

    pParser->nDepth--;

    return parse_member_tail(pParser, pNode, 1);
}

static JSNode *parse_left_hand_side(JSParser *pParser)
{
    JSNode *pNode = NULL;

    if (tok(pParser)->type == T_NEW) {
        return parse_new(pParser);
    }

    pNode = parse_primary(pParser);

    return parse_member_tail(pParser, pNode, 1);
}

static JSNode *parse_postfix(JSParser *pParser)
{
    JSNode *pNode = parse_left_hand_side(pParser);

    if (((tok(pParser)->type == T_INC) || (tok(pParser)->type == T_DEC)) && (!tok(pParser)->bNewLineBefore)) {
        JSNode *pUpdate = node_new(N_UPDATE, tok(pParser)->nLine);

        pUpdate->op = (tok(pParser)->type == T_INC) ? OP_INC : OP_DEC;
        pUpdate->nNum = 0; /* postfix */
        pUpdate->a = pNode;
        pParser->nPos++;

        return pUpdate;
    }

    return pNode;
}

static JSNode *parse_unary_inner(JSParser *pParser)
{
    JSToken *pTok = tok(pParser);
    JSOp op = OP_NONE;

    switch (pTok->type) {
        case T_NOT: op = OP_NOT; break;
        case T_BNOT: op = OP_BNOT; break;
        case T_ADD: op = OP_POS; break;
        case T_SUB: op = OP_NEG; break;
        case T_TYPEOF: op = OP_TYPEOF; break;
        case T_VOID: op = OP_VOID; break;
        case T_DELETE: op = OP_DELETE; break;
        default: break;
    }

    if (op != OP_NONE) {
        JSNode *pNode = node_new(N_UNARY, pTok->nLine);

        pParser->nPos++;
        pNode->op = op;
        pNode->a = parse_unary(pParser);

        return pNode;
    }

    if ((pTok->type == T_INC) || (pTok->type == T_DEC)) {
        JSNode *pNode = node_new(N_UPDATE, pTok->nLine);

        pParser->nPos++;
        pNode->op = (pTok->type == T_INC) ? OP_INC : OP_DEC;
        pNode->nNum = 1; /* prefix */
        pNode->a = parse_unary(pParser);

        return pNode;
    }

    return parse_postfix(pParser);
}

static JSNode *parse_unary(JSParser *pParser)
{
    JSNode *pNode = NULL;

    if (!enter_recursion(pParser)) {
        return NULL;
    }

    pNode = parse_unary_inner(pParser);
    pParser->nDepth--;

    return pNode;
}

typedef struct {
    JSTokType token;
    JSOp op;
    int nPrecedence;
} BinOpInfo;

static const BinOpInfo g_binOps[] = {{T_MUL, OP_MUL, 11},
                                     {T_DIV, OP_DIV, 11},
                                     {T_MOD, OP_MOD, 11},
                                     {T_ADD, OP_ADD, 10},
                                     {T_SUB, OP_SUB, 10},
                                     {T_SHL, OP_SHL, 9},
                                     {T_SHR, OP_SHR, 9},
                                     {T_USHR, OP_USHR, 9},
                                     {T_LT, OP_LT, 8},
                                     {T_GT, OP_GT, 8},
                                     {T_LE, OP_LE, 8},
                                     {T_GE, OP_GE, 8},
                                     {T_INSTANCEOF, OP_INSTANCEOF, 8},
                                     {T_IN, OP_IN, 8},
                                     {T_EQ, OP_EQ, 7},
                                     {T_NE, OP_NE, 7},
                                     {T_SEQ, OP_SEQ, 7},
                                     {T_SNE, OP_SNE, 7},
                                     {T_AND, OP_AND, 6},
                                     {T_XOR, OP_XOR, 5},
                                     {T_OR, OP_OR, 4},
                                     {T_LAND, OP_LAND, 3},
                                     {T_LOR, OP_LOR, 2},
                                     {T_EOF, OP_NONE, 0}};

static JSNode *parse_binary(JSParser *pParser, int nMinPrecedence, int bNoIn)
{
    JSNode *pLeft = parse_unary(pParser);

    for (;;) {
        int i = 0;
        const BinOpInfo *pInfo = NULL;

        for (i = 0; g_binOps[i].nPrecedence; i++) {
            if (g_binOps[i].token == tok(pParser)->type) {
                pInfo = &g_binOps[i];
                break;
            }
        }

        if (pInfo == NULL) {
            break;
        }

        if (bNoIn && (pInfo->op == OP_IN)) {
            break;
        }

        if (pInfo->nPrecedence < nMinPrecedence) {
            break;
        }

        {
            JSNode *pNode = node_new((pInfo->op == OP_LAND) || (pInfo->op == OP_LOR) ? N_LOGICAL : N_BINARY, tok(pParser)->nLine);

            pParser->nPos++;
            pNode->op = pInfo->op;
            pNode->a = pLeft;
            pNode->b = parse_binary(pParser, pInfo->nPrecedence + 1, bNoIn);
            pLeft = pNode;
        }
    }

    return pLeft;
}

static JSNode *parse_conditional(JSParser *pParser, int bNoIn)
{
    JSNode *pTest = parse_binary(pParser, 1, bNoIn);

    if (tok(pParser)->type == T_QUESTION) {
        JSNode *pNode = node_new(N_COND, tok(pParser)->nLine);

        pParser->nPos++;
        pNode->a = pTest;
        pNode->b = parse_assignment(pParser, 0);
        expect(pParser, T_COLON, "':'");
        pNode->c = parse_assignment(pParser, bNoIn);

        return pNode;
    }

    return pTest;
}

static JSOp assign_op(JSTokType type)
{
    switch (type) {
        case T_ASSIGN: return OP_ASSIGN;
        case T_ADD_ASSIGN: return OP_ADD;
        case T_SUB_ASSIGN: return OP_SUB;
        case T_MUL_ASSIGN: return OP_MUL;
        case T_DIV_ASSIGN: return OP_DIV;
        case T_MOD_ASSIGN: return OP_MOD;
        case T_AND_ASSIGN: return OP_AND;
        case T_OR_ASSIGN: return OP_OR;
        case T_XOR_ASSIGN: return OP_XOR;
        case T_SHL_ASSIGN: return OP_SHL;
        case T_SHR_ASSIGN: return OP_SHR;
        case T_USHR_ASSIGN: return OP_USHR;
        default: return OP_NONE;
    }
}

static JSNode *parse_assignment(JSParser *pParser, int bNoIn)
{
    JSNode *pLeft = NULL;
    JSOp op = OP_NONE;

    if (!enter_recursion(pParser)) {
        return NULL;
    }

    pLeft = parse_conditional(pParser, bNoIn);
    op = assign_op(tok(pParser)->type);

    if (op != OP_NONE) {
        JSNode *pNode = NULL;

        if ((pLeft->type != N_IDENT) && (pLeft->type != N_MEMBER) && (pLeft->type != N_INDEX)) {
            parse_error(pParser, "invalid assignment target");
        }

        pNode = node_new(N_ASSIGN, tok(pParser)->nLine);
        pNode->op = op;
        pParser->nPos++;
        pNode->a = pLeft;
        pNode->b = parse_assignment(pParser, bNoIn);
        pLeft = pNode;
    }

    pParser->nDepth--;

    return pLeft;
}

static JSNode *parse_expression(JSParser *pParser, int bNoIn)
{
    JSNode *pNode = parse_assignment(pParser, bNoIn);

    while (tok(pParser)->type == T_COMMA) {
        JSNode *pSeq = node_new(N_SEQ, tok(pParser)->nLine);

        pParser->nPos++;
        pSeq->a = pNode;
        pSeq->b = parse_assignment(pParser, bNoIn);
        pNode = pSeq;
    }

    return pNode;
}

/* ------------------------------------------------------------- functions  */

static JSNode *parse_block(JSParser *pParser)
{
    JSNode *pNode = node_new(N_BLOCK, tok(pParser)->nLine);

    expect(pParser, T_LBRACE, "'{'");

    while ((tok(pParser)->type != T_RBRACE) && (tok(pParser)->type != T_EOF)) {
        node_add(pNode, parse_statement(pParser));
    }

    expect(pParser, T_RBRACE, "'}'");

    return pNode;
}

static JSNode *parse_function(JSParser *pParser, int bExpression)
{
    JSNode *pNode = node_new(N_FUNCTION, tok(pParser)->nLine);

    expect(pParser, T_FUNCTION, "'function'");

    if (tok(pParser)->type == T_IDENT) {
        pNode->pStr = token_key(pParser, pNode, tok(pParser));
        pParser->nPos++;
    } else if (!bExpression) {
        parse_error(pParser, "expected function name");
    }

    pNode->a = node_new(N_BLOCK, tok(pParser)->nLine); /* parameter list holder */

    expect(pParser, T_LPAREN, "'('");

    while ((tok(pParser)->type != T_RPAREN) && (tok(pParser)->type != T_EOF)) {
        JSNode *pParam = node_new(N_IDENT, tok(pParser)->nLine);

        if (tok(pParser)->type != T_IDENT) {
            parse_error(pParser, "expected parameter name");
        }

        pParam->pStr = token_key(pParser, pParam, tok(pParser));
        pParser->nPos++;
        node_add(pNode->a, pParam);

        if (!accept(pParser, T_COMMA)) {
            break;
        }
    }

    expect(pParser, T_RPAREN, "')'");

    pNode->b = parse_block(pParser);
    pNode->nNum = bExpression ? 1 : 0;

    return pNode;
}

/* ------------------------------------------------------------ statements  */

static JSNode *parse_var_statement(JSParser *pParser, int bNoIn)
{
    JSNode *pNode = node_new(N_VAR, tok(pParser)->nLine);

    expect(pParser, T_VAR, "'var'");

    for (;;) {
        JSNode *pDecl = node_new(N_VARDECL, tok(pParser)->nLine);

        if (tok(pParser)->type != T_IDENT) {
            parse_error(pParser, "expected variable name");
        }

        pDecl->pStr = token_key(pParser, pDecl, tok(pParser));
        pParser->nPos++;

        if (accept(pParser, T_ASSIGN)) {
            pDecl->a = parse_assignment(pParser, bNoIn);
        }

        node_add(pNode, pDecl);

        if (!accept(pParser, T_COMMA)) {
            break;
        }
    }

    return pNode;
}

static JSNode *parse_for(JSParser *pParser)
{
    int nLine = tok(pParser)->nLine;
    JSNode *pInit = NULL;

    expect(pParser, T_FOR, "'for'");
    expect(pParser, T_LPAREN, "'('");

    if (tok(pParser)->type == T_SEMI) {
        pInit = NULL;
    } else if (tok(pParser)->type == T_VAR) {
        pInit = parse_var_statement(pParser, 1);
    } else {
        pInit = node_new(N_EXPRSTMT, nLine);
        pInit->a = parse_expression(pParser, 1);
    }

    if (tok(pParser)->type == T_IN) {
        JSNode *pNode = node_new(N_FORIN, nLine);

        /* for (var a, b in o) is an early error: one binding only. */
        if (pInit && (pInit->type == N_VAR) && (pInit->nList != 1)) {
            parse_error(pParser, "invalid for-in variable declaration");
        }
        pParser->nPos++;
        pNode->a = pInit;
        pNode->b = parse_expression(pParser, 0);
        expect(pParser, T_RPAREN, "')'");
        pNode->d = parse_statement(pParser);

        return pNode;
    }

    {
        JSNode *pNode = node_new(N_FOR, nLine);

        pNode->a = pInit;
        expect(pParser, T_SEMI, "';'");

        if (tok(pParser)->type != T_SEMI) {
            pNode->b = parse_expression(pParser, 0);
        }

        expect(pParser, T_SEMI, "';'");

        if (tok(pParser)->type != T_RPAREN) {
            pNode->c = parse_expression(pParser, 0);
        }

        expect(pParser, T_RPAREN, "')'");
        pNode->d = parse_statement(pParser);

        return pNode;
    }
}

static JSNode *parse_switch(JSParser *pParser)
{
    JSNode *pNode = node_new(N_SWITCH, tok(pParser)->nLine);

    expect(pParser, T_SWITCH, "'switch'");
    expect(pParser, T_LPAREN, "'('");
    pNode->a = parse_expression(pParser, 0);
    expect(pParser, T_RPAREN, "')'");
    expect(pParser, T_LBRACE, "'{'");

    while ((tok(pParser)->type != T_RBRACE) && (tok(pParser)->type != T_EOF)) {
        JSNode *pCase = node_new(N_CASE, tok(pParser)->nLine);

        if (accept(pParser, T_CASE)) {
            pCase->a = parse_expression(pParser, 0);
        } else {
            expect(pParser, T_DEFAULT, "'case' or 'default'");
        }

        expect(pParser, T_COLON, "':'");

        while ((tok(pParser)->type != T_CASE) && (tok(pParser)->type != T_DEFAULT) && (tok(pParser)->type != T_RBRACE) && (tok(pParser)->type != T_EOF)) {
            node_add(pCase, parse_statement(pParser));
        }

        node_add(pNode, pCase);
    }

    expect(pParser, T_RBRACE, "'}'");

    return pNode;
}

static JSNode *parse_try(JSParser *pParser)
{
    JSNode *pNode = node_new(N_TRY, tok(pParser)->nLine);

    expect(pParser, T_TRY, "'try'");
    pNode->a = parse_block(pParser);

    if (accept(pParser, T_CATCH)) {
        if (accept(pParser, T_LPAREN)) {
            if (tok(pParser)->type != T_IDENT) {
                parse_error(pParser, "expected catch parameter");
            }

            pNode->pStr = token_text(pParser, tok(pParser));
            pParser->nPos++;
            expect(pParser, T_RPAREN, "')'");
        }

        pNode->b = parse_block(pParser);
    }

    if (accept(pParser, T_FINALLY)) {
        pNode->c = parse_block(pParser);
    }
    if (!pNode->b && !pNode->c) {
        parse_error(pParser, "missing catch or finally after try");
    }

    return pNode;
}

static JSNode *parse_statement_inner(JSParser *pParser)
{
    JSToken *pTok = tok(pParser);

    switch (pTok->type) {
        case T_LBRACE: return parse_block(pParser);

        case T_SEMI: pParser->nPos++; return node_new(N_EMPTY, pTok->nLine);
        case T_DEBUGGER: {
            JSNode *pNode = node_new(N_DEBUGGER, pTok->nLine);
            pParser->nPos++;
            consume_semicolon(pParser);
            return pNode;
        }

        case T_VAR: {
            JSNode *pNode = parse_var_statement(pParser, 0);

            consume_semicolon(pParser);

            return pNode;
        }

        case T_FUNCTION: return parse_function(pParser, 0);

        case T_IF: {
            JSNode *pNode = node_new(N_IF, pTok->nLine);

            pParser->nPos++;
            expect(pParser, T_LPAREN, "'('");
            pNode->a = parse_expression(pParser, 0);
            expect(pParser, T_RPAREN, "')'");
            pNode->b = parse_statement(pParser);

            if (accept(pParser, T_ELSE)) {
                pNode->c = parse_statement(pParser);
            }

            return pNode;
        }

        case T_WHILE: {
            JSNode *pNode = node_new(N_WHILE, pTok->nLine);

            pParser->nPos++;
            expect(pParser, T_LPAREN, "'('");
            pNode->a = parse_expression(pParser, 0);
            expect(pParser, T_RPAREN, "')'");
            pNode->d = parse_statement(pParser);

            return pNode;
        }

        case T_DO: {
            JSNode *pNode = node_new(N_DOWHILE, pTok->nLine);

            pParser->nPos++;
            pNode->d = parse_statement(pParser);
            expect(pParser, T_WHILE, "'while'");
            expect(pParser, T_LPAREN, "'('");
            pNode->a = parse_expression(pParser, 0);
            expect(pParser, T_RPAREN, "')'");
            accept(pParser, T_SEMI);

            return pNode;
        }

        case T_FOR: return parse_for(pParser);
        case T_SWITCH: return parse_switch(pParser);
        case T_TRY: return parse_try(pParser);

        case T_RETURN: {
            JSNode *pNode = node_new(N_RETURN, pTok->nLine);

            pParser->nPos++;

            if ((tok(pParser)->type != T_SEMI) && (tok(pParser)->type != T_RBRACE) && (tok(pParser)->type != T_EOF) && (!tok(pParser)->bNewLineBefore)) {
                pNode->a = parse_expression(pParser, 0);
            }

            consume_semicolon(pParser);

            return pNode;
        }

        case T_THROW: {
            JSNode *pNode = node_new(N_THROW, pTok->nLine);

            pParser->nPos++;
            pNode->a = parse_expression(pParser, 0);
            consume_semicolon(pParser);

            return pNode;
        }

        case T_BREAK:
        case T_CONTINUE: {
            JSNode *pNode = node_new((pTok->type == T_BREAK) ? N_BREAK : N_CONTINUE, pTok->nLine);

            pParser->nPos++;

            if ((tok(pParser)->type == T_IDENT) && (!tok(pParser)->bNewLineBefore)) {
                pNode->pStr = token_text(pParser, tok(pParser));
                pParser->nPos++;
            }

            consume_semicolon(pParser);

            return pNode;
        }

        default: break;
    }

    /* Labelled statement. */
    if ((pTok->type == T_IDENT) && (tok_at(pParser, 1)->type == T_COLON)) {
        JSNode *pNode = node_new(N_LABELED, pTok->nLine);

        pNode->pStr = token_text(pParser, pTok);
        pParser->nPos += 2;
        pNode->a = parse_statement(pParser);

        return pNode;
    }

    {
        JSNode *pNode = node_new(N_EXPRSTMT, pTok->nLine);

        pNode->a = parse_expression(pParser, 0);
        consume_semicolon(pParser);

        return pNode;
    }
}

static JSNode *parse_statement(JSParser *pParser)
{
    JSNode *pNode = NULL;

    if (!enter_recursion(pParser)) {
        return NULL;
    }

    {
        int nLine = tok(pParser)->nLine;
        int nColumn = tok(pParser)->nColumn;
        pNode = parse_statement_inner(pParser);
        if (pNode) {
            pNode->nLine = nLine;
            pNode->nColumn = nColumn;
        }
    }
    pParser->nDepth--;

    return pNode;
}

/* ---------------------------------------------------------------- driver  */

JSNode *js_parse_program(JSCtx *pCtx, const char *pSource, const char *pName, char **ppError)
{
    JSParser parser;
    JSNode *pProgram = NULL;
    char *pLexError = NULL;

    (void)pCtx;

    xx_rt_memset(&parser, 0, sizeof(parser));
    parser.pName = pName;

    if (!js_lex_run(&parser.lexer, pSource, &pLexError)) {
        if (ppError) {
            *ppError = pLexError;
        } else {
            xx_js_free(pLexError);
        }

        js_lex_free(&parser.lexer);

        return NULL;
    }

    pProgram = js_program_new(parser.lexer.nCount);
    js_node_set_source(pProgram, pName);
    parser.pRoot = pProgram;

    while ((tok(&parser)->type != T_EOF) && (!parser.bError)) {
        node_add(pProgram, parse_statement(&parser));
    }

    js_lex_free(&parser.lexer);

    if (parser.bError) {
        js_free_node(pProgram);

        if (ppError) {
            *ppError = parser.pError;
        } else {
            xx_js_free(parser.pError);
        }

        return NULL;
    }

    js_prepare_program(pProgram);
    return pProgram;
}
