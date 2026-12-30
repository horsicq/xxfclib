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

/* js_interp.c - tree walking evaluator. */

#include "xx_js_ast.h"
#include "xx_js_code.h"

#include <limits.h>

/* Inline equivalents of the public value helpers (xx_js_internal.h). */
#define js_undefined jsv_undefined
#define js_null jsv_null
#define js_bool jsv_bool
#define js_num jsv_num
#define js_dup jsv_dup
#define js_release jsv_release
#define js_is_callable jsv_is_callable
#define js_to_bool(pCtx, value) jsv_to_bool(value)

typedef enum {
    CT_NORMAL = 0,
    CT_BREAK,
    CT_CONTINUE,
    CT_RETURN
} JSCompletionType;

typedef struct {
    JSCompletionType type;
    JSVal value;
    const char *pLabel;
} JSCompletion;

struct JSDebugFrameState {
    JSDebugFrameState *pPrevious;
    JSScope *pScope;
    JSScope *pBaseScope;
    JSVal thisVal;
    JSObj *pFunction;
    JSNode *pNode;
};
typedef struct {
    JSScope *pScope;
    JSVal thisVal;
    JSObj *pFunction;
    JSDebugFrameState *pDebug;
} JSFrame;

static JSDebugFrameState *debug_frame_at(JSCtx *pCtx, size_t nFrame)
{
    JSDebugFrameState *pFrame;
    if (!pCtx || !pCtx->bDebugInHook) return NULL;
    pFrame = pCtx->pDebugFrame;
    while (pFrame && nFrame--) pFrame = pFrame->pPrevious;
    return pFrame;
}
static const char *debug_source_name(JSDebugFrameState *pFrame)
{
    JSNode *pNode = pFrame ? pFrame->pNode : NULL;
    JSNode *pRoot = pNode ? pNode->pSourceRoot : NULL;
    return pRoot && pRoot->pSourceName ? pRoot->pSourceName : "";
}
static const char *debug_function_name(JSDebugFrameState *pFrame)
{
    if (!pFrame || !pFrame->pFunction) return "<program>";
    return pFrame->pFunction->pFnName && pFrame->pFunction->pFnName[0] ? pFrame->pFunction->pFnName : "<anonymous>";
}
void js_debug_set_hook(JSCtx *pCtx, JSDebugHook pHook, void *pUser)
{
    if (!pCtx || pCtx->pDebugFrame || pCtx->bDebugInHook) return;
    pCtx->pDebugHook = pHook;
    pCtx->pDebugUser = pUser;
    pCtx->bDebugAborted = 0;
}
void js_debug_get_hook(JSCtx *pCtx, JSDebugHook *ppHook, void **ppUser)
{
    if (ppHook) *ppHook = pCtx ? pCtx->pDebugHook : NULL;
    if (ppUser) *ppUser = pCtx ? pCtx->pDebugUser : NULL;
}
size_t js_debug_frame_count(JSCtx *pCtx)
{
    JSDebugFrameState *pFrame = debug_frame_at(pCtx, 0);
    size_t nCount = 0;
    for (; pFrame; pFrame = pFrame->pPrevious) nCount++;
    return nCount;
}
int js_debug_frame(JSCtx *pCtx, size_t nFrame, JSDebugFrameInfo *pInfo)
{
    JSDebugFrameState *pFrame = debug_frame_at(pCtx, nFrame);
    if (!pFrame || !pInfo) return 0;
    pInfo->pSourceName = debug_source_name(pFrame);
    pInfo->pFunctionName = debug_function_name(pFrame);
    pInfo->nLine = pFrame->pNode ? pFrame->pNode->nLine : 0;
    pInfo->nColumn = pFrame->pNode ? pFrame->pNode->nColumn : 0;
    pInfo->bNative = pFrame->pFunction && pFrame->pFunction->cls == JCLASS_NATIVE;
    return 1;
}
static JSProp *debug_local_at(JSCtx *pCtx, JSDebugFrameState *pFrame, size_t nLocal, size_t *pnCount)
{
    JSScope *pScope;
    size_t nCount = 0;
    if (!pFrame || (pFrame->pFunction && pFrame->pFunction->cls == JCLASS_NATIVE)) return NULL;
    for (pScope = pFrame->pScope; pScope; pScope = pScope->pParent) {
        size_t i;
        for (i = 0; i < pScope->pVars->props.nSize; i++) {
            JSProp *pProp = &pScope->pVars->props.pEntries[i];
            if (pProp->bDeleted) continue;
            if (!pnCount && nCount == nLocal) return pProp;
            nCount++;
        }
        if (pScope == pFrame->pBaseScope) break;
    }
    /* Global programs use a NULL scope: their bindings live on pGlobal. */
    if (!pFrame->pBaseScope) {
        size_t i;
        for (i = 0; i < pCtx->pGlobal->props.nSize; i++) {
            JSProp *pProp = &pCtx->pGlobal->props.pEntries[i];
            if (pProp->bDeleted) continue;
            if (!pnCount && nCount == nLocal) return pProp;
            nCount++;
        }
    }
    if (pnCount) *pnCount = nCount;
    return NULL;
}
size_t js_debug_local_count(JSCtx *pCtx, size_t nFrame)
{
    size_t nCount = 0;
    debug_local_at(pCtx, debug_frame_at(pCtx, nFrame), 0, &nCount);
    return nCount;
}
int js_debug_local(JSCtx *pCtx, size_t nFrame, size_t nLocal, const char **ppName, JSVal *pValue)
{
    JSProp *pProp = debug_local_at(pCtx, debug_frame_at(pCtx, nFrame), nLocal, NULL);
    if (ppName) *ppName = NULL;
    if (pValue) *pValue = js_undefined();
    if (!pProp) return 0;
    if (ppName) *ppName = pProp->pKey;
    if (pValue) *pValue = js_dup(pProp->value);
    return 1;
}
int js_debug_lookup(JSCtx *pCtx, size_t nFrame, const char *pIdentifier, JSVal *pValue)
{
    JSDebugFrameState *pFrame = debug_frame_at(pCtx, nFrame);
    JSScope *pScope;
    size_t nSize, i;
    if (pValue) *pValue = js_undefined();
    if (!pFrame || !pIdentifier || !*pIdentifier) return 0;
    if (!xx_rt_strcmp(pIdentifier, "this")) {
        if (pValue) *pValue = js_dup(pFrame->thisVal);
        return 1;
    }
    nSize = xx_rt_strlen(pIdentifier);
    for (i = 0; i < nSize; i++) {
        unsigned char c = (unsigned char)pIdentifier[i];
        if (!(c == '_' || c == '$' || c >= 128 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (i && c >= '0' && c <= '9'))) return 0;
    }
    if (pFrame->pFunction && pFrame->pFunction->cls == JCLASS_NATIVE) return 0;
    for (pScope = pFrame->pScope; pScope; pScope = pScope->pParent) {
        JSProp *pProp = jsprops_find(&pScope->pVars->props, pIdentifier, nSize);
        if (pProp) {
            if (pValue) *pValue = js_dup(pProp->value);
            return 1;
        }
    }
    {
        JSProp *pProp = jsprops_find(&pCtx->pGlobal->props, pIdentifier, nSize);
        if (pProp) {
            if (pValue) *pValue = js_dup(pProp->value);
            return 1;
        }
    }
    return 0;
}
static void abort_execution(JSCtx *pCtx, const char *reason)
{
    pCtx->bDebugAborted = 1;
    js_clear_error(pCtx);
    pCtx->bException = 1;
    pCtx->exception = js_str(pCtx, reason);
    pCtx->pErrorText = xx_js_strdup(reason);
}
/* Poll the host only periodically: a scan observer can take a lock and
 * publish a progress snapshot. Use the same non-catchable unwind as Stop
 * in the debugger, without putting ordinary executions into debug mode. */
static int poll_stop(JSCtx *pCtx)
{
    if (!pCtx->pStopRequested || (++pCtx->nStopTicks & 255U) || !pCtx->pStopRequested(pCtx->pUser)) return 0;
    abort_execution(pCtx, "Execution cancelled");
    return 1;
}
static int debug_emit(JSCtx *pCtx, JSDebugEventType type)
{
    JSDebugEvent event;
    JSDebugFrameState *pFrame = pCtx->pDebugFrame, *pCurrent;
    int bContinue;
    if (pCtx->bDebugAborted) return 0;
    if (!pCtx->pDebugHook || pCtx->bDebugInHook || !pFrame) return 1;
    event.type = type;
    event.pSourceName = debug_source_name(pFrame);
    event.pFunctionName = debug_function_name(pFrame);
    event.nLine = pFrame->pNode ? pFrame->pNode->nLine : 0;
    event.nColumn = pFrame->pNode ? pFrame->pNode->nColumn : 0;
    event.nDepth = 0;
    for (pCurrent = pFrame; pCurrent; pCurrent = pCurrent->pPrevious) event.nDepth++;
    pCtx->bDebugInHook = 1;
    bContinue = pCtx->pDebugHook(pCtx, &event, pCtx->pDebugUser);
    pCtx->bDebugInHook = 0;
    if (!bContinue) abort_execution(pCtx, "Debugger: execution cancelled");
    return bContinue != 0;
}
void js_debug_exception(JSCtx *pCtx)
{
    if (pCtx && pCtx->pDebugHook && !pCtx->bDebugAborted) debug_emit(pCtx, JS_DEBUG_EXCEPTION);
}
static int debug_checkpoint(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    if (pCtx->bDebugAborted || poll_stop(pCtx)) return 0;
    if (pCtx->nDebugBudget && !--pCtx->nDebugBudget) {
        abort_execution(pCtx, "Debugger: execution cancelled");
        return 0;
    }
    if (!pCtx->pDebugHook) return 1;
    pFrame->pDebug->pNode = pNode;
    pFrame->pDebug->pScope = pFrame->pScope;
    return debug_emit(pCtx, pNode && pNode->type == N_DEBUGGER ? JS_DEBUG_DEBUGGER : JS_DEBUG_STATEMENT);
}
static void debug_push(JSCtx *pCtx, JSDebugFrameState *pDebug, JSScope *pScope, JSObj *pFunction, JSVal thisVal, JSNode *pNode)
{
    pDebug->pPrevious = pCtx->pDebugFrame;
    pDebug->pScope = pDebug->pBaseScope = pScope;
    pDebug->pFunction = pFunction;
    pDebug->thisVal = thisVal;
    pDebug->pNode = pNode;
    pCtx->pDebugFrame = pDebug;
}

static JSVal eval_expr_slow(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame);
static JSCompletion exec_stmt(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame);
static JSCompletion exec_body(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame);

/* Only the matching live record can supply an unshadowed slot. Never
 * hold its address across an evaluation that could change the bindings. */
static inline JSVal *local_slot(JSFrame *pFrame, JSNode *pNode)
{
    JSScope *pScope = pFrame->pScope;
    if (pNode && pNode->type == N_IDENT && pNode->nSlot >= 0 && pNode->pLayout && pScope && pScope->pVars->pLayout == pNode->pLayout)
        return &pScope->pVars->props.pEntries[pNode->nSlot].value;
    return NULL;
}

/* Borrow a dense element without taking a temporary reference to its
 * array. Only numeric keys with no conversion or evaluation effects qualify. */
static inline JSVal *array_slot(JSFrame *pFrame, JSVal *pBase, JSNode *pKey)
{
    JSObj *pArray;
    JSVal *pSlot;
    double n;
    if (!pBase || pBase->tag != JT_OBJ || !pKey) return NULL;
    pArray = pBase->u.o;
    if (pArray->cls != JCLASS_ARRAY || pArray->bArraySparse) return NULL;
    if (pKey->type == N_NUM) n = pKey->nNum;
    else {
        JSVal *pIndex = local_slot(pFrame, pKey);
        if (!pIndex || pIndex->tag != JT_NUM) return NULL;
        n = pIndex->u.n;
    }
    if (!(n >= 0 && n < (double)pArray->nArrayUsed && (double)(size_t)n == n)) return NULL;
    pSlot = &pArray->pArrayData[pArray->nArrayStart + (size_t)n];
    return (int)pSlot->tag < 0 ? NULL : pSlot;
}

/* A local or one of its elements can itself be the base of another
 * lookup. Callers check the nesting budget for the entire expression. */
static inline JSVal *local_or_element(JSFrame *pFrame, JSNode *pBase)
{
    if (pBase && pBase->type == N_INDEX) return array_slot(pFrame, local_slot(pFrame, pBase->a), pBase->b);
    return local_slot(pFrame, pBase);
}

static inline int local_length(JSFrame *pFrame, JSNode *pNode, double *pnLength)
{
    JSVal *pBase;
    if (!pNode->bStrKey || pNode->nStrSize != 6 || !jskey_equal(pNode->pStr, "length", 6)) return 0;
    pBase = local_or_element(pFrame, pNode->a);
    if (!pBase) return 0;
    if (pBase->tag == JT_OBJ && (pBase->u.o->cls == JCLASS_ARRAY || pBase->u.o->cls == JCLASS_UINT32_ARRAY))
        *pnLength = (double)pBase->u.o->nArrayLen;
    else if (pBase->tag == JT_STR) *pnLength = (double)pBase->u.s->nSize;
    else return 0;
    return 1;
}

/* Number literals and identifiers are most of what an expression is made of.
 * Under the conditions the evaluator would evaluate them at all - nesting
 * budget left, a node, no pending exception - the common ones are answered at
 * the call site, without a call or the shared type dispatch; the nesting
 * counter would only go up and down. An identifier qualifies while the
 * current record is the untouched layout of its function (see
 * scope_find_node): either the layout binds it, or it does not and the
 * function is not nested, which leaves the global object, read through the
 * per-spelling cache. Everything else, including every miss, is
 * eval_expr_slow. */
JS_FORCEINLINE JSVal eval_expr(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    if (pNode && (pCtx->nEvalDepth < pCtx->nMaxEvalDepth) && !pCtx->bException) {
        if (pNode->type == N_NUM) {
            return js_num(pNode->nNum);
        }

        if (pNode->type == N_BOOL) return js_bool(pNode->nNum != 0);

        if (pNode->type == N_IDENT) {
            JSScope *pScope = pFrame->pScope;

            if (pScope && pNode->pLayout && (pScope->pVars->pLayout == pNode->pLayout)) {
                if (pNode->nSlot >= 0) {
                    return js_dup(pScope->pVars->props.pEntries[pNode->nSlot].value);
                }

                if (!pScope->pParent) {
                    JSGlobalCacheEntry *pCache = &pCtx->globalCache[JS_GLOBAL_CACHE_SLOT(pNode->pStr)];

                    if (pCache->pName == pNode->pStr && pCache->nEpoch == pCtx->nGlobalEpoch) {
                        return js_dup(pCtx->pGlobal->props.pEntries[pCache->nIndex].value);
                    }
                }
            }
        }
    }

    return eval_expr_slow(pCtx, pNode, pFrame);
}
static void hoist_declarations(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, int bTopLevel);
static void hoist_prepared(JSCtx *pCtx, JSHoistPlan *pPlan, JSNode *pBody, JSFrame *pFrame);

static JSCompletion completion_normal(void)
{
    JSCompletion completion;

    completion.type = CT_NORMAL;
    completion.value = js_undefined();
    completion.pLabel = NULL;

    return completion;
}

/* ------------------------------------------------------------ variables  */

/* Fills in a node's cached key length and hash on first use. */
static void node_key(JSNode *pNode, size_t *pnSize, uint32_t *pnHash)
{
    if (!pNode->bStrKey) {
        pNode->nStrSize = xx_rt_strlen(pNode->pStr);
        pNode->nStrHash = xx_js_hash_str(pNode->pStr, pNode->nStrSize);
        pNode->bStrKey = 1;
    }

    *pnSize = pNode->nStrSize;
    *pnHash = pNode->nStrHash;
}

/* The binding an N_IDENT / N_VARDECL node names: the scope chain, then the
 * global object. Variable access is by far the hottest operation in the engine.
 * While the innermost record is still the untouched layout of the function
 * the node belongs to, the layout answers for that record: either the entry
 * at the node's slot or, for a name the function does not bind, nothing, and
 * the walk continues with the parent. A catch scope, a record built by the
 * incremental call sequence or one that was declared into has no layout tag
 * and takes the ordinary hashed walk. */
static JSProp *scope_find_node(JSCtx *pCtx, JSScope *pScope, JSNode *pNode, JSObj **ppHolder)
{
    size_t nNameSize = 0;
    uint32_t nHash = 0;

    if (pScope && pNode->pLayout && (pScope->pVars->pLayout == pNode->pLayout)) {
        if (pNode->nSlot >= 0) {
            *ppHolder = pScope->pVars;

            return &pScope->pVars->props.pEntries[pNode->nSlot];
        }

        pScope = pScope->pParent;
    }

    node_key(pNode, &nNameSize, &nHash);

    /* The global object's entry is remembered per spelling. */
    while (pScope) {
        JSProp *pProp = jsprops_find_hashed(&pScope->pVars->props, pNode->pStr, nNameSize, nHash);

        if (pProp) {
            *ppHolder = pScope->pVars;

            return pProp;
        }

        pScope = pScope->pParent;
    }

    {
        const char *pName = pNode->pStr;
        JSPropMap *pMap = &pCtx->pGlobal->props;
        JSGlobalCacheEntry *pCache = &pCtx->globalCache[JS_GLOBAL_CACHE_SLOT(pName)];
        JSProp *pProp;

        if (pCache->pName == pName && pCache->nEpoch == pCtx->nGlobalEpoch) {
            *ppHolder = pCtx->pGlobal;

            return &pMap->pEntries[pCache->nIndex];
        }

        pProp = jsprops_find_hashed(pMap, pName, nNameSize, nHash);

        if (pProp) {
            pCache->pName = pName;
            pCache->nEpoch = pCtx->nGlobalEpoch;
            pCache->nIndex = (uint32_t)(pProp - pMap->pEntries);
            *ppHolder = pCtx->pGlobal;

            return pProp;
        }
    }

    *ppHolder = NULL;

    return NULL;
}

static JSVal scope_get_node(JSCtx *pCtx, JSScope *pScope, JSNode *pNode, int *pbFound)
{
    JSObj *pHolder = NULL;
    JSProp *pProp = scope_find_node(pCtx, pScope, pNode, &pHolder);

    if (pProp == NULL) {
        *pbFound = 0;

        return js_undefined();
    }

    *pbFound = 1;

    /* jsobj_get_own only deviates from the stored value for arrays and for
     * string wrappers, which a scope record and the global object are not. */
    if ((pHolder->cls == JCLASS_ARRAY) || (pHolder->cls == JCLASS_STRING)) {
        return jsobj_get_own(pCtx, pHolder, pNode->pStr, pNode->nStrSize, NULL);
    }

    return js_dup(pProp->value);
}

