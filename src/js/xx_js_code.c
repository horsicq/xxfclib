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

/* xx_js_code.c - compiles functions to executable code, verifies code read
 * from a file and stores it. The evaluator in xx_js_interp.c defines what the
 * code has to do; see xx_js_code.h for its conventions. */

#include "xx_js_code.h"
#include "xxfclib/threads/xx_threads.h"

#if defined(XX_JS_CODE_CHECK)
#include <stdlib.h>
#endif

const uint8_t js_code_flags[JC_COUNT] = {
#define X(name, flags, pops, pushes) (uint8_t)(flags),
    JS_CODE_OPS(X)
#undef X
};
const uint8_t js_code_pops[JC_COUNT] = {
#define X(name, flags, pops, pushes) pops,
    JS_CODE_OPS(X)
#undef X
};
const uint8_t js_code_pushes[JC_COUNT] = {
#define X(name, flags, pops, pushes) pushes,
    JS_CODE_OPS(X)
#undef X
};

/* Published in place of code the compiler declined to make. */
static JSCode g_no_code;

/* The tree evaluator takes over beyond these. */
#define JS_CODE_MAX_NESTING 600u
#define JS_CODE_MAX_TEMPS 4096u
#define JS_CODE_MAX_INS 0x1000000u

uint32_t js_ref_pops(const JSNode *pAssign)
{
    if (!pAssign || pAssign->type != N_ASSIGN || !pAssign->a) return 0;
    if (pAssign->op == OP_ASSIGN && pAssign->nAssignKind != JS_ASSIGN_ADD) return 0;
    if (pAssign->a->type == N_IDENT) return 2;
    if (pAssign->a->type == N_MEMBER) return 3;
    if (pAssign->a->type == N_INDEX) return 4;
    return 0;
}

/* ------------------------------------------------------------- compiler  */

typedef struct {
    uint8_t m;
    uint32_t i;
} Opd;

typedef struct {
    int32_t nPos;  /* -1: not placed yet */
    int32_t nHead; /* last jump waiting for it; they are chained through c */
} Label;

/* A statement break or continue can name. */
typedef struct Target {
    struct Target *pOuter;
    const JSNode *pLabel;
    int bLoop;
    int bPlainBreak; /* an unlabelled break stops here */
    uint32_t nHeight;
    uint32_t nRegion;
    Label brk;
    Label cont;
} Target;

typedef struct Region {
    struct Region *pOuter;
    uint32_t nHeight;
} Region;

typedef struct {
    JSIns *pIns;
    uint32_t nIns, nInsCap;
    JSVal *pConst;
    uint32_t nConst, nConstCap;
    JSNode **ppNodes;
    uint32_t nNodes, nNodesCap;
    uint32_t h, nTemps;
    uint32_t nMaxDepth;
    uint32_t nLocals;
    uint32_t nNesting;
    uint32_t nRegion;
    Region *pRegion;
    Target *pTarget;
    const JSScopeLayout *pLayout; /* NULL: no binding is addressed directly */
    int nCatch;
    int bCaptured; /* a nested function could change the locals during a call */
    int bFail;
} Comp;

static Opd opd(unsigned m, uint32_t i)
{
    Opd o;
    o.m = (uint8_t)m;
    o.i = i;
    return o;
}
#define NONE opd(JM_K, 0)

static void see_depth(Comp *c, unsigned D)
{
    if (D + 1 > c->nMaxDepth) c->nMaxDepth = D + 1;
}

static uint32_t add_node(Comp *c, JSNode *pNode)
{
    if (c->nNodes && c->ppNodes[c->nNodes - 1] == pNode) return c->nNodes - 1;
    if (c->nNodes == c->nNodesCap) {
        c->nNodesCap = c->nNodesCap ? c->nNodesCap * 2 : 16;
        c->ppNodes = (JSNode **)xx_js_realloc(c->ppNodes, c->nNodesCap * sizeof(JSNode *));
    }
    c->ppNodes[c->nNodes] = pNode;
    return c->nNodes++;
}

static Opd add_const(Comp *c, JSVal value)
{
    uint32_t i;
    for (i = c->nConst > 16 ? c->nConst - 16 : 0; i < c->nConst; i++) {
        if (c->pConst[i].tag == value.tag && !xx_rt_memcmp(&c->pConst[i].u, &value.u, sizeof(double))) return opd(JM_K, i);
    }
    if (c->nConst == c->nConstCap) {
        c->nConstCap = c->nConstCap ? c->nConstCap * 2 : 16;
        c->pConst = (JSVal *)xx_js_realloc(c->pConst, c->nConstCap * sizeof(JSVal));
    }
    c->pConst[c->nConst] = value;
    return opd(JM_K, c->nConst++);
}

/* Emits one instruction. The heights follow from its operands. */
static JSIns *emit(Comp *c, JSCodeOp op, unsigned x, Opd A, Opd B, JSNode *pNode, unsigned nDepth, uint32_t nPops)
{
    unsigned nFlags = js_code_flags[op];
    uint32_t nPush = js_code_pushes[op] + ((nFlags & JI_KEEP) ? (x & 1u) : 0u);
    JSIns *p;
    nPops += js_code_pops[op];
    if ((nFlags & JI_A) && (A.m & JM_REL)) nPops++;
    if ((nFlags & JI_B) && (B.m & JM_REL)) nPops++;
    if (nFlags & JI_NB) nPops += B.i;
    if (nPops > c->h || nDepth > 0xFFFFu || c->nIns >= JS_CODE_MAX_INS) c->bFail = 1;
    if (c->nIns == c->nInsCap) {
        c->nInsCap = c->nInsCap ? c->nInsCap * 2 : 32;
        c->pIns = (JSIns *)xx_js_realloc(c->pIns, c->nInsCap * sizeof(JSIns));
    }
    c->h = c->bFail ? 0 : c->h - nPops;
    p = &c->pIns[c->nIns++];
    p->op = (uint8_t)op;
    p->x = (uint8_t)x;
    p->ma = (nFlags & JI_A) ? A.m : 0;
    p->mb = (nFlags & JI_B) ? B.m : 0;
    p->d = (uint16_t)c->h;
    p->depth = (uint16_t)nDepth;
    p->a = (nFlags & JI_A) ? A.i : 0;
    p->b = B.i;
    p->c = 0;
    p->n = pNode ? add_node(c, pNode) : 0;
    c->h += nPush;
    if (c->h > c->nTemps) c->nTemps = c->h;
    if (c->h > JS_CODE_MAX_TEMPS) c->bFail = 1;
    return p;
}

static Label label_new(void)
{
    Label label;
    label.nPos = label.nHead = -1;
    return label;
}

static void jump_to(Comp *c, Label *pLabel)
{
    int32_t i = (int32_t)c->nIns - 1;
    if (pLabel->nPos >= 0) c->pIns[i].c = pLabel->nPos;
    else {
        c->pIns[i].c = pLabel->nHead;
        pLabel->nHead = i;
    }
}

static void place(Comp *c, Label *pLabel)
{
    int32_t i = pLabel->nHead;
    pLabel->nPos = (int32_t)c->nIns;
    while (i >= 0) {
        int32_t nNext = c->pIns[i].c;
        c->pIns[i].c = pLabel->nPos;
        i = nNext;
    }
    pLabel->nHead = -1;
}

static void drop_to(Comp *c, uint32_t h)
{
    if (c->h > h) emit(c, JC_DROP, 0, NONE, opd(JM_T, c->h - h), NULL, 0, 0);
}

static int is_local(const Comp *c, const JSNode *pNode)
{
    return pNode && pNode->type == N_IDENT && !c->nCatch && c->pLayout && pNode->pLayout == c->pLayout && pNode->nSlot >= 0 &&
           !c->pLayout->pEntries[pNode->nSlot].bSelf;
}

static Opd local(Comp *c, const JSNode *pNode)
{
    if ((uint32_t)pNode->nSlot >= c->nLocals) c->nLocals = (uint32_t)pNode->nSlot + 1;
    return opd(JM_L, (uint32_t)pNode->nSlot);
}

/* Whether evaluating pNode leaves the local alone. *pnBudget bounds the walk;
 * running out counts as a change. */
