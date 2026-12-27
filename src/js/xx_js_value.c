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

/* js_value.c - values, strings, property maps and objects. */

#include "xx_js_internal.h"
#include "xx_js_ast.h"

/* ----------------------------------------------------------------- pools  */

static const size_t g_jspool_size[JS_POOL_COUNT] = {
    sizeof(JSObj),
    sizeof(JSScope),
    sizeof(JSStr) + JS_STR_INLINE0 + 1,
    sizeof(JSStr) + JS_STR_INLINE1 + 1,
    sizeof(JSStr) + JS_STR_INLINE2 + 1,
    sizeof(JSStr),
    JS_PROPS_INITIAL * sizeof(JSProp),
    JS_PROPS_INITIAL_INDEX * sizeof(int32_t),
    JS_ARRAY_INITIAL * sizeof(JSVal),
};

#if JS_POOL_SLABS
static JS_NOINLINE void *jspool_get_slab(JSCtx *pCtx, size_t nSize)
{
    char *pSlab = (char *)xx_js_malloc(JS_POOL_SLAB_SIZE);
    *(void **)(void *)pSlab = pCtx->pSlabs;
    pCtx->pSlabs = pSlab;
    pCtx->pSlabAt = pSlab + 16 + nSize;
    pCtx->nSlabLeft = JS_POOL_SLAB_SIZE - 16 - nSize;
    return pSlab + 16;
}
#endif

static void *jspool_get(JSCtx *pCtx, int nClass)
{
    void *pBlock = pCtx->pPool[nClass];
    if (pBlock) {
        pCtx->pPool[nClass] = *(void **)pBlock;
        pCtx->nPool[nClass]--;
        return pBlock;
    }
#if JS_POOL_SLABS
    {
        size_t nSize = (g_jspool_size[nClass] + 15u) & ~(size_t)15u;
        if (pCtx->nSlabLeft < nSize) return jspool_get_slab(pCtx, nSize);
        pBlock = pCtx->pSlabAt;
        pCtx->pSlabAt += nSize;
        pCtx->nSlabLeft -= nSize;
        return pBlock;
    }
#else
    return xx_js_malloc(g_jspool_size[nClass]);
#endif
}

void jspool_drop(void *pBlock)
{
#if JS_POOL_SLABS
    (void)pBlock;
#else
    xx_js_free(pBlock);
#endif
}

static void jspool_put(JSCtx *pCtx, int nClass, void *pBlock)
{
    if (pCtx->nPool[nClass] >= JS_POOL_LIMIT) {
        xx_js_free(pBlock);
        return;
    }
    *(void **)pBlock = pCtx->pPool[nClass];
    pCtx->pPool[nClass] = pBlock;
    pCtx->nPool[nClass]++;
}

void jspool_release(JSCtx *pCtx)
{
    int nClass;
#if JS_POOL_SLABS
    while (pCtx->pSlabs) {
        void *pNext = *(void **)pCtx->pSlabs;
        xx_js_free(pCtx->pSlabs);
        pCtx->pSlabs = pNext;
    }
    pCtx->nSlabLeft = 0;
    for (nClass = 0; nClass < JS_POOL_COUNT; nClass++) pCtx->pPool[nClass] = NULL;
#endif
    for (nClass = 0; nClass < JS_POOL_COUNT; nClass++) {
        void *pBlock = pCtx->pPool[nClass];
        while (pBlock) {
            void *pNext = *(void **)pBlock;
            xx_js_free(pBlock);
            pBlock = pNext;
        }
        pCtx->pPool[nClass] = NULL;
        pCtx->nPool[nClass] = 0;
    }
}

/* An array block of the initial capacity comes from the pool, and only such. */
static void jsarray_free_data(JSCtx *pCtx, JSObj *pObj)
{
    if (!pObj->pArrayData) return;
    if (pObj->nArrayCapacity == JS_ARRAY_INITIAL) jspool_put(pCtx, JS_POOL_ARRAY, pObj->pArrayData);
    else xx_js_free(pObj->pArrayData);
}

void jsobj_drop_array(JSObj *pObj)
{
    if (pObj->nArrayCapacity == JS_ARRAY_INITIAL) jspool_drop(pObj->pArrayData);
    else xx_js_free(pObj->pArrayData);
}

/* Most strings are shorter than 32 bytes. From 8 bytes on two loads that may
 * overlap cover the whole range without a loop. */
static inline void js_copy_bytes(char *pTo, const char *pFrom, size_t nSize)
{
#if defined(JS_NEON)
    if (nSize >= 16 && nSize <= 32) {
        uint8x16_t head = vld1q_u8((const uint8_t *)pFrom), tail = vld1q_u8((const uint8_t *)pFrom + nSize - 16);
        vst1q_u8((uint8_t *)pTo, head);
        vst1q_u8((uint8_t *)pTo + nSize - 16, tail);
        return;
    }
    if (nSize >= 8 && nSize < 16) {
        uint8x8_t head = vld1_u8((const uint8_t *)pFrom), tail = vld1_u8((const uint8_t *)pFrom + nSize - 8);
        vst1_u8((uint8_t *)pTo, head);
        vst1_u8((uint8_t *)pTo + nSize - 8, tail);
        return;
    }
#elif defined(JS_SSE2)
    if (nSize >= 16 && nSize <= 32) {
        __m128i head = _mm_loadu_si128((const __m128i *)(const void *)pFrom), tail = _mm_loadu_si128((const __m128i *)(const void *)(pFrom + nSize - 16));
        _mm_storeu_si128((__m128i *)(void *)pTo, head);
        _mm_storeu_si128((__m128i *)(void *)(pTo + nSize - 16), tail);
        return;
    }
    if (nSize >= 8 && nSize < 16) {
        __m128i head = _mm_loadl_epi64((const __m128i *)(const void *)pFrom), tail = _mm_loadl_epi64((const __m128i *)(const void *)(pFrom + nSize - 8));
        _mm_storel_epi64((__m128i *)(void *)pTo, head);
        _mm_storel_epi64((__m128i *)(void *)(pTo + nSize - 8), tail);
        return;
    }
#endif
    if (nSize < 32) {
        size_t i;
        for (i = 0; i < nSize; i++) pTo[i] = pFrom[i];
    } else {
        xx_rt_memcpy(pTo, pFrom, nSize);
    }
}

/* --------------------------------------------------------------- strings  */

/* js_free needs the list to release what a string owns outside its pool
 * block. Only a string with a separate buffer owns anything. */
#if JS_POOL_SLABS
#define JS_STR_LISTED(pStr) (!(pStr)->bInline)
#else
#define JS_STR_LISTED(pStr) 1
#endif

static void jsstr_link(JSCtx *pCtx, JSStr *pStr)
{
    pStr->pPrevAll = NULL;
    pStr->pNextAll = pCtx->pAllStrings;
    if (pCtx->pAllStrings) pCtx->pAllStrings->pPrevAll = pStr;
    pCtx->pAllStrings = pStr;
}

/* Short strings keep their bytes in the header's block. A string that later
 * outgrows it (js_concat_str_assign) moves to a separate buffer; pData is
 * the only way to reach the bytes either way. */
JSStr *jsstr_new(JSCtx *pCtx, const char *pData, size_t nSize)
{
    JSStr *pStr;
    if (!nSize && pCtx->pEmptyStr) return jsstr_ref(pCtx->pEmptyStr);
    if (nSize <= JS_STR_INLINE2) {
        int nClass = nSize <= JS_STR_INLINE0 ? JS_POOL_STR0 : (nSize <= JS_STR_INLINE1 ? JS_POOL_STR1 : JS_POOL_STR2);
        pStr = (JSStr *)jspool_get(pCtx, nClass);
        pStr->bInline = 1;
        pStr->nPoolClass = (uint8_t)nClass;
        pStr->nCapacity = nClass == JS_POOL_STR0 ? JS_STR_INLINE0 : (nClass == JS_POOL_STR1 ? JS_STR_INLINE1 : JS_STR_INLINE2);
        pStr->pData = (char *)(pStr + 1);
    } else {
        pStr = (JSStr *)jspool_get(pCtx, JS_POOL_STRHDR);
        pStr->bInline = 0;
        pStr->nPoolClass = JS_POOL_STRHDR;
        pStr->nCapacity = nSize;
        pStr->pData = (char *)xx_js_malloc(nSize + 1);
    }

    pStr->nRef = 1;
    pStr->bText = 0;
    pStr->nSize = nSize;

    if (nSize && pData) {
        js_copy_bytes(pStr->pData, pData, nSize);
    }

    pStr->pData[nSize] = 0;

    if (JS_STR_LISTED(pStr)) jsstr_link(pCtx, pStr);
    /* A context-owned reference keeps the shared empty string immutable:
     * in-place append's nRef==2 guard cannot mutate this cached value. */
    if (!nSize) pCtx->pEmptyStr = jsstr_ref(pStr);

    return pStr;
}

JSVal js_str_take(JSCtx *pCtx, char *pData, size_t nSize, size_t nCapacity)
{
    JSStr *pStr;
    if (!nSize) {
        xx_js_free(pData);
        return js_str(pCtx, "");
    }
    if (!pData || nCapacity <= nSize) {
        JSVal result = js_strn(pCtx, pData, nSize);
        xx_js_free(pData);
        return result;
    }
    pStr = (JSStr *)jspool_get(pCtx, JS_POOL_STRHDR);
    pStr->bInline = 0;
    pStr->nPoolClass = JS_POOL_STRHDR;
    pStr->nRef = 1;
    pStr->bText = 0;
    pStr->nSize = nSize;
    pStr->nCapacity = nCapacity - 1;
    pStr->pData = pData;
    pData[nSize] = 0;
    jsstr_link(pCtx, pStr);
    return jsval_str(pStr);
}

JSVal js_str_literal(JSCtx *pCtx, const char *pText, size_t nSize)
{
    JSStr *pStr, **ppCached = &pCtx->literalCache[(((uintptr_t)pText >> 3) ^ ((uintptr_t)pText >> 13)) & (JS_LITERAL_CACHE_SIZE - 1)];
    if (!nSize) return js_strn(pCtx, "", 0);
    pStr = *ppCached;
    if (pStr && pStr->pData == pText && pStr->nSize == nSize) {
        pStr->nRef++;
        return jsval_str(pStr);
    }
    jsstr_unref(pCtx, pStr);
    pStr = (JSStr *)jspool_get(pCtx, JS_POOL_STRHDR);
    pStr->nRef = 1;
    pStr->bInline = 1;
    pStr->nPoolClass = JS_POOL_STRHDR;
    /* An ASCII suffix must not change how a binary prefix is indexed. */
    pStr->bText = 0;
    for (size_t i = 0; i < nSize; i++) {
        if ((unsigned char)pText[i] >= 0xC2) {
            pStr->bText = 1;
            break;
        }
    }
    pStr->nSize = nSize;
    pStr->nCapacity = nSize;
    pStr->pData = (char *)pText;
    if (JS_STR_LISTED(pStr)) jsstr_link(pCtx, pStr);
    pStr->nRef = 2;
    *ppCached = pStr;
    return jsval_str(pStr);
}

JSVal js_string_part(JSCtx *pCtx, JSVal text, size_t nOffset, size_t nSize)
{
    JSVal result = js_strn(pCtx, text.u.s->pData + nOffset, nSize);
    if (nSize) result.u.s->bText = text.u.s->bText;
    return result;
}

/* Leave a lone byte intact. In particular, a Latin-1 escape need not be
 * the start of a UTF-8 sequence. */
static uint32_t string_next(const JSStr *pStr, size_t *pnByte)
{
    const unsigned char *p = (const unsigned char *)pStr->pData + *pnByte;
    size_t nLeft = pStr->nSize - *pnByte;
    unsigned i, n;
    uint32_t c = *p;
    (*pnByte)++;
    if (!pStr->bText || c < 0xC2 || c > 0xF4) return c;
    n = c < 0xE0 ? 2 : (c < 0xF0 ? 3 : 4);
    if (nLeft < n) return c;
    c &= 0x7F >> n;
    for (i = 1; i < n; i++) {
        if ((p[i] & 0xC0) != 0x80) return *p;
        c = (c << 6) | (p[i] & 63);
    }
    if ((n == 3 && c < 0x800) || (n == 4 && c < 0x10000) || c > 0x10FFFF) return *p;
    *pnByte += n - 1;
    return c;
}

size_t js_string_next_byte(JSVal text, size_t nByte)
{
    if (nByte >= text.u.s->nSize) return nByte + 1;
    string_next(text.u.s, &nByte);
    return nByte;
}

/* In UTF-16 order supplementary characters begin with a high surrogate,
 * before the BMP characters from U+E000 onwards. */
static uint32_t string_unit(const JSStr *pStr, size_t *pnByte, uint32_t *pLow)
{
    uint32_t c = *pLow;
    if (c) {
        *pLow = 0;
        return c;
    }
    c = string_next(pStr, pnByte);
    if (c < 0x10000) return c;
    *pLow = 0xDC00 + (c & 0x3FF);
    return 0xD800 + ((c - 0x10000) >> 10);
}

int js_string_compare(JSVal left, JSVal right)
{
    JSStr *a = left.u.s, *b = right.u.s;
    size_t i = 0, j = 0;
    uint32_t x = 0, y = 0;
    while ((i < a->nSize || x) && (j < b->nSize || y)) {
        uint32_t u = string_unit(a, &i, &x);
        uint32_t v = string_unit(b, &j, &y);
        if (u != v) return u < v ? -1 : 1;
    }
    return (i < a->nSize || x) ? 1 : ((j < b->nSize || y) ? -1 : 0);
}