static void scope_set_node(JSCtx *pCtx, JSScope *pScope, JSNode *pNode, JSVal value)
{
    JSObj *pHolder = NULL;
    JSProp *pProp = scope_find_node(pCtx, pScope, pNode, &pHolder);

    if (pHolder == NULL) {
        /* Implicit global, as in sloppy-mode ECMAScript. */
        pHolder = pCtx->pGlobal;
    } else if (pProp->bSelf) {
        JSObj *pFn = pCtx->pDebugFrame->pFunction;
        js_release(pCtx, value);
        if (pFn && pFn->bStrict) js_throw(pCtx, "TypeError: assignment to function name");
        return;
    } else if (pHolder->cls != JCLASS_ARRAY) {
        /* Overwriting an existing entry of a plain object is all jsobj_put
         * would do here, and the entry is already in hand.                */
        jsprop_store(pCtx, pProp, value);

        return;
    }

    jsobj_put(pCtx, pHolder, pNode->pStr, pNode->nStrSize, value);
}

static void scope_declare(JSCtx *pCtx, JSScope *pScope, const char *pName, JSVal value)
{
    JSObj *pVars = pScope ? pScope->pVars : pCtx->pGlobal;

    /* A record that is declared into is no longer known to be its layout. */
    pVars->pLayout = NULL;
    jsobj_put(pCtx, pVars, pName, xx_rt_strlen(pName), value);
}

/* scope_declare for a name spelled by an AST node (N_IDENT parameter,
 * N_VARDECL, N_FUNCTION). A scope record is a plain property map, so the
 * binding is the map entry itself; it borrows the node's spelling and hash
 * instead of copying and rehashing them on every call. Programs are pinned
 * for the lifetime of the context, so the spelling outlives the record. */
static void scope_declare_key(JSCtx *pCtx, JSScope *pScope, const char *pName, size_t nNameSize, uint32_t nHash, JSVal value)
{
    if (pScope && pScope->pVars->cls == JCLASS_SCOPE) {
        pScope->pVars->pLayout = NULL;
        jsprop_store(pCtx, jsprops_put_borrowed_hashed(pCtx, &pScope->pVars->props, pName, nNameSize, nHash), value);
    } else {
        jsobj_put_hashed(pCtx, pScope ? pScope->pVars : pCtx->pGlobal, pName, nNameSize, nHash, value);
    }
}

static void scope_declare_node(JSCtx *pCtx, JSScope *pScope, JSNode *pNode, JSVal value)
{
    size_t nNameSize = 0;
    uint32_t nHash = 0;

    node_key(pNode, &nNameSize, &nHash);
    scope_declare_key(pCtx, pScope, pNode->pStr, nNameSize, nHash, value);
}

/* ----------------------------------------------------- property helpers  */

static JSObj *proto_for_primitive(JSCtx *pCtx, JSVal value)
{
    switch (value.tag) {
        case JT_STR: return pCtx->pStringProto;
        case JT_NUM: return pCtx->pNumberProto;
        case JT_BOOL: return pCtx->pBooleanProto;
        default: return NULL;
    }
}

static JSVal get_property_slow(JSCtx *pCtx, JSVal base, const char *pKey, size_t nKeySize, const uint32_t *pnHash);

static JSVal get_property(JSCtx *pCtx, JSVal base, const char *pKey, size_t nKeySize)
{
    return get_property_slow(pCtx, base, pKey, nKeySize, NULL);
}

/* obj.name with the name's size and hash cached on the N_MEMBER node. */
static JSVal get_member(JSCtx *pCtx, JSVal base, JSNode *pNode)
{
    size_t nKeySize = 0;
    uint32_t nHash = 0;

    node_key(pNode, &nKeySize, &nHash);

    if (base.tag == JT_OBJ) {
        return jsobj_get_hashed(pCtx, base.u.o, pNode->pStr, nKeySize, nHash);
    }

    return get_property_slow(pCtx, base, pNode->pStr, nKeySize, &nHash);
}

static JSVal get_property_slow(JSCtx *pCtx, JSVal base, const char *pKey, size_t nKeySize, const uint32_t *pnHash)
{
    if ((base.tag == JT_UNDEF) || (base.tag == JT_NULL)) {
        char sKey[128];

        xx_rt_snprintf(sKey, sizeof(sKey), "%.*s", (int)nKeySize, pKey);
        js_throw(pCtx, "TypeError: cannot read property '%s' of %s", sKey, (base.tag == JT_NULL) ? "null" : "undefined");

        return js_undefined();
    }

    if (base.tag == JT_STR) {
        if ((nKeySize == 6) && jskey_equal(pKey, "length", 6)) {
            return js_num((double)base.u.s->nSize);
        }

        {
            int64_t nIndex = 0;

            if (js_is_array_index(pKey, nKeySize, &nIndex)) {
                if ((nIndex >= 0) && ((size_t)nIndex < base.u.s->nSize)) {
                    return js_strn(pCtx, base.u.s->pData + nIndex, 1);
                }

                return js_undefined();
            }
        }
    }

    if (pnHash) {
        return jsobj_get_hashed(pCtx, (base.tag == JT_OBJ) ? base.u.o : proto_for_primitive(pCtx, base), pKey, nKeySize, *pnHash);
    }

    if (base.tag == JT_OBJ) {
        return jsobj_get(pCtx, base.u.o, pKey, nKeySize);
    }

    return jsobj_get(pCtx, proto_for_primitive(pCtx, base), pKey, nKeySize);
}

static void set_property(JSCtx *pCtx, JSVal base, const char *pKey, size_t nKeySize, JSVal value)
{
    if (base.tag != JT_OBJ) {
        js_release(pCtx, value);
        return;
    }

    jsobj_put(pCtx, base.u.o, pKey, nKeySize, value);
}

static void set_member(JSCtx *pCtx, JSVal base, JSNode *pNode, JSVal value)
{
    size_t nKeySize = 0;
    uint32_t nHash = 0;

    if (base.tag != JT_OBJ) {
        js_release(pCtx, value);
        return;
    }

    node_key(pNode, &nKeySize, &nHash);
    jsobj_put_borrowed_hashed(pCtx, base.u.o, pNode->pStr, nKeySize, nHash, value);
}

/* Converts an arbitrary value into a property key string. Numeric keys -
 * array indices, overwhelmingly - are rendered straight into the caller's
 * scratch buffer, so the common case allocates nothing at all. String keys
 * borrow their bytes while the caller keeps value alive. Release the result
 * with key_release() before releasing value.                               */
#define KEY_SCRATCH_SIZE 32

static char *key_from_value(JSCtx *pCtx, JSVal value, size_t *pnSize, char *pScratch)
{
    JSVal str;
    char *pResult = NULL;

    if (value.tag == JT_STR) {
        if (pnSize) *pnSize = value.u.s->nSize;
        return value.u.s->pData;
    }

    if (value.tag == JT_NUM) {
        int nSize = js_int_to_buf(pScratch, value.u.n);

        if (nSize > 0) {
            if (pnSize) {
                *pnSize = (size_t)nSize;
            }

            return pScratch;
        }
    }

    str = js_to_string(pCtx, value);
    pResult = xx_js_strndup(js_str_data(str), js_str_len(str));

    if (pnSize) {
        *pnSize = js_str_len(str);
    }

    js_release(pCtx, str);

    return pResult;
}

static void key_release(char *pKey, const char *pScratch, JSVal value)
{
    if (pKey != pScratch && (value.tag != JT_STR || pKey != value.u.s->pData)) {
        xx_js_free(pKey);
    }
}

/* js_get_index includes prototype fallback and ordinary object properties.
 * Stay inside the exact-integer decimal range, where ToString(number) and
 * the integer-key spelling are identical (including negative zero). */
static JS_NOINLINE JSVal get_indexed_property(JSCtx *pCtx, JSVal base, JSVal key)
{
    char sScratch[KEY_SCRATCH_SIZE];
    size_t nKeySize = 0;
    char *pKey;
    JSVal result;
    if (base.tag == JT_OBJ && key.tag == JT_NUM && key.u.n >= 0 && key.u.n <= 9007199254740991.0 && (double)(int64_t)key.u.n == key.u.n)
        return js_get_index(pCtx, base, (int64_t)key.u.n);
    pKey = key_from_value(pCtx, key, &nKeySize, sScratch);
    result = get_property(pCtx, base, pKey, nKeySize);
    key_release(pKey, sScratch, key);
    return result;
}

/* base[key] = value. An integer key in the array-index range spells the same
 * decimal key either way, and js_set_index stores under that key exactly as
 * jsobj_put does (dense slot, uint32 element or named entry); it only skips
 * rendering the key when a dense slot or an element takes the value. */
static JS_NOINLINE void set_indexed_property(JSCtx *pCtx, JSVal base, JSVal key, JSVal value)
{
    char sScratch[KEY_SCRATCH_SIZE];
    size_t nKeySize = 0;
    char *pKey;

    if (base.tag == JT_OBJ && key.tag == JT_NUM && key.u.n >= 0 && key.u.n <= 2147483647.0 && (double)(int64_t)key.u.n == key.u.n) {
        js_set_index(pCtx, base, (int64_t)key.u.n, value);

        return;
    }

    pKey = key_from_value(pCtx, key, &nKeySize, sScratch);
    set_property(pCtx, base, pKey, nKeySize, value);
    key_release(pKey, sScratch, key);
}

/* Most calls in signature scripts have only a few arguments. Keep their
 * temporary argument vectors on the stack; values still have their usual
 * references and the heap path remains available for larger calls. */
#define JS_LOCAL_ARGS 8

/* --------------------------------------------------------------- calling  */

static int has_strict_directive(const JSNode *pBody)
{
    size_t i;
    for (i = 0; pBody && i < pBody->nList; i++) {
        JSNode *pStmt = pBody->ppList[i];
        if (!pStmt || pStmt->type != N_EXPRSTMT || !pStmt->a || pStmt->a->type != N_STR) break;
        if (pStmt->a->nNum == 10 && !xx_rt_memcmp(pStmt->a->pStr, "use strict", 10)) return 1;
    }
    return 0;
}

static JS_NOINLINE JSVal make_function(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    JSObj *pFn = jsobj_new(pCtx, JCLASS_FUNCTION, pCtx->pFunctionProto);
    JSVal prototype = js_new_object(pCtx);
    JSVal values[3];

    pFn->pFnNode = pNode;
    pFn->bStrict = has_strict_directive(pNode->b) ||
                   (pFrame->pFunction ? pFrame->pFunction->bStrict : has_strict_directive(pNode->pSourceRoot));
    pFn->pScope = pFrame->pScope ? jsscope_ref(pFrame->pScope) : NULL;
    /* Programs stay retained while their runtime objects can execute. Keep
     * the immutable AST spelling instead of duplicating it for every closure. */
    pFn->pFnName = pNode->pStr ? pNode->pStr : "";
    pFn->bBorrowedFnName = 1;

    values[0] = jsval_obj(jsobj_ref(pFn));
    jsobj_put_shape(pCtx, prototype.u.o, JS_SHAPE_PROTOTYPE, values);
    values[0] = prototype;
    values[1] = js_num((double)(pNode->a ? pNode->a->nList : 0));
    values[2] = js_str_literal(pCtx, pFn->pFnName, pNode->pStr ? pNode->nStrSize : 0);
    jsobj_put_shape(pCtx, pFn, JS_SHAPE_FUNCTION, values);

    return jsval_obj(pFn);
}

static JSVal make_arguments(JSCtx *pCtx, JSObj *pFn, JSScope *pScope, int nArgc, JSVal *pArgv)
{
    JSObj *pArgs = jsobj_new(pCtx, JCLASS_ARGUMENTS, pCtx->pObjectProto);
    JSNode *pParams = pFn->pFnNode->a;
    JSVal arguments = jsval_obj(pArgs);
    size_t i;

    for (i = 0; i < (size_t)nArgc; i++) js_set_index(pCtx, arguments, (int64_t)i, js_dup(pArgv[i]));
    jsobj_put_hidden_static(pCtx, pArgs, "length", js_num(nArgc));
    if (pFn->bStrict) {
        pArgs->bStrict = 1;
        jsobj_put_hidden_static(pCtx, pArgs, "callee", js_undefined());
        return arguments;
    }
    jsobj_put_hidden_static(pCtx, pArgs, "callee", jsval_obj(jsobj_ref(pFn)));

    /* Only the last declaration of a name aliases its argument. Attach
     * the mapping to the original property so deletion breaks the link. */
    if (nArgc && pParams->nList) {
        JSPropMap names;
        jsprops_init(&names);
        pArgs->pScope = jsscope_ref(pScope);
        pArgs->pFnNode = pFn->pFnNode;
        for (i = pParams->nList; i > 0; i--) {
            JSNode *pParam = pParams->ppList[i - 1];
            size_t nBefore = names.nLive;
            jsprops_put_borrowed_hashed(pCtx, &names, pParam->pStr, pParam->nStrSize, pParam->nStrHash);
            if (i <= (size_t)nArgc && names.nLive != nBefore) {
                JSProp *pProp = &pArgs->props.pEntries[i - 1];
                jsprop_store(pCtx, pProp, js_undefined());
                pProp->nArgument = (uint32_t)i;
            }
        }
        jsprops_free(pCtx, &names);
    }
    return arguments;
}

JSVal js_call_function(JSCtx *pCtx, JSObj *pFn, JSVal thisVal, int nArgc, JSVal *pArgv, int bConstruct)
{
    JSVal result = js_undefined();

    if (pCtx->bDebugAborted) return result;

    if (pFn == NULL) {
        return js_throw(pCtx, "TypeError: value is not a function");
    }

    /* Public callers supply an int argument count. Validate it before any
     * unsigned loop bound or bound-function addition can use it. */
    if (nArgc < 0) {
        return js_throw(pCtx, "RangeError: invalid argument count");
    }
    if ((pFn->cls == JCLASS_NATIVE) && pFn->pBoundTarget && (pFn->nBoundArgs > 0)) {
        if ((pFn->nBoundArgs > INT_MAX - nArgc) || ((size_t)(pFn->nBoundArgs + nArgc) > SIZE_MAX / sizeof(JSVal))) {
            return js_throw(pCtx, "RangeError: too many arguments");
        }
    }

    if (pCtx->nCallDepth >= pCtx->nMaxCallDepth) {
        return js_throw(pCtx, "RangeError: maximum call stack size exceeded");
    }

    pCtx->nCallDepth++;

    if (pFn->cls == JCLASS_NATIVE) {
        JSDebugFrameState debug;
        debug_push(pCtx, &debug, NULL, pFn, thisVal, pCtx->pDebugFrame ? pCtx->pDebugFrame->pNode : NULL);
        if (pFn->pBoundTarget) {
            /* bound function: the arguments captured by bind come first */
            JSVal target = jsval_obj(jsobj_ref(pFn->pBoundTarget));

            if (pFn->nBoundArgs > 0) {
                int nTotal = pFn->nBoundArgs + nArgc;
                JSVal localArgs[JS_LOCAL_ARGS];
                JSVal *pCallArgs = (nTotal <= JS_LOCAL_ARGS) ? localArgs : (JSVal *)xx_js_malloc((size_t)nTotal * sizeof(JSVal));
                int i = 0;

                for (i = 0; i < pFn->nBoundArgs; i++) {
                    pCallArgs[i] = pFn->pBoundArgs[i];
                }

                for (i = 0; i < nArgc; i++) {
                    pCallArgs[pFn->nBoundArgs + i] = pArgv[i];
                }

                result = js_call_function(pCtx, pFn->pBoundTarget, pFn->boundThis, nTotal, pCallArgs, bConstruct);
                if (pCallArgs != localArgs) {
                    xx_js_free(pCallArgs);
                }
            } else {
                result = js_call_function(pCtx, pFn->pBoundTarget, pFn->boundThis, nArgc, pArgv, bConstruct);
            }

            js_release(pCtx, target);
        } else if (pFn->nativeFn) {
            int bPreviousConstruct = pCtx->bNativeConstruct;
            pCtx->bNativeConstruct = bConstruct;
            result = pFn->nativeFn(pCtx, thisVal, nArgc, pArgv, pFn->pUser);
            pCtx->bNativeConstruct = bPreviousConstruct;
        }

        pCtx->pDebugFrame = debug.pPrevious;
        pCtx->nCallDepth--;

        return result;
    }

    if (pFn->cls != JCLASS_FUNCTION) {
        pCtx->nCallDepth--;

        return js_throw(pCtx, "TypeError: value is not a function");
    }

    {
        JSNode *pFnNode = pFn->pFnNode;
        const JSScopeLayout *pLayout = pFnNode->pLayout;
        int bSelfName = pFn->pFnName && pFn->pFnName[0] && (pFnNode->nNum != 0);
        JSScope *pScope;
        JSFrame frame;
        JSDebugFrameState debug;
        JSNode *pParams = pFn->pFnNode->a;
        size_t i = 0;
        JSVal globalThis = js_undefined();
        JSCompletion completion;

        /* The layout stands for the whole sequence below only when that
         * sequence would bind exactly its names: the function object still
         * carries the node's own name, and the nesting budget accepts every
         * hoist step (hoist_prepared skips or rejects steps otherwise). */
        if (pLayout) {
            if (bSelfName != (pLayout->nSelfSlot >= 0) || (bSelfName && pFn->pFnName != pFnNode->pStr)) {
                pLayout = NULL;
            } else if (pFnNode->bNeedsHoist) {
                unsigned nBudget = pCtx->nEvalDepth < pCtx->nMaxEvalDepth ? (unsigned)(pCtx->nMaxEvalDepth - pCtx->nEvalDepth) : 0;

                if (pLayout->nMaxDepth >= nBudget) pLayout = NULL;
            }
        }

        pScope = pLayout ? jsscope_new_layout(pCtx, pFn->pScope, pLayout) : jsscope_new(pCtx, pFn->pScope);

        frame.pScope = pScope;
        frame.thisVal = thisVal;
        frame.pFunction = pFn;

        /* Sloppy-mode ECMAScript: an undefined or null `this` becomes the
           global object. */
        if ((thisVal.tag == JT_UNDEF) || (thisVal.tag == JT_NULL)) {
            globalThis = jsval_obj(jsobj_ref(pCtx->pGlobal));
            frame.thisVal = globalThis;
        }

        frame.pDebug = &debug;
        debug_push(pCtx, &debug, pScope, pFn, frame.thisVal, pFn->pFnNode);

        if (pLayout) {
            /* Same values in the same order as the sequence below; every
             * binding already has its entry. */
            JSProp *pEntries = pScope->pVars->props.pEntries;

            if (pLayout->nArgumentsSlot >= 0) {
                jsprop_store(pCtx, &pEntries[pLayout->nArgumentsSlot], make_arguments(pCtx, pFn, pScope, nArgc, pArgv));
            }

            if (pLayout->nSelfSlot >= 0 && pEntries[pLayout->nSelfSlot].bSelf) {
                jsprop_store(pCtx, &pEntries[pLayout->nSelfSlot], jsval_obj(jsobj_ref(pFn)));
            }

            for (i = 0; i < pParams->nList; i++) {
                jsprop_store(pCtx, &pEntries[pLayout->pParamSlots[i]], ((int)i < nArgc) ? js_dup(pArgv[i]) : js_undefined());
            }

            if (pFnNode->bNeedsHoist) {
                JSHoistPlan *pPlan = pFnNode->u1.pHoistPlan;

                for (i = 0; i < pPlan->nSteps; i++) {
                    if (pLayout->pStepSlots[i] >= 0) {
                        jsprop_store(pCtx, &pEntries[pLayout->pStepSlots[i]], make_function(pCtx, pPlan->steps[i].pNode, &frame));
                    }
                }
            }
        } else {
            /* Identifier references to arguments/eval, including nested
             * closures, conservatively keep this activation's arguments. */
            if (pFn->pFnNode->bNeedsArguments) {
                scope_declare(pCtx, pScope, "arguments", make_arguments(pCtx, pFn, pScope, nArgc, pArgv));
            }

            for (i = 0; i < pParams->nList; i++) {
                JSVal value = ((int)i < nArgc) ? js_dup(pArgv[i]) : js_undefined();

                scope_declare_node(pCtx, pScope, pParams->ppList[i], value);
            }

            if (pFn->pFnNode->bNeedsHoist) {
                hoist_prepared(pCtx, pFn->pFnNode->u1.pHoistPlan, pFn->pFnNode->b, &frame);
            }
            if (bSelfName) {
                JSPropMap *pVars = &pScope->pVars->props;
                size_t nSize = xx_rt_strlen(pFn->pFnName);
                if (!jsprops_find(pVars, pFn->pFnName, nSize)) {
                    JSProp *pSelf = jsprops_put(pCtx, pVars, pFn->pFnName, nSize);
                    jsprop_store(pCtx, pSelf, jsval_obj(jsobj_ref(pFn)));
                    pSelf->bSelf = 1;
                }
            }
        }

        completion = exec_body(pCtx, pFnNode, &frame);

        if (completion.type == CT_RETURN) {
            result = completion.value;
        } else {
            if (completion.type != CT_NORMAL && !pCtx->bException) {
                js_throw(pCtx, "SyntaxError: illegal %s statement", (completion.type == CT_BREAK) ? "break" : "continue");
            }
            js_release(pCtx, completion.value);
            result = js_undefined();
        }

        pCtx->pDebugFrame = debug.pPrevious;
        js_release(pCtx, globalThis);
        jsscope_close(pCtx, pScope);
    }

    pCtx->nCallDepth--;

    return result;
}