static int keeps_local(const Comp *c, const JSNode *pNode, uint32_t nSlot, int *pnBudget)
{
    while (pNode) {
        size_t i;
        if (--*pnBudget < 0) return 0;
        if ((pNode->type == N_ASSIGN || pNode->type == N_UPDATE) && is_local(c, pNode->a) && (uint32_t)pNode->a->nSlot == nSlot) return 0;
        if (pNode->type == N_FUNCTION) return 0;
        if (c->bCaptured && pNode->type != N_NUM && pNode->type != N_STR && pNode->type != N_BOOL && pNode->type != N_NULL && pNode->type != N_THIS &&
            pNode->type != N_IDENT)
            return 0;
        for (i = 0; i < pNode->nList; i++) {
            if (!keeps_local(c, pNode->ppList[i], nSlot, pnBudget)) return 0;
        }
        if (pNode->b && !keeps_local(c, pNode->b, nSlot, pnBudget)) return 0;
        if (pNode->c && !keeps_local(c, pNode->c, nSlot, pnBudget)) return 0;
        pNode = pNode->a;
    }
    return 1;
}

static Opd to_temp(Comp *c, Opd o)
{
    if (o.m == (JM_T | JM_REL)) return o;
    emit(c, JC_LOAD, 0, o, NONE, NULL, 0, 0);
    return opd(JM_T | JM_REL, c->h - 1);
}

/* An operand read in place is read late: copy it if what runs before the
 * instruction can change it. */
static Opd hold(Comp *c, Opd o, const JSNode *pNext, const JSNode *pAfter)
{
    int nBudget = 48;
    if (o.m == JM_L && !(keeps_local(c, pNext, o.i, &nBudget) && keeps_local(c, pAfter, o.i, &nBudget))) return to_temp(c, o);
    return o;
}

static Opd top(const Comp *c)
{
    return opd(JM_T | JM_REL, c->h ? c->h - 1 : 0);
}

static Opd expr(Comp *c, JSNode *pNode, unsigned D);
static void effect(Comp *c, JSNode *pNode, unsigned D);

static void expr_temp(Comp *c, JSNode *pNode, unsigned D)
{
    (void)to_temp(c, expr(c, pNode, D));
}

static JSCodeOp compare_jump(int op)
{
    switch (op) {
        case OP_LT: return JC_JLT;
        case OP_GT: return JC_JGT;
        case OP_LE: return JC_JLE;
        case OP_GE: return JC_JGE;
        case OP_EQ: return JC_JEQ;
        case OP_NE: return JC_JNE;
        case OP_SEQ: return JC_JSEQ;
        case OP_SNE: return JC_JSNE;
        default: return JC_COUNT;
    }
}

static int enter(Comp *c, unsigned D)
{
    see_depth(c, D);
    if (c->bFail || c->nNesting >= JS_CODE_MAX_NESTING) {
        c->bFail = 1;
        return 0;
    }
    c->nNesting++;
    return 1;
}

/* Jumps to pLabel when the truth value of pNode is bSense. */
static void cond(Comp *c, JSNode *pNode, unsigned D, int bSense, Label *pLabel)
{
    if (!enter(c, D)) return;
    if (pNode && pNode->type == N_LOGICAL && (pNode->op == OP_LAND || pNode->op == OP_LOR)) {
        int bStop = pNode->op == OP_LOR; /* the value of a that decides */
        if (bStop == bSense) {
            cond(c, pNode->a, D + 1, bSense, pLabel);
            cond(c, pNode->b, D + 1, bSense, pLabel);
        } else {
            Label skip = label_new();
            cond(c, pNode->a, D + 1, bStop, &skip);
            cond(c, pNode->b, D + 1, bSense, pLabel);
            place(c, &skip);
        }
    } else if (pNode && pNode->type == N_UNARY && pNode->op == OP_NOT) {
        cond(c, pNode->a, D + 1, !bSense, pLabel);
    } else if (pNode && pNode->type == N_BINARY && compare_jump(pNode->op) != JC_COUNT) {
        Opd A = hold(c, expr(c, pNode->a, D + 1), pNode->b, NULL);
        Opd B = expr(c, pNode->b, D + 1);
        emit(c, compare_jump(pNode->op), (unsigned)bSense, A, B, NULL, D + 1, 0);
        jump_to(c, pLabel);
    } else if (pNode && (pNode->type == N_NUM || pNode->type == N_BOOL)) {
        int bValue = pNode->nNum != 0 && pNode->nNum == pNode->nNum;
        if (pNode->type == N_BOOL) bValue = pNode->nNum != 0;
        if (bValue == bSense) {
            emit(c, JC_JMP, 0, NONE, NONE, NULL, 0, 0);
            jump_to(c, pLabel);
        }
    } else {
        Opd A = expr(c, pNode, D);
        emit(c, bSense ? JC_JT : JC_JF, 0, A, NONE, NULL, 0, 0);
        jump_to(c, pLabel);
    }
    c->nNesting--;
}

static void arguments(Comp *c, JSNode *pNode, unsigned D)
{
    size_t i;
    for (i = 0; i < pNode->nList; i++) expr_temp(c, pNode->ppList[i], D);
}

/* Receiver and function of a call whose own nesting is E. */
static void callee(Comp *c, JSNode *pNode, unsigned E)
{
    JSNode *pCallee = pNode->a;
    if (pCallee->type == N_MEMBER) {
        see_depth(c, E);
        if (pCallee->a && pCallee->a->type == N_IDENT && !is_local(c, pCallee->a)) emit(c, JC_METHODV, 0, NONE, NONE, pNode, E, 0);
        else emit(c, JC_METHOD, 0, expr(c, pCallee->a, E), NONE, pNode, E, 0);
    } else if (pCallee->type == N_INDEX) {
        expr_temp(c, pCallee->a, E);
        expr_temp(c, pCallee->b, E);
        emit(c, JC_METHODI, 0, NONE, NONE, pNode, E, 0);
    } else if (pCallee->type == N_IDENT && !is_local(c, pCallee)) {
        see_depth(c, E);
        emit(c, JC_FNVAR, 0, NONE, NONE, pNode, E, 0);
    } else {
        emit(c, JC_FNVAL, 0, expr(c, pCallee, E), NONE, pNode, E, 0);
    }
}

static void call(Comp *c, JSNode *pNode, unsigned E, int bKeep)
{
    callee(c, pNode, E);
    arguments(c, pNode, E);
    emit(c, JC_CALL, (unsigned)bKeep, NONE, opd(JM_T, (uint32_t)pNode->nList), NULL, E, 0);
}

static void tree_eval(Comp *c, JSNode *pNode, unsigned D)
{
    emit(c, JC_EVAL, 0, NONE, NONE, pNode, D, 0);
}