JSStr *jsstr_ref(JSStr *pStr)
{
    if (pStr) {
        pStr->nRef++;
    }

    return pStr;
}

void jsstr_unref(JSCtx *pCtx, JSStr *pStr)
{
    if (pStr == NULL) {
        return;
    }

    pStr->nRef--;

    if (pStr->nRef > 0) {
        return;
    }

    if (JS_STR_LISTED(pStr)) {
        if (pStr->pPrevAll) pStr->pPrevAll->pNextAll = pStr->pNextAll;
        else pCtx->pAllStrings = pStr->pNextAll;
        if (pStr->pNextAll) pStr->pNextAll->pPrevAll = pStr->pPrevAll;
    }

    if (!pStr->bInline) xx_js_free(pStr->pData);
    jspool_put(pCtx, pStr->nPoolClass, pStr);
}

/* -------------------------------------------------------------- property  */

void jsprops_init(JSPropMap *pMap)
{
    static const JSPropMap empty = {0};
    *pMap = empty;
}

/* Puts value into an entry: the entry takes over the caller's reference and
 * the previous one is released. A stored object also carries a count of the
 * property maps that hold it, and jsobj_unref refuses to free anything with
 * a map still pointing at it. A caller that releases one time too many then
 * costs a delayed reclamation - the entry lives until the final sweep, as
 * everything did before - instead of leaving a dangling entry behind.     */
void jsprop_store(JSCtx *pCtx, JSProp *pProp, JSVal value)
{
    JSVal old = pProp->value;

    if (value.tag == JT_OBJ) {
        value.u.o->nMapRefs++;
    }

    pProp->value = value;

    if (old.tag == JT_OBJ) {
        old.u.o->nMapRefs--;
    }

    js_release(pCtx, old);
}

/* The initial entry and index tables are recycled per context; every other
 * size is an ordinary allocation. */
static JSProp *jsprops_entries_alloc(JSCtx *pCtx, size_t nCapacity)
{
    if (nCapacity == JS_PROPS_INITIAL) return (JSProp *)jspool_get(pCtx, JS_POOL_ENTRIES);
    return (JSProp *)xx_js_malloc(nCapacity * sizeof(JSProp));
}

static void jsprops_entries_free(JSCtx *pCtx, JSProp *pEntries, size_t nCapacity)
{
    if (!pEntries) return;
    if (nCapacity == JS_PROPS_INITIAL) jspool_put(pCtx, JS_POOL_ENTRIES, pEntries);
    else xx_js_free(pEntries);
}

static JSProp *jsprops_entries_resize(JSCtx *pCtx, JSProp *pEntries, size_t nOldCapacity, size_t nUsed, size_t nCapacity)
{
    JSProp *pNew;
    if (nOldCapacity != JS_PROPS_INITIAL && nCapacity != JS_PROPS_INITIAL) return (JSProp *)xx_js_realloc(pEntries, nCapacity * sizeof(JSProp));
    pNew = jsprops_entries_alloc(pCtx, nCapacity);
    if (nUsed) xx_rt_memcpy(pNew, pEntries, nUsed * sizeof(JSProp));
    jsprops_entries_free(pCtx, pEntries, nOldCapacity);
    return pNew;
}

static int32_t *jsprops_index_alloc(JSCtx *pCtx, size_t nIndexSize)
{
    if (nIndexSize == JS_PROPS_INITIAL_INDEX) return (int32_t *)jspool_get(pCtx, JS_POOL_INDEX);
    return (int32_t *)xx_js_malloc(nIndexSize * sizeof(int32_t));
}

static void jsprops_index_free(JSCtx *pCtx, int32_t *pIndex, size_t nIndexSize)
{
    if (!pIndex) return;
    if (nIndexSize == JS_PROPS_INITIAL_INDEX) jspool_put(pCtx, JS_POOL_INDEX, pIndex);
    else xx_js_free(pIndex);
}

void jsprops_free(JSCtx *pCtx, JSPropMap *pMap)
{
    size_t i = 0;

    for (i = 0; i < pMap->nSize; i++) {
        if (!pMap->pEntries[i].bBorrowedKey) xx_js_free(pMap->pEntries[i].pKey);

        if (!pMap->pEntries[i].bDeleted) {
            if (pMap->pEntries[i].value.tag == JT_OBJ) {
                pMap->pEntries[i].value.u.o->nMapRefs--;
            }

            jsv_release(pCtx, pMap->pEntries[i].value);
        }
    }

    jsprops_entries_free(pCtx, pMap->pEntries, pMap->nCapacity);
    jsprops_index_free(pCtx, pMap->pIndex, pMap->nIndexSize);
    jsprops_init(pMap);
}

/* -1 is empty; -2 is a deleted hash slot. Deleted entries release their
 * key immediately; insertion appends a new entry, preserving key order. */
static void jsprops_rehash(JSCtx *pCtx, JSPropMap *pMap)
{
    size_t nNew = 16, i;
    while (nNew < (pMap->nLive + 1) * 2) nNew *= 2;
    jsprops_index_free(pCtx, pMap->pIndex, pMap->nIndexSize);
    pMap->pIndex = jsprops_index_alloc(pCtx, nNew);
    pMap->nIndexSize = nNew;
    for (i = 0; i < nNew; i++) pMap->pIndex[i] = -1;
    for (i = 0; i < pMap->nSize; i++) {
        size_t nSlot;
        if (pMap->pEntries[i].bDeleted) continue;
        nSlot = pMap->pEntries[i].nHash & (nNew - 1);
        while (pMap->pIndex[nSlot] != -1) nSlot = (nSlot + 1) & (nNew - 1);
        pMap->pIndex[nSlot] = (int32_t)i;
    }
}

/* Compaction invalidates entry pointers. Call only at the end of insertion
 * or public object deletion, after internal JSProp users have finished.
 * for-in and Object.keys use owned key snapshots. */
static void jsprops_compact(JSCtx *pCtx, JSPropMap *pMap)
{
    size_t i, nOut = 0, nNew = 8;
    if (pCtx->pGlobal && pMap == &pCtx->pGlobal->props) js_global_epoch_advance(pCtx);
    for (i = 0; i < pMap->nSize; i++) {
        if (!pMap->pEntries[i].bDeleted) pMap->pEntries[nOut++] = pMap->pEntries[i];
    }
    pMap->nSize = nOut;
    while (nNew < nOut + 1) nNew *= 2;
    if (nNew < pMap->nCapacity) {
        pMap->pEntries = jsprops_entries_resize(pCtx, pMap->pEntries, pMap->nCapacity, nOut, nNew);
        pMap->nCapacity = nNew;
    }
    jsprops_rehash(pCtx, pMap);
}

JSProp *jsprops_find_hashed(JSPropMap *pMap, const char *pKey, size_t nKeySize, uint32_t nHash)
{
    size_t nSlot, nProbe;
    if (!pMap->nIndexSize) return NULL;
    nSlot = nHash & (pMap->nIndexSize - 1);
    for (nProbe = 0; nProbe < pMap->nIndexSize; nProbe++) {
        int32_t nIndex = pMap->pIndex[nSlot];
        if (nIndex == -1) return NULL;
        if (nIndex >= 0) {
            JSProp *pProp = &pMap->pEntries[nIndex];
            if (pProp->nHash == nHash && pProp->nKeySize == nKeySize && jskey_equal(pProp->pKey, pKey, nKeySize)) return pProp;
        }
        nSlot = (nSlot + 1) & (pMap->nIndexSize - 1);
    }
    return NULL;
}

JSProp *jsprops_find(JSPropMap *pMap, const char *pKey, size_t nKeySize)
{
    return pMap->nIndexSize ? jsprops_find_hashed(pMap, pKey, nKeySize, xx_js_hash_str(pKey, nKeySize)) : NULL;
}

static JSProp *jsprops_insert(JSCtx *pCtx, JSPropMap *pMap, const char *pKey, size_t nKeySize, uint32_t nHash, int bBorrowedKey)
{
    size_t nSlot, nProbe, nDeleted = (size_t)-1;
    JSProp *pProp;
    if (pMap->nSize > 32 && pMap->nSize - pMap->nLive > pMap->nLive) jsprops_compact(pCtx, pMap);
    if (!pMap->nIndexSize || (pMap->nLive + 1) * 2 > pMap->nIndexSize) jsprops_rehash(pCtx, pMap);
    nSlot = nHash & (pMap->nIndexSize - 1);
    for (nProbe = 0; nProbe < pMap->nIndexSize; nProbe++) {
        if (pMap->pIndex[nSlot] == -1) break;
        if (pMap->pIndex[nSlot] == -2 && nDeleted == (size_t)-1) nDeleted = nSlot;
        nSlot = (nSlot + 1) & (pMap->nIndexSize - 1);
    }
    if (nDeleted != (size_t)-1) nSlot = nDeleted;
    if (pMap->nSize + 1 > pMap->nCapacity) {
        size_t nNew = pMap->nCapacity ? pMap->nCapacity * 2 : 8;
        pMap->pEntries = pMap->nCapacity ? jsprops_entries_resize(pCtx, pMap->pEntries, pMap->nCapacity, pMap->nSize, nNew) : jsprops_entries_alloc(pCtx, nNew);
        pMap->nCapacity = nNew;
    }
    pProp = &pMap->pEntries[pMap->nSize];
    pProp->pKey = bBorrowedKey ? (char *)pKey : xx_js_strndup(pKey, nKeySize);
    pProp->nKeySize = nKeySize;
    pProp->nHash = nHash;
    pProp->value = js_undefined();
    pProp->bDeleted = pProp->bDontEnum = 0;
    pProp->bBorrowedKey = (uint8_t)bBorrowedKey;
    pProp->bSelf = 0;
    pProp->nArgument = 0;
    pMap->pIndex[nSlot] = (int32_t)pMap->nSize++;
    pMap->nLive++;
    return pProp;
}

static JSProp *jsprops_put_hashed_impl(JSCtx *pCtx, JSPropMap *pMap, const char *pKey, size_t nKeySize, uint32_t nHash, int bBorrowedKey)
{
    JSProp *pProp = jsprops_find_hashed(pMap, pKey, nKeySize, nHash);
    return pProp ? pProp : jsprops_insert(pCtx, pMap, pKey, nKeySize, nHash, bBorrowedKey);
}

static JSProp *jsprops_put_impl(JSCtx *pCtx, JSPropMap *pMap, const char *pKey, size_t nKeySize, int bBorrowedKey)
{
    return jsprops_put_hashed_impl(pCtx, pMap, pKey, nKeySize, xx_js_hash_str(pKey, nKeySize), bBorrowedKey);
}

JSProp *jsprops_put_borrowed_hashed(JSCtx *pCtx, JSPropMap *pMap, const char *pKey, size_t nKeySize, uint32_t nHash)
{
    return jsprops_put_hashed_impl(pCtx, pMap, pKey, nKeySize, nHash, 1);
}

JSProp *jsprops_put(JSCtx *pCtx, JSPropMap *pMap, const char *pKey, size_t nKeySize)
{
    return jsprops_put_impl(pCtx, pMap, pKey, nKeySize, 0);
}

int jsprops_del(JSCtx *pCtx, JSPropMap *pMap, const char *pKey)
{
    size_t nKeySize = xx_rt_strlen(pKey), nSlot, nProbe;
    uint32_t nHash = xx_js_hash_str(pKey, nKeySize);
    if (!pMap->nIndexSize) return 0;
    if (pCtx->pGlobal && pMap == &pCtx->pGlobal->props) js_global_epoch_advance(pCtx);
    nSlot = nHash & (pMap->nIndexSize - 1);
    for (nProbe = 0; nProbe < pMap->nIndexSize; nProbe++) {
        int32_t nIndex = pMap->pIndex[nSlot];
        JSProp *pProp;
        if (nIndex == -1) return 0;
        if (nIndex < 0) {
            nSlot = (nSlot + 1) & (pMap->nIndexSize - 1);
            continue;
        }
        pProp = &pMap->pEntries[nIndex];
        if (pProp->nHash == nHash && pProp->nKeySize == nKeySize && jskey_equal(pProp->pKey, pKey, nKeySize)) {
            jsprop_store(pCtx, pProp, js_undefined());
            if (!pProp->bBorrowedKey) xx_js_free(pProp->pKey);
            pProp->pKey = NULL;
            pProp->bDeleted = 1;
            pMap->pIndex[nSlot] = -2;
            if (!--pMap->nLive) {
                jsprops_entries_free(pCtx, pMap->pEntries, pMap->nCapacity);
                jsprops_index_free(pCtx, pMap->pIndex, pMap->nIndexSize);
                jsprops_init(pMap);
            }
            return 1;
        }
        nSlot = (nSlot + 1) & (pMap->nIndexSize - 1);
    }
    return 0;
}

#define JS_ARRAY_HOLE ((JSTag) - 1)
#define JS_ARRAY_GAP ((JSTag) - 2)
#define JS_IS_ARRAY_HOLE(value) ((int)(value).tag < 0)
#define JS_DENSE_ARRAY_LIMIT 1048576u

static size_t js_index_key(char *pKey, int64_t nIndex);

static void jsarray_store(JSCtx *pCtx, JSVal *pSlot, JSVal value)
{
    JSVal old = *pSlot;
    if (value.tag == JT_OBJ) value.u.o->nMapRefs++;
    *pSlot = value;
    if (old.tag == JT_OBJ) old.u.o->nMapRefs--;
    js_release(pCtx, old);
}