JSVal js_call(JSCtx *pCtx, JSVal fn, JSVal thisVal, int nArgc, JSVal *pArgv)
{
    if (!js_is_callable(fn)) {
        return js_throw(pCtx, "TypeError: value is not a function");
    }

    return js_call_function(pCtx, fn.u.o, thisVal, nArgc, pArgv, 0);
}

JSVal js_construct(JSCtx *pCtx, JSVal fn, int nArgc, JSVal *pArgv)
{
    JSObj *pObj = NULL;
    JSVal prototype;
    JSVal thisVal;
    JSVal result;

    if (!js_is_callable(fn)) {
        return js_throw(pCtx, "TypeError: value is not a constructor");
    }

    prototype = js_get(pCtx, fn, "prototype");
    pObj = jsobj_new(pCtx, JCLASS_OBJECT, (prototype.tag == JT_OBJ) ? prototype.u.o : pCtx->pObjectProto);
    js_release(pCtx, prototype);

    thisVal = jsval_obj(pObj);
    result = js_call_function(pCtx, fn.u.o, thisVal, nArgc, pArgv, 1);

    if (pCtx->bException) {
        js_release(pCtx, result);
        js_release(pCtx, thisVal);

        return js_undefined();
    }

    if (result.tag == JT_OBJ) {
        js_release(pCtx, thisVal);

        return result;
    }

    js_release(pCtx, result);

    return thisVal;
}

/* --------------------------------------------------------------- hoisting */

/* hoist_declarations, eval_expr and exec_stmt_labeled walk the AST
 * recursively, so like js_call_function they need a ceiling: a deep but
 * perfectly valid tree would otherwise run the native stack out. They share
 * one budget, which bounds mixed statement and expression nesting too. The
 * test is written out at each entry point rather than factored into a helper
 * because these are the hottest functions in the engine.                   */
static void hoist_declarations_node(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, int bTopLevel);

static void hoist_prepared(JSCtx *pCtx, JSHoistPlan *pPlan, JSNode *pBody, JSFrame *pFrame)
{
    size_t i;
    unsigned nBudget = pCtx->nEvalDepth < pCtx->nMaxEvalDepth ? (unsigned)(pCtx->nMaxEvalDepth - pCtx->nEvalDepth) : 0;
    if (!pPlan) {
        hoist_declarations(pCtx, pBody, pFrame, 1);
        return;
    }
    for (i = 0; i < pPlan->nSteps; i++) {
        JSHoistStep *pStep = &pPlan->steps[i];
        JSNode *pNode = pStep->pNode;
        if (pStep->nCheckDepth >= nBudget) js_throw(pCtx, "RangeError: maximum expression nesting exceeded");
        /* The original walker continues with sibling branches after a
         * depth error, but omits bindings inside the rejected subtree. */
        if (!pNode || pStep->nDepth >= nBudget) continue;
        if (pNode->type == N_FUNCTION) {
            scope_declare_node(pCtx, pFrame->pScope, pNode, make_function(pCtx, pNode, pFrame));
        } else {
            JSObj *pVars = pFrame->pScope ? pFrame->pScope->pVars : pCtx->pGlobal;
            if (!jsprops_find_hashed(&pVars->props, pNode->pStr, pNode->nStrSize, pNode->nStrHash)) {
                scope_declare_node(pCtx, pFrame->pScope, pNode, js_undefined());
            }
        }
    }
}

static void hoist_declarations(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, int bTopLevel)
{
    if (pCtx->nEvalDepth >= pCtx->nMaxEvalDepth) {
        js_throw(pCtx, "RangeError: maximum expression nesting exceeded");

        return;
    }

    pCtx->nEvalDepth++;
    hoist_declarations_node(pCtx, pNode, pFrame, bTopLevel);
    pCtx->nEvalDepth--;
}

static void hoist_declarations_node(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, int bTopLevel)
{
    size_t i = 0;

    if (pNode == NULL) {
        return;
    }

    switch (pNode->type) {
        case N_FUNCTION:
            if ((pNode->nNum == 0) && pNode->pStr) {
                scope_declare(pCtx, pFrame->pScope, pNode->pStr, make_function(pCtx, pNode, pFrame));
            }

            return; /* never descend into a nested function body */

        case N_VAR:
            for (i = 0; i < pNode->nList; i++) {
                JSNode *pDecl = pNode->ppList[i];
                JSObj *pVars = pFrame->pScope ? pFrame->pScope->pVars : pCtx->pGlobal;

                if (jsprops_find(&pVars->props, pDecl->pStr, xx_rt_strlen(pDecl->pStr)) == NULL) {
                    scope_declare(pCtx, pFrame->pScope, pDecl->pStr, js_undefined());
                }
            }

            return;

        case N_PROGRAM:
        case N_BLOCK:
        case N_CASE:
            for (i = 0; i < pNode->nList; i++) {
                hoist_declarations(pCtx, pNode->ppList[i], pFrame, 0);
            }

            return;

        case N_SWITCH:
            for (i = 0; i < pNode->nList; i++) {
                hoist_declarations(pCtx, pNode->ppList[i], pFrame, 0);
            }

            return;

        case N_IF:
            hoist_declarations(pCtx, pNode->b, pFrame, 0);
            hoist_declarations(pCtx, pNode->c, pFrame, 0);
            return;

        case N_FOR:
            hoist_declarations(pCtx, pNode->a, pFrame, 0);
            hoist_declarations(pCtx, pNode->d, pFrame, 0);
            return;

        case N_FORIN:
            hoist_declarations(pCtx, pNode->a, pFrame, 0);
            hoist_declarations(pCtx, pNode->d, pFrame, 0);
            return;

        case N_WHILE:
        case N_DOWHILE: hoist_declarations(pCtx, pNode->d, pFrame, 0); return;

        case N_TRY:
            hoist_declarations(pCtx, pNode->a, pFrame, 0);
            hoist_declarations(pCtx, pNode->b, pFrame, 0);
            hoist_declarations(pCtx, pNode->c, pFrame, 0);
            return;

        case N_LABELED: hoist_declarations(pCtx, pNode->a, pFrame, 0); return;

        case N_EXPRSTMT: (void)bTopLevel; return;

        default: return;
    }
}

/* ------------------------------------------------------------- operators  */

static double js_mod(double a, double b)
{
    if ((b == 0) || (a != a) || (b != b)) {
        return xx_rt_nan();
    }

    /* Two positive exact integers: the integer remainder is the (exact)
     * value xx_rt_fmod subtracts its way down to. */
    if ((a > 0) && (b > 0) && (a <= 9007199254740992.0) && (b <= 9007199254740992.0)) {
        int64_t ia = (int64_t)a;
        int64_t ib = (int64_t)b;

        if (((double)ia == a) && ((double)ib == b)) {
            return (double)(ia % ib);
        }
    }

    return xx_rt_fmod(a, b);
}

static int compare_values(JSCtx *pCtx, JSVal left, JSVal right, JSOp op, int *pbUndefined)
{
    JSVal primLeft = js_to_primitive(pCtx, left, 0);
    JSVal primRight;
    int bResult = 0;

    *pbUndefined = 0;
    if (pCtx->bException) {
        /* The right operand's valueOf must not run once the left one threw. */
        js_release(pCtx, primLeft);
        *pbUndefined = 1;
        return 0;
    }
    primRight = js_to_primitive(pCtx, right, 0);

    if ((primLeft.tag == JT_STR) && (primRight.tag == JT_STR)) {
        int nCmp = js_string_compare(primLeft, primRight);

        switch (op) {
            case OP_LT: bResult = (nCmp < 0); break;
            case OP_GT: bResult = (nCmp > 0); break;
            case OP_LE: bResult = (nCmp <= 0); break;
            case OP_GE: bResult = (nCmp >= 0); break;
            default: break;
        }
    } else {
        double a = js_to_number(pCtx, primLeft);
        double b = js_to_number(pCtx, primRight);

        if ((a != a) || (b != b)) {
            *pbUndefined = 1;
        } else {
            switch (op) {
                case OP_LT: bResult = (a < b); break;
                case OP_GT: bResult = (a > b); break;
                case OP_LE: bResult = (a <= b); break;
                case OP_GE: bResult = (a >= b); break;
                default: break;
            }
        }
    }

    js_release(pCtx, primLeft);
    js_release(pCtx, primRight);

    return bResult;
}

static JS_NOINLINE JSVal apply_binary(JSCtx *pCtx, JSOp op, JSVal left, JSVal right)
{
    switch (op) {
        case OP_ADD: {
            JSVal primLeft = js_to_primitive(pCtx, left, 0);
            JSVal primRight;
            JSVal result;

            /* The right operand's valueOf must not run once the left one threw. */
            if (pCtx->bException) {
                js_release(pCtx, primLeft);
                return js_undefined();
            }
            primRight = js_to_primitive(pCtx, right, 0);

            if ((primLeft.tag == JT_STR) || (primRight.tag == JT_STR)) {
                result = js_concat_str(pCtx, primLeft, primRight);
            } else {
                result = js_num(js_to_number(pCtx, primLeft) + js_to_number(pCtx, primRight));
            }

            js_release(pCtx, primLeft);
            js_release(pCtx, primRight);

            return result;
        }

        case OP_SUB: return js_num(js_to_number(pCtx, left) - js_to_number(pCtx, right));
        case OP_MUL: return js_num(js_to_number(pCtx, left) * js_to_number(pCtx, right));
        case OP_DIV: return js_num(js_to_number(pCtx, left) / js_to_number(pCtx, right));
        case OP_MOD: return js_num(js_mod(js_to_number(pCtx, left), js_to_number(pCtx, right)));

        case OP_AND: return js_num((double)(js_to_int32(pCtx, left) & js_to_int32(pCtx, right)));
        case OP_OR: return js_num((double)(js_to_int32(pCtx, left) | js_to_int32(pCtx, right)));
        case OP_XOR: return js_num((double)(js_to_int32(pCtx, left) ^ js_to_int32(pCtx, right)));
        /* Shifted as unsigned: a signed left shift of a negative value, or one
           that overflows, is undefined behaviour in C99. */
        case OP_SHL: return js_num((double)(int32_t)(((uint32_t)js_to_int32(pCtx, left)) << (js_to_int32(pCtx, right) & 31)));
        case OP_SHR: return js_num((double)(js_to_int32(pCtx, left) >> (js_to_int32(pCtx, right) & 31)));
        case OP_USHR: return js_num((double)(((uint32_t)js_to_int32(pCtx, left)) >> (js_to_int32(pCtx, right) & 31)));

        case OP_EQ: return js_bool(js_loose_equals(pCtx, left, right));
        case OP_NE: return js_bool(!js_loose_equals(pCtx, left, right));
        case OP_SEQ: return js_bool(js_strict_equals(pCtx, left, right));
        case OP_SNE: return js_bool(!js_strict_equals(pCtx, left, right));

        case OP_LT:
        case OP_GT:
        case OP_LE:
        case OP_GE: {
            int bUndefined = 0;
            int bResult = compare_values(pCtx, left, right, op, &bUndefined);

            return js_bool(bUndefined ? 0 : bResult);
        }

        case OP_IN: {
            char sScratch[KEY_SCRATCH_SIZE];
            char *pKey = NULL;
            size_t nKeySize = 0;
            int bResult = 0;

            if (right.tag != JT_OBJ) {
                return js_throw(pCtx, "TypeError: 'in' requires an object");
            }

            pKey = key_from_value(pCtx, left, &nKeySize, sScratch);
            bResult = jsobj_has(pCtx, right.u.o, pKey, nKeySize);
            key_release(pKey, sScratch, left);

            return js_bool(bResult);
        }

        case OP_INSTANCEOF: {
            JSVal prototype;
            JSObj *pCurrent = NULL;

            if (!js_is_callable(right)) {
                return js_throw(pCtx, "TypeError: 'instanceof' requires a function");
            }

            if (left.tag != JT_OBJ) {
                return js_bool(0);
            }

            prototype = js_get(pCtx, right, "prototype");
            pCurrent = left.u.o->pProto;

            while (pCurrent) {
                if ((prototype.tag == JT_OBJ) && (pCurrent == prototype.u.o)) {
                    js_release(pCtx, prototype);

                    return js_bool(1);
                }

                pCurrent = pCurrent->pProto;
            }

            js_release(pCtx, prototype);

            return js_bool(0);
        }

        default: break;
    }

    return js_undefined();
}

/* The results apply_binary computes for operand pairs that need no
 * conversion call: two numbers, strict (in)equality of any pair, loose
 * (in)equality of same-typed operands, and + on strings / exact integers.
 * Returns 0 when apply_binary has to do it. Never throws. */
JS_FORCEINLINE int binary_fast(JSCtx *pCtx, JSOp op, JSVal left, JSVal right, JSVal *pResult)
{
    if ((left.tag == JT_NUM) && (right.tag == JT_NUM)) {
        double a = left.u.n;
        double b = right.u.n;
        int32_t ia = 0;
        int32_t ib = 0;

        switch (op) {
            case OP_ADD: *pResult = js_num(a + b); return 1;
            case OP_SUB: *pResult = js_num(a - b); return 1;
            case OP_MUL: *pResult = js_num(a * b); return 1;
            case OP_DIV: *pResult = js_num(a / b); return 1;
            case OP_LT: *pResult = js_bool(a < b); return 1;
            case OP_GT: *pResult = js_bool(a > b); return 1;
            case OP_LE: *pResult = js_bool(a <= b); return 1;
            case OP_GE: *pResult = js_bool(a >= b); return 1;
            case OP_EQ:
            case OP_SEQ: *pResult = js_bool(a == b); return 1;
            case OP_NE:
            case OP_SNE: *pResult = js_bool(!(a == b)); return 1;
            case OP_AND:
            case OP_OR:
            case OP_XOR:
            case OP_SHL:
            case OP_SHR:
            case OP_USHR:
                if (!jsv_int32_fast(a, &ia) || !jsv_int32_fast(b, &ib)) return 0;

                switch (op) {
                    case OP_AND: *pResult = js_num((double)(ia & ib)); break;
                    case OP_OR: *pResult = js_num((double)(ia | ib)); break;
                    case OP_XOR: *pResult = js_num((double)(ia ^ ib)); break;
                    case OP_SHL: *pResult = js_num((double)(int32_t)(((uint32_t)ia) << (ib & 31))); break;
                    case OP_SHR: *pResult = js_num((double)(ia >> (ib & 31))); break;
                    default: *pResult = js_num((double)(((uint32_t)ia) >> (ib & 31))); break;
                }

                return 1;
            default: return 0;
        }
    }

    switch (op) {
        case OP_SEQ: *pResult = js_bool(jsv_strict_equals(left, right)); return 1;
        case OP_SNE: *pResult = js_bool(!jsv_strict_equals(left, right)); return 1;
        case OP_EQ:
            if (left.tag != right.tag) return 0;
            *pResult = js_bool(jsv_strict_equals(left, right));
            return 1;
        case OP_NE:
            if (left.tag != right.tag) return 0;
            *pResult = js_bool(!jsv_strict_equals(left, right));
            return 1;
        case OP_ADD:
            if ((left.tag == JT_STR) || (right.tag == JT_STR)) return js_concat_primitive(pCtx, left, right, pResult);
            return 0;
        default: return 0;
    }
}

static const char *typeof_string(JSVal value)
{
    switch (value.tag) {
        case JT_UNDEF: return "undefined";
        case JT_NULL: return "object";
        case JT_BOOL: return "boolean";
        case JT_NUM: return "number";
        case JT_STR: return "string";
        case JT_OBJ: return js_is_callable(value) ? "function" : "object";
        default: break;
    }

    return "undefined";
}

/* ------------------------------------------------------------ expression  */

