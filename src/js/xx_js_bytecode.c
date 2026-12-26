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

/* xx_js_bytecode.c - bytecode files.
 *
 * Version 4: header; the number of nodes; the strings, each once; the syntax
 * tree; the executable code of the program and its functions (xx_js_code.h).
 * The engine runs that code; the tree supplies names, literals and line
 * numbers, and is what the debugger and the decompiler work on.
 *
 * Versions 1 to 3 hold only a tree, of fixed-size numbers and with every
 * string in place. They are read but no longer written, and their functions
 * are compiled when they are called. */

#include "xx_js_internal.h"
#include "xx_js_ast.h"
#include "xx_js_code.h"
#include "xxfclib/buf/xx_buf.h"

#define JS_BC_MAGIC_0 0x1B
#define JS_BC_MAGIC_1 'D'
#define JS_BC_MAGIC_2 'I'
#define JS_BC_MAGIC_3 'E'
#define JS_BC_VERSION 4
/* Serialized trees feed the same recursive evaluator as parsed source, so
 * their nesting must fit below the depth that evaluator is capped at; the
 * serializer and the reader both stop there instead of exhausting the stack. */
#define JS_BC_MAX_DEPTH 8000

/* What a node of versions 1 to 3 has. */
#define BC_FLAG_STR 0x0001
#define BC_FLAG_STR2 0x0002
#define BC_FLAG_NODE_A 0x0004
#define BC_FLAG_NODE_B 0x0008
#define BC_FLAG_NODE_C 0x0010
#define BC_FLAG_NODE_D 0x0020
#define BC_FLAG_LIST 0x0040
#define BC_FLAG_VARNAMES 0x0080
#define BC_FLAG_NUM 0x0100
#define BC_FLAG_SOURCE 0x0200

int js_is_bytecode(const void *pData, size_t nSize)
{
    const uint8_t *p = (const uint8_t *)pData;
    if (!p || nSize < 8) {
        return 0;
    }
    return (p[0] == JS_BC_MAGIC_0 && p[1] == JS_BC_MAGIC_1 && p[2] == JS_BC_MAGIC_2 && p[3] == JS_BC_MAGIC_3);
}

/* ----------------------------------------------------------- serialization  */

/* A node is
 *   the type, with BC_HEAD_OP and BC_HEAD_LINE;
 *   what it has, BC_HAS_...;
 *   with BC_HAS_MORE a second such byte, BC_MORE_...;
 *   the operator;
 *   the line as the difference to the node before and the column, or on the
 *   same line only the difference in columns;
 *   the number, the strings by their place in the table, and the children. */
#define BC_HEAD_TYPE 0x3Fu
#define BC_HEAD_OP 0x40u
#define BC_HEAD_LINE 0x80u
#define BC_HEAD_NONE 0x3Fu /* a missing entry of a list */
#define BC_HAS_STR 0x01u
#define BC_HAS_STR2 0x02u
#define BC_HAS_A 0x04u
#define BC_HAS_B 0x08u
#define BC_HAS_C 0x10u
#define BC_HAS_D 0x20u
#define BC_HAS_LIST 0x40u
#define BC_HAS_MORE 0x80u
#define BC_MORE_NUM 0x03u /* JS_CODE_NUM_... */
#define BC_MORE_SOURCE 0x08u

typedef struct {
    const char *pText; /* borrowed from the tree */
    uint32_t nSize;
    uint32_t nHash;
} BcString;

typedef struct {
    xx_buf_t tree;
    BcString *pStrings;
    uint32_t nStrings, nCapacity;
    uint32_t *pIndex; /* open addressing, place + 1; twice nCapacity slots */
    uint32_t nNodes;
    uint32_t nLine, nColumn;
} BcWriter;

static uint32_t *writer_find(BcWriter *w, const char *pText, uint32_t nSize, uint32_t nHash)
{
    uint32_t nMask = w->nCapacity * 2 - 1, i = nHash & nMask;
    while (w->pIndex[i]) {
        const BcString *pString = &w->pStrings[w->pIndex[i] - 1];
        if (pString->nHash == nHash && pString->nSize == nSize && !xx_rt_memcmp(pString->pText, pText, nSize)) break;
        i = (i + 1) & nMask;
    }
    return &w->pIndex[i];
}

static void write_string(BcWriter *w, const char *pText, size_t nTextSize)
{
    uint32_t nSize = (uint32_t)nTextSize, nHash = xx_js_hash_str(pText, nTextSize);
    uint32_t *pSlot;
    if (nTextSize > 0x7FFFFFFFu) {
        w->tree.failed = true;
        return;
    }
    if (w->nStrings == w->nCapacity) {
        uint32_t i;
        w->nCapacity = w->nCapacity ? w->nCapacity * 2 : 64;
        w->pStrings = (BcString *)xx_js_realloc(w->pStrings, w->nCapacity * sizeof(BcString));
        xx_js_free(w->pIndex);
        w->pIndex = (uint32_t *)xx_js_calloc((size_t)w->nCapacity * 2, sizeof(uint32_t));
        for (i = 0; i < w->nStrings; i++) *writer_find(w, w->pStrings[i].pText, w->pStrings[i].nSize, w->pStrings[i].nHash) = i + 1;
    }
    pSlot = writer_find(w, pText, nSize, nHash);
    if (!*pSlot) {
        BcString *pString = &w->pStrings[w->nStrings++];
        pString->pText = pText;
        pString->nSize = nSize;
        pString->nHash = nHash;
        *pSlot = w->nStrings;
    }
    js_code_put_u32(&w->tree, *pSlot - 1);
}