/* Descriptor changes migrate to the general map. Named metadata and sparse
 * trailing indices may coexist with a dense prefix. */
static void jsarray_to_sparse(JSCtx *pCtx, JSObj *pObj)
{
    size_t i;
    JSPropMap old;
    if (pObj->bArraySparse) return;
    old = pObj->props;
    jsprops_init(&pObj->props);
    for (i = 0; i < pObj->nArrayUsed; i++) {
        char key[32];
        size_t nKeySize;
        JSProp *pProp;
        JSVal value = pObj->pArrayData[pObj->nArrayStart + i];
        if (JS_IS_ARRAY_HOLE(value)) continue;
        nKeySize = js_index_key(key, (int64_t)i);
        pProp = jsprops_put(pCtx, &pObj->props, key, nKeySize);
        if (value.tag == JT_OBJ) value.u.o->nMapRefs--;
        jsprop_store(pCtx, pProp, value);
    }
    for (i = 0; i < old.nSize; i++) {
        JSProp *pOld = &old.pEntries[i], *pNew;
        if (pOld->bDeleted) continue;
        pNew = jsprops_put_impl(pCtx, &pObj->props, pOld->pKey, pOld->nKeySize, pOld->bBorrowedKey);
        jsprop_store(pCtx, pNew, js_dup(pOld->value));
        pNew->bDontEnum = pOld->bDontEnum;
    }
    jsprops_free(pCtx, &old);
    jsarray_free_data(pCtx, pObj);
    pObj->pArrayData = NULL;
    pObj->nArrayCapacity = pObj->nArrayUsed = 0;
    pObj->nArrayStart = pObj->nArrayHoles = 0;
    pObj->bArraySparse = 1;
}

/* Growing after an enumerable named/map property would reorder Object.keys
 * relative to the legacy insertion order. Keep those new entries in props;
 * updating the existing prefix still stays dense. Hidden metadata is harmless. */
static int jsarray_can_grow(JSObj *pObj)
{
    size_t i;
    for (i = 0; i < pObj->props.nSize; i++) {
        if (!pObj->props.pEntries[i].bDeleted && !pObj->props.pEntries[i].bDontEnum) return 0;
    }
    return 1;
}

static void jsarray_reserve(JSCtx *pCtx, JSObj *pObj, size_t nNeeded)
{
    size_t nNew;
    if (pObj->nArrayStart + nNeeded <= pObj->nArrayCapacity) return;
    if (pObj->nArrayStart && nNeeded <= pObj->nArrayCapacity) {
        xx_rt_memmove(pObj->pArrayData, pObj->pArrayData + pObj->nArrayStart, pObj->nArrayUsed * sizeof(JSVal));
        pObj->nArrayStart = 0;
        return;
    }
    nNew = pObj->nArrayCapacity ? pObj->nArrayCapacity : JS_ARRAY_INITIAL;
    while (nNew < nNeeded) nNew *= 2;
    if (pObj->nArrayStart) {
        xx_rt_memmove(pObj->pArrayData, pObj->pArrayData + pObj->nArrayStart, pObj->nArrayUsed * sizeof(JSVal));
        pObj->nArrayStart = 0;
    }
    /* Short-lived literals often fit in the initial allocation: only that
     * size comes from the pool. */
    if (!pObj->pArrayData && nNew == JS_ARRAY_INITIAL) pObj->pArrayData = (JSVal *)jspool_get(pCtx, JS_POOL_ARRAY);
    else if (pObj->nArrayCapacity == JS_ARRAY_INITIAL) {
        JSVal *pData = (JSVal *)xx_js_malloc(nNew * sizeof(JSVal));
        xx_rt_memcpy(pData, pObj->pArrayData, pObj->nArrayUsed * sizeof(JSVal));
        jspool_put(pCtx, JS_POOL_ARRAY, pObj->pArrayData);
        pObj->pArrayData = pData;
    } else pObj->pArrayData = (JSVal *)xx_js_realloc(pObj->pArrayData, nNew * sizeof(JSVal));
    /* Both growing writes and unshift initialize every slot they expose. */
    pObj->nArrayCapacity = nNew;
}

/* Initialize a numeric prefix of a fresh literal. Use the same first
 * allocation as jsarray_put_dense and stop before any evaluated element. */
size_t js_array_init_numbers(JSCtx *pCtx, JSObj *pArray, JSNode *pLiteral)
{
    size_t i = 0;
    JSVal *pData = (JSVal *)jspool_get(pCtx, JS_POOL_ARRAY);
    do {
        pData[i] = jsv_num(pLiteral->ppList[i]->nNum);
        i++;
    } while (i < JS_ARRAY_INITIAL && i < pLiteral->nList && pLiteral->ppList[i] && pLiteral->ppList[i]->type == N_NUM);
    pArray->pArrayData = pData;
    pArray->nArrayCapacity = JS_ARRAY_INITIAL;
    pArray->nArrayUsed = i;
    pArray->nArrayLen = (int64_t)i;
    return i;
}

static int jsarray_put_dense(JSCtx *pCtx, JSObj *pObj, int64_t nIndex, JSVal value)
{
    size_t i, nSlot;
    int bNew = (uint64_t)nIndex >= pObj->nArrayUsed;
    if (pObj->bArraySparse || nIndex < 0 || nIndex >= JS_DENSE_ARRAY_LIMIT) return 0;
    /* A contiguous append with no map entries needs neither a temporary
     * hole nor a decimal key to check for a descriptor. */
    if ((uint64_t)nIndex == pObj->nArrayUsed && !pObj->props.nLive) {
        if (pObj->nArrayStart + pObj->nArrayUsed == pObj->nArrayCapacity) jsarray_reserve(pCtx, pObj, pObj->nArrayUsed + 1);
        return jsarray_append_reserved(pObj, nIndex, value);
    }
    if ((uint64_t)nIndex >= pObj->nArrayUsed) {
        /* Bound hole allocations and retain old ordering of arbitrary sparse
         * writes. A hole in a freshly built array can grow by at most 64. */
        if ((uint64_t)nIndex > pObj->nArrayUsed + 64 || !jsarray_can_grow(pObj)) return 0;
        jsarray_reserve(pCtx, pObj, (size_t)nIndex + 1);
        for (i = pObj->nArrayUsed; i <= (size_t)nIndex; i++) {
            pObj->pArrayData[pObj->nArrayStart + i] = js_undefined();
            pObj->pArrayData[pObj->nArrayStart + i].tag = JS_ARRAY_GAP;
        }
        pObj->pArrayData[pObj->nArrayStart + nIndex].tag = JS_ARRAY_HOLE;
        pObj->nArrayHoles += (size_t)nIndex + 1 - pObj->nArrayUsed;
        pObj->nArrayUsed = (size_t)nIndex + 1;
    }
    nSlot = pObj->nArrayStart + (size_t)nIndex;
    if (pObj->pArrayData[nSlot].tag == JS_ARRAY_GAP || (!bNew && pObj->bArrayMapOrder && JS_IS_ARRAY_HOLE(pObj->pArrayData[nSlot]))) return 0;
    if (pObj->pArrayData[nSlot].tag == JS_ARRAY_HOLE) {
        /* A hidden descriptor or a previously sparse entry may own this key. */
        char key[32];
        size_t nKeySize = js_index_key(key, nIndex);
        if (jsprops_find(&pObj->props, key, nKeySize)) return 0;
        if (!jsarray_can_grow(pObj)) return 0;
        pObj->nArrayHoles--;
    }
    jsarray_store(pCtx, &pObj->pArrayData[nSlot], value);
    if (nIndex >= pObj->nArrayLen) pObj->nArrayLen = nIndex + 1;
    return 1;
}

int js_array_shift_dense(JSCtx *pCtx, JSObj *pObj, JSVal *pResult)
{
    JSVal value;
    (void)pCtx;
    if (pObj->cls != JCLASS_ARRAY || pObj->bArraySparse || pObj->nArrayHoles || (uint64_t)pObj->nArrayLen != pObj->nArrayUsed) return 0;
    if (!pObj->nArrayUsed) {
        *pResult = js_undefined();
        return 1;
    }
    value = pObj->pArrayData[pObj->nArrayStart];
    if (value.tag == JT_OBJ) value.u.o->nMapRefs--;
    pObj->pArrayData[pObj->nArrayStart].tag = JS_ARRAY_HOLE;
    pObj->nArrayStart++;
    pObj->nArrayUsed--;
    pObj->nArrayLen--;
    if (!pObj->nArrayUsed) pObj->nArrayStart = 0;
    *pResult = value;
    return 1;
}

int js_array_unshift_dense(JSCtx *pCtx, JSObj *pObj, int nArgc, JSVal *pArgv)
{
    size_t i, nTotal;
    if (pObj->cls != JCLASS_ARRAY || pObj->bArraySparse || pObj->nArrayHoles || nArgc < 0 || (uint64_t)pObj->nArrayLen != pObj->nArrayUsed ||
        (size_t)nArgc > JS_DENSE_ARRAY_LIMIT - pObj->nArrayUsed)
        return 0;
    if (!nArgc) return 1;
    /* Named keys must remain between the old prefix and subsequent entries. */
    if (!jsarray_can_grow(pObj)) return 0;
    nTotal = pObj->nArrayUsed + (size_t)nArgc;
    if (pObj->nArrayStart >= (size_t)nArgc) pObj->nArrayStart -= (size_t)nArgc;
    else {
        jsarray_reserve(pCtx, pObj, nTotal);
        xx_rt_memmove(pObj->pArrayData + pObj->nArrayStart + nArgc, pObj->pArrayData + pObj->nArrayStart, pObj->nArrayUsed * sizeof(JSVal));
    }
    for (i = 0; i < (size_t)nArgc; i++) {
        JSVal value = js_dup(pArgv[i]);
        if (value.tag == JT_OBJ) value.u.o->nMapRefs++;
        pObj->pArrayData[pObj->nArrayStart + i] = value;
    }
    pObj->nArrayUsed = nTotal;
    pObj->nArrayLen = (int64_t)nTotal;
    return 1;
}

/* --------------------------------------------------------------- objects  */

/* All-zero images: a structure assignment clears a recycled block without
 * going through the dispatching xx_rt_memset. */
static const JSObj g_jsobj_zero = {0};
static const JSScope g_jsscope_zero = {0};

JSObj *jsobj_new(JSCtx *pCtx, JSClass cls, JSObj *pProto)
{
    JSObj *pObj = (JSObj *)jspool_get(pCtx, JS_POOL_OBJ);

    *pObj = g_jsobj_zero;
    pObj->nRef = 1;
    pObj->cls = cls;
    pObj->pProto = pProto ? jsobj_ref(pProto) : NULL;
    pObj->bExtensible = 1;
    /* g_jsobj_zero already provides an empty map and undefined values. */
    pObj->pNextAll = pCtx->pAllObjects;

    if (pCtx->pAllObjects) {
        pCtx->pAllObjects->pPrevAll = pObj;
    }

    pCtx->pAllObjects = pObj;

    return pObj;
}

JSObj *jsobj_ref(JSObj *pObj)
{
    if (pObj) {
        pObj->nRef++;
    }

    return pObj;
}

/* Deepest chain of nested frees; anything below is handed to the final
 * sweep rather than risking the native stack on a long object chain.     */
#define JS_MAX_FREE_DEPTH 96

void jsobj_unref(JSCtx *pCtx, JSObj *pObj)
{
    int i = 0;

    if (pObj == NULL) {
        return;
    }

    pObj->nRef--;

    /* A script constructor and its otherwise unreferenced prototype form
     * a small, identifiable cycle. Both incoming references must be exactly
     * the two property links checked below; external aliases or additional
     * cycles make the counts larger and keep the general final sweep path.
     * Hold the function while removing constructor so recursive unref cannot
     * reclaim it before this frame has finished. */
    if (pObj->nRef == 1 && pObj->nMapRefs == 1 && pObj->cls == JCLASS_FUNCTION && !pObj->bSweeping && pCtx->nFreeDepth < JS_MAX_FREE_DEPTH) {
        JSProp *pPrototype = jsprops_find(&pObj->props, "prototype", 9);
        JSObj *pProto = pPrototype && pPrototype->value.tag == JT_OBJ ? pPrototype->value.u.o : NULL;
        if (pProto && pProto != pObj && pProto->nRef == 1 && pProto->nMapRefs == 1 && !pProto->bSweeping) {
            JSProp *pConstructor = jsprops_find(&pProto->props, "constructor", 11);
            if (pConstructor && pConstructor->value.tag == JT_OBJ && pConstructor->value.u.o == pObj) {
                jsobj_ref(pObj);
                jsprops_del(pCtx, &pProto->props, "constructor");
                jsobj_unref(pCtx, pObj);
                return;
            }
        }
    }

    if (pObj->nRef > 0) {
        return;
    }

    /* Objects that take part in a reference cycle - a closure and its scope,
     * a constructor and its prototype - never reach zero and are reclaimed
     * by the final sweep in js_free. Everything else goes now.            */
    if (pObj->bSweeping || (pObj->nMapRefs > 0) || (pCtx->nFreeDepth >= JS_MAX_FREE_DEPTH)) {
        return;
    }

    pObj->bSweeping = 1;

    if (pObj->pPrevAll) {
        pObj->pPrevAll->pNextAll = pObj->pNextAll;
    } else {
        pCtx->pAllObjects = pObj->pNextAll;
    }

    if (pObj->pNextAll) {
        pObj->pNextAll->pPrevAll = pObj->pPrevAll;
    }

    pCtx->nFreeDepth++;

    if (pObj->props.pEntries || pObj->props.pIndex) jsprops_free(pCtx, &pObj->props);
    if (pObj->pArrayData) {
        size_t j;
        for (j = 0; j < pObj->nArrayUsed; j++) {
            JSVal item = pObj->pArrayData[pObj->nArrayStart + j];
            if (item.tag == JT_OBJ) item.u.o->nMapRefs--;
            jsv_release(pCtx, item);
        }
        jsarray_free_data(pCtx, pObj);
    }
    if (pObj->pProto) jsv_release(pCtx, jsval_obj(pObj->pProto));
    if (pObj->pBoundTarget) jsobj_unref(pCtx, pObj->pBoundTarget);
    if (pObj->pScope) jsscope_unref(pCtx, pObj->pScope);
    js_release(pCtx, pObj->primitive);
    js_release(pCtx, pObj->boundThis);

    for (i = 0; i < pObj->nBoundArgs; i++) {
        js_release(pCtx, pObj->pBoundArgs[i]);
    }

    pCtx->nFreeDepth--;

    if (pObj->pUint32Data) xx_js_free(pObj->pUint32Data);
    if (pObj->pBoundArgs) xx_js_free(pObj->pBoundArgs);
    if (!pObj->bBorrowedFnName && pObj->pFnName) xx_js_free(pObj->pFnName);

    if (pObj->pRegExp) {
        xx_regex_free(pObj->pRegExp);
    }

    jspool_put(pCtx, JS_POOL_OBJ, pObj);
}