/* A resolved assignment target. See ref_resolve below. The optional call
 * hint lets a native concat retain the ordinary method/argument evaluation
 * order while proving that an assignment still owns its string receiver. */
typedef struct {
    JSNode *pTarget;
    JSVal base;
    JSVal key;
} JSRef;

static int ref_owns_string(JSCtx *pCtx, JSRef *pRef, JSFrame *pFrame, JSVal current);

static inline JSVal update_number(JSNode *pNode, JSVal *pSlot)
{
    double nOld = pSlot->u.n;
    double nNew = (pNode->op == OP_INC) ? (nOld + 1) : (nOld - 1);
    pSlot->u.n = nNew;
    return js_num((pNode->nNum != 0) ? nNew : nOld);
}

/* Resolve an identifier or its own, ordinary method without running
 * user code. The returned values are borrowed until argument evaluation. */
static JSVal borrow_callee(JSCtx *pCtx, JSFrame *pFrame, JSNode *pCallee, JSVal *pThis)
{
    JSNode *pName;
    JSProp *pProp;
    JSObj *pHolder;
    *pThis = js_undefined();
    if (!pCallee) return js_undefined();
    pName = pCallee->type == N_MEMBER ? pCallee->a : pCallee;
    if (!pName || pName->type != N_IDENT || !pName->bStrKey) return js_undefined();
    pProp = scope_find_node(pCtx, pFrame->pScope, pName, &pHolder);
    if (!pProp || pHolder->cls == JCLASS_ARRAY || pHolder->cls == JCLASS_STRING) return js_undefined();
    if (pCallee->type == N_MEMBER) {
        JSVal base = pProp->value;
        if (!pCallee->bStrKey || base.tag != JT_OBJ || (base.u.o->cls != JCLASS_OBJECT && base.u.o->cls != JCLASS_NATIVE)) return js_undefined();
        pProp = jsprops_find_hashed(&base.u.o->props, pCallee->pStr, pCallee->nStrSize, pCallee->nStrHash);
        if (!pProp) return js_undefined();
        *pThis = base;
    }
    return pProp->value;
}

/* A resolved non-function still evaluates its arguments, in order.
 * An exception in an argument takes precedence over the call error. */
static JS_NOINLINE JSVal call_non_function(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    JSNode *pCallee = pNode->a;
    size_t i;
    for (i = 0; i < pNode->nList; i++) {
        JSVal value = eval_expr(pCtx, pNode->ppList[i], pFrame);
        js_release(pCtx, value);
        if (pCtx->bException || pCtx->bDebugAborted) return js_undefined();
    }
    return js_throw(pCtx, "TypeError: %s is not a function (line %d)", (pCallee->type == N_MEMBER || pCallee->type == N_IDENT) ? pCallee->pStr : "expression", pNode->nLine);
}

static JS_NOINLINE JSVal eval_call(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, JSRef *pAppendRef)
{
    JSVal thisVal = js_undefined();
    JSVal fn = js_undefined();
    JSVal localArgs[JS_LOCAL_ARGS];
    JSVal *pArgv = pNode->nList ? localArgs : NULL;
    JSVal result = js_undefined();
    size_t i = 0;
    JSNode *pCallee = pNode->a;

    /* With a numeric slot argument we can capture the method and apply a
     * prefix/postfix update without a second trip through the evaluator. */
    if (pNode->nList == 1 && !pAppendRef && pCtx->nEvalDepth < pCtx->nMaxEvalDepth) {
        JSNode *pArg = pNode->ppList[0];
        int bUpdate = pArg && pArg->type == N_UPDATE;
        JSVal *pSlot = local_slot(pFrame, bUpdate ? pArg->a : pArg);
        if (pSlot && pSlot->tag == JT_NUM) {
            JSVal receiver;
            JSVal callee = borrow_callee(pCtx, pFrame, pCallee, &receiver);
            if (js_is_callable(callee)) {
                JSVal arg;
                receiver = js_dup(receiver);
                callee = js_dup(callee);
                arg = bUpdate ? update_number(pArg, pSlot) : *pSlot;
                result = js_call_function(pCtx, callee.u.o, receiver, 1, &arg, 0);
                js_release(pCtx, arg);
                js_release(pCtx, receiver);
                js_release(pCtx, callee);
                return result;
            }
        }
    }

    if (pCallee->type == N_MEMBER) {
        thisVal = eval_expr(pCtx, pCallee->a, pFrame);

        if (pCtx->bException) {
            return js_undefined();
        }

        fn = get_member(pCtx, thisVal, pCallee);
    } else if (pCallee->type == N_INDEX) {
        JSVal key;

        thisVal = eval_expr(pCtx, pCallee->a, pFrame);

        if (pCtx->bException) {
            return js_undefined();
        }

        key = eval_expr(pCtx, pCallee->b, pFrame);

        if (pCtx->bException) {
            js_release(pCtx, thisVal);
            js_release(pCtx, key);

            return js_undefined();
        }

        fn = get_indexed_property(pCtx, thisVal, key);
        js_release(pCtx, key);
    } else {
        fn = eval_expr(pCtx, pCallee, pFrame);
    }

    if (pCtx->bException) {
        js_release(pCtx, thisVal);
        js_release(pCtx, fn);

        return js_undefined();
    }

    if (!js_is_callable(fn)) {
        result = call_non_function(pCtx, pNode, pFrame);
        js_release(pCtx, thisVal);
        js_release(pCtx, fn);
        return result;
    }

    if (pNode->nList > JS_LOCAL_ARGS) {
        pArgv = (JSVal *)xx_js_malloc(pNode->nList * sizeof(JSVal));
    }

    for (i = 0; i < pNode->nList; i++) {
        pArgv[i] = eval_expr(pCtx, pNode->ppList[i], pFrame);

        if (pCtx->bException) {
            size_t j = 0;

            for (j = 0; j <= i; j++) {
                js_release(pCtx, pArgv[j]);
            }

            if (pArgv != localArgs) {
                xx_js_free(pArgv);
            }
            js_release(pCtx, thisVal);
            js_release(pCtx, fn);

            return js_undefined();
        }
    }

    if (pAppendRef && pNode->nList == 1 && thisVal.tag == JT_STR && pArgv[0].tag == JT_STR && js_is_string_concat(fn.u.o) && pCtx->nCallDepth < pCtx->nMaxCallDepth &&
        ref_owns_string(pCtx, pAppendRef, pFrame, thisVal)) {
        result = js_concat_str_assign(pCtx, thisVal, pArgv[0]);
    }
    if (result.tag == JT_UNDEF) result = js_call_function(pCtx, fn.u.o, thisVal, (int)pNode->nList, pArgv, 0);

    for (i = 0; i < pNode->nList; i++) {
        js_release(pCtx, pArgv[i]);
    }

    if (pArgv != localArgs) {
        xx_js_free(pArgv);
    }
    js_release(pCtx, thisVal);
    js_release(pCtx, fn);

    return result;
}

static JS_NOINLINE JSVal eval_new(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    JSVal fn = eval_expr(pCtx, pNode->a, pFrame);
    JSVal localArgs[JS_LOCAL_ARGS];
    JSVal *pArgv = pNode->nList ? localArgs : NULL;
    JSVal result = js_undefined();
    size_t i = 0;

    if (pCtx->bException) {
        js_release(pCtx, fn);

        return js_undefined();
    }

    if (pNode->nList > JS_LOCAL_ARGS) {
        pArgv = (JSVal *)xx_js_malloc(pNode->nList * sizeof(JSVal));
    }

    for (i = 0; i < pNode->nList; i++) {
        pArgv[i] = eval_expr(pCtx, pNode->ppList[i], pFrame);
    }

    if (!pCtx->bException) {
        result = js_construct(pCtx, fn, (int)pNode->nList, pArgv);
    }

    for (i = 0; i < pNode->nList; i++) {
        js_release(pCtx, pArgv[i]);
    }

    if (pArgv != localArgs) {
        xx_js_free(pArgv);
    }
    js_release(pCtx, fn);

    return result;
}

/* A resolved assignment target. ECMAScript evaluates the left hand side to a
   reference once, before the right hand side runs, and reuses that reference
   for both the read and the store.

   For an indexed target the reference keeps the key *value*, not the converted
   key string: ToPropertyKey is applied again by every read and every store, so
   `o[k] += 1` calls a side effecting k.toString() twice, as the reference
   engine does. Only the key expression itself is evaluated once. */
static int ref_resolve(JSCtx *pCtx, JSNode *pTarget, JSFrame *pFrame, JSRef *pRef)
{
    pRef->pTarget = pTarget;
    pRef->base = js_undefined();
    pRef->key = js_undefined();

    if ((pTarget->type == N_MEMBER) || (pTarget->type == N_INDEX)) {
        pRef->base = eval_expr(pCtx, pTarget->a, pFrame);

        if (pCtx->bException) {
            return 0;
        }
    }

    if (pTarget->type == N_INDEX) {
        pRef->key = eval_expr(pCtx, pTarget->b, pFrame);

        if (pCtx->bException) {
            return 0;
        }
    }

    return 1;
}

static void ref_free(JSCtx *pCtx, JSRef *pRef)
{
    js_release(pCtx, pRef->key);
    js_release(pCtx, pRef->base);
}

static JSVal ref_get(JSCtx *pCtx, JSRef *pRef, JSFrame *pFrame)
{
    JSNode *pTarget = pRef->pTarget;

    if (pTarget->type == N_IDENT) {
        int bFound = 0;
        JSVal value = scope_get_node(pCtx, pFrame->pScope, pTarget, &bFound);

        if (!bFound) {
            js_release(pCtx, value);

            return js_throw(pCtx, "ReferenceError: %s is not defined (line %d)", pTarget->pStr, pTarget->nLine);
        }

        return value;
    }

    if (pTarget->type == N_MEMBER) {
        return get_member(pCtx, pRef->base, pTarget);
    }

    if (pTarget->type == N_INDEX) {
        return get_indexed_property(pCtx, pRef->base, pRef->key);
    }

    return eval_expr(pCtx, pTarget, pFrame);
}

static void ref_put(JSCtx *pCtx, JSRef *pRef, JSFrame *pFrame, JSVal value)
{
    JSNode *pTarget = pRef->pTarget;

    if (pTarget->type == N_IDENT) {
        scope_set_node(pCtx, pFrame->pScope, pTarget, value);
    } else if (pTarget->type == N_MEMBER) {
        set_member(pCtx, pRef->base, pTarget, value);
    } else if (pTarget->type == N_INDEX) {
        set_indexed_property(pCtx, pRef->base, pRef->key, value);
    } else {
        js_release(pCtx, value);
    }
}

/* A primitive string can be extended only while its original assignment
 * slot still owns it. Never convert an object key here: conversion belongs
 * to ref_get/ref_put and can execute arbitrary JavaScript. */
static int ref_owns_string(JSCtx *pCtx, JSRef *pRef, JSFrame *pFrame, JSVal current)
{
    JSNode *pTarget = pRef->pTarget;
    JSProp *pProp = NULL;
    if (current.tag != JT_STR || current.u.s->nRef != 2) return 0;
    if (pTarget->type == N_IDENT) {
        JSObj *pHolder = NULL;
        pProp = scope_find_node(pCtx, pFrame->pScope, pTarget, &pHolder);
    } else if (pRef->base.tag == JT_OBJ && pTarget->type == N_MEMBER) {
        pProp = jsprops_find(&pRef->base.u.o->props, pTarget->pStr, xx_rt_strlen(pTarget->pStr));
    } else if (pRef->base.tag == JT_OBJ && pTarget->type == N_INDEX && (pRef->key.tag == JT_STR || pRef->key.tag == JT_NUM)) {
        char sScratch[KEY_SCRATCH_SIZE];
        size_t nKeySize;
        char *pKey = key_from_value(pCtx, pRef->key, &nKeySize, sScratch);
        pProp = jsprops_find(&pRef->base.u.o->props, pKey, nKeySize);
        key_release(pKey, sScratch, pRef->key);
    }
    return pProp && pProp->value.tag == JT_STR && pProp->value.u.s == current.u.s;
}

static JSVal eval_add_assignment(JSCtx *pCtx, JSNode *pBinary, JSFrame *pFrame, JSRef *pRef)
{
    JSVal left, right = js_undefined(), result = js_undefined();
    /* This replaces eval_expr(binary), so retain its nesting budget exactly. */
    if (pCtx->nEvalDepth >= pCtx->nMaxEvalDepth) return js_throw(pCtx, "RangeError: maximum expression nesting exceeded");
    pCtx->nEvalDepth++;
    left = eval_expr(pCtx, pBinary->a, pFrame);
    if (!pCtx->bException) right = eval_expr(pCtx, pBinary->b, pFrame);
    if (!pCtx->bException) {
        if (right.tag == JT_STR && ref_owns_string(pCtx, pRef, pFrame, left)) result = js_concat_str_assign(pCtx, left, right);
        if (result.tag == JT_UNDEF && !binary_fast(pCtx, OP_ADD, left, right, &result)) result = apply_binary(pCtx, OP_ADD, left, right);
    }
    js_release(pCtx, left);
    js_release(pCtx, right);
    pCtx->nEvalDepth--;
    return result;
}

static JSVal eval_concat_assignment(JSCtx *pCtx, JSNode *pCall, JSFrame *pFrame, JSRef *pRef)
{
    JSVal result;
    if (pCtx->nEvalDepth >= pCtx->nMaxEvalDepth) return js_throw(pCtx, "RangeError: maximum expression nesting exceeded");
    pCtx->nEvalDepth++;
    result = eval_call(pCtx, pCall, pFrame, pRef);
    pCtx->nEvalDepth--;
    return result;
}

/* Resolve the target after any calls or conversions in the RHS. Only
 * writes between non-reference values can skip jsprop_store. */
static inline JSVal assign_identifier(JSCtx *pCtx, JSFrame *pFrame, JSNode *pTarget, JSVal value)
{
    JSVal *pSlot;
    if (pCtx->bException) {
        js_release(pCtx, value);
        return js_undefined();
    }
    pSlot = local_slot(pFrame, pTarget);
    if (pSlot && pSlot->tag < JT_STR && value.tag < JT_STR) *pSlot = value;
    else scope_set_node(pCtx, pFrame->pScope, pTarget, js_dup(value));
    return value;
}

static JSVal eval_assign(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    JSVal value = js_undefined();
    JSRef ref;

    if (pNode->op != OP_ASSIGN) {
        JSVal *pSlot = local_slot(pFrame, pNode->a);
        if (pSlot && pSlot->tag == JT_NUM) {
            /* A number can be saved across operand evaluation by value. */
            JSVal current = *pSlot;
            JSVal operand = eval_expr(pCtx, pNode->b, pFrame);
            if (!pCtx->bException && !binary_fast(pCtx, pNode->op, current, operand, &value))
                value = apply_binary(pCtx, pNode->op, current, operand);
            js_release(pCtx, operand);
            return assign_identifier(pCtx, pFrame, pNode->a, value);
        }
    }

    if (!ref_resolve(pCtx, pNode->a, pFrame, &ref)) {
        ref_free(pCtx, &ref);

        return js_undefined();
    }

    if (pNode->op == OP_ASSIGN) {
        JSNode *pBinary = pNode->b;
        /* The prepared AST already knows which of the three forms this is. */
        if (pNode->nAssignKind == JS_ASSIGN_PLAIN) {
            value = eval_expr(pCtx, pBinary, pFrame);
        } else if (pNode->nAssignKind == JS_ASSIGN_ADD) {
            value = eval_add_assignment(pCtx, pBinary, pFrame, &ref);
        } else if (pNode->nAssignKind == JS_ASSIGN_CONCAT) {
            value = eval_concat_assignment(pCtx, pBinary, pFrame, &ref);
        } else if (pNode->a->type == N_IDENT && pBinary->type == N_BINARY && pBinary->op == OP_ADD && pBinary->a->type == N_IDENT &&
            !xx_rt_strcmp(pNode->a->pStr, pBinary->a->pStr)) {
            value = eval_add_assignment(pCtx, pBinary, pFrame, &ref);
        } else if (pNode->a->type == N_IDENT && pBinary->type == N_CALL && pBinary->nList == 1 && pBinary->a->type == N_MEMBER &&
                   !xx_rt_strcmp(pBinary->a->pStr, "concat") && pBinary->a->a->type == N_IDENT && !xx_rt_strcmp(pNode->a->pStr, pBinary->a->a->pStr)) {
            value = eval_concat_assignment(pCtx, pBinary, pFrame, &ref);
        } else {
            value = eval_expr(pCtx, pBinary, pFrame);
        }
    } else {
        JSVal current = ref_get(pCtx, &ref, pFrame);
        JSVal operand;

        if (pCtx->bException) {
            js_release(pCtx, current);
            ref_free(pCtx, &ref);

            return js_undefined();
        }

        operand = eval_expr(pCtx, pNode->b, pFrame);

        if (pCtx->bException) {
            js_release(pCtx, current);
            js_release(pCtx, operand);
            ref_free(pCtx, &ref);

            return js_undefined();
        }

        /* A callback may reassign the slot or retain the old string. Own
         * property checks also exclude strings inherited from prototypes. */
        if (pNode->op == OP_ADD && operand.tag == JT_STR && ref_owns_string(pCtx, &ref, pFrame, current)) {
            value = js_concat_str_assign(pCtx, current, operand);
        }

        if (value.tag == JT_UNDEF && !binary_fast(pCtx, pNode->op, current, operand, &value)) {
            value = apply_binary(pCtx, pNode->op, current, operand);
        }
        js_release(pCtx, current);
        js_release(pCtx, operand);
    }

    if (pCtx->bException) {
        js_release(pCtx, value);
        ref_free(pCtx, &ref);

        return js_undefined();
    }

    ref_put(pCtx, &ref, pFrame, js_dup(value));
    ref_free(pCtx, &ref);

    return value;
}

static JSVal eval_update(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    JSRef ref;
    JSVal current;
    double nOld = 0;
    double nNew = 0;
    JSVal newValue;

    /* A binding that holds a number: reading it converts nothing and owns
     * nothing, and the store below would find this same entry again. */
    if (pNode->a->type == N_IDENT) {
        JSObj *pHolder = NULL;
        JSProp *pProp = scope_find_node(pCtx, pFrame->pScope, pNode->a, &pHolder);

        if (pProp && (pProp->value.tag == JT_NUM) && (pHolder->cls != JCLASS_ARRAY) && (pHolder->cls != JCLASS_STRING)) {
            return update_number(pNode, &pProp->value);
        }
    }

    if (!ref_resolve(pCtx, pNode->a, pFrame, &ref)) {
        ref_free(pCtx, &ref);

        return js_undefined();
    }

    current = ref_get(pCtx, &ref, pFrame);

    if (pCtx->bException) {
        js_release(pCtx, current);
        ref_free(pCtx, &ref);

        return js_undefined();
    }

    nOld = (current.tag == JT_NUM) ? current.u.n : js_to_number(pCtx, current);
    js_release(pCtx, current);
    nNew = (pNode->op == OP_INC) ? (nOld + 1) : (nOld - 1);
    newValue = js_num(nNew);

    ref_put(pCtx, &ref, pFrame, js_dup(newValue));
    ref_free(pCtx, &ref);

    if (pNode->nNum != 0) {
        return newValue;
    }

    js_release(pCtx, newValue);

    return js_num(nOld);
}