static void write_node(BcWriter *w, const JSNode *pNode, int nDepth)
{
    xx_buf_t *pBuf = &w->tree;
    /* The number of these is the size of the string. */
    int bSized = pNode->type == N_STR || pNode->type == N_PROP;
    unsigned nHead = pNode->type, nHas = 0, nMore = 0;
    uint32_t nLine = (uint32_t)pNode->nLine, nColumn = pNode->nColumn > 0 ? (uint32_t)pNode->nColumn : 0;
    uint8_t head[4];
    size_t nBytes = 0, i;

    if (pBuf->failed) return;
    if (nDepth >= JS_BC_MAX_DEPTH) {
        /* A left-leaning operator chain nests in ->a as deep as it is long;
         * the parser folds those iteratively, so without a ceiling a large
         * source overflows the native stack instead of failing cleanly. */
        pBuf->failed = true;
        return;
    }
    if (pNode->op) nHead |= BC_HEAD_OP;
    if (nLine != w->nLine) nHead |= BC_HEAD_LINE;
    if (pNode->pStr) nHas |= BC_HAS_STR;
    if (pNode->type == N_REGEXP && pNode->u1.pStr2) nHas |= BC_HAS_STR2;
    if (pNode->a) nHas |= BC_HAS_A;
    if (pNode->b) nHas |= BC_HAS_B;
    if (pNode->c) nHas |= BC_HAS_C;
    if (pNode->d) nHas |= BC_HAS_D;
    if (pNode->nList > 0 && pNode->ppList) nHas |= BC_HAS_LIST;
    if (!bSized && (pNode->type == N_NUM || pNode->nNum != 0.0)) nMore |= js_code_num_kind(pNode->nNum);
    if (pNode->type == N_PROGRAM && pNode->pSourceName) nMore |= BC_MORE_SOURCE;
    if (nMore) nHas |= BC_HAS_MORE;

    w->nNodes++;
    head[nBytes++] = (uint8_t)nHead;
    head[nBytes++] = (uint8_t)nHas;
    if (nMore) head[nBytes++] = (uint8_t)nMore;
    if (pNode->op) head[nBytes++] = pNode->op;
    xx_buf_append(pBuf, head, nBytes);
    if (nHead & BC_HEAD_LINE) {
        js_code_put_u32(pBuf, js_code_zigzag(nLine - w->nLine));
        js_code_put_u32(pBuf, nColumn);
    } else js_code_put_u32(pBuf, js_code_zigzag(nColumn - w->nColumn));
    w->nLine = nLine;
    w->nColumn = nColumn;
    if (nMore & BC_MORE_NUM) js_code_put_num(pBuf, nMore & BC_MORE_NUM, pNode->nNum);
    if (nMore & BC_MORE_SOURCE) write_string(w, pNode->pSourceName, xx_rt_strlen(pNode->pSourceName));
    if (pNode->pStr) write_string(w, pNode->pStr, bSized && pNode->nNum > 0.0 ? (size_t)pNode->nNum : xx_rt_strlen(pNode->pStr));
    if (nHas & BC_HAS_STR2) write_string(w, pNode->u1.pStr2, xx_rt_strlen(pNode->u1.pStr2));
    if (pNode->a) write_node(w, pNode->a, nDepth + 1);
    if (pNode->b) write_node(w, pNode->b, nDepth + 1);
    if (pNode->c) write_node(w, pNode->c, nDepth + 1);
    if (pNode->d) write_node(w, pNode->d, nDepth + 1);
    if (nHas & BC_HAS_LIST) {
        js_code_put_u32(pBuf, (uint32_t)pNode->nList);
        for (i = 0; i < pNode->nList && !pBuf->failed; i++) {
            if (pNode->ppList[i]) write_node(w, pNode->ppList[i], nDepth + 1);
            else xx_buf_append_char(pBuf, (char)BC_HEAD_NONE);
        }
    }
}

static void write_program(xx_buf_t *pBuf, JSNode *pProgram)
{
    BcWriter w = {0};
    uint32_t i;
    xx_buf_init(&w.tree);
    write_node(&w, pProgram, 0);
    js_code_put_u32(pBuf, w.nNodes);
    js_code_put_u32(pBuf, w.nStrings);
    /* The sizes, then the text. */
    for (i = 0; i < w.nStrings; i++) js_code_put_u32(pBuf, w.pStrings[i].nSize);
    for (i = 0; i < w.nStrings; i++) xx_buf_append(pBuf, w.pStrings[i].pText, w.pStrings[i].nSize);
    if (xx_buf_ok(&w.tree)) xx_buf_append(pBuf, w.tree.data, w.tree.size);
    else pBuf->failed = true;
    xx_buf_free(&w.tree);
    xx_js_free(w.pStrings);
    xx_js_free(w.pIndex);
    if (xx_buf_ok(pBuf)) js_code_write_program(pBuf, pProgram);
}

void *js_compile_to_bytecode(JSCtx *pCtx, const char *pSource, const char *pName, size_t *pOutSize)
{
    char *pError = NULL;
    JSNode *pProgram = NULL;
    xx_buf_t buf;
    uint8_t header[8];
    uint16_t version = JS_BC_VERSION;
    uint16_t reserved = 0;

    if (!pCtx || !pSource) {
        return NULL;
    }

    pProgram = js_parse_program(pCtx, pSource, pName, &pError);
    if (!pProgram) {
        if (pError) {
            xx_js_free(pError);
        }
        return NULL;
    }

    xx_buf_init(&buf);

    header[0] = JS_BC_MAGIC_0;
    header[1] = JS_BC_MAGIC_1;
    header[2] = JS_BC_MAGIC_2;
    header[3] = JS_BC_MAGIC_3;
    xx_rt_memcpy(&header[4], &version, sizeof(version));
    xx_rt_memcpy(&header[6], &reserved, sizeof(reserved));

    xx_buf_append(&buf, header, sizeof(header));
    write_program(&buf, pProgram);

    js_free_node(pProgram);

    if (!xx_buf_ok(&buf)) {
        xx_buf_free(&buf);
        return NULL;
    }

    return xx_buf_detach(&buf, pOutSize);
}