JSScope *jsscope_new(JSCtx *pCtx, JSScope *pParent)
{
    JSScope *pScope = (JSScope *)jspool_get(pCtx, JS_POOL_SCOPE);

    *pScope = g_jsscope_zero;
    pScope->nRef = 1;
    pScope->pVars = jsobj_new(pCtx, JCLASS_SCOPE, NULL);
    pScope->pParent = pParent ? jsscope_ref(pParent) : NULL;

    pScope->pPrevAll = NULL;
    pScope->pNextAll = pCtx->pAllScopes;

    if (pCtx->pAllScopes) {
        pCtx->pAllScopes->pPrevAll = pScope;
    }

    pCtx->pAllScopes = pScope;

    return pScope;
}

JSScope *jsscope_new_layout(JSCtx *pCtx, JSScope *pParent, const JSScopeLayout *pLayout)
{
    JSScope *pScope = jsscope_new(pCtx, pParent);
    JSObj *pVars = pScope->pVars;

    if (pLayout->nCount) {
        size_t i;

        pVars->props.pEntries = jsprops_entries_alloc(pCtx, pLayout->nCapacity);
        pVars->props.pIndex = jsprops_index_alloc(pCtx, pLayout->nIndexSize);
        for (i = 0; i < pLayout->nCount; i++) pVars->props.pEntries[i] = pLayout->pEntries[i];
        for (i = 0; i < pLayout->nIndexSize; i++) pVars->props.pIndex[i] = pLayout->pIndex[i];
        pVars->props.nSize = pVars->props.nLive = pLayout->nCount;
        pVars->props.nCapacity = pLayout->nCapacity;
        pVars->props.nIndexSize = pLayout->nIndexSize;
    }

    pVars->pLayout = pLayout;

    return pScope;
}

JSScope *jsscope_ref(JSScope *pScope)
{
    if (pScope) {
        pScope->nRef++;
    }

    return pScope;
}

void jsscope_unref(JSCtx *pCtx, JSScope *pScope)
{
    if (pScope == NULL) {
        return;
    }

    pScope->nRef--;
    if (pScope->bSweeping) return;

    if (pScope->nRef > 0) {
        return;
    }

    if (pCtx->nFreeDepth >= JS_MAX_FREE_DEPTH) {
        return;
    }

    if (pScope->pPrevAll) {
        pScope->pPrevAll->pNextAll = pScope->pNextAll;
    } else {
        pCtx->pAllScopes = pScope->pNextAll;
    }

    if (pScope->pNextAll) {
        pScope->pNextAll->pPrevAll = pScope->pPrevAll;
    }

    pCtx->nFreeDepth++;
    jsobj_unref(pCtx, pScope->pVars);
    jsscope_unref(pCtx, pScope->pParent);
    pCtx->nFreeDepth--;

    jspool_put(pCtx, JS_POOL_SCOPE, pScope);
}

/* Trial deletion runs only after an interpreted frame relinquishes its scope.
 * Subtract references from the candidate graph, then mark nodes with external
 * references and everything they retain. Context roots and ancestor scopes
 * are boundaries; references to them are released if a child cycle dies.
 * This does not infer escape from source syntax or particular refcounts. */
typedef struct {
    void *pNode;
    int bScope;
} JSGCNode;

typedef struct {
    JSCtx *pCtx;
    JSScope *pBoundary;
    JSGCNode *pNodes;
    size_t nSize, nCapacity, nEdges;
    int bOverflow;
} JSGCTrial;

#define JS_GC_CANDIDATE 1
#define JS_GC_MARKED 2
#define JS_GC_MAX_NODES 65536u
#define JS_GC_MAX_EDGES 1048576u

static int jsgc_object_boundary(JSCtx *pCtx, JSObj *pObj)
{
    return pObj == pCtx->pGlobal || pObj == pCtx->pObjectProto || pObj == pCtx->pFunctionProto || pObj == pCtx->pArrayProto || pObj == pCtx->pUint32ArrayProto ||
           pObj == pCtx->pStringProto || pObj == pCtx->pNumberProto || pObj == pCtx->pBooleanProto || pObj == pCtx->pRegExpProto || pObj == pCtx->pErrorProto;
}

static void jsgc_add(JSGCTrial *pTrial, void *pNode, int bScope)
{
    uint8_t *pState;
    if (!pNode || pTrial->bOverflow) return;
    if (bScope) {
        JSScope *pScope = (JSScope *)pNode, *pAncestor;
        if (pScope == pTrial->pCtx->pGlobalScope || pScope->bSweeping) return;
        for (pAncestor = pTrial->pBoundary; pAncestor; pAncestor = pAncestor->pParent)
            if (pScope == pAncestor) return;
        pState = &pScope->bGCState;
    } else {
        JSObj *pObj = (JSObj *)pNode;
        if (pObj->bSweeping || jsgc_object_boundary(pTrial->pCtx, pObj)) return;
        pState = &pObj->bGCState;
    }
    if (*pState & JS_GC_CANDIDATE) return;
    if (pTrial->nSize >= JS_GC_MAX_NODES) {
        pTrial->bOverflow = 1;
        return;
    }
    if (pTrial->nSize == pTrial->nCapacity) {
        pTrial->nCapacity = pTrial->nCapacity ? pTrial->nCapacity * 2 : 16;
        pTrial->pNodes = (JSGCNode *)xx_js_realloc(pTrial->pNodes, pTrial->nCapacity * sizeof(JSGCNode));
    }
    *pState = JS_GC_CANDIDATE;
    pTrial->pNodes[pTrial->nSize].pNode = pNode;
    pTrial->pNodes[pTrial->nSize++].bScope = bScope;
    if (bScope) ((JSScope *)pNode)->nGCRef = ((JSScope *)pNode)->nRef;
    else ((JSObj *)pNode)->nGCRef = ((JSObj *)pNode)->nRef;
}

/* phase 0 discovers edges; phase 1 subtracts internal edges; phase 2 marks
 * reachability. A negative residual count conservatively becomes a root. */
static void jsgc_edge(JSGCTrial *pTrial, void *pNode, int bScope, int nPhase)
{
    uint8_t *pState;
    int32_t *pRef;
    if (!pNode || pTrial->bOverflow) return;
    if (++pTrial->nEdges > JS_GC_MAX_EDGES) {
        pTrial->bOverflow = 1;
        return;
    }
    if (!nPhase) {
        jsgc_add(pTrial, pNode, bScope);
        return;
    }
    pState = bScope ? &((JSScope *)pNode)->bGCState : &((JSObj *)pNode)->bGCState;
    if (!(*pState & JS_GC_CANDIDATE)) return;
    pRef = bScope ? &((JSScope *)pNode)->nGCRef : &((JSObj *)pNode)->nGCRef;
    if (nPhase == 1) (*pRef)--;
    else *pState |= JS_GC_MARKED;
}

static void jsgc_edges(JSGCTrial *pTrial, JSGCNode node, int nPhase)
{
    size_t i;
    if (node.bScope) {
        JSScope *pScope = (JSScope *)node.pNode;
        jsgc_edge(pTrial, pScope->pVars, 0, nPhase);
        jsgc_edge(pTrial, pScope->pParent, 1, nPhase);
    } else {
        JSObj *pObj = (JSObj *)node.pNode;
        jsgc_edge(pTrial, pObj->pProto, 0, nPhase);
        jsgc_edge(pTrial, pObj->pBoundTarget, 0, nPhase);
        jsgc_edge(pTrial, pObj->pScope, 1, nPhase);
        if (pObj->primitive.tag == JT_OBJ) jsgc_edge(pTrial, pObj->primitive.u.o, 0, nPhase);
        if (pObj->boundThis.tag == JT_OBJ) jsgc_edge(pTrial, pObj->boundThis.u.o, 0, nPhase);
        for (i = 0; i < (size_t)pObj->nBoundArgs; i++)
            if (pObj->pBoundArgs[i].tag == JT_OBJ) jsgc_edge(pTrial, pObj->pBoundArgs[i].u.o, 0, nPhase);
        for (i = 0; i < pObj->props.nSize; i++) {
            JSProp *pProp = &pObj->props.pEntries[i];
            if (!pProp->bDeleted && pProp->value.tag == JT_OBJ) jsgc_edge(pTrial, pProp->value.u.o, 0, nPhase);
        }
        for (i = 0; i < pObj->nArrayUsed; i++) {
            JSVal value = pObj->pArrayData[pObj->nArrayStart + i];
            if (value.tag == JT_OBJ) jsgc_edge(pTrial, value.u.o, 0, nPhase);
        }
    }
}

static void jsscope_collect_cycle(JSCtx *pCtx, JSScope *pScope)
{
    JSGCTrial trial;
    size_t i;
    int bChanged;
    if (pCtx->bCollectingCycles || pCtx->nFreeDepth >= JS_MAX_FREE_DEPTH) return;
    xx_rt_memset(&trial, 0, sizeof(trial));
    trial.pCtx = pCtx;
    trial.pBoundary = pScope->pParent;
    pCtx->bCollectingCycles = 1;
    jsgc_add(&trial, pScope, 1);
    for (i = 0; i < trial.nSize && !trial.bOverflow; i++) jsgc_edges(&trial, trial.pNodes[i], 0);
    for (i = 0; i < trial.nSize && !trial.bOverflow; i++) jsgc_edges(&trial, trial.pNodes[i], 1);
    for (i = 0; i < trial.nSize; i++) {
        JSGCNode node = trial.pNodes[i];
        int32_t nRef = node.bScope ? ((JSScope *)node.pNode)->nGCRef : ((JSObj *)node.pNode)->nGCRef;
        if (nRef != 0) {
            if (node.bScope) ((JSScope *)node.pNode)->bGCState |= JS_GC_MARKED;
            else ((JSObj *)node.pNode)->bGCState |= JS_GC_MARKED;
        }
    }
    /* Iterative fixed point keeps the native stack bounded. Each edge is
     * visited once after its source first becomes marked. */
    do {
        bChanged = 0;
        for (i = 0; i < trial.nSize && !trial.bOverflow; i++) {
            JSGCNode node = trial.pNodes[i];
            if (++trial.nEdges > JS_GC_MAX_EDGES) {
                trial.bOverflow = 1;
                break;
            }
            uint8_t *pState = node.bScope ? &((JSScope *)node.pNode)->bGCState : &((JSObj *)node.pNode)->bGCState;
            if ((*pState & (JS_GC_MARKED | 4)) == JS_GC_MARKED) {
                *pState |= 4;
                jsgc_edges(&trial, node, 2);
                bChanged = 1;
            }
        }
    } while (bChanged && !trial.bOverflow);
    if (trial.bOverflow) {
        for (i = 0; i < trial.nSize; i++) {
            if (trial.pNodes[i].bScope) ((JSScope *)trial.pNodes[i].pNode)->bGCState = 0;
            else ((JSObj *)trial.pNodes[i].pNode)->bGCState = 0;
        }
        xx_js_free(trial.pNodes);
        pCtx->bCollectingCycles = 0;
        return;
    }
    /* Hold all survivors before releasing any graph edge. Garbage headers
     * remain alive and bSweeping throughout the complete release phase. */
    for (i = 0; i < trial.nSize; i++) {
        JSGCNode node = trial.pNodes[i];
        if (node.bScope) {
            JSScope *p = (JSScope *)node.pNode;
            if (p->bGCState & JS_GC_MARKED) {
                jsscope_ref(p);
                p->bGCState = JS_GC_MARKED;
            } else {
                p->bSweeping = 1;
                if (p->pPrevAll) p->pPrevAll->pNextAll = p->pNextAll;
                else pCtx->pAllScopes = p->pNextAll;
                if (p->pNextAll) p->pNextAll->pPrevAll = p->pPrevAll;
            }
        } else {
            JSObj *p = (JSObj *)node.pNode;
            if (p->bGCState & JS_GC_MARKED) {
                jsobj_ref(p);
                p->bGCState = JS_GC_MARKED;
            } else {
                p->bSweeping = 1;
                if (p->pPrevAll) p->pPrevAll->pNextAll = p->pNextAll;
                else pCtx->pAllObjects = p->pNextAll;
                if (p->pNextAll) p->pNextAll->pPrevAll = p->pPrevAll;
            }
        }
    }
    for (i = 0; i < trial.nSize; i++) {
        JSGCNode node = trial.pNodes[i];
        if (node.bScope) {
            JSScope *p = (JSScope *)node.pNode;
            if (!(p->bGCState & JS_GC_MARKED)) {
                jsobj_unref(pCtx, p->pVars);
                jsscope_unref(pCtx, p->pParent);
            }
        } else {
            JSObj *p = (JSObj *)node.pNode;
            size_t j;
            if (p->bGCState & JS_GC_MARKED) continue;
            jsprops_free(pCtx, &p->props);
            for (j = 0; j < p->nArrayUsed; j++) {
                JSVal value = p->pArrayData[p->nArrayStart + j];
                if (value.tag == JT_OBJ) value.u.o->nMapRefs--;
                js_release(pCtx, value);
            }
            jsobj_unref(pCtx, p->pProto);
            jsobj_unref(pCtx, p->pBoundTarget);
            jsscope_unref(pCtx, p->pScope);
            js_release(pCtx, p->primitive);
            js_release(pCtx, p->boundThis);
            for (j = 0; j < (size_t)p->nBoundArgs; j++) js_release(pCtx, p->pBoundArgs[j]);
        }
    }
    for (i = 0; i < trial.nSize; i++) {
        JSGCNode node = trial.pNodes[i];
        if (node.bScope) {
            JSScope *p = (JSScope *)node.pNode;
            if (!(p->bGCState & JS_GC_MARKED)) {
                jspool_put(pCtx, JS_POOL_SCOPE, p);
                trial.pNodes[i].bScope = -1;
            } else trial.pNodes[i].bScope = 2;
        } else {
            JSObj *p = (JSObj *)node.pNode;
            if (!(p->bGCState & JS_GC_MARKED)) {
                jsarray_free_data(pCtx, p);
                xx_js_free(p->pUint32Data);
                xx_js_free(p->pBoundArgs);
                if (!p->bBorrowedFnName) xx_js_free(p->pFnName);
                if (p->pRegExp) xx_regex_free(p->pRegExp);
                jspool_put(pCtx, JS_POOL_OBJ, p);
                trial.pNodes[i].bScope = -1;
            } else trial.pNodes[i].bScope = 3;
        }
    }
    /* Every remaining entry has its own hold, so releasing earlier entries
     * cannot invalidate a later survivor before its flag is reset. */
    for (i = 0; i < trial.nSize; i++) {
        JSGCNode node = trial.pNodes[i];
        /* Freed candidate addresses must not be dereferenced: save survivor
         * identity in the vector before physical reclamation (below). */
        if (node.bScope == 2) {
            JSScope *p = (JSScope *)node.pNode;
            p->bGCState = 0;
            jsscope_unref(pCtx, p);
        } else if (node.bScope == 3) {
            JSObj *p = (JSObj *)node.pNode;
            p->bGCState = 0;
            jsobj_unref(pCtx, p);
        }
    }
    xx_js_free(trial.pNodes);
    pCtx->bCollectingCycles = 0;
}