/* The value of an assignment to a local can be read from the local. */
static Opd assign(Comp *c, JSNode *pNode, unsigned E, int bKeep)
{
    JSNode *pTarget = pNode->a, *pValue = pNode->b;
    int bLocal = is_local(c, pTarget);
    int op = pNode->op;
    unsigned V = E;

    if (op == OP_ASSIGN && pTarget->type == N_IDENT) {
        if (pNode->nAssignKind == JS_ASSIGN_ADD) {
            op = OP_ADD;
            pValue = pValue->b;
            V = E + 1; /* the addition is a node of its own */
            see_depth(c, E);
            see_depth(c, V);
        } else if (pNode->nAssignKind != JS_ASSIGN_PLAIN && pNode->nAssignKind != JS_ASSIGN_CONCAT) {
            tree_eval(c, pNode, E - 1);
            return top(c);
        }
    }
    if (op == OP_ASSIGN) {
        if (pTarget->type == N_IDENT) {
            Opd value;
            if (pNode->nAssignKind == JS_ASSIGN_CONCAT) {
                see_depth(c, E);
                callee(c, pValue, E + 1);
                arguments(c, pValue, E + 1);
                emit(c, JC_CALLCAT, 0, NONE, NONE, pNode, E + 1, 0);
                value = top(c);
            } else value = expr(c, pValue, E);
            if (bLocal) {
                Opd slot = local(c, pTarget);
                emit(c, JC_STL, 0, value, slot, NULL, 0, 0);
                return slot;
            }
            emit(c, JC_STV, (unsigned)bKeep, value, NONE, pTarget, E, 0);
        } else if (pTarget->type == N_MEMBER) {
            Opd base = hold(c, expr(c, pTarget->a, E), pValue, NULL);
            Opd value = expr(c, pValue, E);
            emit(c, JC_SETMEM, (unsigned)bKeep, base, value, pTarget, E, 0);
        } else if (pTarget->type == N_INDEX) {
            Opd base = hold(c, expr(c, pTarget->a, E), pTarget->b, pValue);
            Opd key = hold(c, expr(c, pTarget->b, E), pValue, NULL);
            Opd value = expr(c, pValue, E);
            JSIns *p = emit(c, JC_SETIDX, (unsigned)bKeep | ((unsigned)value.m << 4), base, key, NULL, E, (value.m & JM_REL) ? 1u : 0u);
            p->c = (int32_t)value.i;
        } else {
            tree_eval(c, pNode, E - 1);
            return top(c);
        }
    } else if (bLocal) {
        Opd slot = local(c, pTarget);
        int nBudget = 48;
        if (keeps_local(c, pValue, slot.i, &nBudget)) {
            Opd value = expr(c, pValue, V);
            emit(c, JC_OPL, (unsigned)op, value, slot, NULL, V, 0);
        } else {
            Opd value;
            (void)to_temp(c, slot);
            value = to_temp(c, expr(c, pValue, V));
            emit(c, JC_OPL2, (unsigned)op, value, slot, NULL, V, 0);
        }
        return slot;
    } else if (pTarget->type == N_IDENT) {
        /* x = x + ...: an error names the line of the x that is read */
        emit(c, JC_GETVAR, 0, NONE, NONE, pNode->op == OP_ASSIGN ? pNode->b->a : pTarget, V, 0);
        expr_temp(c, pValue, V);
        emit(c, JC_OPREF, 0, NONE, NONE, pNode, V, 2);
    } else if (pTarget->type == N_MEMBER) {
        expr_temp(c, pTarget->a, V);
        emit(c, JC_GETMEM, 0, opd(JM_T, c->h - 1), NONE, pTarget, V, 0);
        expr_temp(c, pValue, V);
        emit(c, JC_OPREF, 0, NONE, NONE, pNode, V, 3);
    } else if (pTarget->type == N_INDEX) {
        expr_temp(c, pTarget->a, V);
        expr_temp(c, pTarget->b, V);
        emit(c, JC_GETIDX, 0, opd(JM_T, c->h - 2), opd(JM_T, c->h - 1), NULL, V, 0);
        expr_temp(c, pValue, V);
        emit(c, JC_OPREF, 0, NONE, NONE, pNode, V, 4);
    } else {
        tree_eval(c, pNode, E - 1);
    }
    return top(c);
}

/* Returns whether a value was pushed; a prefix update of a local leaves it to
 * the caller to read the local. */
static int update(Comp *c, JSNode *pNode, unsigned E, int bKeep, Opd *pResult)
{
    JSNode *pTarget = pNode->a;
    if (is_local(c, pTarget)) {
        unsigned bPrefix = pNode->nNum != 0;
        Opd slot = local(c, pTarget);
        emit(c, JC_INCL, (bKeep && !bPrefix ? 1u : 0u) | (pNode->op == OP_INC ? 0u : 2u) | (bPrefix ? 4u : 0u), NONE, slot, NULL, E, 0);
        *pResult = bPrefix ? slot : top(c);
        return bKeep && !bPrefix;
    }
    if (pTarget->type == N_IDENT) {
        see_depth(c, E);
        emit(c, JC_UPDVAR, (unsigned)bKeep, NONE, NONE, pNode, E, 0);
    } else if (pTarget->type == N_MEMBER) {
        emit(c, JC_UPDREF, (unsigned)bKeep, expr(c, pTarget->a, E), add_const(c, js_undefined()), pNode, E, 0);
    } else if (pTarget->type == N_INDEX) {
        Opd base = hold(c, expr(c, pTarget->a, E), pTarget->b, NULL);
        Opd key = expr(c, pTarget->b, E);
        emit(c, JC_UPDREF, (unsigned)bKeep, base, key, pNode, E, 0);
    } else {
        tree_eval(c, pNode, E - 1);
        bKeep = 1;
    }
    *pResult = top(c);
    return bKeep;
}

static JSCodeOp binary_op(int op)
{
    switch (op) {
        case OP_ADD: return JC_ADD;
        case OP_SUB: return JC_SUB;
        case OP_MUL: return JC_MUL;
        case OP_AND: return JC_AND;
        case OP_OR: return JC_OR;
        case OP_XOR: return JC_XOR;
        case OP_SHL: return JC_SHL;
        case OP_SHR: return JC_SHR;
        case OP_USHR: return JC_USHR;
        default: return JC_BIN;
    }
}

static Opd expr_node(Comp *c, JSNode *pNode, unsigned D)
{
    unsigned E = D + 1;
    uint32_t h = c->h;
    size_t i;

    if (!pNode) return add_const(c, js_undefined());
    switch (pNode->type) {
        case N_NUM: {
            JSVal value = jsv_undefined();
            value.tag = JT_NUM;
            value.u.n = pNode->nNum;
            return add_const(c, value);
        }
        case N_BOOL: return add_const(c, jsv_bool(pNode->nNum != 0));
        case N_NULL: return add_const(c, jsv_null());
        case N_EMPTY: return add_const(c, js_undefined());
        case N_THIS: return opd(JM_THIS, 0);
        case N_STR: emit(c, JC_STR, 0, NONE, NONE, pNode, 0, 0); break;
        case N_IDENT:
            if (is_local(c, pNode)) return local(c, pNode);
            emit(c, JC_GETVAR, 0, NONE, NONE, pNode, E, 0);
            break;
        case N_ARRAY: {
            size_t nNumbers = 0;
            emit(c, JC_ARRAY, 0, NONE, NONE, pNode, E, 0);
            while (nNumbers < JS_ARRAY_INITIAL && nNumbers < pNode->nList && pNode->ppList[nNumbers] && pNode->ppList[nNumbers]->type == N_NUM) nNumbers++;
            if (pNode->nList) see_depth(c, E);
            for (i = nNumbers; i < pNode->nList; i++) {
                if (!pNode->ppList[i] || pNode->ppList[i]->type == N_EMPTY) continue;
                emit(c, JC_ELEM, 0, expr(c, pNode->ppList[i], E), opd(JM_T, (uint32_t)i), NULL, E, 0);
            }
            emit(c, JC_ARREND, 0, NONE, opd(JM_T, (uint32_t)pNode->nList), NULL, 0, 0);
            break;
        }
        case N_OBJECT:
            emit(c, JC_OBJECT, 0, NONE, NONE, NULL, E, 0);
            for (i = 0; i < pNode->nList; i++) emit(c, JC_PROP, 0, expr(c, pNode->ppList[i]->a, E), NONE, pNode->ppList[i], E, 0);
            break;
        case N_MEMBER: emit(c, JC_GETMEM, 0, expr(c, pNode->a, E), NONE, pNode, E, 0); break;
        case N_INDEX: {
            Opd A = hold(c, expr(c, pNode->a, E), pNode->b, NULL);
            Opd B = expr(c, pNode->b, E);
            emit(c, JC_GETIDX, 0, A, B, NULL, E, 0);
            break;
        }
        case N_CALL: call(c, pNode, E, 1); break;
        case N_NEW:
            expr_temp(c, pNode->a, E);
            arguments(c, pNode, E);
            emit(c, JC_NEW, 0, NONE, opd(JM_T, (uint32_t)pNode->nList), NULL, E, 0);
            break;
        case N_ASSIGN: return assign(c, pNode, E, 1);
        case N_UPDATE: {
            Opd result;
            (void)update(c, pNode, E, 1, &result);
            return result;
        }
        case N_UNARY:
            if (pNode->op == OP_NEG && pNode->a && pNode->a->type == N_NUM) {
                JSVal value = jsv_undefined();
                see_depth(c, E);
                value.tag = JT_NUM;
                value.u.n = -pNode->a->nNum;
                return add_const(c, value);
            }
            if (pNode->op == OP_NOT) emit(c, JC_NOT, 0, expr(c, pNode->a, E), NONE, NULL, 0, 0);
            else if (pNode->op == OP_BNOT || pNode->op == OP_NEG || pNode->op == OP_POS || pNode->op == OP_VOID ||
                     (pNode->op == OP_TYPEOF && (pNode->a->type != N_IDENT || is_local(c, pNode->a))))
                emit(c, JC_UNARY, pNode->op, expr(c, pNode->a, E), NONE, NULL, E, 0);
            else tree_eval(c, pNode, D);
            break;
        case N_BINARY: {
            Opd A = hold(c, expr(c, pNode->a, E), pNode->b, NULL);
            Opd B = expr(c, pNode->b, E);
            emit(c, binary_op(pNode->op), pNode->op, A, B, NULL, E, 0);
            break;
        }
        case N_LOGICAL: {
            Label end = label_new();
            if (pNode->op != OP_LAND && pNode->op != OP_LOR) {
                tree_eval(c, pNode, D);
                break;
            }
            emit(c, pNode->op == OP_LAND ? JC_JFK : JC_JTK, 0, expr(c, pNode->a, E), NONE, NULL, 0, 0);
            jump_to(c, &end);
            expr_temp(c, pNode->b, E);
            place(c, &end);
            break;
        }
        case N_COND: {
            Label other = label_new(), end = label_new();
            cond(c, pNode->a, E, 0, &other);
            expr_temp(c, pNode->b, E);
            emit(c, JC_JMP, 0, NONE, NONE, NULL, 0, 0);
            jump_to(c, &end);
            c->h = h;
            place(c, &other);
            expr_temp(c, pNode->c, E);
            place(c, &end);
            break;
        }
        case N_SEQ: effect(c, pNode->a, E); return expr(c, pNode->b, E);
        case N_REGEXP:
        case N_FUNCTION: tree_eval(c, pNode, D); break;
        default: return add_const(c, js_undefined()); /* no value, as in the tree evaluator */
    }
    return top(c);
}