/* ------------------------------------------------- reading versions 1 to 3  */

typedef struct {
    const uint8_t *pData;
    size_t nSize;
    size_t nPos;
    int bError;
    int nDepth;
    uint16_t nVersion;
} BcReader;

static bool bc_read(BcReader *r, void *dest, size_t len)
{
    /* Compare against the remaining bytes: nPos + len can wrap. */
    if (r->bError || (len > r->nSize - r->nPos)) {
        r->bError = 1;
        return false;
    }
    xx_rt_memcpy(dest, r->pData + r->nPos, len);
    r->nPos += len;
    return true;
}

static char *bc_read_str(BcReader *r, size_t *pnSize)
{
    uint32_t len = 0;
    char *s = NULL;

    if (pnSize) *pnSize = 0;
    if (!bc_read(r, &len, sizeof(len))) {
        return NULL;
    }
    /* Compare against the remaining bytes: nPos + len can wrap on a 32-bit
     * size_t. */
    if (len > r->nSize - r->nPos) {
        r->bError = 1;
        return NULL;
    }

    s = (char *)xx_js_malloc((size_t)len + 1);
    xx_rt_memcpy(s, r->pData + r->nPos, len);
    s[len] = '\0';
    r->nPos += len;
    if (pnSize) *pnSize = len;
    return s;
}

static JSNode *deserialize_node(BcReader *r, JSNode *pRoot)
{
    uint8_t type = 0;
    uint8_t op = 0;
    int32_t line = 0;
    int32_t column = 0;
    uint16_t flags = 0;
    JSNode *pNode = NULL;

    if (r->bError || (r->nPos >= r->nSize)) {
        /* A child flag with no payload behind it used to leave a silently
         * NULL pointer in the tree for the evaluator to dereference. */
        r->bError = 1;
        return NULL;
    }
    if (r->nDepth >= JS_BC_MAX_DEPTH) {
        r->bError = 1;
        return NULL;
    }
    r->nDepth++;

    if (!bc_read(r, &type, 1) || !bc_read(r, &op, 1) || !bc_read(r, &line, sizeof(line))) {
        return NULL;
    }

    pNode = js_node_new((JSNodeType)type, (int)line);
    if (!pRoot) pRoot = pNode;
    pNode->pSourceRoot = pRoot;
    pNode->op = (JSOp)op;
    if (type > N_DEBUGGER || (r->nVersion < 3 && type > N_EXPRSTMT) || op > OP_ASSIGN) {
        js_free_node(pNode);
        r->bError = 1;
        return NULL;
    }

    if (!bc_read(r, &flags, sizeof(flags))) {
        js_free_node(pNode);
        return NULL;
    }

    if (r->nVersion >= 3) {
        if (!bc_read(r, &column, sizeof(column))) {
            js_free_node(pNode);
            return NULL;
        }
        pNode->nColumn = column > 0 ? (int)column : 0;
    }
    if (flags & BC_FLAG_NUM) {
        if (!bc_read(r, &pNode->nNum, sizeof(double))) {
            js_free_node(pNode);
            return NULL;
        }
    }

    if (r->nVersion >= 3 && (flags & BC_FLAG_SOURCE)) pNode->pSourceName = bc_read_str(r, NULL);
    if (flags & BC_FLAG_STR) {
        size_t nStrSize = 0;
        pNode->pStr = bc_read_str(r, &nStrSize);
        /* The payload length is the byte count the serializer wrote from nNum;
         * the stream's own nNum is never trusted for a string. */
        if (pNode->type == N_STR || pNode->type == N_PROP) pNode->nNum = (double)nStrSize;
    } else if (pNode->type == N_STR || pNode->type == N_PROP) {
        pNode->nNum = 0;
    }
    if (flags & BC_FLAG_STR2) {
        char *pText = bc_read_str(r, NULL);
        if (pNode->type == N_REGEXP) pNode->u1.pStr2 = pText;
        else xx_js_free(pText);
    }
    if (flags & BC_FLAG_NODE_A) pNode->a = deserialize_node(r, pRoot);
    if (flags & BC_FLAG_NODE_B) pNode->b = deserialize_node(r, pRoot);
    if (flags & BC_FLAG_NODE_C) pNode->c = deserialize_node(r, pRoot);
    if (flags & BC_FLAG_NODE_D) pNode->d = deserialize_node(r, pRoot);

    if (flags & BC_FLAG_LIST) {
        uint32_t count = 0;
        if (bc_read(r, &count, sizeof(count)) && count > 0) {
            uint32_t i = 0;
            /* Every entry costs at least one marker byte; a count beyond the
             * remaining input is a corrupt stream and would otherwise drive an
             * enormous allocation. */
            if (count > r->nSize - r->nPos) {
                r->bError = 1;
                js_free_node(pNode);
                return NULL;
            }
            pNode->ppList = (JSNode **)xx_js_calloc(count, sizeof(JSNode *));
            pNode->nList = count;
            for (i = 0; i < count; i++) {
                uint8_t marker = 0;
                if (!bc_read(r, &marker, 1)) {
                    r->bError = 1;
                    break;
                }
                if (marker != 0) {
                    pNode->ppList[i] = deserialize_node(r, pRoot);
                } else {
                    pNode->ppList[i] = NULL;
                }
            }
        }
    }

    if (flags & BC_FLAG_VARNAMES) {
        uint32_t count = 0;
        if (bc_read(r, &count, sizeof(count)) && count > 0) {
            uint32_t i = 0;
            /* Each name is at least its 4-byte length prefix. */
            if (count > (r->nSize - r->nPos) / sizeof(uint32_t)) {
                r->bError = 1;
                js_free_node(pNode);
                return NULL;
            }
            /* Declared names, which the hoist plan has replaced. */
            for (i = 0; i < count; i++) xx_js_free(bc_read_str(r, NULL));
        }
    }

    if (r->bError) {
        js_free_node(pNode);
        return NULL;
    }

    r->nDepth--;
    return pNode;
}