void jsscope_close(JSCtx *pCtx, JSScope *pScope)
{
    int bRetained = pScope && pScope->nRef > 1;
    jsscope_unref(pCtx, pScope);
    if (bRetained) jsscope_collect_cycle(pCtx, pScope);
}

/* ---------------------------------------------------------------- values  */

JSVal js_undefined(void)
{
    JSVal value;

    value.tag = JT_UNDEF;
    value.u.n = 0;

    return value;
}

JSVal js_null(void)
{
    JSVal value;

    value.tag = JT_NULL;
    value.u.n = 0;

    return value;
}

JSVal js_bool(int bValue)
{
    JSVal value;

    value.tag = JT_BOOL;
    value.u.b = bValue ? 1 : 0;

    return value;
}

JSVal js_num(double nValue)
{
    JSVal value;

    value.tag = JT_NUM;
    value.u.n = nValue;

    return value;
}

JSVal js_int(int64_t nValue)
{
    return js_num((double)nValue);
}

JSVal jsval_obj(JSObj *pObj)
{
    JSVal value;

    value.tag = JT_OBJ;
    value.u.o = pObj;

    return value;
}

JSVal jsval_str(JSStr *pStr)
{
    JSVal value;

    value.tag = JT_STR;
    value.u.s = pStr;

    return value;
}

JSVal js_str(JSCtx *pCtx, const char *pString)
{
    return js_strn(pCtx, pString, pString ? xx_rt_strlen(pString) : 0);
}

JSVal js_strn(JSCtx *pCtx, const char *pString, size_t nSize)
{
    return jsval_str(jsstr_new(pCtx, pString, nSize));
}

JSVal js_dup(JSVal value)
{
    if (value.tag == JT_STR) {
        jsstr_ref(value.u.s);
    } else if (value.tag == JT_OBJ) {
        jsobj_ref(value.u.o);
    }

    return value;
}

void js_release(JSCtx *pCtx, JSVal value)
{
    if (value.tag == JT_STR) {
        jsstr_unref(pCtx, value.u.s);
    } else if (value.tag == JT_OBJ) {
        jsobj_unref(pCtx, value.u.o);
    }
}

int js_is_undefined(JSVal value)
{
    return (value.tag == JT_UNDEF) ? 1 : 0;
}

int js_is_array(JSVal value)
{
    return value.tag == JT_OBJ && value.u.o->cls == JCLASS_ARRAY;
}

int js_is_callable(JSVal value)
{
    if (value.tag != JT_OBJ) {
        return 0;
    }

    return ((value.u.o->cls == JCLASS_FUNCTION) || (value.u.o->cls == JCLASS_NATIVE)) ? 1 : 0;
}

const char *js_str_data(JSVal value)
{
    if (value.tag == JT_STR) {
        return value.u.s->pData;
    }

    return "";
}

size_t js_str_len(JSVal value)
{
    if (value.tag == JT_STR) {
        return value.u.s->nSize;
    }

    return 0;
}

/* ------------------------------------------------------------ conversion  */

int js_is_array_index(const char *pKey, size_t nKeySize, int64_t *pnIndex)
{
    size_t i = 0;
    int64_t nValue = 0;
    int bNegative = 0;

    if (nKeySize == 0) {
        return 0;
    }

    if (pKey[0] == '-') {
        bNegative = 1;
        i = 1;

        if (nKeySize == 1) {
            return 0;
        }
    }

    for (; i < nKeySize; i++) {
        if ((pKey[i] < '0') || (pKey[i] > '9')) {
            return 0;
        }

        nValue = nValue * 10 + (pKey[i] - '0');

        if (nValue >= 0xFFFFFFFFll) {
            return 0;
        }
    }

    /* Reject "01" style keys - they are ordinary property names. */
    if ((nKeySize > (size_t)(bNegative ? 2 : 1)) && (pKey[bNegative ? 1 : 0] == '0')) {
        return 0;
    }

    if (pnIndex) {
        *pnIndex = bNegative ? -nValue : nValue;
    }

    return bNegative ? 0 : 1;
}

/* Read the integer prefix once. For power-of-two bases keep two extra
 * bits and fold all remaining nonzero bits into the low bit, so the final
 * conversion to double rounds only once. */
double js_parse_digits(const char *pData, size_t nSize, int nRadix, size_t *pnUsed)
{
    size_t i;
    uint64_t nTop = 0;
    double nScale = 1;
    double nResult = 0;
    int bBinary = !(nRadix & (nRadix - 1));

    for (i = 0; i < nSize; i++) {
        int nDigit;
        char nChar = pData[i];
        if (nChar >= '0' && nChar <= '9') nDigit = nChar - '0';
        else if (nChar >= 'a' && nChar <= 'z') nDigit = nChar - 'a' + 10;
        else if (nChar >= 'A' && nChar <= 'Z') nDigit = nChar - 'A' + 10;
        else break;
        if (nDigit >= nRadix) break;

        if (!bBinary) {
            nResult = nResult * nRadix + nDigit;
        } else if (nTop < (1ULL << 54)) {
            nTop = nTop * nRadix + nDigit;
        } else {
            if (nDigit) nTop |= 1;
            nScale *= nRadix;
        }
    }

    if (pnUsed) *pnUsed = i;
    if (!i) return xx_rt_nan();
    if (bBinary) return (double)nTop * nScale;
    if (nRadix == 10 && i > 15) {
        char *pCopy = xx_js_strndup(pData, i);
        nResult = xx_rt_strtod(pCopy, NULL);
        xx_js_free(pCopy);
    }
    return nResult;
}

double js_string_to_number(const char *pData, size_t nSize)
{
    size_t nStart = js_skip_number_space(pData, nSize);
    size_t nUsed;
    double nResult;

    if (nStart == nSize) return 0;
    pData += nStart;
    nSize -= nStart;

    if (nSize >= 2 && pData[0] == '0' && (pData[1] == 'x' || pData[1] == 'X')) {
        nResult = js_parse_digits(pData + 2, nSize - 2, 16, &nUsed);
        nUsed += 2;
    } else {
        const char *pEnd;
        char *pCopy = xx_js_strndup(pData, nSize);
        nResult = xx_rt_strtod(pCopy, &pEnd);
        nUsed = (size_t)(pEnd - pCopy);
        xx_js_free(pCopy);
    }

    if (!nUsed || js_skip_number_space(pData + nUsed, nSize - nUsed) != nSize - nUsed) return xx_rt_nan();
    return nResult;
}

JSVal js_to_primitive(JSCtx *pCtx, JSVal value, int bPreferString)
{
    static const char *pOrderString[2] = {"toString", "valueOf"};
    static const char *pOrderNumber[2] = {"valueOf", "toString"};
    const char **ppOrder = bPreferString ? pOrderString : pOrderNumber;
    int i = 0;

    if (value.tag != JT_OBJ) {
        return js_dup(value);
    }

    for (i = 0; i < 2; i++) {
        JSVal fn = jsobj_get(pCtx, value.u.o, ppOrder[i], xx_rt_strlen(ppOrder[i]));

        if (js_is_callable(fn)) {
            JSVal result = js_call(pCtx, fn, value, 0, NULL);

            js_release(pCtx, fn);

            if (pCtx->bException) {
                js_release(pCtx, result);
                return js_undefined();
            }

            if (result.tag != JT_OBJ) {
                return result;
            }

            js_release(pCtx, result);
        } else {
            js_release(pCtx, fn);
        }
    }

    return js_throw(pCtx, "TypeError: cannot convert object to primitive value");
}

double js_to_number(JSCtx *pCtx, JSVal value)
{
    switch (value.tag) {
        case JT_UNDEF: return xx_rt_nan();
        case JT_NULL: return 0;
        case JT_BOOL: return value.u.b ? 1 : 0;
        case JT_NUM: return value.u.n;
        case JT_STR: return js_string_to_number(value.u.s->pData, value.u.s->nSize);
        case JT_OBJ: {
            JSVal prim = js_to_primitive(pCtx, value, 0);
            double nResult = 0;

            if (prim.tag == JT_OBJ) {
                js_release(pCtx, prim);
                return xx_rt_nan();
            }

            nResult = js_to_number(pCtx, prim);
            js_release(pCtx, prim);

            return nResult;
        }

        default: break;
    }

    return xx_rt_nan();
}

int js_to_bool(JSCtx *pCtx, JSVal value)
{
    (void)pCtx;

    switch (value.tag) {
        case JT_UNDEF:
        case JT_NULL: return 0;
        case JT_BOOL: return value.u.b;
        case JT_NUM: return ((value.u.n != 0) && (!(value.u.n != value.u.n))) ? 1 : 0;
        case JT_STR: return (value.u.s->nSize > 0) ? 1 : 0;
        case JT_OBJ: return 1;
        default: break;
    }

    return 0;
}

/* Every exact safe integer has its exact decimal integer spelling under
 * Number::toString. Stay below 2^53: larger integral doubles can have a shorter
 * round-tripping decimal representation. pBuf must hold 32 bytes. */
int js_int_to_buf(char *pBuf, double nValue)
{
    char sTmp[20];
    int64_t nInt = 0;
    uint64_t nAbs = 0;
    int nTmp = 0;
    int nOut = 0;

    /* Written so that NaN, which compares false either way, falls through. */
    if (!((nValue >= -9007199254740991.0) && (nValue <= 9007199254740991.0))) {
        return 0;
    }

    nInt = (int64_t)nValue;

    if ((double)nInt != nValue) {
        return 0;
    }

    /* -0 takes this path too: it compares equal to 0 and String(-0) is "0". */
    if (nInt < 0) {
        pBuf[nOut++] = '-';
        nAbs = (uint64_t)(-nInt);
    } else {
        nAbs = (uint64_t)nInt;
    }

    do {
        sTmp[nTmp++] = (char)('0' + (int)(nAbs % 10));
        nAbs /= 10;
    } while (nAbs != 0);

    while (nTmp > 0) {
        pBuf[nOut++] = sTmp[--nTmp];
    }

    pBuf[nOut] = 0;

    return nOut;
}

/* ECMAScript Number::toString. xx_rt_dtoa_shortest implements the specification
 * directly - shortest round-tripping digits plus the exponent rules - so no
 * printf-style float formatting is involved anywhere in the engine.        */
static void js_double_to_buf(char *pBuf, size_t nBufSize, double nValue)
{
    if ((nBufSize >= 32) && (js_int_to_buf(pBuf, nValue) > 0)) {
        return;
    }

    xx_rt_dtoa_shortest(nValue, pBuf, nBufSize);
}