static int delete_member(JSCtx *pCtx, JSFrame *pFrame, JSObj *pObj, const char *pKey)
{
    if (pObj->cls == JCLASS_ARGUMENTS && pObj->bStrict && !xx_rt_strcmp(pKey, "callee")) {
        if (pFrame->pFunction && pFrame->pFunction->bStrict) js_throw(pCtx, "TypeError: strict arguments.callee");
        return 0;
    }
    jsobj_del(pCtx, pObj, pKey);
    return 1;
}

static JS_NOINLINE JSVal eval_unary(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    if (pNode->op == OP_TYPEOF) {
        JSVal value;

        if (pNode->a->type == N_IDENT) {
            int bFound = 0;

            value = scope_get_node(pCtx, pFrame->pScope, pNode->a, &bFound);

            if (!bFound) {
                return js_str(pCtx, "undefined");
            }
        } else {
            value = eval_expr(pCtx, pNode->a, pFrame);

            if (pCtx->bException) {
                js_release(pCtx, value);

                return js_undefined();
            }
        }

        {
            JSVal result = js_str(pCtx, typeof_string(value));

            js_release(pCtx, value);

            return result;
        }
    }

    if (pNode->op == OP_DELETE) {
        JSNode *pTarget = pNode->a;
        int bDeleted = 1;

        if (pTarget->type == N_MEMBER) {
            JSVal base = eval_expr(pCtx, pTarget->a, pFrame);

            if ((!pCtx->bException) && (base.tag == JT_OBJ)) {
                bDeleted = delete_member(pCtx, pFrame, base.u.o, pTarget->pStr);
            }

            js_release(pCtx, base);

            /* Sloppy-mode delete reports success even for a property that was
               not there, which is what the index form below does as well. */
            return js_bool(bDeleted);
        }

        if (pTarget->type == N_INDEX) {
            JSVal base = eval_expr(pCtx, pTarget->a, pFrame);
            JSVal key = js_undefined();

            if (!pCtx->bException) {
                key = eval_expr(pCtx, pTarget->b, pFrame);
            }

            if ((!pCtx->bException) && (base.tag == JT_OBJ)) {
                char sScratch[KEY_SCRATCH_SIZE];
                char *pKey = key_from_value(pCtx, key, NULL, sScratch);

                bDeleted = delete_member(pCtx, pFrame, base.u.o, pKey);
                key_release(pKey, sScratch, key);
            }

            js_release(pCtx, key);
            js_release(pCtx, base);

            return js_bool(bDeleted);
        }

        return js_bool(1);
    }

    {
        JSVal value = eval_expr(pCtx, pNode->a, pFrame);
        JSVal result = js_undefined();

        if (pCtx->bException) {
            js_release(pCtx, value);

            return js_undefined();
        }

        switch (pNode->op) {
            case OP_NOT: result = js_bool(!js_to_bool(pCtx, value)); break;
            case OP_BNOT: result = js_num((double)(~js_to_int32(pCtx, value))); break;
            case OP_NEG: result = js_num(-js_to_number(pCtx, value)); break;
            case OP_POS: result = js_num(js_to_number(pCtx, value)); break;
            case OP_VOID: result = js_undefined(); break;
            default: break;
        }

        js_release(pCtx, value);

        return result;
    }
}

JS_FORCEINLINE JSVal eval_expr_node(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame);

static JSVal eval_expr_slow(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    JSVal result;

    if (pCtx->nEvalDepth >= pCtx->nMaxEvalDepth) {
        return js_throw(pCtx, "RangeError: maximum expression nesting exceeded");
    }

    pCtx->nEvalDepth++;
    result = eval_expr_node(pCtx, pNode, pFrame);
    pCtx->nEvalDepth--;

    return result;
}

JS_FORCEINLINE JSVal eval_expr_node(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    if ((pNode == NULL) || pCtx->bException) {
        return js_undefined();
    }

    switch (pNode->type) {
        case N_NUM: return js_num(pNode->nNum);
        case N_STR: return js_str_literal(pCtx, pNode->pStr, (size_t)pNode->nNum);
        case N_NULL: return js_null();
        case N_BOOL: return js_bool(pNode->nNum != 0);
        case N_THIS: return js_dup(pFrame->thisVal);
        case N_EMPTY: return js_undefined();

        case N_REGEXP: return pNode->u2.pRegExpLiteral ? js_new_regexp_shared_val(pCtx, pNode->u2.pRegExpLiteral) : js_new_regexp_val(pCtx, pNode->pStr, pNode->u1.pStr2);

        case N_IDENT: {
            int bFound = 0;
            JSVal value = scope_get_node(pCtx, pFrame->pScope, pNode, &bFound);

            if (!bFound) {
                js_release(pCtx, value);

                return js_throw(pCtx, "ReferenceError: %s is not defined (line %d)", pNode->pStr, pNode->nLine);
            }

            return value;
        }

        case N_ARRAY: {
            JSVal array = js_new_array(pCtx);
            size_t i = 0;

            if (pCtx->nEvalDepth < pCtx->nMaxEvalDepth && pNode->nList && pNode->ppList[0] && pNode->ppList[0]->type == N_NUM)
                i = js_array_init_numbers(pCtx, array.u.o, pNode);
            for (; i < pNode->nList; i++) {
                /* An elision is a missing property, not an own undefined
                 * value: prototype lookup and enumeration can observe it. */
                if (!pNode->ppList[i] || pNode->ppList[i]->type == N_EMPTY) continue;
                JSVal item = eval_expr(pCtx, pNode->ppList[i], pFrame);

                if (pCtx->bException) {
                    js_release(pCtx, item);
                    js_release(pCtx, array);

                    return js_undefined();
                }

                if (!jsarray_append_reserved(array.u.o, (int64_t)i, item)) js_set_index(pCtx, array, (int64_t)i, item);
            }

            array.u.o->nArrayLen = (int64_t)pNode->nList;

            return array;
        }

        case N_OBJECT: {
            JSVal object = js_new_object(pCtx);
            size_t i = 0;

            for (i = 0; i < pNode->nList; i++) {
                JSNode *pProp = pNode->ppList[i];
                JSVal value = eval_expr(pCtx, pProp->a, pFrame);

                if (pCtx->bException) {
                    js_release(pCtx, value);
                    js_release(pCtx, object);

                    return js_undefined();
                }

                /* The parser stores the key's byte count in nNum, as N_STR does. */
                if (pProp->bStrKey) {
                    jsobj_put_borrowed_hashed(pCtx, object.u.o, pProp->pStr, pProp->nStrSize, pProp->nStrHash, value);
                } else {
                    jsobj_put(pCtx, object.u.o, pProp->pStr, (size_t)pProp->nNum, value);
                }
            }

            return object;
        }

        case N_FUNCTION: return make_function(pCtx, pNode, pFrame);

        case N_MEMBER: {
            JSVal base, result;
            double nLength;

            if (pCtx->nMaxEvalDepth - pCtx->nEvalDepth >= 2 && local_length(pFrame, pNode, &nLength)) return js_num(nLength);
            base = eval_expr(pCtx, pNode->a, pFrame);

            if (pCtx->bException) {
                js_release(pCtx, base);

                return js_undefined();
            }

            result = get_member(pCtx, base, pNode);
            js_release(pCtx, base);

            return result;
        }

        case N_INDEX: {
            JSVal base, key, result;

            if (pCtx->nMaxEvalDepth - pCtx->nEvalDepth >= 2) {
                JSVal *pSlot = array_slot(pFrame, local_or_element(pFrame, pNode->a), pNode->b);
                if (pSlot) return js_dup(*pSlot);
            }
            base = eval_expr(pCtx, pNode->a, pFrame);

            if (pCtx->bException) {
                js_release(pCtx, base);

                return js_undefined();
            }

            key = eval_expr(pCtx, pNode->b, pFrame);

            if (pCtx->bException) {
                js_release(pCtx, base);
                js_release(pCtx, key);

                return js_undefined();
            }

            result = get_indexed_property(pCtx, base, key);
            js_release(pCtx, key);
            js_release(pCtx, base);

            return result;
        }

        case N_CALL: return eval_call(pCtx, pNode, pFrame, NULL);
        case N_NEW: return eval_new(pCtx, pNode, pFrame);
        case N_ASSIGN: {
            JSNode *pTarget = pNode->a;
            JSVal value;

            if (pNode->nAssignKind != JS_ASSIGN_PLAIN || pNode->op != OP_ASSIGN || pTarget->type != N_IDENT)
                return eval_assign(pCtx, pNode, pFrame);

            /* Skip dispatch for a call on the RHS, retaining its depth. */
            if (pNode->b && pNode->b->type == N_CALL && pCtx->nEvalDepth < pCtx->nMaxEvalDepth) {
                pCtx->nEvalDepth++;
                value = eval_call(pCtx, pNode->b, pFrame, NULL);
                pCtx->nEvalDepth--;
            } else value = eval_expr(pCtx, pNode->b, pFrame);
            return assign_identifier(pCtx, pFrame, pTarget, value);
        }

        case N_UPDATE: {
            JSNode *pTarget = pNode->a;
            JSVal *pSlot = local_slot(pFrame, pTarget);
            if (pTarget->type == N_INDEX && pCtx->nEvalDepth < pCtx->nMaxEvalDepth) {
                JSVal *pBase = local_slot(pFrame, pTarget->a);
                pSlot = array_slot(pFrame, pBase, pTarget->b);
                if (pSlot && (uint64_t)pBase->u.o->nArrayLen < pBase->u.o->nArrayUsed) pSlot = NULL;
            }
            if (pSlot && pSlot->tag == JT_NUM) return update_number(pNode, pSlot);
            return eval_update(pCtx, pNode, pFrame);
        }
        case N_UNARY: return eval_unary(pCtx, pNode, pFrame);

        case N_BINARY: {
            JSVal left = eval_expr(pCtx, pNode->a, pFrame);
            JSVal right;
            JSVal result;

            if (pCtx->bException) {
                js_release(pCtx, left);

                return js_undefined();
            }

            right = eval_expr(pCtx, pNode->b, pFrame);

            if (pCtx->bException) {
                js_release(pCtx, left);
                js_release(pCtx, right);

                return js_undefined();
            }

            if (!binary_fast(pCtx, pNode->op, left, right, &result)) {
                result = apply_binary(pCtx, pNode->op, left, right);
            }
            js_release(pCtx, left);
            js_release(pCtx, right);

            return result;
        }

        case N_LOGICAL: {
            JSVal left = eval_expr(pCtx, pNode->a, pFrame);
            int bLeft = 0;

            if (pCtx->bException) {
                js_release(pCtx, left);

                return js_undefined();
            }

            bLeft = js_to_bool(pCtx, left);

            if (((pNode->op == OP_LAND) && (!bLeft)) || ((pNode->op == OP_LOR) && bLeft)) {
                return left;
            }

            js_release(pCtx, left);

            return eval_expr(pCtx, pNode->b, pFrame);
        }

        case N_COND: {
            JSVal test = eval_expr(pCtx, pNode->a, pFrame);
            int bTest = 0;

            if (pCtx->bException) {
                js_release(pCtx, test);

                return js_undefined();
            }

            bTest = js_to_bool(pCtx, test);
            js_release(pCtx, test);

            return eval_expr(pCtx, bTest ? pNode->b : pNode->c, pFrame);
        }

        case N_SEQ: {
            JSVal left = eval_expr(pCtx, pNode->a, pFrame);

            js_release(pCtx, left);

            return eval_expr(pCtx, pNode->b, pFrame);
        }

        default: break;
    }

    return js_undefined();
}

/* A condition needs only a truth value. Borrow numeric operands as long
 * as the whole comparison is free of conversions and side effects. */
static inline int test_number(JSFrame *pFrame, JSNode *pNode, double *pnValue)
{
    JSVal *pSlot;
    if (!pNode) return 0;
    if (pNode->type == N_NUM) {
        *pnValue = pNode->nNum;
        return 1;
    }
    if (pNode->type == N_MEMBER) return local_length(pFrame, pNode, pnValue);
    if (pNode->type == N_INDEX) pSlot = array_slot(pFrame, local_or_element(pFrame, pNode->a), pNode->b);
    else pSlot = local_slot(pFrame, pNode);
    if (!pSlot || pSlot->tag != JT_NUM) return 0;
    *pnValue = pSlot->u.n;
    return 1;
}

static int test_builtin(JSCtx *pCtx, JSFrame *pFrame, JSNode *pCall)
{
    JSVal *pValue, thisVal, fn;
    if (pCall->nList != 1 || pCtx->pDebugHook || pCtx->bDebugAborted || pCtx->nCallDepth >= pCtx->nMaxCallDepth) return -1;
    pValue = local_or_element(pFrame, pCall->ppList[0]);
    if (!pValue || (pValue->tag == JT_OBJ && pValue->u.o->cls == JCLASS_FUNCTION)) return -1;
    fn = borrow_callee(pCtx, pFrame, pCall->a, &thisVal);
    return js_builtin_predicate(fn, *pValue);
}

static int test_condition_fast(JSCtx *pCtx, JSFrame *pFrame, JSNode *pNode)
{
    double a, b;
    if (!pNode) return -1;
    if (pNode->type == N_CALL) return test_builtin(pCtx, pFrame, pNode);
    if (pNode->type == N_UNARY && pNode->op == OP_NOT && pNode->a) {
        if (pNode->a->type == N_CALL) {
            int bResult = test_builtin(pCtx, pFrame, pNode->a);
            return bResult < 0 ? -1 : !bResult;
        }
        if (test_number(pFrame, pNode->a, &a)) return a == 0 || a != a;
    }
    if (pNode->type != N_BINARY || !test_number(pFrame, pNode->a, &a) || !test_number(pFrame, pNode->b, &b)) return -1;
    switch (pNode->op) {
        case OP_LT: return a < b;
        case OP_GT: return a > b;
        case OP_LE: return a <= b;
        case OP_GE: return a >= b;
        case OP_EQ:
        case OP_SEQ: return a == b;
        case OP_NE:
        case OP_SNE: return a != b;
        default: return -1;
    }
}

static int eval_condition(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    JSVal test;
    int bTest;
    /* At most logical, comparison, member/index, index, leaf. Near the
     * limit the ordinary walk must perform each check at its usual point. */
    if (pNode && !pCtx->bException && pCtx->nMaxEvalDepth - pCtx->nEvalDepth >= 5) {
        if (pNode->type == N_LOGICAL) {
            bTest = test_condition_fast(pCtx, pFrame, pNode->a);
            if (bTest >= 0 && !((pNode->op == OP_LAND && !bTest) || (pNode->op == OP_LOR && bTest)))
                bTest = test_condition_fast(pCtx, pFrame, pNode->b);
        } else bTest = test_condition_fast(pCtx, pFrame, pNode);
        if (bTest >= 0) return bTest;
    }
    test = eval_expr(pCtx, pNode, pFrame);
    bTest = !pCtx->bException && js_to_bool(pCtx, test);
    js_release(pCtx, test);
    return bTest;
}

/* ------------------------------------------------------------ statements  */

JS_FORCEINLINE JSCompletion exec_if(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    JSCompletion completion = completion_normal();
    JSNode *branch = pNode;

    /* An else-if chain is represented as nested N_IF nodes. Walk
     * the false branches without consuming one C stack frame per
     * clause; bundled detection scripts can have hundreds of them. */
    while (branch && branch->type == N_IF) {
        int bTest;
        if (branch != pNode && !debug_checkpoint(pCtx, branch, pFrame)) return completion;
        bTest = eval_condition(pCtx, branch->a, pFrame);
        if (pCtx->bException) return completion;
        if (bTest) return exec_stmt(pCtx, branch->b, pFrame);
        branch = branch->c;
    }
    return branch ? exec_stmt(pCtx, branch, pFrame) : completion;
}

static JSCompletion exec_block_list(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    size_t i;

    for (i = 0; i < pNode->nList; i++) {
        JSNode *pStmt = pNode->ppList[i];
        JSCompletion completion;

        /* Keep common loop statements here. Leave debugger checkpoints
         * and depth failures to the ordinary statement dispatcher. */
        if (pStmt && !pCtx->pDebugHook && !pCtx->bDebugAborted && !pCtx->bException && pCtx->nEvalDepth < pCtx->nMaxEvalDepth) {
            if (pStmt->type == N_EXPRSTMT) {
                JSVal value;
                pCtx->nEvalDepth++;
                value = eval_expr(pCtx, pStmt->a, pFrame);
                js_release(pCtx, value);
                pCtx->nEvalDepth--;
                if (pCtx->bException) break;
                continue;
            }
            if (pStmt->type == N_BREAK || pStmt->type == N_CONTINUE) {
                completion.type = pStmt->type == N_BREAK ? CT_BREAK : CT_CONTINUE;
                completion.pLabel = pStmt->pStr;
                completion.value = js_undefined();
                return completion;
            }
            if (pStmt->type == N_IF) {
                pCtx->nEvalDepth++;
                completion = exec_if(pCtx, pStmt, pFrame);
                pCtx->nEvalDepth--;
            } else completion = exec_stmt(pCtx, pStmt, pFrame);
        } else completion = exec_stmt(pCtx, pStmt, pFrame);

        if (pCtx->bException) {
            js_release(pCtx, completion.value);
            break;
        }
        if (completion.type != CT_NORMAL) return completion;
        /* Only CT_RETURN carries a value. */
    }

    return completion_normal();
}

static int loop_break(JSCompletion *pCompletion, const JSNode *pLabel, JSCompletion *pOut)
{
    if (pCompletion->type == CT_BREAK) {
        if ((pCompletion->pLabel == NULL) || js_label_matches(pLabel, pCompletion->pLabel)) {
            *pOut = completion_normal();

            return 1;
        }

        *pOut = *pCompletion;

        return 1;
    }

    if (pCompletion->type == CT_RETURN) {
        *pOut = *pCompletion;

        return 1;
    }

    if (pCompletion->type == CT_CONTINUE) {
        if ((pCompletion->pLabel != NULL) && !js_label_matches(pLabel, pCompletion->pLabel)) {
            *pOut = *pCompletion;

            return 1;
        }
    }

    return 0;
}