/* D is the evaluator's nesting where it would be called for pNode. */
static Opd expr(Comp *c, JSNode *pNode, unsigned D)
{
    Opd result = NONE;
    if (!enter(c, D)) return result;
    result = expr_node(c, pNode, D);
    c->nNesting--;
    return result;
}

/* pNode for its side effects only. */
static void effect(Comp *c, JSNode *pNode, unsigned D)
{
    uint32_t h = c->h;
    unsigned E = D + 1;
    if (!pNode || !enter(c, D)) return;
    switch (pNode->type) {
        case N_CALL: call(c, pNode, E, 0); break;
        case N_ASSIGN: (void)assign(c, pNode, E, 0); break;
        case N_UPDATE: {
            Opd result;
            (void)update(c, pNode, E, 0, &result);
            break;
        }
        case N_SEQ:
            effect(c, pNode->a, E);
            effect(c, pNode->b, E);
            break;
        case N_LOGICAL: {
            Label end = label_new();
            if (pNode->op != OP_LAND && pNode->op != OP_LOR) {
                tree_eval(c, pNode, D);
                break;
            }
            cond(c, pNode->a, E, pNode->op == OP_LAND ? 0 : 1, &end);
            effect(c, pNode->b, E);
            place(c, &end);
            break;
        }
        case N_COND: {
            Label other = label_new(), end = label_new();
            cond(c, pNode->a, E, 0, &other);
            effect(c, pNode->b, E);
            emit(c, JC_JMP, 0, NONE, NONE, NULL, 0, 0);
            jump_to(c, &end);
            place(c, &other);
            effect(c, pNode->c, E);
            place(c, &end);
            break;
        }
        default: (void)expr_node(c, pNode, D); break;
    }
    drop_to(c, h);
    c->nNesting--;
}

/* ----------------------------------------------------------- statements  */

static void stmt(Comp *c, JSNode *pNode, unsigned D, const JSNode *pLabel);

static void stmt_list(Comp *c, JSNode *pNode, unsigned D)
{
    size_t i;
    for (i = 0; i < pNode->nList; i++) stmt(c, pNode->ppList[i], D, NULL);
}

/* Goes to a label of an enclosing statement, out of the protected ranges in
 * between. Each range ends before its finally part runs, so what is held
 * outside of it is dropped after leaving it. */
static void go_out(Comp *c, uint32_t nHeight, uint32_t nRegion, Label *pLabel)
{
    uint32_t h = c->h, r = c->nRegion;
    Region *pRegion = c->pRegion;
    while (c->nRegion > nRegion) {
        drop_to(c, c->pRegion->nHeight);
        emit(c, JC_LEAVE, 0, NONE, NONE, NULL, 0, 0);
        c->pIns[c->nIns - 1].c = (int32_t)c->nIns;
        c->pRegion = c->pRegion->pOuter;
        c->nRegion--;
    }
    drop_to(c, nHeight);
    emit(c, JC_JMP, 0, NONE, NONE, NULL, 0, 0);
    jump_to(c, pLabel);
    c->h = h;
    c->nRegion = r;
    c->pRegion = pRegion;
}

static void target_push(Comp *c, Target *pTarget, const JSNode *pLabel, int bLoop, int bPlainBreak)
{
    pTarget->pOuter = c->pTarget;
    pTarget->pLabel = pLabel;
    pTarget->bLoop = bLoop;
    pTarget->bPlainBreak = bPlainBreak;
    pTarget->nHeight = c->h;
    pTarget->nRegion = c->nRegion;
    pTarget->brk = label_new();
    pTarget->cont = label_new();
    c->pTarget = pTarget;
}

static void jump_statement(Comp *c, JSNode *pNode)
{
    int bBreak = pNode->type == N_BREAK;
    const char *pLabel = pNode->pStr;
    Target *t;
    for (t = c->pTarget; t; t = t->pOuter) {
        if (!bBreak && !t->bLoop) continue;
        if (pLabel ? js_label_matches(t->pLabel, pLabel) : (bBreak ? t->bPlainBreak : 1)) {
            go_out(c, t->nHeight, t->nRegion, bBreak ? &t->brk : &t->cont);
            return;
        }
    }
    c->bFail = 1; /* an error the tree evaluator reports when it gets there */
}

static void range(Comp *c, JSNode *pNode, unsigned D)
{
    Region region;
    region.pOuter = c->pRegion;
    region.nHeight = c->h;
    c->pRegion = &region;
    c->nRegion++;
    stmt(c, pNode, D, NULL);
    emit(c, JC_ENDTRY, 0, NONE, NONE, NULL, 0, 0);
    c->nRegion--;
    c->pRegion = region.pOuter;
}

static void stmt_try(Comp *c, JSNode *pNode, unsigned E)
{
    uint32_t nTry = c->nIns;
    emit(c, JC_TRY, 0, NONE, NONE, pNode, E, 0);
    range(c, pNode->a, E);
    if (pNode->b) {
        c->pIns[nTry].a = c->nIns;
        c->nCatch++; /* its scope may shadow any name */
        range(c, pNode->b, E);
        c->nCatch--;
    }
    if (pNode->c) {
        c->pIns[nTry].b = c->nIns;
        range(c, pNode->c, E);
    }
    c->pIns[nTry].c = (int32_t)c->nIns;
}

static void stmt_forin(Comp *c, JSNode *pNode, unsigned E, const JSNode *pLabel)
{
    Target target;
    JSNode *pLeft = pNode->a, *pTarget = NULL;
    if (pLeft->type == N_VAR) pTarget = pLeft->ppList[0];
    else if (pLeft->type == N_EXPRSTMT) pTarget = pLeft->a;
    emit(c, JC_FORIN, 0, expr(c, pNode->b, E), NONE, NULL, E, 0);
    target_push(c, &target, pLabel, 1, 1);
    place(c, &target.cont);
    emit(c, JC_FORNEXT, 0, NONE, NONE, NULL, E, 0);
    jump_to(c, &target.brk);
    if (pTarget && (pTarget->type == N_IDENT || pTarget->type == N_VARDECL)) {
        if (!c->nCatch && c->pLayout && pTarget->pLayout == c->pLayout && pTarget->nSlot >= 0) emit(c, JC_STL, 0, top(c), local(c, pTarget), NULL, 0, 0);
        else emit(c, JC_STV, 0, top(c), NONE, pTarget, E, 0);
    } else if (pTarget && pTarget->type == N_MEMBER) {
        Opd key = top(c);
        Opd base = to_temp(c, expr(c, pTarget->a, E));
        emit(c, JC_KEYMEM, 0, key, base, pTarget, E, 0);
    } else if (pTarget && pTarget->type == N_INDEX) {
        Opd key = top(c);
        Opd base = to_temp(c, expr(c, pTarget->a, E));
        Opd index = to_temp(c, expr(c, pTarget->b, E));
        JSIns *p = emit(c, JC_KEYIDX, (unsigned)index.m << 4, key, base, NULL, E, 1);
        p->c = (int32_t)index.i;
    } else drop_to(c, target.nHeight);
    stmt(c, pNode->d, E, NULL);
    emit(c, JC_JMP, 0, NONE, NONE, NULL, 0, 0);
    jump_to(c, &target.cont);
    place(c, &target.brk);
    c->pTarget = target.pOuter;
    emit(c, JC_DROP, 0, NONE, opd(JM_T, 4), NULL, 0, 0);
}