JSVal js_number_to_string(JSCtx *pCtx, double nValue, int nRadix)
{
    char sBuf[64];

    if ((nRadix == 10) || (nRadix == 0)) {
        js_double_to_buf(sBuf, sizeof(sBuf), nValue);

        return js_str(pCtx, sBuf);
    }

    if (nValue != nValue) {
        return js_str(pCtx, "NaN");
    }

    if (nValue == xx_rt_inf()) {
        return js_str(pCtx, "Infinity");
    }

    if (nValue == (-xx_rt_inf())) {
        return js_str(pCtx, "-Infinity");
    }

    /* Everything below stays in double arithmetic: a value of 2^64 or more
     * cannot be converted to an integer type, and the digit sequence has to
     * match the reference engine, which divides and multiplies doubles.   */
    {
        static const char *pDigits = "0123456789abcdefghijklmnopqrstuvwxyz";
        /* A double needs at most 1075 binary digits on either side of the
         * point, plus the sign and the terminator.                        */
        char sTmp[1088];
        int nPos = (int)sizeof(sTmp);
        int bNegative = (nValue < 0) ? 1 : 0;
        double nAbs = bNegative ? -nValue : nValue;
        double nFrac = nAbs - xx_rt_floor(nAbs);
        double nInteger = xx_rt_floor(nAbs);

        sTmp[--nPos] = 0;

        do {
            sTmp[--nPos] = pDigits[(int)xx_rt_fmod(nInteger, (double)nRadix)];
            nInteger = xx_rt_floor(nInteger / nRadix);
        } while ((nInteger != 0) && (nPos > 1));

        if (bNegative) {
            sTmp[--nPos] = '-';
        }

        if (nFrac > 0) {
            xx_buf_t buf;
            int i = 0;
            JSVal result;

            xx_buf_init(&buf);
            xx_buf_append_str(&buf, sTmp + nPos);
            xx_buf_append_char(&buf, '.');

            for (i = 0; (i < ((nRadix & (nRadix - 1)) ? 20 : 1074)) && (nFrac > 0); i++) {
                int nDigit = 0;

                nFrac *= nRadix;
                nDigit = (int)xx_rt_floor(nFrac);
                nFrac -= nDigit;
                xx_buf_append_char(&buf, pDigits[nDigit]);
            }

            result = js_strn(pCtx, buf.data, buf.size);
            xx_buf_free(&buf);

            return result;
        }

        return js_str(pCtx, sTmp + nPos);
    }
}

JSVal js_to_string(JSCtx *pCtx, JSVal value)
{
    switch (value.tag) {
        case JT_UNDEF: return js_str(pCtx, "undefined");
        case JT_NULL: return js_str(pCtx, "null");
        case JT_BOOL: return js_str(pCtx, value.u.b ? "true" : "false");
        case JT_NUM: return js_number_to_string(pCtx, value.u.n, 10);
        case JT_STR: return js_dup(value);
        case JT_OBJ: {
            JSVal prim = js_to_primitive(pCtx, value, 1);
            JSVal result;

            if (prim.tag == JT_OBJ) {
                js_release(pCtx, prim);
                return js_str(pCtx, "[object Object]");
            }

            result = js_to_string(pCtx, prim);
            js_release(pCtx, prim);

            return result;
        }

        default: break;
    }

    return js_str(pCtx, "");
}

char *js_to_cstr(JSCtx *pCtx, JSVal value)
{
    JSVal str = js_to_string(pCtx, value);
    char *pResult = xx_js_strndup(js_str_data(str), js_str_len(str));

    js_release(pCtx, str);

    return pResult;
}

int64_t js_to_int64(JSCtx *pCtx, JSVal value)
{
    double nValue = js_to_number(pCtx, value);

    if (nValue != nValue) {
        return 0;
    }

    if (nValue >= 9.2233720368547758e18) {
        return 0x7FFFFFFFFFFFFFFFll;
    }

    if (nValue <= -9.2233720368547758e18) {
        return (-0x7FFFFFFFFFFFFFFFll - 1);
    }

    return (int64_t)nValue;
}

int32_t js_to_int32(JSCtx *pCtx, JSVal value)
{
    double nValue;
    double nTrunc = 0;
    uint32_t nBits = 0;
    int32_t nFast = 0;

    /* An integer already in range needs neither floor nor fmod. */
    if (value.tag == JT_NUM && jsv_int32_fast(value.u.n, &nFast)) {
        return nFast;
    }

    nValue = js_to_number(pCtx, value);

    if ((nValue != nValue) || (nValue == xx_rt_inf()) || (nValue == (-xx_rt_inf()))) {
        return 0;
    }

    nTrunc = (nValue < 0) ? -xx_rt_floor(-nValue) : xx_rt_floor(nValue);
    nTrunc = xx_rt_fmod(nTrunc, 4294967296.0);

    if (nTrunc < 0) {
        nTrunc += 4294967296.0;
    }

    nBits = (uint32_t)nTrunc;

    return (int32_t)nBits;
}

/* Called only after the interpreter proves the identifier still owns left.
 * The two references are that slot and the evaluated left operand; any alias
 * (including a self-append right operand) forces the immutable fallback. */
JSVal js_concat_str_assign(JSCtx *pCtx, JSVal left, JSVal right)
{
    JSStr *pStr;
    size_t nNeeded, nCapacity;
    (void)pCtx;
    if (left.tag != JT_STR || right.tag != JT_STR || left.u.s->nRef != 2) return js_undefined();
    pStr = left.u.s;
    if (right.u.s->nSize > SIZE_MAX - pStr->nSize - 1) return js_undefined();
    nNeeded = pStr->nSize + right.u.s->nSize;
    if (nNeeded > pStr->nCapacity) {
        nCapacity = pStr->nCapacity < 32 ? 32 : pStr->nCapacity;
        while (nCapacity < nNeeded) {
            if (nCapacity > (SIZE_MAX - 1) / 2) {
                nCapacity = nNeeded;
                break;
            }
            nCapacity *= 2;
        }
        if (pStr->bInline) {
            char *pData = (char *)xx_js_malloc(nCapacity + 1);
            js_copy_bytes(pData, pStr->pData, pStr->nSize);
            pStr->pData = pData;
            if (!JS_STR_LISTED(pStr)) jsstr_link(pCtx, pStr);
            pStr->bInline = 0;
        } else {
            pStr->pData = (char *)xx_js_realloc(pStr->pData, nCapacity + 1);
        }
        pStr->nCapacity = nCapacity;
    }
    /* Appending nothing must not write: the text may be a literal's. */
    if (right.u.s->nSize) {
        js_copy_bytes(pStr->pData + pStr->nSize, right.u.s->pData, right.u.s->nSize);
        pStr->bText |= right.u.s->bText;
        pStr->nSize = nNeeded;
        pStr->pData[nNeeded] = 0;
    }
    return js_dup(left);
}

int js_concat_primitive(JSCtx *pCtx, JSVal left, JSVal right, JSVal *pResult)
{
    char sLeft[32], sRight[32];
    const char *pLeft, *pRight;
    size_t nLeft, nRight;
    JSStr *pStr;

    if (left.tag == JT_STR) {
        pLeft = left.u.s->pData;
        nLeft = left.u.s->nSize;
    } else if (left.tag == JT_NUM) {
        int nSize = js_int_to_buf(sLeft, left.u.n);
        if (nSize <= 0) return 0;
        pLeft = sLeft;
        nLeft = (size_t)nSize;
    } else return 0;

    if (right.tag == JT_STR) {
        pRight = right.u.s->pData;
        nRight = right.u.s->nSize;
    } else if (right.tag == JT_NUM) {
        int nSize = js_int_to_buf(sRight, right.u.n);
        if (nSize <= 0) return 0;
        pRight = sRight;
        nRight = (size_t)nSize;
    } else return 0;

    /* The general path reports this one. */
    if (nRight > SIZE_MAX - nLeft - 1) return 0;

    pStr = jsstr_new(pCtx, NULL, nLeft + nRight);
    pStr->bText = (left.tag == JT_STR && left.u.s->bText) || (right.tag == JT_STR && right.u.s->bText);
    js_copy_bytes(pStr->pData, pLeft, nLeft);
    js_copy_bytes(pStr->pData + nLeft, pRight, nRight);
    pStr->pData[nLeft + nRight] = 0;
    *pResult = jsval_str(pStr);

    return 1;
}

JSVal js_concat_str(JSCtx *pCtx, JSVal left, JSVal right)
{
    JSVal a = js_to_string(pCtx, left);
    JSVal b = js_to_string(pCtx, right);
    size_t nSizeA = js_str_len(a);
    size_t nSizeB = js_str_len(b);
    /* Two strings whose sizes do not fit size_t together cannot be joined. */
    if (nSizeB > SIZE_MAX - nSizeA - 1) {
        js_release(pCtx, a);
        js_release(pCtx, b);
        return js_throw(pCtx, "RangeError: string too long");
    }
    JSStr *pStr = jsstr_new(pCtx, NULL, nSizeA + nSizeB);
    pStr->bText = (a.tag == JT_STR && a.u.s->bText) || (b.tag == JT_STR && b.u.s->bText);

    xx_rt_memcpy(pStr->pData, js_str_data(a), nSizeA);
    xx_rt_memcpy(pStr->pData + nSizeA, js_str_data(b), nSizeB);
    pStr->pData[nSizeA + nSizeB] = 0;

    js_release(pCtx, a);
    js_release(pCtx, b);

    return jsval_str(pStr);
}

/* ---------------------------------------------------------- object model  */

/* Resolve by name, since declaring another local can move the entries. */
static JSProp *argument_binding(JSObj *pObj, JSProp *pProp)
{
    if (pObj->cls == JCLASS_ARGUMENTS && pProp->nArgument) {
        JSNode *pParam = pObj->pFnNode->a->ppList[pProp->nArgument - 1];
        JSProp *pBinding = jsprops_find_hashed(&pObj->pScope->pVars->props, pParam->pStr, pParam->nStrSize, pParam->nStrHash);
        if (pBinding) return pBinding;
    }
    return pProp;
}

static JSVal jsobj_get_own_hashed(JSCtx *pCtx, JSObj *pObj, const char *pKey, size_t nKeySize, uint32_t nHash, int *pbFound)
{
    JSProp *pProp = NULL;

    if (pbFound) {
        *pbFound = 0;
    }

    if (pObj == NULL) {
        return js_undefined();
    }

    if (pObj->cls == JCLASS_UINT32_ARRAY) {
        int64_t index;
        if ((nKeySize == 6 && jskey_equal(pKey, "length", 6)) || (nKeySize == 10 && jskey_equal(pKey, "byteLength", 10))) {
            if (pbFound) *pbFound = 1;
            return js_num((double)pObj->nArrayLen * (nKeySize == 10 ? 4 : 1));
        }
        if (js_is_array_index(pKey, nKeySize, &index) && index <= INT32_MAX) {
            if (index < pObj->nArrayLen) {
                if (pbFound) *pbFound = 1;
                return js_num((double)pObj->pUint32Data[index]);
            }
            return js_undefined();
        }
    }

    if (pObj->cls == JCLASS_ARRAY && !pObj->bArraySparse) {
        int64_t nIndex;
        if (js_is_array_index(pKey, nKeySize, &nIndex) && (uint64_t)nIndex < pObj->nArrayUsed && !JS_IS_ARRAY_HOLE(pObj->pArrayData[pObj->nArrayStart + nIndex])) {
            if (pbFound) *pbFound = 1;
            return js_dup(pObj->pArrayData[pObj->nArrayStart + nIndex]);
        }
    }

    /* Array/String length and string indices are computed. */
    if ((nKeySize == 6) && jskey_equal(pKey, "length", 6)) {
        if (pObj->cls == JCLASS_ARRAY) {
            if (pbFound) {
                *pbFound = 1;
            }

            return js_num((double)pObj->nArrayLen);
        }

        if (pObj->cls == JCLASS_STRING) {
            if (pbFound) {
                *pbFound = 1;
            }

            return js_num((double)js_str_len(pObj->primitive));
        }
    }

    if (pObj->cls == JCLASS_STRING) {
        int64_t nIndex = 0;

        if (js_is_array_index(pKey, nKeySize, &nIndex)) {
            const char *pData = js_str_data(pObj->primitive);
            size_t nSize = js_str_len(pObj->primitive);

            if ((nIndex >= 0) && ((size_t)nIndex < nSize)) {
                if (pbFound) {
                    *pbFound = 1;
                }

                return js_strn(pCtx, pData + nIndex, 1);
            }
        }
    }

    pProp = jsprops_find_hashed(&pObj->props, pKey, nKeySize, nHash);

    if (pProp) {
        if (pbFound) {
            *pbFound = 1;
        }

        return js_dup(argument_binding(pObj, pProp)->value);
    }

    return js_undefined();
}

JSVal jsobj_get_own(JSCtx *pCtx, JSObj *pObj, const char *pKey, size_t nKeySize, int *pbFound)
{
    if (pObj == NULL) {
        if (pbFound) {
            *pbFound = 0;
        }

        return js_undefined();
    }

    return jsobj_get_own_hashed(pCtx, pObj, pKey, nKeySize, xx_js_hash_str(pKey, nKeySize), pbFound);
}

static int restricted_callee(JSObj *pObj, const char *pKey, size_t nKeySize)
{
    return pObj->cls == JCLASS_ARGUMENTS && pObj->bStrict && nKeySize == 6 && jskey_equal(pKey, "callee", 6);
}