/* The interpreter dereferences these children and names without checks;
 * the parser guarantees them, so a decoded tree is held to the same shape
 * before it is published. The depth bound also keeps this walk, the
 * prepare/hoist walkers and js_free_node off a hostile stack depth. */
static int bc_valid_node(const JSNode *pNode)
{
    size_t i;
    JSNodeType listType;

    switch (pNode->type) {
        case N_IDENT:
        case N_VARDECL:
        case N_MEMBER:
        case N_PROP:
        case N_LABELED: return pNode->pStr != NULL;
        case N_FUNCTION:
            if (!pNode->a || pNode->a->type != N_BLOCK || !pNode->b) return 0;
            for (i = 0; i < pNode->a->nList; i++) {
                const JSNode *pParam = pNode->a->ppList[i];
                if (!pParam || pParam->type != N_IDENT || !pParam->pStr) return 0;
            }
            return 1;
        case N_CALL:
        case N_UNARY:
        case N_UPDATE:
        case N_BINARY: return pNode->a != NULL;
        case N_ASSIGN: return pNode->a && pNode->b;
        case N_VAR:
            if (!pNode->nList) return 0;
            listType = N_VARDECL;
            break;
        case N_OBJECT: listType = N_PROP; break;
        case N_SWITCH: listType = N_CASE; break;
        case N_FORIN: return pNode->a && (pNode->a->type == N_VAR || (pNode->a->type == N_EXPRSTMT && pNode->a->a));
        default: return 1; /* any list entry, NULL allowed */
    }
    for (i = 0; i < pNode->nList; i++) {
        if (!pNode->ppList[i] || pNode->ppList[i]->type != listType) return 0;
    }
    return 1;
}

static int bc_valid_tree(const JSNode *pNode, int nDepth)
{
    size_t i;
    if (!pNode) return 1;
    if (nDepth > JS_BC_MAX_DEPTH || !bc_valid_node(pNode)) return 0;
    for (i = 0; i < pNode->nList; i++) {
        if (!bc_valid_tree(pNode->ppList[i], nDepth + 1)) return 0;
    }
    return bc_valid_tree(pNode->a, nDepth + 1) && bc_valid_tree(pNode->b, nDepth + 1) && bc_valid_tree(pNode->c, nDepth + 1) && bc_valid_tree(pNode->d, nDepth + 1);
}

static JSNode *read_old_tree(const uint8_t *pData, size_t nSize, uint16_t nVersion)
{
    BcReader r;
    JSNode *pProgram;
    r.pData = pData;
    r.nSize = nSize;
    r.nPos = 8;
    r.bError = 0;
    r.nDepth = 0;
    r.nVersion = nVersion;
    pProgram = deserialize_node(&r, NULL);
    if (pProgram && !r.bError) return pProgram;
    js_free_node(pProgram);
    return NULL;
}

/* ------------------------------------------------------- reading version 4  */

typedef struct {
    char *pText; /* zero-terminated, shared by the nodes that use it */
    size_t nSize;
    size_t nKeySize; /* up to the first zero: a name */
    uint32_t nKeyHash;
} TreeString;

typedef struct {
    JSCodeReader in;
    JSNode *pRoot; /* owns every node, list and string */
    TreeString *pStrings;
    uint32_t nStrings;
    JSCodeNodes nodes; /* the root, then pNodes in the order of the file */
    JSNodePrepare prepare;
    uint32_t nLine, nColumn;
    int bRun; /* prepare the program to be run */
} TreeReader;

static const TreeString *read_string(TreeReader *r)
{
    static const TreeString none = {NULL, 0, 0, 0};
    uint32_t n = js_code_get_u32(&r->in);
    if (r->in.bBad || n >= r->nStrings) {
        r->in.bBad = 1;
        return &none;
    }
    return &r->pStrings[n];
}

/* NULL for a missing list entry, and on an error. A node is checked and
 * prepared as soon as its children are there, so the tree is walked once.
 * nPrepare is the nesting js_prepare_program counts, which a chain of left
 * operands does not add to; what the function around has to provide for is
 * added to *pnInfo. */