static JSCompletion exec_stmt_labeled(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, const JSNode *pLabel);

static JSCompletion exec_stmt(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    return exec_stmt_labeled(pCtx, pNode, pFrame, NULL);
}

JS_FORCEINLINE JSCompletion exec_stmt_node(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, const JSNode *pLabel);

static JSCompletion exec_stmt_labeled(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, const JSNode *pLabel)
{
    JSCompletion completion;

    if (pCtx->nEvalDepth >= pCtx->nMaxEvalDepth) {
        js_throw(pCtx, "RangeError: maximum expression nesting exceeded");

        return completion_normal();
    }

    if (pCtx->bDebugAborted) return completion_normal();
    if (pNode && pNode->type != N_PROGRAM && pNode->type != N_BLOCK && pNode->type != N_FUNCTION && pNode->type != N_EMPTY && pNode->type != N_CASE &&
        !pCtx->bException && !debug_checkpoint(pCtx, pNode, pFrame))
        return completion_normal();
    pCtx->nEvalDepth++;
    completion = exec_stmt_node(pCtx, pNode, pFrame, pLabel);
    pCtx->nEvalDepth--;

    return completion;
}

static JS_NOINLINE JSCompletion exec_forin(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, const JSNode *pLabel)
{
    JSVal object = eval_expr(pCtx, pNode->b, pFrame);
    JSVal keys;
    JSNode *pVarDecl = NULL;
    JSNode *pTarget = NULL;
    int64_t i, nKeys;

    if (pCtx->bException) {
        js_release(pCtx, object);
        return completion_normal();
    }
    if (pNode->a->type == N_VAR) {
        pVarDecl = pNode->a->ppList[0];
    } else if (pNode->a->type == N_EXPRSTMT) {
        pTarget = pNode->a->a;
    }

    /* An owned snapshot preserves enumeration order while the body
     * inserts/deletes properties or promotes a dense array to a map. */
    keys = object.tag == JT_OBJ ? jsobj_keys(pCtx, object.u.o) : js_new_array(pCtx);
    if (object.tag == JT_STR) {
        size_t j;
        for (j = 0; j < object.u.s->nSize; j++) {
            char sBuf[32];
            xx_rt_snprintf(sBuf, sizeof(sBuf), "%llu", (unsigned long long)j);
            js_set_index(pCtx, keys, (int64_t)j, js_str(pCtx, sBuf));
        }
    }
    nKeys = js_array_length(pCtx, keys);
    for (i = 0; i < nKeys; i++) {
        JSVal key = js_get_index(pCtx, keys, i);
        JSCompletion body;
        JSCompletion out;

        if (i && !debug_checkpoint(pCtx, pNode, pFrame)) {
            js_release(pCtx, key);
            break;
        }
        if (pVarDecl) {
            scope_set_node(pCtx, pFrame->pScope, pVarDecl, js_dup(key));
        } else if (pTarget && pTarget->type == N_IDENT) {
            scope_set_node(pCtx, pFrame->pScope, pTarget, js_dup(key));
        } else if (pTarget && pTarget->type == N_MEMBER) {
            JSVal base = eval_expr(pCtx, pTarget->a, pFrame);
            set_property(pCtx, base, pTarget->pStr, xx_rt_strlen(pTarget->pStr), js_dup(key));
            js_release(pCtx, base);
        } else if (pTarget && pTarget->type == N_INDEX) {
            /* for (a[i] in o): the computed target is re-evaluated per key. */
            JSVal base = eval_expr(pCtx, pTarget->a, pFrame);
            JSVal index = eval_expr(pCtx, pTarget->b, pFrame);
            if (!pCtx->bException) {
                char sScratch[KEY_SCRATCH_SIZE];
                size_t nKeySize = 0;
                char *pKey = key_from_value(pCtx, index, &nKeySize, sScratch);
                set_property(pCtx, base, pKey, nKeySize, js_dup(key));
                key_release(pKey, sScratch, index);
            }
            js_release(pCtx, index);
            js_release(pCtx, base);
        }
        js_release(pCtx, key);
        body = exec_stmt(pCtx, pNode->d, pFrame);
        if (pCtx->bException) {
            js_release(pCtx, body.value);
            break;
        }
        if (loop_break(&body, pLabel, &out)) {
            js_release(pCtx, keys);
            js_release(pCtx, object);
            return out;
        }
        js_release(pCtx, body.value);
    }
    js_release(pCtx, keys);
    js_release(pCtx, object);
    return completion_normal();
}

static JS_NOINLINE JSCompletion exec_try(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, const JSNode *pLabel)
{
    (void)pLabel;
    JSCompletion result = exec_stmt(pCtx, pNode->a, pFrame);

    if (pCtx->bException && !pCtx->bDebugAborted && pNode->b) {
        JSVal exception = pCtx->exception;
        JSScope *pCatchScope = jsscope_new(pCtx, pFrame->pScope);
        JSFrame catchFrame = *pFrame;

        pCtx->bException = 0;
        pCtx->exception = js_undefined();
        xx_js_free(pCtx->pErrorText);
        pCtx->pErrorText = NULL;

        catchFrame.pScope = pCatchScope;

        if (pNode->pStr) {
            scope_declare(pCtx, pCatchScope, pNode->pStr, exception);
        } else {
            js_release(pCtx, exception);
        }

        js_release(pCtx, result.value);
        result = exec_stmt(pCtx, pNode->b, &catchFrame);
        jsscope_unref(pCtx, pCatchScope);
    }

    if (pNode->c && !pCtx->bDebugAborted) {
        int bSavedException = pCtx->bException;
        JSVal savedValue = pCtx->exception;
        char *pSavedText = pCtx->pErrorText;
        JSCompletion finallyResult;

        pCtx->bException = 0;
        pCtx->exception = js_undefined();
        pCtx->pErrorText = NULL;

        finallyResult = exec_stmt(pCtx, pNode->c, pFrame);

        if (pCtx->bException) {
            /* An exception in `finally` replaces the pending one. */
            if (bSavedException) {
                js_release(pCtx, savedValue);
                xx_js_free(pSavedText);
            }

            js_release(pCtx, result.value);
            js_release(pCtx, finallyResult.value);

            return completion_normal();
        }

        if (finallyResult.type != CT_NORMAL) {
            /* An abrupt completion in `finally` replaces the try
               completion, discarding the pending exception. */
            if (bSavedException) {
                js_release(pCtx, savedValue);
                xx_js_free(pSavedText);
            }

            js_release(pCtx, result.value);

            return finallyResult;
        }

        pCtx->bException = bSavedException;
        pCtx->exception = savedValue;
        pCtx->pErrorText = pSavedText;

        js_release(pCtx, finallyResult.value);
    }

    return result;
}

static JS_NOINLINE JSCompletion exec_switch(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, const JSNode *pLabel)
{
    (void)pLabel;
    JSVal discriminant = eval_expr(pCtx, pNode->a, pFrame);
    size_t i = 0;
    size_t nStart = (size_t)-1;
    size_t nDefault = (size_t)-1;

    if (pCtx->bException) {
        js_release(pCtx, discriminant);

        return completion_normal();
    }

    for (i = 0; i < pNode->nList; i++) {
        JSNode *pCase = pNode->ppList[i];

        if (pCase->a == NULL) {
            nDefault = i;
            continue;
        }

        {
            JSVal test = eval_expr(pCtx, pCase->a, pFrame);
            int bMatch = 0;

            if (pCtx->bException) {
                js_release(pCtx, test);
                js_release(pCtx, discriminant);

                return completion_normal();
            }

            bMatch = jsv_strict_equals(discriminant, test);
            js_release(pCtx, test);

            if (bMatch) {
                nStart = i;
                break;
            }
        }
    }

    js_release(pCtx, discriminant);

    if (nStart == (size_t)-1) {
        nStart = nDefault;
    }

    if (nStart == (size_t)-1) {
        return completion_normal();
    }

    for (i = nStart; i < pNode->nList; i++) {
        JSCompletion body = exec_block_list(pCtx, pNode->ppList[i], pFrame);

        if (pCtx->bException) {
            js_release(pCtx, body.value);

            return completion_normal();
        }

        if (body.type == CT_BREAK && body.pLabel == NULL) return completion_normal();
        if (body.type != CT_NORMAL) return body;
    }

    return completion_normal();
}

JS_FORCEINLINE JSCompletion exec_stmt_node(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame, const JSNode *pLabel)
{
    JSCompletion completion = completion_normal();

    if ((pNode == NULL) || pCtx->bException) {
        return completion;
    }

    switch (pNode->type) {
        case N_PROGRAM:
        case N_BLOCK: return exec_block_list(pCtx, pNode, pFrame);

        case N_EMPTY:
        case N_DEBUGGER: return completion;

        case N_FUNCTION:
            /* Handled by hoisting. */
            return completion;

        case N_EXPRSTMT: {
            JSVal value = eval_expr(pCtx, pNode->a, pFrame);

            js_release(pCtx, value);

            return completion;
        }

        case N_VAR: {
            size_t i = 0;

            for (i = 0; i < pNode->nList; i++) {
                JSNode *pDecl = pNode->ppList[i];

                if (pDecl->a) {
                    JSVal value = eval_expr(pCtx, pDecl->a, pFrame);

                    if (pCtx->bException) {
                        js_release(pCtx, value);

                        return completion;
                    }

                    scope_set_node(pCtx, pFrame->pScope, pDecl, value);
                } else {
                    JSObj *pVars = pFrame->pScope ? pFrame->pScope->pVars : pCtx->pGlobal;
                    size_t nNameSize = 0;
                    uint32_t nHash = 0;

                    node_key(pDecl, &nNameSize, &nHash);

                    if (jsprops_find_hashed(&pVars->props, pDecl->pStr, nNameSize, nHash) == NULL) {
                        scope_declare_key(pCtx, pFrame->pScope, pDecl->pStr, nNameSize, nHash, js_undefined());
                    }
                }
            }

            return completion;
        }

        case N_IF: return exec_if(pCtx, pNode, pFrame);

        case N_WHILE: {
            int bFirst = 1;
            for (;;) {
                JSCompletion body;
                JSCompletion out;
                if (!bFirst && !debug_checkpoint(pCtx, pNode, pFrame)) return completion_normal();
                bFirst = 0;
                if (!eval_condition(pCtx, pNode->a, pFrame)) break;

                body = exec_stmt(pCtx, pNode->d, pFrame);

                if (pCtx->bException) {
                    js_release(pCtx, body.value);

                    return completion_normal();
                }

                if (loop_break(&body, pLabel, &out)) {
                    return out;
                }
            }

            return completion_normal();
        }

        case N_DOWHILE: {
            int bFirst = 1;
            for (;;) {
                JSCompletion body;
                if (!bFirst && !debug_checkpoint(pCtx, pNode, pFrame)) return completion_normal();
                bFirst = 0;
                body = exec_stmt(pCtx, pNode->d, pFrame);
                JSCompletion out;

                if (pCtx->bException) {
                    js_release(pCtx, body.value);

                    return completion_normal();
                }

                if (loop_break(&body, pLabel, &out)) {
                    return out;
                }

                if (!debug_checkpoint(pCtx, pNode, pFrame)) return completion_normal();
                if (!eval_condition(pCtx, pNode->a, pFrame)) break;
            }

            return completion_normal();
        }

        case N_FOR: {
            int bFirst = 1;
            if (pNode->a) {
                JSCompletion init = exec_stmt(pCtx, pNode->a, pFrame);

                js_release(pCtx, init.value);

                if (pCtx->bException) {
                    return completion_normal();
                }
            }

            for (;;) {
                JSCompletion body;
                JSCompletion out;

                if (!bFirst && !debug_checkpoint(pCtx, pNode, pFrame)) return completion_normal();
                bFirst = 0;
                if (pNode->b && !eval_condition(pCtx, pNode->b, pFrame)) break;

                body = exec_stmt(pCtx, pNode->d, pFrame);

                if (pCtx->bException) {
                    js_release(pCtx, body.value);

                    return completion_normal();
                }

                if (loop_break(&body, pLabel, &out)) {
                    return out;
                }

                if (pNode->c) {
                    JSVal update;
                    if (!debug_checkpoint(pCtx, pNode->c, pFrame)) return completion_normal();
                    update = eval_expr(pCtx, pNode->c, pFrame);

                    js_release(pCtx, update);

                    if (pCtx->bException) {
                        return completion_normal();
                    }
                }
            }

            return completion_normal();
        }

        case N_FORIN: return exec_forin(pCtx, pNode, pFrame, pLabel);

        case N_RETURN: {
            JSCompletion result;

            result.type = CT_RETURN;
            result.pLabel = NULL;
            result.value = pNode->a ? eval_expr(pCtx, pNode->a, pFrame) : js_undefined();

            return result;
        }

        case N_BREAK: {
            JSCompletion result;

            result.type = CT_BREAK;
            result.pLabel = pNode->pStr;
            result.value = js_undefined();

            return result;
        }

        case N_CONTINUE: {
            JSCompletion result;

            result.type = CT_CONTINUE;
            result.pLabel = pNode->pStr;
            result.value = js_undefined();

            return result;
        }

        case N_THROW: {
            JSVal value = eval_expr(pCtx, pNode->a, pFrame);

            if (!pCtx->bException) {
                js_throw_value(pCtx, value);
            } else {
                js_release(pCtx, value);
            }

            return completion_normal();
        }

        case N_TRY: return exec_try(pCtx, pNode, pFrame, pLabel);

        case N_SWITCH: return exec_switch(pCtx, pNode, pFrame, pLabel);

        case N_LABELED: {
            JSCompletion body = exec_stmt_labeled(pCtx, pNode->a, pFrame, pLabel ? pLabel : pNode);

            if ((body.type == CT_BREAK) && body.pLabel && (xx_rt_strcmp(body.pLabel, pNode->pStr) == 0)) {
                js_release(pCtx, body.value);

                return completion_normal();
            }

            return body;
        }

        default: {
            JSVal value = eval_expr(pCtx, pNode, pFrame);

            js_release(pCtx, value);

            return completion_normal();
        }
    }
}

/* ------------------------------------------------------------- run code  */

/* Runs the code xx_js_code.c makes of a function or program. The tree
 * evaluator above defines the behaviour and still runs whatever has no code,
 * everything while a debugger is attached, and activations that could reach
 * the nesting limit (so that the limit is hit at the same place). */

typedef enum {
    VM_END = 0, /* the end of a protected, catch or finally range */
    VM_LEAVE,   /* go on at pc in the enclosing range */
    VM_RETURN,
    VM_THROW
} VMStatus;

typedef struct {
    JSVal value;
    uint32_t pc;
} VMOut;

static VMStatus vm_run(JSCtx *pCtx, const JSCode *pCode, JSFrame *pFrame, JSVal *T, uint32_t pc, uint32_t nBase, int nEntry, VMOut *pOut);

/* A borrowed operand is held while user code may run. */
static JS_NOINLINE JSVal vm_binary(JSCtx *pCtx, int op, JSVal left, JSVal right)
{
    JSVal result;
    if (binary_fast(pCtx, (JSOp)op, left, right, &result)) return result;
    left = js_dup(left);
    right = js_dup(right);
    result = apply_binary(pCtx, (JSOp)op, left, right);
    js_release(pCtx, left);
    js_release(pCtx, right);
    return result;
}

static JS_NOINLINE JSVal vm_unary(JSCtx *pCtx, int op, JSVal value)
{
    JSVal result = js_undefined();
    value = js_dup(value);
    switch (op) {
        case OP_BNOT: result = js_num((double)(~js_to_int32(pCtx, value))); break;
        case OP_NEG: result = js_num(-js_to_number(pCtx, value)); break;
        case OP_POS: result = js_num(js_to_number(pCtx, value)); break;
        case OP_TYPEOF: result = js_str(pCtx, typeof_string(value)); break;
        default: break;
    }
    js_release(pCtx, value);
    return result;
}

static JS_NOINLINE JSVal vm_get_index(JSCtx *pCtx, JSVal base, JSVal key)
{
    JSVal result;
    if (key.tag < JT_OBJ) return get_indexed_property(pCtx, base, key);
    base = js_dup(base);
    key = js_dup(key);
    result = get_indexed_property(pCtx, base, key);
    js_release(pCtx, base);
    js_release(pCtx, key);
    return result;
}

static JS_NOINLINE void vm_set_index(JSCtx *pCtx, JSVal base, JSVal key, JSVal value)
{
    base = js_dup(base);
    key = js_dup(key);
    set_indexed_property(pCtx, base, key, value);
    js_release(pCtx, base);
    js_release(pCtx, key);
}

/* A present element of a dense array, as js_get_index finds it. */
JS_FORCEINLINE JSVal *vm_element(JSVal base, JSVal key)
{
    JSObj *pArray;
    JSVal *pSlot;
    if (base.tag != JT_OBJ || key.tag != JT_NUM) return NULL;
    pArray = base.u.o;
    if (pArray->cls != JCLASS_ARRAY || pArray->bArraySparse || !(key.u.n >= 0 && key.u.n < (double)pArray->nArrayUsed)) return NULL;
    if ((double)(int64_t)key.u.n != key.u.n) return NULL;
    pSlot = &pArray->pArrayData[pArray->nArrayStart + (size_t)(int64_t)key.u.n];
    return (int)pSlot->tag < 0 ? NULL : pSlot;
}

JS_FORCEINLINE int vm_int32(JSVal value, int32_t *pnResult)
{
    if (value.tag != JT_NUM) return 0;
#if defined(__ARM_FEATURE_JCVT) && defined(__clang__)
    *pnResult = __builtin_arm_jcvt(value.u.n);
    return 1;
#else
    return jsv_int32_fast(value.u.n, pnResult);
#endif
}

/* The value of a binding found by name; throws when there is none. */
JS_FORCEINLINE JSVal vm_get_var(JSCtx *pCtx, JSFrame *pFrame, JSNode *pNode)
{
    JSScope *pScope = pFrame->pScope;
    int bFound = 0;
    JSVal value;
    if (!pScope || (pNode->pLayout && pNode->nSlot < 0 && !pScope->pParent && pScope->pVars->pLayout == pNode->pLayout)) {
        JSGlobalCacheEntry *pCache = &pCtx->globalCache[JS_GLOBAL_CACHE_SLOT(pNode->pStr)];
        if (pCache->pName == pNode->pStr && pCache->nEpoch == pCtx->nGlobalEpoch) return js_dup(pCtx->pGlobal->props.pEntries[pCache->nIndex].value);
    }
    value = scope_get_node(pCtx, pScope, pNode, &bFound);
    if (!bFound) {
        js_release(pCtx, value);
        return js_throw(pCtx, "ReferenceError: %s is not defined (line %d)", pNode->pStr, pNode->nLine);
    }
    return value;
}