/* The key hash is computed once and reused for the whole prototype walk.
 * Only arrays, uint32 arrays and String wrappers have computed properties
 * (jsobj_get_own_hashed); every other class is its property map. */
JSVal jsobj_get_hashed(JSCtx *pCtx, JSObj *pObj, const char *pKey, size_t nKeySize, uint32_t nHash)
{
    JSObj *pCurrent = pObj;

    while (pCurrent) {
        if (pCurrent->cls == JCLASS_ARRAY || pCurrent->cls == JCLASS_UINT32_ARRAY || pCurrent->cls == JCLASS_STRING) {
            int bFound = 0;
            JSVal value = jsobj_get_own_hashed(pCtx, pCurrent, pKey, nKeySize, nHash, &bFound);

            if (bFound) {
                return value;
            }

            js_release(pCtx, value);
        } else {
            JSProp *pProp = jsprops_find_hashed(&pCurrent->props, pKey, nKeySize, nHash);

            if (pProp) {
                if (restricted_callee(pCurrent, pKey, nKeySize)) return js_throw(pCtx, "TypeError: strict arguments.callee");
                return js_dup(argument_binding(pCurrent, pProp)->value);
            }
        }

        pCurrent = pCurrent->pProto;
    }

    return js_undefined();
}

JSVal jsobj_get(JSCtx *pCtx, JSObj *pObj, const char *pKey, size_t nKeySize)
{
    if (pObj == NULL) {
        return js_undefined();
    }

    return jsobj_get_hashed(pCtx, pObj, pKey, nKeySize, xx_js_hash_str(pKey, nKeySize));
}

int jsobj_has(JSCtx *pCtx, JSObj *pObj, const char *pKey, size_t nKeySize)
{
    JSObj *pCurrent = pObj;
    uint32_t nHash = 0;

    if (pCurrent == NULL) {
        return 0;
    }

    nHash = xx_js_hash_str(pKey, nKeySize);

    while (pCurrent) {
        int bFound = 0;
        JSVal value = jsobj_get_own_hashed(pCtx, pCurrent, pKey, nKeySize, nHash, &bFound);

        js_release(pCtx, value);

        if (bFound) {
            return 1;
        }

        pCurrent = pCurrent->pProto;
    }

    return 0;
}

static void jsobj_put_impl(JSCtx *pCtx, JSObj *pObj, const char *pKey, size_t nKeySize, const uint32_t *pnHash, int bBorrowedKey, JSVal value)
{
    JSProp *pProp = NULL;

    if (pObj == NULL) {
        js_release(pCtx, value);
        return;
    }

    if (restricted_callee(pObj, pKey, nKeySize)) {
        js_release(pCtx, value);
        js_throw(pCtx, "TypeError: strict arguments.callee");
        return;
    }

    if (pObj->cls == JCLASS_UINT32_ARRAY) {
        int64_t index;
        if ((nKeySize == 6 && jskey_equal(pKey, "length", 6)) || (nKeySize == 10 && jskey_equal(pKey, "byteLength", 10))) {
            js_release(pCtx, value);
            return;
        }
        if (js_is_array_index(pKey, nKeySize, &index) && index <= INT32_MAX) {
            if (index < pObj->nArrayLen) pObj->pUint32Data[index] = (uint32_t)js_to_int32(pCtx, value);
            js_release(pCtx, value);
            return;
        }
    }

    if ((pObj->cls == JCLASS_ARRAY) && (nKeySize == 6) && jskey_equal(pKey, "length", 6)) {
        double nLength = js_to_number(pCtx, value);
        int64_t nNewLen;
        /* ES5 15.4.5.1 compares ToUint32(value) with ToNumber(value).
         * Object conversion can run script on both calls. */
        if (value.tag == JT_OBJ && !pCtx->bException) {
            uint32_t nFirst = (uint32_t)js_to_int32(pCtx, js_num(nLength));
            nLength = js_to_number(pCtx, value);
            if (nLength != (double)nFirst) nLength = xx_rt_nan();
        }
        if (pCtx->bException) {
            js_release(pCtx, value);
            return;
        }
        if (!(nLength >= 0 && nLength <= 4294967295.0 && nLength == xx_rt_floor(nLength))) {
            js_release(pCtx, value);
            js_throw(pCtx, "RangeError: invalid array length");
            return;
        }
        nNewLen = (int64_t)nLength;

        if (nNewLen < pObj->nArrayLen) {
            size_t j;
            if (!pObj->bArraySparse) {
                for (j = (size_t)nNewLen; j < pObj->nArrayUsed; j++) {
                    JSVal *pSlot = &pObj->pArrayData[pObj->nArrayStart + j];
                    if (JS_IS_ARRAY_HOLE(*pSlot)) pObj->nArrayHoles--;
                    jsarray_store(pCtx, pSlot, js_undefined());
                    pSlot->tag = JS_ARRAY_HOLE;
                }
                if ((uint64_t)nNewLen < pObj->nArrayUsed) pObj->nArrayUsed = (size_t)nNewLen;
                if (!pObj->nArrayUsed) {
                    jsarray_free_data(pCtx, pObj);
                    pObj->pArrayData = NULL;
                    pObj->nArrayCapacity = pObj->nArrayStart = pObj->nArrayHoles = 0;
                }
            }
            /* Map deletion itself never compacts: retain pointers throughout
             * this pass, then compact once at the completed mutation boundary. */
            for (j = 0; j < pObj->props.nSize; j++) {
                JSProp *pEntry = &pObj->props.pEntries[j];
                int64_t nIndex;
                if (!pEntry->bDeleted && js_is_array_index(pEntry->pKey, pEntry->nKeySize, &nIndex) && nIndex >= nNewLen) jsprops_del(pCtx, &pObj->props, pEntry->pKey);
            }
            if (pObj->props.nSize > 8 && pObj->props.nLive < pObj->props.nSize / 4) jsprops_compact(pCtx, &pObj->props);
        }

        pObj->nArrayLen = nNewLen;
        js_release(pCtx, value);

        return;
    }

    if (pObj->cls == JCLASS_ARRAY) {
        int64_t nIndex = 0;

        if (js_is_array_index(pKey, nKeySize, &nIndex)) {
            if (jsarray_put_dense(pCtx, pObj, nIndex, value)) return;
            if (nIndex >= pObj->nArrayMapEnd) pObj->nArrayMapEnd = (uint32_t)nIndex + 1;
            if (nIndex >= pObj->nArrayLen) {
                pObj->nArrayLen = nIndex + 1;
            }
        }
    }

    if (pObj->cls == JCLASS_ARRAY) pObj->bArrayMapOrder = 1;
    pProp = jsprops_put_hashed_impl(pCtx, &pObj->props, pKey, nKeySize, pnHash ? *pnHash : xx_js_hash_str(pKey, nKeySize), bBorrowedKey);
    jsprop_store(pCtx, argument_binding(pObj, pProp), value);
}

void jsobj_put(JSCtx *pCtx, JSObj *pObj, const char *pKey, size_t nKeySize, JSVal value)
{
    jsobj_put_impl(pCtx, pObj, pKey, nKeySize, NULL, 0, value);
}

void jsobj_put_hashed(JSCtx *pCtx, JSObj *pObj, const char *pKey, size_t nKeySize, uint32_t nHash, JSVal value)
{
    jsobj_put_impl(pCtx, pObj, pKey, nKeySize, &nHash, 0, value);
}

void jsobj_put_borrowed_hashed(JSCtx *pCtx, JSObj *pObj, const char *pKey, size_t nKeySize, uint32_t nHash, JSVal value)
{
    jsobj_put_impl(pCtx, pObj, pKey, nKeySize, &nHash, 1, value);
}

void jsobj_put_hidden(JSCtx *pCtx, JSObj *pObj, const char *pKey, JSVal value)
{
    JSProp *pProp;
    if (pObj->cls == JCLASS_ARRAY) {
        pObj->bArrayMapOrder = 1;
        if (js_is_array_index(pKey, xx_rt_strlen(pKey), NULL)) jsarray_to_sparse(pCtx, pObj);
    }
    pProp = jsprops_put(pCtx, &pObj->props, pKey, xx_rt_strlen(pKey));
    jsprop_store(pCtx, pProp, value);
    pProp->bDontEnum = 1;
}

void jsobj_put_hidden_static(JSCtx *pCtx, JSObj *pObj, const char *pKey, JSVal value)
{
    JSProp *pProp;
    if (pObj->cls == JCLASS_ARRAY) {
        pObj->bArrayMapOrder = 1;
        if (js_is_array_index(pKey, xx_rt_strlen(pKey), NULL)) jsarray_to_sparse(pCtx, pObj);
    }
    pProp = jsprops_put_impl(pCtx, &pObj->props, pKey, xx_rt_strlen(pKey), 1);
    jsprop_store(pCtx, pProp, value);
    pProp->bDontEnum = 1;
}

void jsobj_put_shape(JSCtx *pCtx, JSObj *pObj, int nShape, const JSVal *pValues)
{
    static const char *const names[JS_SHAPE_COUNT][JS_SHAPE_MAX] = {
        {"source", "flags", "global", "ignoreCase", "multiline", "lastIndex"}, {"prototype", "length", "name"}, {"length", "name"}, {"constructor"}, {"index", "input"}};
    JSShape *pShape = &pCtx->shapes[nShape];
    JSProp *pEntries;
    int32_t *pIndex;
    uint32_t i;
    if (!pShape->nCount) {
        /* The same tables as inserting the names one by one. */
        for (i = 0; i < JS_PROPS_INITIAL_INDEX; i++) pShape->index[i] = -1;
        for (i = 0; i < JS_SHAPE_MAX && names[nShape][i]; i++) {
            JSProp *pProp = &pShape->entries[i];
            size_t nSlot;
            pProp->pKey = (char *)names[nShape][i];
            pProp->nKeySize = xx_rt_strlen(pProp->pKey);
            pProp->nHash = xx_js_hash_str(pProp->pKey, pProp->nKeySize);
            pProp->value = js_undefined();
            pProp->bDontEnum = 1;
            pProp->bBorrowedKey = 1;
            nSlot = pProp->nHash & (JS_PROPS_INITIAL_INDEX - 1);
            while (pShape->index[nSlot] != -1) nSlot = (nSlot + 1) & (JS_PROPS_INITIAL_INDEX - 1);
            pShape->index[nSlot] = (int32_t)i;
        }
        pShape->nCount = i;
    }
    pEntries = jsprops_entries_alloc(pCtx, JS_PROPS_INITIAL);
    pIndex = jsprops_index_alloc(pCtx, JS_PROPS_INITIAL_INDEX);
    for (i = 0; i < pShape->nCount; i++) {
        pEntries[i] = pShape->entries[i];
        pEntries[i].value = pValues[i];
        if (pValues[i].tag == JT_OBJ) pValues[i].u.o->nMapRefs++;
    }
    for (i = 0; i < JS_PROPS_INITIAL_INDEX; i++) pIndex[i] = pShape->index[i];
    pObj->props.pEntries = pEntries;
    pObj->props.pIndex = pIndex;
    pObj->props.nSize = pObj->props.nLive = pShape->nCount;
    pObj->props.nCapacity = JS_PROPS_INITIAL;
    pObj->props.nIndexSize = JS_PROPS_INITIAL_INDEX;
}

int jsobj_del(JSCtx *pCtx, JSObj *pObj, const char *pKey)
{
    int64_t nIndex;
    int bDeleted;
    if (!pObj) return 0;
    if (pObj->cls == JCLASS_ARRAY && !pObj->bArraySparse && js_is_array_index(pKey, xx_rt_strlen(pKey), &nIndex)) {
        if ((uint64_t)nIndex < pObj->nArrayUsed && !JS_IS_ARRAY_HOLE(pObj->pArrayData[pObj->nArrayStart + nIndex])) {
            jsarray_store(pCtx, &pObj->pArrayData[pObj->nArrayStart + nIndex], js_undefined());
            pObj->pArrayData[pObj->nArrayStart + nIndex].tag = JS_ARRAY_HOLE;
            pObj->nArrayHoles++;
            return 1;
        }
    }
    bDeleted = jsprops_del(pCtx, &pObj->props, pKey);
    /* No JSProp pointer from lookup or an active mutation is retained here.
     * Script callbacks never run in deletion or refcount reclamation. */
    if (bDeleted && pObj->props.nSize > 8 && pObj->props.nLive < pObj->props.nSize / 4) jsprops_compact(pCtx, &pObj->props);
    return bDeleted;
}

JSVal jsobj_keys(JSCtx *pCtx, JSObj *pObj)
{
    JSVal result = js_new_array(pCtx);
    size_t i;
    if (pObj->cls == JCLASS_ARRAY && !pObj->bArraySparse) {
        for (i = 0; i < pObj->nArrayUsed; i++)
            if (!JS_IS_ARRAY_HOLE(pObj->pArrayData[pObj->nArrayStart + i])) {
                char key[32];
                size_t nKeySize = js_index_key(key, (int64_t)i);
                js_array_push(pCtx, result, js_strn(pCtx, key, nKeySize));
            }
    }
    for (i = 0; i < pObj->props.nSize; i++) {
        JSProp *pProp = &pObj->props.pEntries[i];
        if (!pProp->bDeleted && !pProp->bDontEnum) js_array_push(pCtx, result, js_strn(pCtx, pProp->pKey, pProp->nKeySize));
    }
    return result;
}