static JSNode *read_node(TreeReader *r, int nDepth, unsigned nPrepare, unsigned *pnInfo)
{
    JSCodeReader *in = &r->in;
    uint32_t nHead = js_code_get_byte(in), nType = nHead & BC_HEAD_TYPE, nHas, nMore = 0, nOp = 0, i;
    unsigned nInfo = 0;
    size_t nMark = r->prepare.nNames, nBody;
    JSNode *pNode;

    if (in->bBad || nHead == BC_HEAD_NONE) return NULL;
    nHas = js_code_get_byte(in);
    if (nHas & BC_HAS_MORE) nMore = js_code_get_byte(in);
    if (nHead & BC_HEAD_OP) nOp = js_code_get_byte(in);
    if (in->bBad || nDepth >= JS_BC_MAX_DEPTH || nType > N_DEBUGGER || nOp > OP_ASSIGN || nMore > (BC_MORE_NUM | BC_MORE_SOURCE) || (nMore & BC_MORE_NUM) == BC_MORE_NUM ||
        r->nodes.nCount == r->nodes.nCapacity) {
        in->bBad = 1;
        return NULL;
    }
    pNode = js_code_node(&r->nodes, r->nodes.nCount++);
    pNode->bInArena = 1;
    pNode->pSourceRoot = r->pRoot;
    pNode->type = (uint8_t)nType;
    pNode->op = (uint8_t)nOp;
    if (nHead & BC_HEAD_LINE) {
        r->nLine += js_code_unzigzag(js_code_get_u32(in));
        r->nColumn = js_code_get_u32(in);
    } else r->nColumn += js_code_unzigzag(js_code_get_u32(in));
    pNode->nLine = (int)(int32_t)r->nLine;
    pNode->nColumn = (int32_t)r->nColumn > 0 ? (int)r->nColumn : 0;
    if (nMore & BC_MORE_NUM) pNode->nNum = js_code_get_num(in, nMore & BC_MORE_NUM);
    if (nMore & BC_MORE_SOURCE) {
        const TreeString *pName = read_string(r);
        if (pNode == r->pRoot && pName->pText) pNode->pSourceName = xx_js_strdup(pName->pText);
    }
    if (nHas & BC_HAS_STR) {
        const TreeString *pString = read_string(r);
        pNode->pStr = pString->pText;
        if (nType == N_STR || nType == N_PROP) pNode->nNum = (double)pString->nSize;
        if (nType == N_IDENT || nType == N_VARDECL || nType == N_FUNCTION || nType == N_MEMBER || (nType == N_PROP && pString->nSize == pString->nKeySize)) {
            /* What js_prepare_node would work out for each use. */
            pNode->nStrSize = pString->nKeySize;
            pNode->nStrHash = pString->nKeyHash;
            pNode->bStrKey = 1;
        }
    } else if (nType == N_STR || nType == N_PROP) pNode->nNum = 0;
    if (nHas & BC_HAS_STR2) {
        const TreeString *pString = read_string(r);
        if (nType == N_REGEXP) pNode->u1.pStr2 = pString->pText;
    }
    if (nType == N_FUNCTION) {
        /* Names of parameters declare bindings and read none. */
        unsigned nIgnored = 0;
        if (nHas & BC_HAS_A) pNode->a = read_node(r, nDepth + 1, nPrepare + 1, &nIgnored);
        r->prepare.nNames = nMark;
    } else if (nHas & BC_HAS_A) pNode->a = read_node(r, nDepth + 1, nPrepare, &nInfo);
    if (nHas & BC_HAS_B) pNode->b = read_node(r, nDepth + 1, nPrepare + 1, &nInfo);
    nBody = r->prepare.nNames;
    if (nHas & BC_HAS_C) pNode->c = read_node(r, nDepth + 1, nPrepare + 1, &nInfo);
    if (nHas & BC_HAS_D) pNode->d = read_node(r, nDepth + 1, nPrepare + 1, &nInfo);
    if (nHas & BC_HAS_LIST) {
        uint32_t nCount = js_code_get_u32(in);
        /* An entry takes a byte at least. */
        if (in->bBad || nCount > in->nLeft) {
            in->bBad = 1;
            return NULL;
        }
        pNode->ppList = (JSNode **)js_program_alloc(r->pRoot, nCount * sizeof(JSNode *));
        pNode->nList = nCount;
        for (i = 0; i < nCount && !in->bBad; i++) pNode->ppList[i] = read_node(r, nDepth + 1, nPrepare + 1, &nInfo);
    }
    if (in->bBad || !bc_valid_node(pNode)) {
        in->bBad = 1;
        return NULL;
    }
    if (!r->bRun) return pNode;
    switch (nType) {
        case N_IDENT:
        case N_VARDECL: r->prepare.ppNames[r->prepare.nNames++] = pNode; break;
        case N_PROP:
        case N_ASSIGN:
        case N_REGEXP: js_prepare_node(pNode); break;
        case N_FUNCTION:
            r->prepare.nNames = nBody;
            js_prepare_function(&r->prepare, pNode, nInfo, nMark);
            break;
        default: break;
    }
    if (nPrepare >= JS_PREPARE_MAX_DEPTH) nInfo |= JS_PREPARE_ARGUMENTS | JS_PREPARE_HOIST;
    *pnInfo |= nInfo | js_prepare_info(pNode);
    return pNode;
}

/* The string table, and the storage of the program. Nothing is allocated
 * before the input is known to hold it. */
static void read_strings(TreeReader *r)
{
    JSCodeReader *in = &r->in;
    size_t nTotal = 0, nNodeBytes;
    uint32_t i;
    char *pText;
    r->nStrings = js_code_get_u32(in);
    if (in->bBad || r->nStrings > in->nLeft) {
        in->bBad = 1;
        return;
    }
    r->pStrings = (TreeString *)xx_js_malloc((r->nStrings ? r->nStrings : 1) * sizeof(TreeString));
    for (i = 0; i < r->nStrings; i++) {
        uint32_t nSize = js_code_get_u32(in);
        /* The sum stays below the size of the input, so it cannot wrap. */
        if (in->bBad || nSize > in->nLeft || nTotal > in->nLeft - nSize) {
            in->bBad = 1;
            return;
        }
        r->pStrings[i].nSize = nSize;
        nTotal += nSize;
    }
    if (nTotal > in->nLeft) {
        in->bBad = 1;
        return;
    }
    /* One block for the nodes, the text and about as much as the lists and
     * the layouts take. */
    nNodeBytes = (r->nodes.nCapacity - 1) * sizeof(JSNode);
    r->pRoot = js_program_new_sized(nNodeBytes + nTotal + r->nStrings + 1 + r->nodes.nCapacity * 2 * sizeof(JSNode *) + 64);
    r->nodes.pRoot = r->pRoot;
    r->nodes.pNodes = (JSNode *)js_program_alloc(r->pRoot, nNodeBytes);
    pText = (char *)js_program_alloc(r->pRoot, nTotal + r->nStrings + 1);
    for (i = 0; i < r->nStrings; i++) {
        TreeString *pString = &r->pStrings[i];
        pString->pText = pText;
        if (pString->nSize) xx_rt_memcpy(pText, in->p, pString->nSize);
        pText[pString->nSize] = '\0';
        pString->nKeySize = xx_rt_strlen(pText);
        pString->nKeyHash = xx_js_hash_str(pText, pString->nKeySize);
        pText += pString->nSize + 1;
        in->p += pString->nSize;
        in->nLeft -= pString->nSize;
    }
}