/* The compound assignment whose reference, current value and operand are at
 * pAt. Takes them and returns the assigned value. */
static JS_NOINLINE JSVal vm_assign_ref(JSCtx *pCtx, JSFrame *pFrame, JSNode *pNode, JSVal *pAt)
{
    uint32_t nPops = js_ref_pops(pNode);
    int op = pNode->op == OP_ASSIGN ? OP_ADD : pNode->op;
    JSVal current = pAt[nPops - 2], operand = pAt[nPops - 1], value = js_undefined();
    JSRef ref;
    ref.pTarget = pNode->a;
    ref.base = nPops > 2 ? pAt[0] : js_undefined();
    ref.key = nPops > 3 ? pAt[1] : js_undefined();
    if (op == OP_ADD && operand.tag == JT_STR && ref_owns_string(pCtx, &ref, pFrame, current)) value = js_concat_str_assign(pCtx, current, operand);
    if (value.tag == JT_UNDEF && !binary_fast(pCtx, (JSOp)op, current, operand, &value)) value = apply_binary(pCtx, (JSOp)op, current, operand);
    js_release(pCtx, current);
    js_release(pCtx, operand);
    if (pCtx->bException) {
        js_release(pCtx, value);
        value = js_undefined();
    } else ref_put(pCtx, &ref, pFrame, js_dup(value));
    ref_free(pCtx, &ref);
    return value;
}

/* pSlot <op>= operand. Takes both; current is the value read earlier. */
static JS_NOINLINE void vm_assign_local(JSCtx *pCtx, JSProp *pProp, int op, JSVal current, JSVal operand)
{
    JSVal value = js_undefined();
    if (op == OP_ADD && operand.tag == JT_STR && current.tag == JT_STR && current.u.s->nRef == 2 && pProp->value.tag == JT_STR && pProp->value.u.s == current.u.s)
        value = js_concat_str_assign(pCtx, current, operand);
    if (value.tag == JT_UNDEF && !binary_fast(pCtx, (JSOp)op, current, operand, &value)) value = apply_binary(pCtx, (JSOp)op, current, operand);
    js_release(pCtx, current);
    js_release(pCtx, operand);
    if (pCtx->bException) js_release(pCtx, value);
    else jsprop_store(pCtx, pProp, value);
}

/* ++ and -- of a binding that does not hold a number. */
static JS_NOINLINE double vm_update_local(JSCtx *pCtx, JSProp *pProp, double nDelta)
{
    JSVal current = js_dup(pProp->value);
    double nOld = js_to_number(pCtx, current);
    js_release(pCtx, current);
    jsprop_store(pCtx, pProp, js_num(nOld + nDelta));
    return nOld;
}

/* ++ and -- of base.name or base[key]. */
static JS_NOINLINE JSVal vm_update_ref(JSCtx *pCtx, JSFrame *pFrame, JSNode *pNode, JSVal base, JSVal key)
{
    JSRef ref;
    JSVal current;
    double nOld = 0, nNew = 0;
    ref.pTarget = pNode->a;
    if (pNode->a->type == N_INDEX) {
        JSVal *pSlot = vm_element(base, key);
        if (pSlot && pSlot->tag == JT_NUM && (uint64_t)base.u.o->nArrayLen >= base.u.o->nArrayUsed) return update_number(pNode, pSlot);
    }
    ref.base = js_dup(base);
    ref.key = js_dup(key);
    current = ref_get(pCtx, &ref, pFrame);
    if (pCtx->bException) js_release(pCtx, current);
    else {
        nOld = current.tag == JT_NUM ? current.u.n : js_to_number(pCtx, current);
        js_release(pCtx, current);
        nNew = pNode->op == OP_INC ? nOld + 1 : nOld - 1;
        ref_put(pCtx, &ref, pFrame, js_num(nNew));
    }
    ref_free(pCtx, &ref);
    return js_num(pNode->nNum != 0 ? nNew : nOld);
}

/* The object to enumerate is in T[0]; adds the keys, the index and the count. */
static JS_NOINLINE void vm_forin(JSCtx *pCtx, JSVal *T)
{
    JSVal object = T[0];
    JSVal keys = object.tag == JT_OBJ ? jsobj_keys(pCtx, object.u.o) : js_new_array(pCtx);
    if (object.tag == JT_STR) {
        size_t j;
        for (j = 0; j < object.u.s->nSize; j++) {
            char sBuf[32];
            xx_rt_snprintf(sBuf, sizeof(sBuf), "%llu", (unsigned long long)j);
            js_set_index(pCtx, keys, (int64_t)j, js_str(pCtx, sBuf));
        }
    }
    T[1] = keys;
    T[2] = js_num(0);
    T[3] = js_num((double)js_array_length(pCtx, keys));
}

/* var without a value: declares the name unless the record has it. */
static JS_NOINLINE void vm_declare(JSCtx *pCtx, JSFrame *pFrame, JSNode *pDecl)
{
    JSObj *pVars = pFrame->pScope ? pFrame->pScope->pVars : pCtx->pGlobal;
    size_t nNameSize = 0;
    uint32_t nHash = 0;
    node_key(pDecl, &nNameSize, &nHash);
    if (!jsprops_find_hashed(&pVars->props, pDecl->pStr, nNameSize, nHash)) scope_declare_key(pCtx, pFrame->pScope, pDecl->pStr, nNameSize, nHash, js_undefined());
}

/* exec_try for the three ranges of the TRY at pc. */
static JS_NOINLINE VMStatus vm_try(JSCtx *pCtx, const JSCode *pCode, JSFrame *pFrame, JSVal *T, uint32_t pc, int nEntry, VMOut *pOut)
{
    const JSIns *p = &pCode->pIns[pc];
    VMStatus status = vm_run(pCtx, pCode, pFrame, T, pc + 1, p->d, nEntry, pOut);

    if (status == VM_THROW && p->a && !pCtx->bDebugAborted) {
        JSNode *pNode = pCode->ppNodes[p->n];
        JSVal exception = pCtx->exception;
        JSScope *pCatchScope = jsscope_new(pCtx, pFrame->pScope);
        JSFrame catchFrame = *pFrame;

        pCtx->bException = 0;
        pCtx->exception = js_undefined();
        xx_js_free(pCtx->pErrorText);
        pCtx->pErrorText = NULL;
        catchFrame.pScope = pCatchScope;
        if (pNode->pStr) scope_declare(pCtx, pCatchScope, pNode->pStr, exception);
        else js_release(pCtx, exception);
        status = vm_run(pCtx, pCode, &catchFrame, T, p->a, p->d, nEntry, pOut);
        jsscope_unref(pCtx, pCatchScope);
    }

    if (p->b && !pCtx->bDebugAborted) {
        int bSavedException = pCtx->bException;
        JSVal savedValue = pCtx->exception;
        char *pSavedText = pCtx->pErrorText;
        VMOut finallyOut;
        VMStatus finallyStatus;

        pCtx->bException = 0;
        pCtx->exception = js_undefined();
        pCtx->pErrorText = NULL;
        finallyStatus = vm_run(pCtx, pCode, pFrame, T, p->b, p->d, nEntry, &finallyOut);
        if (finallyStatus != VM_END) {
            /* It replaces a pending exception or completion. */
            if (bSavedException) {
                js_release(pCtx, savedValue);
                xx_js_free(pSavedText);
            }
            if (status == VM_RETURN) js_release(pCtx, pOut->value);
            *pOut = finallyOut;
            return finallyStatus;
        }
        pCtx->bException = bSavedException;
        pCtx->exception = savedValue;
        pCtx->pErrorText = pSavedText;
    }
    return status;
}

/* Bytecode loops bypass debug_checkpoint. Poll on a taken backward jump,
 * after releasing its operands, so fail can unwind the live temporaries. */
#define CHECK_LOOP_STOP if (pCode->pIns + p->c <= p && poll_stop(pCtx)) goto fail

#if defined(__GNUC__) || defined(__clang__)
#define VM_THREADED 1
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#define OP(name) L_##name
#define NEXT          \
    do {              \
        p++;          \
        goto *pLabels[p->op]; \
    } while (0)
#define JUMP                      \
    do {                          \
        CHECK_LOOP_STOP;          \
        p = pCode->pIns + p->c;   \
        goto *pLabels[p->op];     \
    } while (0)
#else
#define VM_THREADED 0
#define OP(name) case JC_##name
#define NEXT      \
    do {          \
        p++;      \
        goto next; \
    } while (0)
#define JUMP                    \
    do {                        \
        CHECK_LOOP_STOP;        \
        p = pCode->pIns + p->c; \
        goto next;              \
    } while (0)
#endif

#define VAL(mode, offset) (*(JSVal *)(void *)(pBases[(mode)&JM_MASK] + (offset)))
#define VA VAL(p->ma, p->a)
#define VB VAL(p->mb, p->b)
#define FREE_A(value) \
    do {              \
        if (p->ma & JM_REL) js_release(pCtx, value); \
    } while (0)
#define FREE_B(value) \
    do {              \
        if (p->mb & JM_REL) js_release(pCtx, value); \
    } while (0)
/* An operand's value as an owned one. */
#define TAKE_A(value) ((p->ma & JM_REL) ? (value) : js_dup(value))
#define TAKE_B(value) ((p->mb & JM_REL) ? (value) : js_dup(value))
#define NODE pCode->ppNodes[p->n]
#define DEPTH pCtx->nEvalDepth = nEntry + p->depth
/* The record entry a local operand is the value of. */
#define PROP_B ((JSProp *)(void *)(pBases[JM_L] + p->b - offsetof(JSProp, value)))

#define ARITHMETIC(name, code, number)            \
    OP(name) :                                    \
    {                                             \
        JSVal a = VA, b = VB;                     \
        if (a.tag == JT_NUM && b.tag == JT_NUM) { \
            T[p->d] = js_num(number);             \
            NEXT;                                 \
        }                                         \
        op = code;                                \
        goto binary;                              \
    }
#define BITWISE(name, code, number)               \
    OP(name) :                                    \
    {                                             \
        JSVal a = VA, b = VB;                     \
        int32_t ia, ib;                           \
        if (vm_int32(a, &ia) && vm_int32(b, &ib)) { \
            T[p->d] = js_num((double)(number));   \
            NEXT;                                 \
        }                                         \
        op = code;                                \
        goto binary;                              \
    }
#define COMPARE(name, code, test)                 \
    OP(name) :                                    \
    {                                             \
        JSVal a = VA, b = VB;                     \
        if (a.tag == JT_NUM && b.tag == JT_NUM) { \
            if ((test) == p->x) JUMP;             \
            NEXT;                                 \
        }                                         \
        op = code;                                \
        goto compare;                             \
    }
#define STRICT(name, test, equal)                 \
    OP(name) :                                    \
    {                                             \
        JSVal a = VA, b = VB;                     \
        int bTest;                                \
        if (a.tag == JT_NUM && b.tag == JT_NUM) bTest = (test); \
        else {                                    \
            bTest = jsv_strict_equals(a, b) == (equal); \
            FREE_A(a);                            \
            FREE_B(b);                            \
        }                                         \
        if (bTest == p->x) JUMP;                  \
        NEXT;                                     \
    }