int jsobj_property_is_enumerable(JSObj *pObj, const char *pKey, size_t nKeySize)
{
    JSProp *pProp;
    int64_t nIndex;
    if (pObj->cls == JCLASS_ARRAY && !pObj->bArraySparse && js_is_array_index(pKey, nKeySize, &nIndex) && (uint64_t)nIndex < pObj->nArrayUsed &&
        !JS_IS_ARRAY_HOLE(pObj->pArrayData[pObj->nArrayStart + nIndex]))
        return 1;
    pProp = jsprops_find(&pObj->props, pKey, nKeySize);
    return pProp && !pProp->bDontEnum;
}

void jsobj_set_enumerable(JSCtx *pCtx, JSObj *pObj, const char *pKey, size_t nKeySize, int bEnumerable)
{
    JSProp *pProp;
    if (pObj->cls == JCLASS_ARRAY && js_is_array_index(pKey, nKeySize, NULL)) jsarray_to_sparse(pCtx, pObj);
    pProp = jsprops_find(&pObj->props, pKey, nKeySize);
    if (pProp) pProp->bDontEnum = !bEnumerable;
}

/* ------------------------------------------------------------ public API  */

JSVal js_new_object(JSCtx *pCtx)
{
    return jsval_obj(jsobj_new(pCtx, JCLASS_OBJECT, pCtx->pObjectProto));
}

JSVal js_new_array(JSCtx *pCtx)
{
    return jsval_obj(jsobj_new(pCtx, JCLASS_ARRAY, pCtx->pArrayProto));
}

JSVal js_new_uint32_array(JSCtx *pCtx, const uint32_t *data, size_t count)
{
    JSObj *object;
    uint32_t *storage = NULL;
    /* Mirrors the bounded native relation result budget (128 MiB). */
    if (count > 33554432u) return js_null();
    if (count) {
        storage = xx_rt_calloc(count, sizeof(uint32_t));
        if (!storage) return js_null();
    }
    object = jsobj_new(pCtx, JCLASS_UINT32_ARRAY, pCtx->pUint32ArrayProto);
    object->nArrayLen = (int64_t)count;
    if (count) {
        object->pUint32Data = storage;
        if (data) xx_rt_memcpy(object->pUint32Data, data, count * sizeof(uint32_t));
    }
    return jsval_obj(object);
}

JSVal js_new_native(JSCtx *pCtx, const char *pName, JSNativeFn fn, int nArgc, void *pUser)
{
    JSVal values[2];
    JSObj *pObj = jsobj_new(pCtx, JCLASS_NATIVE, pCtx->pFunctionProto);

    pObj->nativeFn = fn;
    pObj->pUser = pUser;
    pObj->nNativeArgc = nArgc;
    pObj->pFnName = xx_js_strdup(pName ? pName : "");

    values[0] = js_num(nArgc);
    values[1] = js_str(pCtx, pName ? pName : "");
    jsobj_put_shape(pCtx, pObj, JS_SHAPE_NATIVE, values);

    return jsval_obj(pObj);
}

JSVal js_get(JSCtx *pCtx, JSVal object, const char *pKey)
{
    if (object.tag != JT_OBJ) {
        return js_undefined();
    }

    return jsobj_get(pCtx, object.u.o, pKey, xx_rt_strlen(pKey));
}

void js_set(JSCtx *pCtx, JSVal object, const char *pKey, JSVal value)
{
    if (object.tag != JT_OBJ) {
        js_release(pCtx, value);
        return;
    }

    jsobj_put(pCtx, object.u.o, pKey, xx_rt_strlen(pKey), value);
}

int js_has(JSCtx *pCtx, JSVal object, const char *pKey)
{
    if (object.tag != JT_OBJ) {
        return 0;
    }

    return jsobj_has(pCtx, object.u.o, pKey, xx_rt_strlen(pKey));
}

/* Full int64 conversion without locale machinery or signed-negation overflow. */
static size_t js_index_key(char *pKey, int64_t nIndex)
{
    char digits[20];
    size_t nDigits = 0, nSize = 0;
    uint64_t nMagnitude;
    if (nIndex < 0) {
        pKey[nSize++] = '-';
        nMagnitude = (uint64_t)(-(nIndex + 1)) + 1;
    } else nMagnitude = (uint64_t)nIndex;
    do {
        digits[nDigits++] = (char)('0' + nMagnitude % 10);
        nMagnitude /= 10;
    } while (nMagnitude);
    while (nDigits) pKey[nSize++] = digits[--nDigits];
    pKey[nSize] = 0;
    return nSize;
}

JSVal js_get_index(JSCtx *pCtx, JSVal object, int64_t nIndex)
{
    char sKey[32];
    size_t nKeySize;
    if (object.tag != JT_OBJ) return js_undefined();
    if (object.u.o->cls == JCLASS_UINT32_ARRAY && nIndex >= 0 && nIndex < object.u.o->nArrayLen) {
        return js_num((double)object.u.o->pUint32Data[nIndex]);
    }
    if (object.u.o->cls == JCLASS_ARRAY && !object.u.o->bArraySparse && nIndex >= 0 && (uint64_t)nIndex < object.u.o->nArrayUsed &&
        !JS_IS_ARRAY_HOLE(object.u.o->pArrayData[object.u.o->nArrayStart + nIndex]))
        return js_dup(object.u.o->pArrayData[object.u.o->nArrayStart + nIndex]);
    nKeySize = js_index_key(sKey, nIndex);
    return jsobj_get(pCtx, object.u.o, sKey, nKeySize);
}

void js_set_index(JSCtx *pCtx, JSVal object, int64_t nIndex, JSVal value)
{
    char sKey[32];
    size_t nKeySize;
    if (object.tag != JT_OBJ) {
        js_release(pCtx, value);
        return;
    }
    if (object.u.o->cls == JCLASS_UINT32_ARRAY && nIndex >= 0 && nIndex < 0xFFFFFFFFll) {
        if (nIndex < object.u.o->nArrayLen) object.u.o->pUint32Data[nIndex] = (uint32_t)js_to_int32(pCtx, value);
        js_release(pCtx, value);
        return;
    }
    if (object.u.o->cls == JCLASS_ARRAY) {
        JSObj *pArray = object.u.o;
        if (jsarray_append_reserved(pArray, nIndex, value) || jsarray_put_dense(pCtx, pArray, nIndex, value)) return;
        /* jsobj_put would parse the index and retry the same dense write.
         * Outside js_is_array_index's range this is an ordinary named key. */
        if ((uint64_t)nIndex < 0xFFFFFFFFu && nIndex >= pArray->nArrayLen) pArray->nArrayLen = nIndex + 1;
        pArray->bArrayMapOrder = 1;
        nKeySize = js_index_key(sKey, nIndex);
        /* Unlike length, this bound never shrinks. Both indexed and named
         * writes advance it. Numeric descriptors force sparse mode. */
        if (!pArray->bArraySparse && nIndex >= pArray->nArrayMapEnd && nIndex < 0xFFFFFFFFll) {
            uint32_t nHash = xx_js_hash_str(sKey, nKeySize);
            pArray->nArrayMapEnd = (uint32_t)nIndex + 1;
            jsprop_store(pCtx, jsprops_insert(pCtx, &pArray->props, sKey, nKeySize, nHash, 0), value);
        } else {
            jsprop_store(pCtx, jsprops_put(pCtx, &pArray->props, sKey, nKeySize), value);
        }
        return;
    }
    nKeySize = js_index_key(sKey, nIndex);
    jsobj_put(pCtx, object.u.o, sKey, nKeySize, value);
}

int64_t js_array_length(JSCtx *pCtx, JSVal array)
{
    if ((array.tag == JT_OBJ) && (array.u.o->cls == JCLASS_ARRAY)) {
        return array.u.o->nArrayLen;
    }

    {
        JSVal length = js_get(pCtx, array, "length");
        int64_t nResult = js_to_int64(pCtx, length);

        js_release(pCtx, length);

        return nResult;
    }
}

void js_array_push(JSCtx *pCtx, JSVal array, JSVal value)
{
    if ((array.tag == JT_OBJ) && (array.u.o->cls == JCLASS_ARRAY)) {
        js_set_index(pCtx, array, array.u.o->nArrayLen, value);
    } else {
        js_release(pCtx, value);
    }
}

JSVal js_global(JSCtx *pCtx)
{
    return jsval_obj(jsobj_ref(pCtx->pGlobal));
}

void js_def_fn(JSCtx *pCtx, const char *pName, JSNativeFn fn, int nArgc, void *pUser)
{
    jsobj_put_hidden(pCtx, pCtx->pGlobal, pName, js_new_native(pCtx, pName, fn, nArgc, pUser));
}

void js_def_method(JSCtx *pCtx, JSVal object, const char *pName, JSNativeFn fn, int nArgc, void *pUser)
{
    if (object.tag == JT_OBJ) {
        jsobj_put_hidden(pCtx, object.u.o, pName, js_new_native(pCtx, pName, fn, nArgc, pUser));
    }
}

/* -------------------------------------------------------------- equality  */

int js_strict_equals(JSCtx *pCtx, JSVal left, JSVal right)
{
    (void)pCtx;

    if (left.tag != right.tag) {
        return 0;
    }

    switch (left.tag) {
        case JT_UNDEF:
        case JT_NULL: return 1;
        case JT_BOOL: return (left.u.b == right.u.b) ? 1 : 0;
        case JT_NUM: return (left.u.n == right.u.n) ? 1 : 0;
        case JT_STR:
            if (left.u.s == right.u.s) {
                return 1;
            }

            return ((left.u.s->nSize == right.u.s->nSize) && (xx_rt_memcmp(left.u.s->pData, right.u.s->pData, left.u.s->nSize) == 0)) ? 1 : 0;
        case JT_OBJ: return (left.u.o == right.u.o) ? 1 : 0;
        default: break;
    }

    return 0;
}

int js_loose_equals(JSCtx *pCtx, JSVal left, JSVal right)
{
    if (left.tag == right.tag) {
        return js_strict_equals(pCtx, left, right);
    }

    if (((left.tag == JT_NULL) && (right.tag == JT_UNDEF)) || ((left.tag == JT_UNDEF) && (right.tag == JT_NULL))) {
        return 1;
    }

    if ((left.tag == JT_NULL) || (left.tag == JT_UNDEF) || (right.tag == JT_NULL) || (right.tag == JT_UNDEF)) {
        return 0;
    }

    if ((left.tag == JT_NUM) && (right.tag == JT_STR)) {
        return (left.u.n == js_to_number(pCtx, right)) ? 1 : 0;
    }

    if ((left.tag == JT_STR) && (right.tag == JT_NUM)) {
        return (js_to_number(pCtx, left) == right.u.n) ? 1 : 0;
    }

    if (left.tag == JT_BOOL) {
        JSVal converted = js_num(left.u.b ? 1 : 0);

        return js_loose_equals(pCtx, converted, right);
    }

    if (right.tag == JT_BOOL) {
        JSVal converted = js_num(right.u.b ? 1 : 0);

        return js_loose_equals(pCtx, left, converted);
    }

    if (((left.tag == JT_NUM) || (left.tag == JT_STR)) && (right.tag == JT_OBJ)) {
        JSVal prim = js_to_primitive(pCtx, right, 0);
        int bResult = js_loose_equals(pCtx, left, prim);

        js_release(pCtx, prim);

        return bResult;
    }

    if ((left.tag == JT_OBJ) && ((right.tag == JT_NUM) || (right.tag == JT_STR))) {
        JSVal prim = js_to_primitive(pCtx, left, 0);
        int bResult = js_loose_equals(pCtx, prim, right);

        js_release(pCtx, prim);

        return bResult;
    }

    return 0;
}

/* ------------------------------------------------------------ exceptions  */

int js_has_exception(JSCtx *pCtx)
{
    return pCtx->bException;
}

JSVal js_throw_value(JSCtx *pCtx, JSVal value)
{
    if (!pCtx->bException) {
        /* The text has to be produced before the flag is raised: with the
         * flag set js_to_primitive refuses to call the value's toString and
         * every object would report "undefined".                          */
        JSVal text = js_to_string(pCtx, value);

        if (pCtx->bException) {
            /* Stringifying threw; that exception wins. */
            js_release(pCtx, text);
            js_release(pCtx, value);

            return js_undefined();
        }

        pCtx->bException = 1;
        pCtx->exception = value;

        xx_js_free(pCtx->pErrorText);
        pCtx->pErrorText = xx_js_strndup(js_str_data(text), js_str_len(text));
        js_release(pCtx, text);
        js_debug_exception(pCtx);
    } else {
        js_release(pCtx, value);
    }

    return js_undefined();
}

XX_RT_PRINTF_LIKE(2, 3) JSVal js_throw(JSCtx *pCtx, const char *pFormat, ...)
{
    char sBuf[1024];
    XX_RT_VA_LIST args;

    XX_RT_VA_START(args, pFormat);
    xx_rt_vsnprintf(sBuf, sizeof(sBuf), pFormat, args);
    XX_RT_VA_END(args);

    return js_throw_value(pCtx, js_str(pCtx, sBuf));
}

const char *js_error(JSCtx *pCtx)
{
    return pCtx->pErrorText ? pCtx->pErrorText : "";
}

void js_clear_error(JSCtx *pCtx)
{
    if (pCtx->bException) {
        js_release(pCtx, pCtx->exception);
    }

    pCtx->bException = 0;
    pCtx->exception = js_undefined();
    xx_js_free(pCtx->pErrorText);
    pCtx->pErrorText = NULL;
}

void js_set_user(JSCtx *pCtx, void *pUser)
{
    pCtx->pUser = pUser;
}

void *js_get_user(JSCtx *pCtx)
{
    return pCtx->pUser;
}