/* Leaves the reader behind the tree; the caller frees pStrings and the names. */
static JSNode *read_tree(TreeReader *r)
{
    uint32_t nNodes = js_code_get_u32(&r->in);
    unsigned nInfo = 0;
    /* A node takes three bytes at least. */
    if (r->in.bBad || !nNodes || nNodes > r->in.nLeft / 3) return NULL;
    r->nodes.nCapacity = nNodes;
    read_strings(r);
    if (!r->in.bBad) {
        if (r->bRun) r->prepare.ppNames = (JSNode **)xx_js_malloc(nNodes * sizeof(JSNode *));
        if (read_node(r, 0, 0, &nInfo) && r->nodes.nCount == nNodes) return r->pRoot;
    }
    if (r->pRoot) {
        /* Whatever type was read, this is the root of the storage. */
        r->pRoot->pSourceRoot = r->pRoot;
        js_free_node(r->pRoot);
    }
    return NULL;
}

/* The tree of a file of any version, with the code of version 4 when the
 * program is to be run. */
static JSNode *read_program(const void *pBytecode, size_t nSize, int bRun)
{
    const uint8_t *pData = (const uint8_t *)pBytecode;
    TreeReader r = {0};
    JSNode *pProgram;
    uint16_t nVersion;
    int bOk;
    if (!js_is_bytecode(pBytecode, nSize)) return NULL;
    xx_rt_memcpy(&nVersion, pData + 4, sizeof(nVersion));
    if (nVersion < 1 || nVersion > JS_BC_VERSION) return NULL;
    r.in.p = pData + 8;
    r.in.nLeft = nSize - 8;
    r.bRun = bRun;
    pProgram = nVersion >= 4 ? read_tree(&r) : read_old_tree(pData, nSize, nVersion);
    bOk = pProgram && pProgram->type == N_PROGRAM && (nVersion >= 4 || bc_valid_tree(pProgram, 0));
    if (bOk && bRun) {
        js_node_set_source(pProgram, NULL);
        if (nVersion >= 4) {
            js_prepare_root(pProgram);
            bOk = js_code_read_program(pProgram, &r.nodes, &r.in);
        } else js_prepare_program(pProgram);
    }
    xx_js_free(r.pStrings);
    xx_js_free(r.prepare.ppNames);
    if (bOk) return pProgram;
    js_free_node(pProgram);
    return NULL;
}

/* Decode without retaining any context state; the caller owns the AST. */
JSNode *js_parse_bytecode(const void *pBytecode, size_t nSize)
{
    return read_program(pBytecode, nSize, 1);
}

/* ------------------------------------------------------------- decompiler  */

static const char *bc_op_str(JSOp op)
{
    switch (op) {
        case OP_ADD: return "+";
        case OP_SUB: return "-";
        case OP_MUL: return "*";
        case OP_DIV: return "/";
        case OP_MOD: return "%";
        case OP_LT: return "<";
        case OP_GT: return ">";
        case OP_LE: return "<=";
        case OP_GE: return ">=";
        case OP_EQ: return "==";
        case OP_NE: return "!=";
        case OP_SEQ: return "===";
        case OP_SNE: return "!==";
        case OP_AND: return "&";
        case OP_OR: return "|";
        case OP_XOR: return "^";
        case OP_SHL: return "<<";
        case OP_SHR: return ">>";
        case OP_USHR: return ">>>";
        case OP_LAND: return "&&";
        case OP_LOR: return "||";
        case OP_NOT: return "!";
        case OP_BNOT: return "~";
        case OP_NEG: return "-";
        case OP_POS: return "+";
        case OP_TYPEOF: return "typeof ";
        case OP_VOID: return "void ";
        case OP_DELETE: return "delete ";
        case OP_IN: return " in ";
        case OP_INSTANCEOF: return " instanceof ";
        case OP_INC: return "++";
        case OP_DEC: return "--";
        case OP_ASSIGN: return "=";
        default: return "";
    }
}

/* Strings are byte strings: the literal's byte count comes from the node, so
 * an embedded NUL is printed as an escape instead of ending the text. */
static void bc_print_escaped_str(xx_buf_t *buf, const char *str, size_t len)
{
    xx_buf_append_str(buf, "\"");
    if (str) {
        const char *p = str;
        const char *end = str + len;
        while (p < end) {
            switch (*p) {
                case '\"': xx_buf_append_str(buf, "\\\""); break;
                case '\\': xx_buf_append_str(buf, "\\\\"); break;
                case '\n': xx_buf_append_str(buf, "\\n"); break;
                case '\r': xx_buf_append_str(buf, "\\r"); break;
                case '\t': xx_buf_append_str(buf, "\\t"); break;
                default: {
                    unsigned char c = (unsigned char)*p;
                    if (c < 32) {
                        char tmp[8];
                        xx_rt_snprintf(tmp, sizeof(tmp), "\\x%02x", c);
                        xx_buf_append_str(buf, tmp);
                    } else {
                        xx_buf_append(buf, p, 1);
                    }
                    break;
                }
            }
            p++;
        }
    }
    xx_buf_append_str(buf, "\"");
}