static void stmt_switch(Comp *c, JSNode *pNode, unsigned E)
{
    Target target;
    Label *pCases;
    size_t i, nDefault = pNode->nList;
    uint32_t h = c->h;
    if (!pNode->nList) {
        effect(c, pNode->a, E);
        return;
    }
    pCases = (Label *)xx_js_malloc(pNode->nList * sizeof(Label));
    expr_temp(c, pNode->a, E);
    for (i = 0; i < pNode->nList; i++) {
        JSNode *pCase = pNode->ppList[i];
        pCases[i] = label_new();
        if (!pCase->a) {
            nDefault = i;
            continue;
        }
        emit(c, JC_CASE, 0, expr(c, pCase->a, E), NONE, NULL, 0, 0);
        jump_to(c, &pCases[i]);
    }
    drop_to(c, h);
    target_push(c, &target, NULL, 0, 1);
    emit(c, JC_JMP, 0, NONE, NONE, NULL, 0, 0);
    jump_to(c, nDefault < pNode->nList ? &pCases[nDefault] : &target.brk);
    for (i = 0; i < pNode->nList; i++) {
        place(c, &pCases[i]);
        stmt_list(c, pNode->ppList[i], E);
    }
    place(c, &target.brk);
    c->pTarget = target.pOuter;
    xx_js_free(pCases);
}

static void stmt_node(Comp *c, JSNode *pNode, unsigned E, const JSNode *pLabel)
{
    size_t i;
    switch (pNode->type) {
        case N_PROGRAM:
        case N_BLOCK: stmt_list(c, pNode, E); return;
        case N_EMPTY:
        case N_DEBUGGER:
        case N_FUNCTION: return;
        case N_EXPRSTMT: effect(c, pNode->a, E); return;
        case N_VAR:
            for (i = 0; i < pNode->nList; i++) {
                JSNode *pDecl = pNode->ppList[i];
                int bLocal = !c->nCatch && c->pLayout && pDecl->pLayout == c->pLayout && pDecl->nSlot >= 0;
                if (pDecl->a) {
                    Opd value = expr(c, pDecl->a, E);
                    if (bLocal) emit(c, JC_STL, 0, value, local(c, pDecl), NULL, 0, 0);
                    else emit(c, JC_STV, 0, value, NONE, pDecl, E, 0);
                } else if (!bLocal) emit(c, JC_VAR, 0, NONE, NONE, pDecl, E, 0);
            }
            return;
        case N_IF: {
            Label end = label_new();
            while (pNode && pNode->type == N_IF) {
                Label next = label_new();
                cond(c, pNode->a, E, 0, &next);
                stmt(c, pNode->b, E, NULL);
                if (pNode->c) {
                    emit(c, JC_JMP, 0, NONE, NONE, NULL, 0, 0);
                    jump_to(c, &end);
                }
                place(c, &next);
                pNode = pNode->c;
            }
            if (pNode) stmt(c, pNode, E, NULL);
            place(c, &end);
            return;
        }
        case N_WHILE:
        case N_DOWHILE:
        case N_FOR: {
            /* The test is placed after the body: one jump per round. */
            Target target;
            Label test = label_new(), body = label_new();
            int bFor = pNode->type == N_FOR;
            if (bFor && pNode->a) stmt(c, pNode->a, E, NULL);
            target_push(c, &target, pLabel, 1, 1);
            if (pNode->type != N_DOWHILE) {
                emit(c, JC_JMP, 0, NONE, NONE, NULL, 0, 0);
                jump_to(c, &test);
            }
            place(c, &body);
            stmt(c, pNode->d, E, NULL);
            place(c, &target.cont);
            if (bFor && pNode->c) effect(c, pNode->c, E);
            place(c, &test);
            if (bFor && !pNode->b) {
                emit(c, JC_JMP, 0, NONE, NONE, NULL, 0, 0);
                jump_to(c, &body);
            } else cond(c, bFor ? pNode->b : pNode->a, E, 1, &body);
            place(c, &target.brk);
            c->pTarget = target.pOuter;
            return;
        }
        case N_FORIN: stmt_forin(c, pNode, E, pLabel); return;
        case N_RETURN:
            if (pNode->a) emit(c, JC_RET, 0, expr(c, pNode->a, E), NONE, NULL, 0, 0);
            else emit(c, JC_RETU, 0, NONE, NONE, NULL, 0, 0);
            return;
        case N_BREAK:
        case N_CONTINUE: jump_statement(c, pNode); return;
        case N_THROW: emit(c, JC_THROW, 0, expr(c, pNode->a, E), NONE, NULL, E, 0); return;
        case N_TRY: stmt_try(c, pNode, E); return;
        case N_SWITCH: stmt_switch(c, pNode, E); return;
        case N_LABELED: {
            Target target;
            target_push(c, &target, pNode, 0, 0);
            stmt(c, pNode->a, E, pLabel ? pLabel : pNode);
            place(c, &target.brk);
            c->pTarget = target.pOuter;
            return;
        }
        default: effect(c, pNode, E); return;
    }
}

static void stmt(Comp *c, JSNode *pNode, unsigned D, const JSNode *pLabel)
{
    if (!enter(c, D)) return;
    if (pNode) stmt_node(c, pNode, D + 1, pLabel);
    c->nNesting--;
}

/* -------------------------------------------------------------- objects  */

void js_code_free(JSCode *pCode)
{
    if (!pCode || pCode == &g_no_code) return;
    if (pCode->bBlock) {
        xx_js_free(pCode);
        return;
    }
    xx_js_free(pCode->pIns);
    xx_js_free(pCode->pConst);
    xx_js_free(pCode->ppNodes);
    xx_js_free(pCode);
}

static int has_closure(const JSNode *pNode)
{
    while (pNode) {
        size_t i;
        if (pNode->type == N_FUNCTION) return 1;
        for (i = 0; i < pNode->nList; i++) {
            if (has_closure(pNode->ppList[i])) return 1;
        }
        if ((pNode->b && has_closure(pNode->b)) || (pNode->c && has_closure(pNode->c)) || (pNode->d && has_closure(pNode->d))) return 1;
        pNode = pNode->a;
    }
    return 0;
}

static JSCode *code_build(JSNode *pNode)
{
    Comp c;
    JSCode *pCode;
    xx_rt_memset(&c, 0, sizeof(c));
    if (pNode->type == N_FUNCTION) {
        c.pLayout = pNode->pLayout;
        c.bCaptured = pNode->bNeedsArguments || has_closure(pNode->b);
    }
    stmt(&c, pNode->type == N_FUNCTION ? pNode->b : pNode, 0, NULL);
    emit(&c, JC_RETU, 0, NONE, NONE, NULL, 0, 0);
    pCode = (JSCode *)xx_js_calloc(1, sizeof(*pCode));
    pCode->pIns = c.pIns;
    pCode->pConst = c.pConst;
    pCode->ppNodes = c.ppNodes;
    pCode->nIns = c.nIns;
    pCode->nConst = c.nConst;
    pCode->nNodes = c.nNodes;
    pCode->nTemps = c.nTemps;
    pCode->nMaxDepth = c.nMaxDepth;
    pCode->nLocals = c.nLocals;
    if (c.bFail) {
        js_code_free(pCode);
        return NULL;
    }
    return pCode;
}

static uint32_t operand_offset(unsigned m, uint32_t i)
{
    switch (m & JM_MASK) {
        case JM_L: return (uint32_t)(i * sizeof(JSProp) + offsetof(JSProp, value));
        case JM_THIS: return 0;
        default: return (uint32_t)(i * sizeof(JSVal));
    }
}

/* Replaces operand indices by offsets from the base of their mode. */
static void code_link(JSCode *pCode)
{
    uint32_t i;
    for (i = 0; i < pCode->nIns; i++) {
        JSIns *p = &pCode->pIns[i];
        unsigned nFlags = js_code_flags[p->op];
        if (nFlags & JI_A) p->a = operand_offset(p->ma, p->a);
        if (nFlags & JI_B) p->b = operand_offset(p->mb, p->b);
        if (nFlags & JI_C) p->c = (int32_t)operand_offset(p->x >> 4, (uint32_t)p->c);
    }
}

/* ------------------------------------------------------------- verifier  */

/* Code from a file is run only when every reachable instruction keeps to the
 * conventions the interpreter relies on: operands exist, temporaries are
 * initialised and released once, jumps agree on the height, nodes have the
 * shape the instruction reads. */