static VMStatus vm_run(JSCtx *pCtx, const JSCode *pCode, JSFrame *pFrame, JSVal *T, uint32_t pc, uint32_t nBase, int nEntry, VMOut *pOut)
{
    const JSIns *p = pCode->pIns + pc;
    char *pBases[4];
    int op;
#if VM_THREADED
    static const void *const pLabels[JC_COUNT] = {
#define X(name, flags, pops, pushes) &&L_##name,
        JS_CODE_OPS(X)
#undef X
    };
#endif

    pBases[JM_T] = (char *)T;
    pBases[JM_L] = pCode->nLocals ? (char *)pFrame->pScope->pVars->props.pEntries : NULL;
    pBases[JM_K] = (char *)pCode->pConst;
    pBases[JM_THIS] = (char *)&pFrame->thisVal;

#if VM_THREADED
    goto *pLabels[p->op];
    {
#else
next:
    switch (p->op) {
#endif
        OP(LOAD) : {
            JSVal a = VA;
            T[p->d] = TAKE_A(a);
            NEXT;
        }
        OP(STR) : {
            JSNode *pNode = NODE;
            T[p->d] = js_str_literal(pCtx, pNode->pStr, (size_t)pNode->nNum);
            NEXT;
        }
        OP(GETVAR) : {
            T[p->d] = vm_get_var(pCtx, pFrame, NODE);
            if (pCtx->bException) goto drop1;
            NEXT;
        }
        OP(GETMEM) : {
            JSVal a = VA;
            JSNode *pNode = NODE;
            JSVal result = get_member(pCtx, a, pNode);
            FREE_A(a);
            T[p->d] = result;
            if (pCtx->bException) goto drop1;
            NEXT;
        }
        OP(GETIDX) : {
            JSVal a = VA, b = VB, result;
            JSVal *pSlot = vm_element(a, b);
            if (pSlot) result = js_dup(*pSlot);
            else {
                DEPTH;
                result = vm_get_index(pCtx, a, b);
            }
            FREE_A(a);
            FREE_B(b);
            T[p->d] = result;
            if (pCtx->bException) goto drop1;
            NEXT;
        }
        OP(BIN) : {
            op = p->x;
            goto binary;
        }
        ARITHMETIC(ADD, OP_ADD, a.u.n + b.u.n)
        ARITHMETIC(SUB, OP_SUB, a.u.n - b.u.n)
        ARITHMETIC(MUL, OP_MUL, a.u.n * b.u.n)
        BITWISE(AND, OP_AND, ia & ib)
        BITWISE(OR, OP_OR, ia | ib)
        BITWISE(XOR, OP_XOR, ia ^ ib)
        BITWISE(SHL, OP_SHL, (int32_t)(((uint32_t)ia) << (ib & 31)))
        BITWISE(SHR, OP_SHR, ia >> (ib & 31))
        BITWISE(USHR, OP_USHR, ((uint32_t)ia) >> (ib & 31))
        OP(NOT) : {
            JSVal a = VA;
            int bValue = jsv_to_bool(a);
            FREE_A(a);
            T[p->d] = js_bool(!bValue);
            NEXT;
        }
        OP(UNARY) : {
            JSVal a = VA, result;
            DEPTH;
            result = vm_unary(pCtx, p->x, a);
            FREE_A(a);
            T[p->d] = result;
            if (pCtx->bException) goto drop1;
            NEXT;
        }
        OP(JMP) : JUMP;
        OP(JT) : {
            JSVal a = VA;
            int bValue = jsv_to_bool(a);
            FREE_A(a);
            if (bValue) JUMP;
            NEXT;
        }
        OP(JF) : {
            JSVal a = VA;
            int bValue = jsv_to_bool(a);
            FREE_A(a);
            if (!bValue) JUMP;
            NEXT;
        }
        OP(JTK) : {
            JSVal a = VA;
            if (jsv_to_bool(a)) {
                T[p->d] = TAKE_A(a);
                JUMP;
            }
            FREE_A(a);
            NEXT;
        }
        OP(JFK) : {
            JSVal a = VA;
            if (!jsv_to_bool(a)) {
                T[p->d] = TAKE_A(a);
                JUMP;
            }
            FREE_A(a);
            NEXT;
        }
        COMPARE(JLT, OP_LT, a.u.n < b.u.n)
        COMPARE(JGT, OP_GT, a.u.n > b.u.n)
        COMPARE(JLE, OP_LE, a.u.n <= b.u.n)
        COMPARE(JGE, OP_GE, a.u.n >= b.u.n)
        COMPARE(JEQ, OP_EQ, a.u.n == b.u.n)
        COMPARE(JNE, OP_NE, !(a.u.n == b.u.n))
        STRICT(JSEQ, a.u.n == b.u.n, 1)
        STRICT(JSNE, !(a.u.n == b.u.n), 0)
        OP(METHOD) : {
            JSVal a = VA, fn;
            JSNode *pNode = NODE;
            a = TAKE_A(a);
            fn = get_member(pCtx, a, pNode->a);
            T[p->d] = a;
            T[p->d + 1] = fn;
            if (pCtx->bException) goto drop2;
            if (!js_is_callable(fn)) goto not_callable;
            NEXT;
        }
        OP(METHODV) : {
            JSNode *pNode = NODE;
            JSVal a = vm_get_var(pCtx, pFrame, pNode->a->a), fn;
            T[p->d] = a;
            if (pCtx->bException) goto drop1;
            fn = get_member(pCtx, a, pNode->a);
            T[p->d + 1] = fn;
            if (pCtx->bException) goto drop2;
            if (!js_is_callable(fn)) goto not_callable;
            NEXT;
        }
        OP(METHODI) : {
            JSVal key = T[p->d + 1], fn;
            DEPTH;
            fn = vm_get_index(pCtx, T[p->d], key);
            js_release(pCtx, key);
            T[p->d + 1] = fn;
            if (pCtx->bException) goto drop2;
            if (!js_is_callable(fn)) goto not_callable;
            NEXT;
        }
        OP(FNVAR) : {
            JSNode *pNode = NODE;
            JSVal fn = vm_get_var(pCtx, pFrame, pNode->a);
            T[p->d] = js_undefined();
            T[p->d + 1] = fn;
            if (pCtx->bException) goto drop2;
            if (!js_is_callable(fn)) goto not_callable;
            NEXT;
        }
        OP(FNVAL) : {
            JSVal fn = VA;
            fn = TAKE_A(fn);
            T[p->d] = js_undefined();
            T[p->d + 1] = fn;
            if (!js_is_callable(fn)) goto not_callable;
            NEXT;
        }
        OP(CALL) : {
            JSVal *pAt = T + p->d;
            uint32_t i, nArgs = p->b;
            JSVal result;
            int bPredicate = -1;
            if (nArgs == 1 && pAt[2].tag != JT_STR && pCtx->nCallDepth < pCtx->nMaxCallDepth) bPredicate = js_builtin_predicate(pAt[1], pAt[2]);
            if (bPredicate >= 0) result = js_bool(bPredicate);
            else {
                DEPTH;
                /* js_call also accepts what only verified code can put here. */
                if (js_is_callable(pAt[1])) result = js_call_function(pCtx, pAt[1].u.o, pAt[0], (int)nArgs, nArgs ? pAt + 2 : NULL, 0);
                else result = js_call(pCtx, pAt[1], pAt[0], (int)nArgs, pAt + 2);
            }
            for (i = 0; i < nArgs + 2; i++) js_release(pCtx, pAt[i]);
            if (pCtx->bException) {
                js_release(pCtx, result);
                goto fail;
            }
            if (p->x & 1) T[p->d] = result;
            else js_release(pCtx, result);
            NEXT;
        }
        OP(CALLCAT) : {
            JSVal *pAt = T + p->d;
            JSVal result = js_undefined();
            JSRef ref;
            ref.pTarget = NODE->a;
            ref.base = ref.key = js_undefined();
            DEPTH;
            if (!js_is_callable(pAt[1])) js_throw(pCtx, "TypeError: value is not a function");
            else {
                if (pAt[0].tag == JT_STR && pAt[2].tag == JT_STR && js_is_string_concat(pAt[1].u.o) && pCtx->nCallDepth < pCtx->nMaxCallDepth &&
                    ref_owns_string(pCtx, &ref, pFrame, pAt[0]))
                    result = js_concat_str_assign(pCtx, pAt[0], pAt[2]);
                if (result.tag == JT_UNDEF) result = js_call_function(pCtx, pAt[1].u.o, pAt[0], 1, pAt + 2, 0);
            }
            js_release(pCtx, pAt[2]);
            js_release(pCtx, pAt[0]);
            js_release(pCtx, pAt[1]);
            T[p->d] = result;
            if (pCtx->bException) goto drop1;
            NEXT;
        }
        OP(NEW) : {
            JSVal *pAt = T + p->d;
            uint32_t i;
            JSVal result;
            DEPTH;
            result = js_construct(pCtx, pAt[0], (int)p->b, p->b ? pAt + 1 : NULL);
            for (i = 0; i <= p->b; i++) js_release(pCtx, pAt[i]);
            T[p->d] = result;
            if (pCtx->bException) goto drop1;
            NEXT;
        }
        OP(ARRAY) : {
            JSNode *pNode = NODE;
            JSVal array = js_new_array(pCtx);
            if (pNode->nList && pNode->ppList[0] && pNode->ppList[0]->type == N_NUM) (void)js_array_init_numbers(pCtx, array.u.o, pNode);
            T[p->d] = array;
            NEXT;
        }
        OP(ELEM) : {
            JSVal a = VA, array = T[p->d - 1];
            a = TAKE_A(a);
            if (array.tag != JT_OBJ || array.u.o->cls != JCLASS_ARRAY || !jsarray_append_reserved(array.u.o, (int64_t)p->b, a)) js_set_index(pCtx, array, (int64_t)p->b, a);
            NEXT;
        }
        OP(ARREND) : {
            JSVal array = T[p->d - 1];
            if (array.tag == JT_OBJ && array.u.o->cls == JCLASS_ARRAY && (uint64_t)p->b >= array.u.o->nArrayUsed) array.u.o->nArrayLen = (int64_t)p->b;
            NEXT;
        }
        OP(OBJECT) : {
            T[p->d] = js_new_object(pCtx);
            NEXT;
        }
        OP(PROP) : {
            JSVal a = VA, object = T[p->d - 1];
            JSNode *pNode = NODE;
            a = TAKE_A(a);
            if (object.tag != JT_OBJ) js_release(pCtx, a);
            else if (pNode->bStrKey) jsobj_put_borrowed_hashed(pCtx, object.u.o, pNode->pStr, pNode->nStrSize, pNode->nStrHash, a);
            else jsobj_put(pCtx, object.u.o, pNode->pStr, (size_t)pNode->nNum, a);
            NEXT;
        }
        OP(STL) : {
            JSVal a = VA;
            JSVal *pSlot = &VB;
            if (a.tag < JT_STR && pSlot->tag < JT_STR) *pSlot = a;
            else jsprop_store(pCtx, PROP_B, TAKE_A(a));
            NEXT;
        }
        OP(STV) : {
            JSVal a = VA;
            a = TAKE_A(a);
            if (p->x & 1) T[p->d] = js_dup(a);
            scope_set_node(pCtx, pFrame->pScope, NODE, a);
            if (pCtx->bException) goto keep1;
            NEXT;
        }
        OP(SETMEM) : {
            JSVal a = VA, b = VB;
            set_member(pCtx, a, NODE, js_dup(b));
            FREE_A(a);
            if (p->x & 1) T[p->d] = TAKE_B(b);
            else FREE_B(b);
            if (pCtx->bException) goto keep1;
            NEXT;
        }
        OP(SETIDX) : {
            JSVal a = VA, b = VB;
            unsigned mc = p->x >> 4;
            JSVal value = VAL(mc, (uint32_t)p->c);
            JSVal *pSlot = value.tag < JT_STR ? vm_element(a, b) : NULL;
            if (pSlot && pSlot->tag < JT_STR && (uint64_t)a.u.o->nArrayLen >= a.u.o->nArrayUsed) *pSlot = value;
            else {
                DEPTH;
                vm_set_index(pCtx, a, b, js_dup(value));
            }
            FREE_A(a);
            FREE_B(b);
            if (p->x & 1) T[p->d] = (mc & JM_REL) ? value : js_dup(value);
            else if (mc & JM_REL) js_release(pCtx, value);
            if (pCtx->bException) goto keep1;
            NEXT;
        }
        OP(OPL) : {
            JSVal a = VA;
            JSVal *pSlot = &VB;
            if (a.tag == JT_NUM && pSlot->tag == JT_NUM) {
                if (p->x == OP_ADD) {
                    pSlot->u.n += a.u.n;
                    NEXT;
                }
                if (binary_fast(pCtx, (JSOp)p->x, *pSlot, a, pSlot)) NEXT;
            }
            DEPTH;
            vm_assign_local(pCtx, PROP_B, p->x, js_dup(*pSlot), TAKE_A(a));
            if (pCtx->bException) goto fail;
            NEXT;
        }
        OP(OPL2) : {
            JSVal a = VA;
            DEPTH;
            vm_assign_local(pCtx, PROP_B, p->x, T[p->d], TAKE_A(a));
            if (pCtx->bException) goto fail;
            NEXT;
        }
        OP(OPREF) : {
            DEPTH;
            T[p->d] = vm_assign_ref(pCtx, pFrame, NODE, T + p->d);
            if (pCtx->bException) goto drop1;
            NEXT;
        }
        OP(INCL) : {
            JSVal *pSlot = &VB;
            double nDelta = (p->x & 2) ? -1.0 : 1.0, nOld;
            if (pSlot->tag == JT_NUM) {
                nOld = pSlot->u.n;
                pSlot->u.n = nOld + nDelta;
            } else {
                DEPTH;
                nOld = vm_update_local(pCtx, PROP_B, nDelta);
                if (pCtx->bException) goto fail;
            }
            if (p->x & 1) T[p->d] = js_num(nOld);
            NEXT;
        }
        OP(UPDVAR) : {
            JSVal result;
            DEPTH;
            result = eval_update(pCtx, NODE, pFrame);
            if (pCtx->bException) {
                js_release(pCtx, result);
                goto fail;
            }
            if (p->x & 1) T[p->d] = result;
            NEXT;
        }
        OP(UPDREF) : {
            JSVal a = VA, b = VB, result;
            DEPTH;
            result = vm_update_ref(pCtx, pFrame, NODE, a, b);
            FREE_A(a);
            FREE_B(b);
            if (pCtx->bException) goto fail;
            if (p->x & 1) T[p->d] = result;
            NEXT;
        }
        OP(CASE) : {
            JSVal a = VA, value = T[p->d - 1];
            int bMatch = jsv_strict_equals(value, a);
            FREE_A(a);
            if (bMatch) {
                js_release(pCtx, value);
                JUMP;
            }
            NEXT;
        }
        OP(DROP) : {
            uint32_t i;
            for (i = 0; i < p->b; i++) js_release(pCtx, T[p->d + i]);
            NEXT;
        }
        OP(FORIN) : {
            JSVal a = VA;
            T[p->d] = TAKE_A(a);
            vm_forin(pCtx, T + p->d);
            if (pCtx->bException) goto drop2;
            NEXT;
        }
        OP(FORNEXT) : {
            JSVal *pIndex = &T[p->d - 2];
            if (pIndex->tag != JT_NUM || T[p->d - 1].tag != JT_NUM || !(pIndex->u.n < T[p->d - 1].u.n)) JUMP;
            T[p->d] = js_get_index(pCtx, T[p->d - 3], (int64_t)pIndex->u.n);
            pIndex->u.n += 1;
            NEXT;
        }
        OP(KEYMEM) : {
            JSVal key = VA, base = VB;
            JSNode *pNode = NODE;
            set_property(pCtx, base, pNode->pStr, xx_rt_strlen(pNode->pStr), TAKE_A(key));
            FREE_B(base);
            NEXT;
        }
        OP(KEYIDX) : {
            JSVal key = VA, base = VB;
            unsigned mc = p->x >> 4;
            JSVal index = VAL(mc, (uint32_t)p->c);
            char sScratch[KEY_SCRATCH_SIZE];
            size_t nKeySize = 0;
            char *pKey;
            key = TAKE_A(key);
            base = TAKE_B(base);
            if (!(mc & JM_REL)) index = js_dup(index);
            DEPTH;
            pKey = key_from_value(pCtx, index, &nKeySize, sScratch);
            set_property(pCtx, base, pKey, nKeySize, key);
            key_release(pKey, sScratch, index);
            js_release(pCtx, index);
            js_release(pCtx, base);
            if (pCtx->bException) goto fail;
            NEXT;
        }
        OP(RET) : {
            JSVal a = VA;
            pOut->value = TAKE_A(a);
            goto leave;
        }
        OP(RETU) : {
            pOut->value = js_undefined();
            goto leave;
        }
        OP(THROW) : {
            JSVal a = VA;
            DEPTH;
            js_throw_value(pCtx, TAKE_A(a));
            goto fail;
        }
        OP(TRY) : {
            VMStatus status = vm_try(pCtx, pCode, pFrame, T, (uint32_t)(p - pCode->pIns), nEntry, pOut);
            if (status == VM_THROW) goto fail;
            if (status == VM_RETURN) goto leave;
            p = pCode->pIns + (status == VM_LEAVE ? (int32_t)pOut->pc : p->c);
#if VM_THREADED
            goto *pLabels[p->op];
#else
            goto next;
#endif
        }
        OP(ENDTRY) : return VM_END;
        OP(LEAVE) : {
            pOut->pc = (uint32_t)p->c;
            return VM_LEAVE;
        }
        OP(VAR) : {
            vm_declare(pCtx, pFrame, NODE);
            NEXT;
        }
        OP(EVAL) : {
            DEPTH;
            T[p->d] = eval_expr(pCtx, NODE, pFrame);
            if (pCtx->bException) goto drop1;
            NEXT;
        }
#if !VM_THREADED
        default: break;
#endif
    }

binary: {
    JSVal a = VA, b = VB, result;
    DEPTH;
    result = vm_binary(pCtx, op, a, b);
    FREE_A(a);
    FREE_B(b);
    T[p->d] = result;
    if (pCtx->bException) goto drop1;
    NEXT;
}
compare: {
    JSVal a = VA, b = VB, result;
    int bResult;
    DEPTH;
    result = vm_binary(pCtx, op, a, b);
    FREE_A(a);
    FREE_B(b);
    bResult = result.tag == JT_BOOL && result.u.b;
    js_release(pCtx, result);
    if (pCtx->bException) goto fail;
    if (bResult == p->x) JUMP;
    NEXT;
}
not_callable:
    DEPTH;
    call_non_function(pCtx, NODE, pFrame);
drop2:
    js_release(pCtx, T[p->d + 1]);
drop1:
    js_release(pCtx, T[p->d]);
    goto fail;
keep1:
    if (p->x & 1) js_release(pCtx, T[p->d]);
fail: {
    uint32_t i = p->d;
    while (i > nBase) js_release(pCtx, T[--i]);
    return VM_THROW;
}
leave: {
    uint32_t i = p->d;
    while (i > nBase) js_release(pCtx, T[--i]);
    return VM_RETURN;
}
}

#undef OP
#undef NEXT
#undef JUMP
#undef CHECK_LOOP_STOP
#undef VAL
#undef VA
#undef VB
#undef FREE_A
#undef FREE_B
#undef TAKE_A
#undef TAKE_B
#undef NODE
#undef DEPTH
#undef PROP_B
#undef ARITHMETIC
#undef BITWISE
#undef COMPARE
#undef STRICT
#if VM_THREADED
#pragma GCC diagnostic pop
#endif

/* Most functions need only a few temporaries. */
#define VM_LOCAL_TEMPS 24u

/* The statements of an N_FUNCTION or N_PROGRAM, in an activation the caller
 * has set up. */
static JSCompletion exec_body(JSCtx *pCtx, JSNode *pNode, JSFrame *pFrame)
{
    if (!pCtx->pDebugHook && !pCtx->bDebugAborted && !pCtx->bException) {
        const JSCode *pCode = js_code_get(pNode);
        if (pCode && pCtx->nEvalDepth <= pCtx->nMaxEvalDepth && pCode->nMaxDepth <= (uint32_t)(pCtx->nMaxEvalDepth - pCtx->nEvalDepth) &&
            (!pCode->nLocals || (pFrame->pScope && pFrame->pScope->pVars->pLayout == pNode->pLayout))) {
            JSVal temps[VM_LOCAL_TEMPS];
            JSVal *T = temps;
            JSCompletion completion = completion_normal();
            VMOut out;
            int nEntry = pCtx->nEvalDepth;
            if (pCode->nTemps > VM_LOCAL_TEMPS) T = (JSVal *)xx_js_malloc(pCode->nTemps * sizeof(JSVal));
            if (vm_run(pCtx, pCode, pFrame, T, 0, 0, nEntry, &out) == VM_RETURN) {
                completion.type = CT_RETURN;
                completion.value = out.value;
            }
            pCtx->nEvalDepth = nEntry;
            if (T != temps) xx_js_free(T);
            return completion;
        }
    }
    return exec_stmt(pCtx, pNode->type == N_FUNCTION ? pNode->b : pNode, pFrame);
}

/* ---------------------------------------------------------------- driver  */

JSVal js_debug_run(JSCtx *pCtx, JSNode *pProgram, size_t nFrame)
{
    JSDebugFrameState *pTarget = debug_frame_at(pCtx, nFrame);
    JSFrame frame;
    JSDebugFrameState debug;
    JSVal result = js_undefined();
    size_t i;

    if (!pTarget) return result;
    frame.pScope = pTarget->pScope;
    frame.thisVal = js_dup(pTarget->thisVal);
    frame.pFunction = pTarget->pFunction;
    frame.pDebug = &debug;
    debug_push(pCtx, &debug, frame.pScope, frame.pFunction, frame.thisVal, pProgram);
    hoist_prepared(pCtx, pProgram->u1.pHoistPlan, pProgram, &frame);
    for (i = 0; i < pProgram->nList && !pCtx->bException && !pCtx->bDebugAborted; i++) {
        JSNode *pStatement = pProgram->ppList[i];
        if (i + 1 == pProgram->nList && pStatement->type == N_EXPRSTMT) result = eval_expr(pCtx, pStatement->a, &frame);
        else {
            JSCompletion completion = exec_stmt(pCtx, pStatement, &frame);
            js_release(pCtx, completion.value);
            if (completion.type != CT_NORMAL) break;
        }
    }
    pCtx->pDebugFrame = debug.pPrevious;
    js_release(pCtx, frame.thisVal);
    return result;
}

size_t js_debug_property_count(JSCtx *pCtx, JSVal object)
{
    size_t i, nCount = 0;
    if (!pCtx || object.tag != JT_OBJ) return 0;
    if (js_is_array(object)) nCount = (size_t)js_array_length(pCtx, object);
    for (i = 0; i < object.u.o->props.nSize; i++) {
        JSProp *pProp = &object.u.o->props.pEntries[i];
        int64_t nIndex;
        if (!pProp->bDeleted && !(js_is_array(object) && js_is_array_index(pProp->pKey, pProp->nKeySize, &nIndex))) nCount++;
    }
    return nCount;
}

int js_debug_property(JSCtx *pCtx, JSVal object, size_t nProperty, char *pName, size_t nNameSize, JSVal *pValue)
{
    size_t i;
    if (pName && nNameSize) pName[0] = 0;
    if (pValue) *pValue = js_undefined();
    if (!pCtx || object.tag != JT_OBJ) return 0;
    if (js_is_array(object)) {
        size_t nLength = (size_t)js_array_length(pCtx, object);
        if (nProperty < nLength) {
            if (pName && nNameSize) xx_rt_snprintf(pName, nNameSize, "%llu", (unsigned long long)nProperty);
            if (pValue) *pValue = js_get_index(pCtx, object, (int64_t)nProperty);
            return 1;
        }
        nProperty -= nLength;
    }
    for (i = 0; i < object.u.o->props.nSize; i++) {
        JSProp *pProp = &object.u.o->props.pEntries[i];
        int64_t nIndex;
        if (pProp->bDeleted || (js_is_array(object) && js_is_array_index(pProp->pKey, pProp->nKeySize, &nIndex))) continue;
        if (nProperty--) continue;
        if (pName && nNameSize) {
            size_t nCopy = pProp->nKeySize < nNameSize - 1 ? pProp->nKeySize : nNameSize - 1;
            xx_rt_memcpy(pName, pProp->pKey, nCopy);
            pName[nCopy] = 0;
        }
        if (pValue) *pValue = js_dup(pProp->value);
        return 1;
    }
    return 0;
}

JSVal js_run_program(JSCtx *pCtx, JSNode *pProgram, JSScope *pScope, JSVal thisVal)
{
    JSFrame frame;
    JSDebugFrameState debug;
    JSCompletion completion;

    frame.pScope = pScope;
    frame.thisVal = thisVal;
    frame.pFunction = NULL;
    frame.pDebug = &debug;
    debug_push(pCtx, &debug, pScope, NULL, thisVal, pProgram);

    hoist_prepared(pCtx, pProgram->u1.pHoistPlan, pProgram, &frame);

    if (pCtx->bException || pCtx->bDebugAborted) {
        pCtx->pDebugFrame = debug.pPrevious;
        js_release(pCtx, thisVal);
        return js_undefined();
    }

    completion = exec_body(pCtx, pProgram, &frame);
    pCtx->pDebugFrame = debug.pPrevious;
    /* The caller hands over one reference to thisVal; nothing kept it. */
    js_release(pCtx, thisVal);

    if (completion.type == CT_RETURN) {
        return completion.value;
    }

    if (completion.type != CT_NORMAL && !pCtx->bException) {
        /* A break or continue outside any loop is a syntax error in the
         * reference engine; silently ending the program hid script typos. */
        js_throw(pCtx, "SyntaxError: illegal %s statement", (completion.type == CT_BREAK) ? "break" : "continue");
    }

    js_release(pCtx, completion.value);

    return js_undefined();
}