static void bc_decompile_node(xx_buf_t *buf, const JSNode *node)
{
    if (!node) return;

    switch (node->type) {
        case N_PROGRAM: {
            size_t i;
            for (i = 0; i < node->nList; i++) {
                bc_decompile_node(buf, node->ppList[i]);
                if (node->ppList[i] && node->ppList[i]->type != N_FUNCTION && node->ppList[i]->type != N_IF && node->ppList[i]->type != N_FOR &&
                    node->ppList[i]->type != N_WHILE && node->ppList[i]->type != N_BLOCK) {
                    xx_buf_append_str(buf, ";\n");
                } else {
                    xx_buf_append_str(buf, "\n");
                }
            }
            break;
        }
        case N_BLOCK: {
            size_t i;
            xx_buf_append_str(buf, "{\n");
            for (i = 0; i < node->nList; i++) {
                bc_decompile_node(buf, node->ppList[i]);
                if (node->ppList[i] && node->ppList[i]->type != N_FUNCTION && node->ppList[i]->type != N_IF && node->ppList[i]->type != N_FOR &&
                    node->ppList[i]->type != N_WHILE && node->ppList[i]->type != N_BLOCK) {
                    xx_buf_append_str(buf, ";\n");
                } else {
                    xx_buf_append_str(buf, "\n");
                }
            }
            xx_buf_append_str(buf, "}\n");
            break;
        }
        case N_DEBUGGER: xx_buf_append_str(buf, "debugger"); break;
        case N_EMPTY: {
            xx_buf_append_str(buf, ";");
            break;
        }
        case N_EXPRSTMT: {
            bc_decompile_node(buf, node->a);
            break;
        }
        case N_NUM: {
            char num_str[64];
            /* The engine's own formatter refuses out-of-range values before
             * casting and prints the shortest round-tripping form otherwise. */
            if (!js_int_to_buf(num_str, node->nNum)) {
                xx_rt_dtoa_shortest(node->nNum, num_str, sizeof(num_str));
            }
            xx_buf_append_str(buf, num_str);
            break;
        }
        case N_STR: {
            bc_print_escaped_str(buf, node->pStr, (node->nNum > 0.0) ? (size_t)node->nNum : (node->pStr ? xx_rt_strlen(node->pStr) : 0));
            break;
        }
        case N_REGEXP: {
            if (node->pStr) {
                if (node->pStr[0] == '/') {
                    xx_buf_append_str(buf, node->pStr);
                } else {
                    xx_buf_append_str(buf, "/");
                    xx_buf_append_str(buf, node->pStr);
                    xx_buf_append_str(buf, "/");
                    if (node->u1.pStr2) xx_buf_append_str(buf, node->u1.pStr2);
                }
            }
            break;
        }
        case N_IDENT: {
            xx_buf_append_str(buf, node->pStr ? node->pStr : "");
            break;
        }
        case N_THIS: {
            xx_buf_append_str(buf, "this");
            break;
        }
        case N_NULL: {
            xx_buf_append_str(buf, "null");
            break;
        }
        case N_BOOL: {
            xx_buf_append_str(buf, node->nNum != 0.0 ? "true" : "false");
            break;
        }
        case N_ARRAY: {
            size_t i;
            xx_buf_append_str(buf, "[");
            for (i = 0; i < node->nList; i++) {
                if (i > 0) xx_buf_append_str(buf, ", ");
                bc_decompile_node(buf, node->ppList[i]);
            }
            xx_buf_append_str(buf, "]");
            break;
        }
        case N_OBJECT: {
            size_t i;
            xx_buf_append_str(buf, "{");
            for (i = 0; i < node->nList; i++) {
                if (i > 0) xx_buf_append_str(buf, ", ");
                bc_decompile_node(buf, node->ppList[i]);
            }
            xx_buf_append_str(buf, "}");
            break;
        }
        case N_PROP: {
            xx_buf_append_str(buf, node->pStr ? node->pStr : "");
            xx_buf_append_str(buf, ": ");
            bc_decompile_node(buf, node->a);
            break;
        }
        case N_FUNCTION: {
            size_t i;
            xx_buf_append_str(buf, "function");
            if (node->pStr && node->pStr[0]) {
                xx_buf_append_str(buf, " ");
                xx_buf_append_str(buf, node->pStr);
            }
            xx_buf_append_str(buf, "(");
            if (node->a && node->a->ppList) {
                for (i = 0; i < node->a->nList; i++) {
                    if (i > 0) xx_buf_append_str(buf, ", ");
                    bc_decompile_node(buf, node->a->ppList[i]);
                }
            }
            xx_buf_append_str(buf, ") ");
            bc_decompile_node(buf, node->b);
            break;
        }
        case N_CALL: {
            size_t i;
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, "(");
            for (i = 0; i < node->nList; i++) {
                if (i > 0) xx_buf_append_str(buf, ", ");
                bc_decompile_node(buf, node->ppList[i]);
            }
            xx_buf_append_str(buf, ")");
            break;
        }
        case N_NEW: {
            size_t i;
            xx_buf_append_str(buf, "new ");
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, "(");
            for (i = 0; i < node->nList; i++) {
                if (i > 0) xx_buf_append_str(buf, ", ");
                bc_decompile_node(buf, node->ppList[i]);
            }
            xx_buf_append_str(buf, ")");
            break;
        }
        case N_MEMBER: {
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, ".");
            xx_buf_append_str(buf, node->pStr ? node->pStr : "");
            break;
        }
        case N_INDEX: {
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, "[");
            bc_decompile_node(buf, node->b);
            xx_buf_append_str(buf, "]");
            break;
        }
        case N_UNARY: {
            xx_buf_append_str(buf, bc_op_str(node->op));
            xx_buf_append_str(buf, "(");
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, ")");
            break;
        }
        case N_UPDATE: {
            if (node->nNum == 1.0) {
                xx_buf_append_str(buf, bc_op_str(node->op));
                bc_decompile_node(buf, node->a);
            } else {
                bc_decompile_node(buf, node->a);
                xx_buf_append_str(buf, bc_op_str(node->op));
            }
            break;
        }
        case N_BINARY:
        case N_LOGICAL: {
            xx_buf_append_str(buf, "(");
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, " ");
            xx_buf_append_str(buf, bc_op_str(node->op));
            xx_buf_append_str(buf, " ");
            bc_decompile_node(buf, node->b);
            xx_buf_append_str(buf, ")");
            break;
        }
        case N_ASSIGN: {
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, " ");
            if (node->op != OP_ASSIGN && node->op != OP_NONE) {
                xx_buf_append_str(buf, bc_op_str(node->op));
            }
            xx_buf_append_str(buf, "= ");
            bc_decompile_node(buf, node->b);
            break;
        }
        case N_COND: {
            xx_buf_append_str(buf, "(");
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, " ? ");
            bc_decompile_node(buf, node->b);
            xx_buf_append_str(buf, " : ");
            bc_decompile_node(buf, node->c);
            xx_buf_append_str(buf, ")");
            break;
        }
        case N_SEQ: {
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, ", ");
            bc_decompile_node(buf, node->b);
            break;
        }
        case N_VAR: {
            size_t i;
            xx_buf_append_str(buf, "var ");
            for (i = 0; i < node->nList; i++) {
                if (i > 0) xx_buf_append_str(buf, ", ");
                bc_decompile_node(buf, node->ppList[i]);
            }
            break;
        }
        case N_VARDECL: {
            xx_buf_append_str(buf, node->pStr ? node->pStr : "");
            if (node->a) {
                xx_buf_append_str(buf, " = ");
                bc_decompile_node(buf, node->a);
            }
            break;
        }
        case N_IF: {
            xx_buf_append_str(buf, "if (");
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, ") ");
            bc_decompile_node(buf, node->b);
            if (node->c) {
                xx_buf_append_str(buf, " else ");
                bc_decompile_node(buf, node->c);
            }
            break;
        }
        case N_FOR: {
            xx_buf_append_str(buf, "for (");
            if (node->a) bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, "; ");
            if (node->b) bc_decompile_node(buf, node->b);
            xx_buf_append_str(buf, "; ");
            if (node->c) bc_decompile_node(buf, node->c);
            xx_buf_append_str(buf, ") ");
            bc_decompile_node(buf, node->d);
            break;
        }
        case N_FORIN: {
            xx_buf_append_str(buf, "for (");
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, " in ");
            bc_decompile_node(buf, node->b);
            xx_buf_append_str(buf, ") ");
            bc_decompile_node(buf, node->d);
            break;
        }
        case N_WHILE: {
            xx_buf_append_str(buf, "while (");
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, ") ");
            bc_decompile_node(buf, node->d);
            break;
        }
        case N_DOWHILE: {
            xx_buf_append_str(buf, "do ");
            bc_decompile_node(buf, node->d);
            xx_buf_append_str(buf, " while (");
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, ");");
            break;
        }
        case N_RETURN: {
            xx_buf_append_str(buf, "return");
            if (node->a) {
                xx_buf_append_str(buf, " ");
                bc_decompile_node(buf, node->a);
            }
            break;
        }
        case N_BREAK: {
            xx_buf_append_str(buf, "break");
            if (node->pStr && node->pStr[0]) {
                xx_buf_append_str(buf, " ");
                xx_buf_append_str(buf, node->pStr);
            }
            break;
        }
        case N_CONTINUE: {
            xx_buf_append_str(buf, "continue");
            if (node->pStr && node->pStr[0]) {
                xx_buf_append_str(buf, " ");
                xx_buf_append_str(buf, node->pStr);
            }
            break;
        }
        case N_THROW: {
            xx_buf_append_str(buf, "throw ");
            bc_decompile_node(buf, node->a);
            break;
        }
        case N_TRY: {
            xx_buf_append_str(buf, "try ");
            bc_decompile_node(buf, node->a);
            if (node->pStr) {
                xx_buf_append_str(buf, " catch (");
                xx_buf_append_str(buf, node->pStr);
                xx_buf_append_str(buf, ") ");
                bc_decompile_node(buf, node->b);
            }
            if (node->c) {
                xx_buf_append_str(buf, " finally ");
                bc_decompile_node(buf, node->c);
            }
            break;
        }
        case N_SWITCH: {
            size_t i;
            xx_buf_append_str(buf, "switch (");
            bc_decompile_node(buf, node->a);
            xx_buf_append_str(buf, ") {\n");
            for (i = 0; i < node->nList; i++) {
                bc_decompile_node(buf, node->ppList[i]);
            }
            xx_buf_append_str(buf, "}\n");
            break;
        }
        case N_CASE: {
            size_t i;
            if (node->a) {
                xx_buf_append_str(buf, "case ");
                bc_decompile_node(buf, node->a);
                xx_buf_append_str(buf, ":\n");
            } else {
                xx_buf_append_str(buf, "default:\n");
            }
            for (i = 0; i < node->nList; i++) {
                bc_decompile_node(buf, node->ppList[i]);
                xx_buf_append_str(buf, ";\n");
            }
            break;
        }
        case N_LABELED: {
            xx_buf_append_str(buf, node->pStr ? node->pStr : "");
            xx_buf_append_str(buf, ": ");
            bc_decompile_node(buf, node->a);
            break;
        }
        default: break;
    }
}

char *js_decompile_bytecode(const void *pBytecode, size_t nSize)
{
    JSNode *pProgram = NULL;
    xx_buf_t buf;
    char *pResult = NULL;

    pProgram = read_program(pBytecode, nSize, 0);
    if (!pProgram) return NULL;

    xx_buf_init(&buf);
    bc_decompile_node(&buf, pProgram);
    js_free_node(pProgram);

    if (buf.data) {
        pResult = xx_js_strdup(buf.data);
    }
    xx_buf_free(&buf);

    return pResult;
}

void js_free_decompiled(char *pStr)
{
    if (pStr) {
        xx_rt_free(pStr);
    }
}