typedef struct {
    int32_t h;       /* -1: not reached yet */
    uint32_t region; /* index of the TRY whose range this is, + 1 */
} VPoint;

typedef struct {
    const JSCode *pCode;
    VPoint *pPoints;
    uint32_t *pWork;
    uint32_t nWork;
    uint32_t nCapacity; /* the tables serve every function of a file */
    int bBad;
} Verifier;

static void flow(Verifier *v, uint32_t pc, uint32_t h, uint32_t region)
{
    VPoint *p;
    if (pc >= v->pCode->nIns || h > v->pCode->nTemps) {
        v->bBad = 1;
        return;
    }
    p = &v->pPoints[pc];
    if (p->h < 0) {
        p->h = (int32_t)h;
        p->region = region;
        v->pWork[v->nWork++] = pc;
    } else if (p->h != (int32_t)h || p->region != region) v->bBad = 1;
}

static int check_operand(const JSCode *pCode, unsigned m, uint32_t i, uint32_t h, uint32_t *pnNext)
{
    switch (m) {
        case JM_T: return i < h;
        case JM_T | JM_REL: return i == (*pnNext)++;
        case JM_L: return i < pCode->nLocals;
        case JM_K: return i < pCode->nConst;
        case JM_THIS: return 1;
        default: return 0;
    }
}

/* A tree the evaluator can walk below any call without a depth of its own. */
static int shallow(const JSNode *pNode, unsigned nLeft)
{
    size_t i;
    if (!pNode || pNode->type == N_FUNCTION) return 1;
    if (!nLeft) return 0;
    for (i = 0; i < pNode->nList; i++) {
        if (!shallow(pNode->ppList[i], nLeft - 1)) return 0;
    }
    return shallow(pNode->a, nLeft - 1) && shallow(pNode->b, nLeft - 1) && shallow(pNode->c, nLeft - 1) && shallow(pNode->d, nLeft - 1);
}

static int check_node(const JSIns *p, const JSNode *pNode)
{
    int type = pNode->type;
    switch (p->op) {
        case JC_STR: return type == N_STR && (pNode->pStr || pNode->nNum == 0);
        case JC_GETVAR: return type == N_IDENT;
        case JC_STV: return type == N_IDENT || type == N_VARDECL;
        case JC_VAR: return type == N_VARDECL;
        case JC_GETMEM:
        case JC_SETMEM:
        case JC_KEYMEM: return type == N_MEMBER;
        case JC_METHOD: return type == N_CALL && pNode->a->type == N_MEMBER;
        case JC_METHODV: return type == N_CALL && pNode->a->type == N_MEMBER && pNode->a->a && pNode->a->a->type == N_IDENT;
        case JC_METHODI: return type == N_CALL && pNode->a->type == N_INDEX;
        case JC_FNVAR: return type == N_CALL && pNode->a->type == N_IDENT;
        case JC_FNVAL: return type == N_CALL;
        case JC_CALLCAT: return type == N_ASSIGN && pNode->nAssignKind == JS_ASSIGN_CONCAT;
        case JC_ARRAY: return type == N_ARRAY;
        case JC_PROP: return type == N_PROP;
        case JC_OPREF: return js_ref_pops(pNode) != 0;
        case JC_UPDVAR: return type == N_UPDATE && pNode->a->type == N_IDENT;
        case JC_UPDREF: return type == N_UPDATE && (pNode->a->type == N_MEMBER || pNode->a->type == N_INDEX);
        case JC_TRY: return type == N_TRY;
        case JC_EVAL: return shallow(pNode, 64);
        default: return 0;
    }
}

/* Returns 1 when the next instruction is reached for the first time. */
static int verify_ins(Verifier *v, uint32_t pc)
{
    const JSCode *pCode = v->pCode;
    const JSIns *p = &pCode->pIns[pc];
    unsigned nFlags = js_code_flags[p->op];
    uint32_t h = (uint32_t)v->pPoints[pc].h, region = v->pPoints[pc].region;
    uint32_t nPops = js_code_pops[p->op], nNext, nImplicit, nAfter;

    if ((nFlags & JI_N) && (p->n >= pCode->nNodes || !check_node(p, pCode->ppNodes[p->n]))) goto bad;
    if (nFlags & JI_NB) {
        if (p->b > h) goto bad;
        nPops += p->b;
    }
    if (p->op == JC_OPREF) nPops += js_ref_pops(pCode->ppNodes[p->n]);
    nImplicit = nPops;
    if ((nFlags & JI_A) && p->ma == (JM_T | JM_REL)) nPops++;
    if ((nFlags & JI_B) && p->mb == (JM_T | JM_REL)) nPops++;
    if ((nFlags & JI_C) && (p->x >> 4) == (JM_T | JM_REL)) nPops++;
    if (nPops > h || p->d != h - nPops || p->depth > pCode->nMaxDepth) goto bad;
    nNext = p->d + nImplicit;
    if ((nFlags & JI_A) && !check_operand(pCode, p->ma, p->a, p->d, &nNext)) goto bad;
    if ((nFlags & JI_B) && !check_operand(pCode, p->mb, p->b, p->d, &nNext)) goto bad;
    if ((nFlags & JI_C) && !check_operand(pCode, p->x >> 4, (uint32_t)p->c, p->d, &nNext)) goto bad;
    nAfter = p->d + js_code_pushes[p->op] + ((nFlags & JI_KEEP) ? (p->x & 1u) : 0u);
    /* Results are written before control moves on, whichever way it goes. */
    if (nAfter > pCode->nTemps) goto bad;

    switch (p->op) {
        case JC_BIN:
        case JC_UNARY:
        case JC_OPL:
        case JC_OPL2:
            if (p->x > OP_ASSIGN) goto bad;
            break;
        case JC_ADD:
            if (p->x != OP_ADD) goto bad;
            break;
        case JC_ELEM:
        case JC_ARREND:
        case JC_PROP:
        case JC_CASE:
            if (p->d < 1) goto bad;
            break;
        case JC_FORNEXT:
            if (p->d < 4) goto bad;
            break;
        default: break;
    }
    if ((p->op == JC_STL || p->op == JC_OPL || p->op == JC_OPL2 || p->op == JC_INCL) && p->mb != JM_L) goto bad;
    /* What is below ELEM, PROP, CASE and FORNEXT is checked when they run. */
    if ((p->op == JC_ELEM || p->op == JC_ARREND) && p->b > 0x7FFFFFFFu) goto bad;
    if (nFlags & JI_J) {
        uint32_t nTarget = nAfter;
        if (p->op == JC_JTK || p->op == JC_JFK) nTarget = p->d + 1u;
        else if (p->op == JC_CASE) nTarget = p->d - 1u;
        else if (p->op == JC_FORNEXT) nTarget = p->d;
        flow(v, (uint32_t)p->c, nTarget, region);
    }
    if (p->op == JC_TRY) {
        uint32_t nRange = pc + 1;
        /* A range may only be entered here, once per part. */
        flow(v, pc + 1, h, nRange);
        if (p->a) flow(v, p->a, h, nRange);
        if (p->b) flow(v, p->b, h, nRange);
        if (!p->a && !p->b) goto bad;
        flow(v, (uint32_t)p->c, h, region);
        return 0;
    }
    if (p->op == JC_ENDTRY || p->op == JC_LEAVE) {
        if (!region || h != (uint32_t)v->pPoints[region - 1].h) goto bad;
        if (p->op == JC_LEAVE) flow(v, (uint32_t)p->c, h, v->pPoints[region - 1].region);
        return 0;
    }
    if (nFlags & JI_END) return 0;
    if (pc + 1 < pCode->nIns && nAfter <= pCode->nTemps && v->pPoints[pc + 1].h < 0) {
        v->pPoints[pc + 1].h = (int32_t)nAfter;
        v->pPoints[pc + 1].region = region;
        return 1;
    }
    flow(v, pc + 1, nAfter, region);
    return 0;
bad:
    v->bBad = 1;
    return 0;
}

static int code_verify(Verifier *v, const JSCode *pCode)
{
    uint32_t i;
    if (!pCode->nIns) return 0;
    if (pCode->nIns > v->nCapacity) {
        v->nCapacity = pCode->nIns < 512 ? 512 : pCode->nIns;
        xx_js_free(v->pPoints);
        xx_js_free(v->pWork);
        v->pPoints = (VPoint *)xx_js_malloc(v->nCapacity * sizeof(VPoint));
        v->pWork = (uint32_t *)xx_js_malloc(v->nCapacity * sizeof(uint32_t));
    }
    v->pCode = pCode;
    v->nWork = 0;
    v->bBad = 0;
    for (i = 0; i < pCode->nIns; i++) {
        if (pCode->pIns[i].op >= JC_COUNT) return 0;
        v->pPoints[i].h = -1;
    }
    flow(v, 0, 0, 0);
    while (v->nWork && !v->bBad) {
        i = v->pWork[--v->nWork];
        while (verify_ins(v, i)) i++;
    }
    return !v->bBad;
}

static void verifier_free(Verifier *v)
{
    xx_js_free(v->pPoints);
    xx_js_free(v->pWork);
}

/* ------------------------------------------------------------- publish   */

static const JSCode *code_publish(JSNode *pNode, JSCode *pCode)
{
    JSCode *pOther;
    if (pCode) {
#if defined(XX_JS_CODE_CHECK)
        Verifier v = {0};
        if (!code_verify(&v, pCode)) abort();
        verifier_free(&v);
#endif
        code_link(pCode);
    } else pCode = &g_no_code;
    pOther = (JSCode *)xx_atomic_compare_exchange_ptr((void *volatile *)&pNode->u2.pCode, NULL, pCode);
    if (pOther) {
        js_code_free(pCode);
        pCode = pOther;
    } else if (pNode->bInArena && pCode != &g_no_code) js_code_own(pNode->pSourceRoot, pCode);
    return pCode == &g_no_code ? NULL : pCode;
}

const JSCode *js_code_get(JSNode *pNode)
{
    JSCode *pCode = (JSCode *)xx_atomic_load_ptr((void *volatile *)&pNode->u2.pCode);
    if (pCode) return pCode == &g_no_code ? NULL : pCode;
    return code_publish(pNode, code_build(pNode));
}

/* -------------------------------------------------------------- storage  */

typedef struct {
    JSNode **ppNodes;
    size_t nCount, nCapacity;
} NodeList;

static void list_node(NodeList *pList, JSNode *pNode)
{
    if (pList->nCount == pList->nCapacity) {
        pList->nCapacity = pList->nCapacity ? pList->nCapacity * 2 : 256;
        pList->ppNodes = (JSNode **)xx_js_realloc(pList->ppNodes, pList->nCapacity * sizeof(JSNode *));
    }
    pList->ppNodes[pList->nCount++] = pNode;
}

/* Nodes are named by their position in the file, which this walk follows. */
static void list_nodes(NodeList *pList, JSNode *pNode)
{
    size_t i;
    if (!pNode) return;
    list_node(pList, pNode);
    list_nodes(pList, pNode->a);
    list_nodes(pList, pNode->b);
    list_nodes(pList, pNode->c);
    list_nodes(pList, pNode->d);
    for (i = 0; i < pNode->nList; i++) list_nodes(pList, pNode->ppList[i]);
}

static size_t node_hash(const JSNode *pNode, size_t nMask)
{
    uintptr_t n = (uintptr_t)pNode;
    return (size_t)((n >> 4) ^ (n >> 13)) & nMask;
}

void js_code_put_u32(xx_buf_t *pBuf, uint32_t n)
{
    uint8_t bytes[5];
    size_t nSize = 0;
    while (n >= 0x80u) {
        bytes[nSize++] = (uint8_t)(n | 0x80u);
        n >>= 7;
    }
    bytes[nSize++] = (uint8_t)n;
    xx_buf_append(pBuf, bytes, nSize);
}

unsigned js_code_num_kind(double n)
{
    double zero = 0.0;
    if (n >= 0.0 && n <= 4294967295.0 && (double)(uint32_t)n == n && (n != 0.0 || !xx_rt_memcmp(&n, &zero, sizeof(n)))) return JS_CODE_NUM_INT;
    return JS_CODE_NUM_DOUBLE;
}

void js_code_put_num(xx_buf_t *pBuf, unsigned nKind, double n)
{
    if (nKind == JS_CODE_NUM_INT) js_code_put_u32(pBuf, (uint32_t)n);
    else xx_buf_append(pBuf, &n, sizeof(n));
}

double js_code_get_num(JSCodeReader *r, unsigned nKind)
{
    double n = 0.0;
    if (nKind == JS_CODE_NUM_INT) return (double)js_code_get_u32(r);
    if (r->nLeft < sizeof(n)) {
        r->bBad = 1;
        return 0.0;
    }
    xx_rt_memcpy(&n, r->p, sizeof(n));
    r->p += sizeof(n);
    r->nLeft -= sizeof(n);
    return n;
}

/* An instruction is its code, a byte telling which fields are not zero, and
 * those fields. The depth is the difference to the instruction before; a jump
 * target the distance from the instruction. */
#define INS_X 0x01u
#define INS_MODES 0x02u
#define INS_D 0x04u
#define INS_DEPTH 0x08u
#define INS_B 0x10u
#define INS_A 0x20u
#define INS_C 0x40u
#define INS_N 0x80u

static int jumps(uint8_t op)
{
    return (js_code_flags[op] & JI_J) || op == JC_TRY || op == JC_LEAVE;
}

/* The fields an instruction can have. */
static unsigned ins_fields(uint8_t op)
{
    unsigned nFields = INS_X | INS_MODES | INS_D | INS_DEPTH | INS_B;
    if ((js_code_flags[op] & JI_A) || op == JC_TRY) nFields |= INS_A;
    if ((js_code_flags[op] & JI_C) || jumps(op)) nFields |= INS_C;
    if (js_code_flags[op] & JI_N) nFields |= INS_N;
    return nFields;
}

#define JS_CODE_MIN_INS 2u /* bytes */

static void write_ins(xx_buf_t *pBuf, const JSCode *pCode, uint32_t nAt)
{
    const JSIns *p = &pCode->pIns[nAt];
    uint32_t nDepth = nAt ? p[-1].depth : 0;
    uint32_t c = (uint32_t)p->c - (jumps(p->op) ? nAt : 0);
    unsigned nFields = 0;
    uint8_t head[4];
    size_t nHead = 2;
    if (p->x) nFields |= INS_X;
    if (p->ma | p->mb) nFields |= INS_MODES;
    if (p->d) nFields |= INS_D;
    if (p->depth != nDepth) nFields |= INS_DEPTH;
    if (p->b) nFields |= INS_B;
    if (p->a) nFields |= INS_A;
    if (c) nFields |= INS_C;
    if (p->n) nFields |= INS_N;
    nFields &= ins_fields(p->op);
    head[0] = p->op;
    head[1] = (uint8_t)nFields;
    if (nFields & INS_X) head[nHead++] = p->x;
    if (nFields & INS_MODES) head[nHead++] = (uint8_t)(p->ma | (p->mb << 4));
    xx_buf_append(pBuf, head, nHead);
    if (nFields & INS_D) js_code_put_u32(pBuf, p->d);
    if (nFields & INS_DEPTH) js_code_put_u32(pBuf, js_code_zigzag((uint32_t)p->depth - nDepth));
    if (nFields & INS_B) js_code_put_u32(pBuf, p->b);
    if (nFields & INS_A) js_code_put_u32(pBuf, p->a);
    if (nFields & INS_C) js_code_put_u32(pBuf, js_code_zigzag(c));
    if (nFields & INS_N) js_code_put_u32(pBuf, p->n);
}

#define CONST_INT 0x80u /* a number stored as a whole number */

static void write_code(xx_buf_t *pBuf, JSNode *pOwner, uint32_t nOwner, const NodeList *pList, const uint32_t *pIndex, size_t nMask)
{
    JSCode *pCode = code_build(pOwner);
    uint32_t i, nLast = nOwner;
    if (!pCode) return;
    js_code_put_u32(pBuf, nOwner + 1);
    js_code_put_u32(pBuf, pCode->nIns);
    js_code_put_u32(pBuf, pCode->nConst);
    js_code_put_u32(pBuf, pCode->nNodes);
    js_code_put_u32(pBuf, pCode->nTemps);
    js_code_put_u32(pBuf, pCode->nMaxDepth);
    js_code_put_u32(pBuf, pCode->nLocals);
    for (i = 0; i < pCode->nConst; i++) {
        const JSVal *pValue = &pCode->pConst[i];
        unsigned nKind = pValue->tag == JT_NUM ? js_code_num_kind(pValue->u.n) : 0;
        xx_buf_append_char(pBuf, (char)((unsigned)pValue->tag | (nKind == JS_CODE_NUM_INT ? CONST_INT : 0)));
        if (nKind) js_code_put_num(pBuf, nKind, pValue->u.n);
        else if (pValue->tag == JT_BOOL) xx_buf_append_char(pBuf, pValue->u.b ? 1 : 0);
    }
    for (i = 0; i < pCode->nNodes; i++) {
        size_t s = node_hash(pCode->ppNodes[i], nMask);
        while (pList->ppNodes[pIndex[s] - 1] != pCode->ppNodes[i]) s = (s + 1) & nMask;
        js_code_put_u32(pBuf, js_code_zigzag(pIndex[s] - 1 - nLast));
        nLast = pIndex[s] - 1;
    }
    for (i = 0; i < pCode->nIns; i++) write_ins(pBuf, pCode, i);
    js_code_free(pCode);
}

/* One record per function the compiler accepts, then a zero. */
void js_code_write_program(xx_buf_t *pBuf, JSNode *pProgram)
{
    NodeList list = {0};
    uint32_t *pIndex;
    size_t i, nSize = 64;
    list_nodes(&list, pProgram);
    while (nSize < list.nCount * 2) nSize *= 2;
    pIndex = (uint32_t *)xx_js_calloc(nSize, sizeof(uint32_t));
    for (i = 0; i < list.nCount; i++) {
        size_t s = node_hash(list.ppNodes[i], nSize - 1);
        while (pIndex[s]) s = (s + 1) & (nSize - 1);
        pIndex[s] = (uint32_t)i + 1;
    }
    for (i = 0; i < list.nCount; i++) {
        if (list.ppNodes[i]->type == N_FUNCTION || list.ppNodes[i] == pProgram) write_code(pBuf, list.ppNodes[i], (uint32_t)i, &list, pIndex, nSize - 1);
    }
    js_code_put_u32(pBuf, 0);
    xx_js_free(pIndex);
    xx_js_free(list.ppNodes);
}

/* The longest instruction: four bytes and six numbers. */
#define INS_MAX_BYTES 34u

static inline uint32_t take_u32(const uint8_t **pp, int *pbBad)
{
    const uint8_t *p = *pp;
    uint32_t c = *p++, n = c & 0x7Fu;
    if (c & 0x80u) {
        unsigned nShift = 7;
        do {
            if (nShift > 28) {
                *pbBad = 1;
                break;
            }
            c = *p++;
            n |= (c & 0x7Fu) << nShift;
            nShift += 7;
        } while (c & 0x80u);
    }
    *pp = p;
    return n;
}

static int read_ins(JSCodeReader *r, JSCode *pCode, uint32_t nAt)
{
    JSIns *p = &pCode->pIns[nAt];
    uint8_t tail[INS_MAX_BYTES];
    const uint8_t *q = r->p, *pStart;
    uint32_t nOp, nFields, nModes = 0, x = 0, a = 0, b = 0, c = 0, n = 0, d = 0, nDepth = nAt ? p[-1].depth : 0;
    int bBad = 0;
    size_t nUsed;
    /* One check of the size covers the instruction; near the end of the input
     * it is read from a copy that is long enough. */
    if (r->nLeft < sizeof(tail)) {
        xx_rt_memset(tail, 0, sizeof(tail));
        if (r->nLeft) xx_rt_memcpy(tail, q, r->nLeft);
        q = tail;
    }
    pStart = q;
    nOp = *q++;
    nFields = *q++;
    if (nOp >= JC_COUNT || (nFields & ~ins_fields((uint8_t)nOp))) return 0;
    if (nFields & INS_X) x = *q++;
    if (nFields & INS_MODES) nModes = *q++;
    if (nFields & INS_D) d = take_u32(&q, &bBad);
    if (nFields & INS_DEPTH) nDepth += js_code_unzigzag(take_u32(&q, &bBad));
    if (nFields & INS_B) b = take_u32(&q, &bBad);
    if (nFields & INS_A) a = take_u32(&q, &bBad);
    if (nFields & INS_C) c = js_code_unzigzag(take_u32(&q, &bBad));
    if (nFields & INS_N) n = take_u32(&q, &bBad);
    if (jumps((uint8_t)nOp)) c += nAt;
    p->op = (uint8_t)nOp;
    p->x = (uint8_t)x;
    p->ma = nModes & 15;
    p->mb = (uint8_t)(nModes >> 4);
    p->d = (uint16_t)d;
    p->depth = (uint16_t)nDepth;
    p->a = a;
    p->b = b;
    p->c = (int32_t)c;
    p->n = n;
    nUsed = (size_t)(q - pStart);
    if (bBad || nUsed > r->nLeft || d > 0xFFFFu || nDepth > 0xFFFFu) return 0;
    r->p += nUsed;
    r->nLeft -= nUsed;
    return 1;
}

static int read_code(JSCodeReader *r, JSNode *pProgram, uint32_t nOwner, const JSCodeNodes *pList, Verifier *v)
{
    JSNode *pOwner = js_code_node(pList, nOwner);
    JSCode *pCode;
    uint32_t i, nLast = nOwner, nIns = js_code_get_u32(r), nConst = js_code_get_u32(r), nNodes = js_code_get_u32(r);
    uint32_t nTemps = js_code_get_u32(r), nMaxDepth = js_code_get_u32(r), nLocals = js_code_get_u32(r);
    /* Bound the counts by the input before allocating for them. */
    if (r->bBad || pOwner->u2.pCode || nIns > r->nLeft / JS_CODE_MIN_INS || nConst > r->nLeft || nNodes > r->nLeft || nTemps > JS_CODE_MAX_TEMPS ||
        nMaxDepth > 0xFFFFu || (nLocals && (!pOwner->pLayout || pOwner->type != N_FUNCTION || nLocals > pOwner->pLayout->nCount)))
        return 0;
    /* One block, the strictest alignment first. */
    pCode = (JSCode *)xx_js_malloc(sizeof(JSCodeBlock) + nConst * sizeof(JSVal) + nNodes * sizeof(JSNode *) + nIns * sizeof(JSIns));
    xx_rt_memset(pCode, 0, sizeof(*pCode));
    pCode->bBlock = 1;
    pCode->pConst = (JSVal *)(void *)((char *)pCode + sizeof(JSCodeBlock));
    pCode->ppNodes = (JSNode **)(void *)(pCode->pConst + nConst);
    pCode->pIns = (JSIns *)(void *)(pCode->ppNodes + nNodes);
    pCode->nIns = nIns;
    pCode->nConst = nConst;
    pCode->nNodes = nNodes;
    pCode->nTemps = nTemps;
    pCode->nMaxDepth = nMaxDepth;
    pCode->nLocals = nLocals;
    for (i = 0; i < nConst; i++) {
        switch (js_code_get_byte(r)) {
            case JT_UNDEF: pCode->pConst[i] = js_undefined(); break;
            case JT_NULL: pCode->pConst[i] = jsv_null(); break;
            case JT_BOOL: pCode->pConst[i] = jsv_bool(js_code_get_byte(r) != 0); break;
            case JT_NUM: pCode->pConst[i] = jsv_num(js_code_get_num(r, JS_CODE_NUM_DOUBLE)); break;
            case JT_NUM | CONST_INT: pCode->pConst[i] = jsv_num(js_code_get_num(r, JS_CODE_NUM_INT)); break;
            default: goto bad;
        }
    }
    for (i = 0; i < nNodes; i++) {
        nLast += js_code_unzigzag(js_code_get_u32(r));
        if (r->bBad || nLast >= pList->nCount) goto bad;
        pCode->ppNodes[i] = js_code_node(pList, nLast);
    }
    for (i = 0; i < nIns; i++) {
        if (!read_ins(r, pCode, i)) goto bad;
    }
    if (r->bBad || !code_verify(v, pCode)) goto bad;
    code_link(pCode);
    pOwner->u2.pCode = pCode;
    js_code_own(pProgram, pCode);
    return 1;
bad:
    js_code_free(pCode);
    return 0;
}

/* The program is not shared yet. Functions without a record are compiled when
 * they are first called, like those of older files. */
int js_code_read_program(JSNode *pProgram, const JSCodeNodes *pNodes, JSCodeReader *r)
{
    Verifier v = {0};
    uint32_t nOwner;
    int bOk = 1;
    while (bOk && (nOwner = js_code_get_u32(r)) != 0) {
        bOk = nOwner <= pNodes->nCount && (nOwner == 1 || js_code_node(pNodes, nOwner - 1)->type == N_FUNCTION) &&
              read_code(r, pProgram, nOwner - 1, pNodes, &v);
    }
    verifier_free(&v);
    return bOk && !r->bBad;
}
