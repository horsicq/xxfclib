#include <float.h>
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/installer/apk/xx_apk.h"
#include "xxfclib/buf/xx_buf.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/data/xx_data.h"

/* ------------------------------------------------------------------- AXML */

/* Android binary XML chunk types (only the ones the parser acts on; the
 * remaining RES_XML_* codes - 0x0101 END_NAMESPACE,
 * 0x0180 RESOURCE_MAP - are skipped by chunk size). */
#define AXML_RES_STRING_POOL 0x0001
#define AXML_RES_XML 0x0003
#define AXML_RES_XML_START_NAMESPACE 0x0100
#define AXML_RES_XML_END_NAMESPACE 0x0101
#define AXML_RES_XML_START_ELEMENT 0x0102
#define AXML_RES_XML_END_ELEMENT 0x0103

/* ResStringPool flags. The encoding is selected by UTF8_FLAG alone; bit 0 is
 * SORTED_FLAG and says nothing about the encoding. */
#define AXML_STRING_POOL_UTF8_FLAG 0x0100

/* Total attributes decoded per manifest. Only crafted AXML, where many
 * START_ELEMENT chunks overlap and each declares 0xFFFF attributes, ever
 * approaches this; the largest real manifests use a few hundred. */
#define AXML_MAX_ATTRIBUTES 100000

/* Ceiling on the decoded manifest text. The attribute budget alone does not
 * bound the output: every one of those attributes may point at a string-pool
 * entry of up to 0x10000 bytes, so a 2 MB crafted manifest can still ask for
 * gigabytes. A real AndroidManifest.xml decodes to a few hundred KB at most
 * (the largest here is well under 1 MB), so this only ever trips on crafted
 * input. */
#define AXML_MAX_OUTPUT (16 * 1024 * 1024)
#define AXML_MAX_DEPTH 1024
#define AXML_ANDROID_URI "http://schemas.android.com/apk/res/android"

/* A parsed AXML string pool: strings live in a single joined buffer, indexed
 * through the offset array. */
typedef struct {
    const unsigned char *pData;
    size_t nSize;
    uint32_t nStringCount;
    uint32_t nFlags;
    size_t nEnd;         /* End of this pool chunk, not the whole manifest. */
    size_t nOffsetsBase; /* start of the u32 offset array */
    size_t nStringsBase; /* start of the string data       */
} AxmlPool;

static uint8_t rd8(const unsigned char *pData, size_t nSize, size_t nOffset)
{
    if (nOffset + 1 > nSize) {
        return 0;
    }

    return pData[nOffset];
}

/* Appends the pool string at nIndex to pOut as UTF-8. Out-of-range indices
 * (including 0xFFFFFFFF for "no string") append nothing. */
static void axml_append_string(const AxmlPool *pPool, uint32_t nIndex, xx_buf_t *pOut)
{
    size_t nStrOffset = 0;
    size_t nBase = 0;
    uint32_t nStrOffsetRel = 0;
    uint32_t nLen = 0;
    uint32_t k = 0;

    if (nIndex >= pPool->nStringCount) {
        return;
    }

    nStrOffsetRel = xx_data_get_u32(pPool->pData, pPool->nEnd, pPool->nOffsetsBase + (size_t)nIndex * 4, false);
    if (nStrOffsetRel >= pPool->nEnd - pPool->nStringsBase) {
        pOut->failed = true;
        return;
    }
    nStrOffset = pPool->nStringsBase + nStrOffsetRel;

    if (pPool->nFlags & AXML_STRING_POOL_UTF8_FLAG) {
        /* UTF-8 entry: a UTF-16 character count then a UTF-8 byte count, each
         * one or two bytes with the high bit of the first marking the longer
         * form (_readStringPoolString). The bytes that follow are already
         * UTF-8; read_utf8String caps the run at 0x10000 and stops at the
         * first NUL.                                                        */
        uint8_t nLen16 = 0;
        uint8_t nLen8 = 0;

        nBase = nStrOffset;
        if (nBase >= pPool->nEnd) {
            pOut->failed = true;
            return;
        }
        nLen16 = rd8(pPool->pData, pPool->nEnd, nBase);
        nBase += 1;

        if (nLen16 & 0x80) {
            if (nBase >= pPool->nEnd) {
                pOut->failed = true;
                return;
            }
            nBase += 1;
        }

        if (nBase >= pPool->nEnd) {
            pOut->failed = true;
            return;
        }
        nLen8 = rd8(pPool->pData, pPool->nEnd, nBase);
        nBase += 1;
        nLen = nLen8;

        if (nLen8 & 0x80) {
            if (nBase >= pPool->nEnd) {
                pOut->failed = true;
                return;
            }
            nLen = ((uint32_t)(nLen8 & 0x7F) << 8) | rd8(pPool->pData, pPool->nEnd, nBase);
            nBase += 1;
        }

        if (nBase >= pPool->nEnd || nLen > pPool->nEnd - nBase - 1 || pPool->pData[nBase + nLen] != 0) {
            pOut->failed = true;
            return;
        }

        for (k = 0; k < nLen; k++) {
            size_t nAt = nBase + k;
            unsigned char nByte = 0;

            if (nAt >= pPool->nEnd) {
                pOut->failed = true;
                return;
            }

            nByte = pPool->pData[nAt];

            if (nByte == 0) {
                break;
            }

            xx_buf_append_char(pOut, (char)nByte);
        }

        return;
    }

    /* UTF-16LE entry: a code-unit count of one or two units, 0x8000 marking
     * the longer form. read_unicodeString gives nothing at all for a count of
     * 0x10000 or more. */
    nBase = nStrOffset;
    if (pPool->nEnd - nBase < 2) {
        pOut->failed = true;
        return;
    }
    nLen = xx_data_get_u16(pPool->pData, pPool->nEnd, nBase, false);
    nBase += 2;

    if (nLen & 0x8000) {
        if (pPool->nEnd - nBase < 2) {
            pOut->failed = true;
            return;
        }
        nLen = ((nLen & 0x7FFF) << 16) | xx_data_get_u16(pPool->pData, pPool->nEnd, nBase, false);
        nBase += 2;
    }

    if (nLen >= 0x10000) {
        pOut->failed = true;
        return;
    }
    if (pPool->nEnd - nBase < 2 || nLen > (pPool->nEnd - nBase - 2) / 2 || xx_data_get_u16(pPool->pData, pPool->nEnd, nBase + (size_t)nLen * 2, false) != 0) {
        pOut->failed = true;
        return;
    }

    /* Decode to UTF-8, handling the surrogate pair range. */
    for (k = 0; k < nLen; k++) {
        size_t nAt = nBase + (size_t)k * 2;
        uint32_t nUnit = 0;

        if (nAt + 2 > pPool->nEnd) {
            pOut->failed = true;
            return;
        }

        nUnit = (uint32_t)pPool->pData[nAt] | ((uint32_t)pPool->pData[nAt + 1] << 8);

        /* read_unicodeString stops at the first NUL code unit, even when the
         * declared count is longer. */
        if (nUnit == 0) {
            break;
        }

        if ((nUnit >= 0xD800) && (nUnit <= 0xDBFF) && ((k + 1) < nLen)) {
            uint32_t nLow = xx_data_get_u16(pPool->pData, pPool->nEnd, nBase + (size_t)(k + 1) * 2, false);

            if ((nLow >= 0xDC00) && (nLow <= 0xDFFF)) {
                nUnit = 0x10000 + ((nUnit - 0xD800) << 10) + (nLow - 0xDC00);
                k++;
            }
        }

        if (nUnit < 0x80) {
            xx_buf_append_char(pOut, (char)nUnit);
        } else if (nUnit < 0x800) {
            xx_buf_append_char(pOut, (char)(0xC0 | (nUnit >> 6)));
            xx_buf_append_char(pOut, (char)(0x80 | (nUnit & 0x3F)));
        } else if (nUnit < 0x10000) {
            xx_buf_append_char(pOut, (char)(0xE0 | (nUnit >> 12)));
            xx_buf_append_char(pOut, (char)(0x80 | ((nUnit >> 6) & 0x3F)));
            xx_buf_append_char(pOut, (char)(0x80 | (nUnit & 0x3F)));
        } else {
            xx_buf_append_char(pOut, (char)(0xF0 | (nUnit >> 18)));
            xx_buf_append_char(pOut, (char)(0x80 | ((nUnit >> 12) & 0x3F)));
            xx_buf_append_char(pOut, (char)(0x80 | ((nUnit >> 6) & 0x3F)));
            xx_buf_append_char(pOut, (char)(0x80 | (nUnit & 0x3F)));
        }
    }
}

/* Appends an attribute value as text into pOut, XML-escaping it so the output
 * matches the reference's QXmlStreamWriter. Escaping keeps the regex results
 * identical when a value contains &, <, >, or ". */
static void axml_append_escaped(const char *pData, size_t nSize, xx_buf_t *pOut)
{
    size_t i = 0;

    for (i = 0; i < nSize; i++) {
        char c = pData[i];

        switch (c) {
            case '&': xx_buf_append_str(pOut, "&amp;"); break;
            case '<': xx_buf_append_str(pOut, "&lt;"); break;
            case '>': xx_buf_append_str(pOut, "&gt;"); break;
            case '"': xx_buf_append_str(pOut, "&quot;"); break;
            default: xx_buf_append_char(pOut, c); break;
        }
    }
}

/* Namespace map: uri string index -> prefix string index, filled from the
 * start-namespace chunks. The manifest declares just one (android), but a
 * small fixed table covers any file. */
#define AXML_MAX_NS 16

typedef struct {
    uint32_t nUri[AXML_MAX_NS];
    uint32_t nPrefix[AXML_MAX_NS];
    int nCount;
} AxmlNamespaces;

typedef struct {
    char *package_name, *launcher_activity, *activity;
    size_t application_depth, activity_depth, filter_depth;
    uint32_t application_theme, activity_theme, launcher_theme;
    int alias, main_action, launcher;
} AxmlMetadata;

static char *axml_string(const AxmlPool *pool, uint32_t index)
{
    xx_buf_t value;
    if (index >= pool->nStringCount) return NULL;
    xx_buf_init(&value);
    axml_append_string(pool, index, &value);
    return xx_buf_detach(&value, NULL);
}

static int axml_string_equals(const AxmlPool *pool, uint32_t index, const char *text)
{
    char *value = axml_string(pool, index);
    int result = value && !xx_rt_strcmp(value, text);
    xx_mem_free(value);
    return result;
}

/* String-pool indices are references, not XML name identities. A legal pool
 * can contain equal entries at different indices. The common case needs no
 * allocation; uncommon comparisons use the same bounded string decoder. */
static int axml_pool_strings_equal(const AxmlPool *pool, uint32_t a, uint32_t b)
{
    char *left, *right;
    int result;
    if (a == b) return 1;
    if (a == UINT32_MAX || b == UINT32_MAX) return 0;
    left = axml_string(pool, a);
    right = axml_string(pool, b);
    result = left && right && !xx_rt_strcmp(left, right);
    xx_mem_free(left);
    xx_mem_free(right);
    return result;
}

static void axml_metadata_free(AxmlMetadata *metadata)
{
    xx_mem_free(metadata->package_name);
    xx_mem_free(metadata->launcher_activity);
    xx_mem_free(metadata->activity);
    xx_rt_memset(metadata, 0, sizeof(*metadata));
}

static char *axml_expand_activity(const char *package, const char *activity)
{
    xx_buf_t out;
    int relative = activity[0] == '.';
    int simple = !xx_rt_strchr(activity, '.');
    if (!*activity || ((relative || simple) && (!package || !*package))) return NULL;
    xx_buf_init(&out);
    if (relative || simple) {
        xx_buf_append_str(&out, package);
        if (simple) xx_buf_append_char(&out, '.');
    }
    xx_buf_append_str(&out, activity);
    return xx_buf_detach(&out, NULL);
}

/* Metadata is derived from AXML events and namespace URIs, never from the
 * escaped display text. Depth scopes prevent sibling activities and separate
 * intent filters from accidentally combining their declarations. */
static void axml_metadata_start(AxmlMetadata *metadata, const char *name, uint32_t name_namespace, size_t depth)
{
    if (name_namespace != UINT32_MAX) return;
    if (depth == 2 && !xx_rt_strcmp(name, "application")) {
        metadata->application_depth = depth;
    } else if (metadata->application_depth && depth == metadata->application_depth + 1 && (!xx_rt_strcmp(name, "activity") || !xx_rt_strcmp(name, "activity-alias"))) {
        metadata->activity_depth = depth;
        metadata->activity_theme = 0;
        metadata->alias = !xx_rt_strcmp(name, "activity-alias");
        xx_mem_free(metadata->activity);
        metadata->activity = NULL;
    } else if (metadata->activity_depth && depth == metadata->activity_depth + 1 && !xx_rt_strcmp(name, "intent-filter")) {
        metadata->filter_depth = depth;
        metadata->main_action = metadata->launcher = 0;
    }
}

static int axml_metadata_attribute(AxmlMetadata *metadata, const char *element, uint32_t element_namespace, size_t depth, const char *name, int android_namespace,
                                   uint32_t attribute_namespace, const char *value)
{
    if (element_namespace != UINT32_MAX) return 1;
    if (depth == 1 && !xx_rt_strcmp(element, "manifest") && attribute_namespace == UINT32_MAX && !xx_rt_strcmp(name, "package")) {
        if (metadata->package_name) return 0;
        metadata->package_name = xx_str_create(value);
        return metadata->package_name != NULL;
    }
    if (!android_namespace) return 1;
    if (metadata->activity_depth == depth && !xx_rt_strcmp(name, metadata->alias ? "targetActivity" : "name")) {
        if (metadata->activity) return 0;
        metadata->activity = xx_str_create(value);
        return metadata->activity != NULL;
    }
    if (metadata->filter_depth && depth == metadata->filter_depth + 1 && !xx_rt_strcmp(name, "name")) {
        if (!xx_rt_strcmp(element, "action") && !xx_rt_strcmp(value, "android.intent.action.MAIN")) metadata->main_action = 1;
        if (!xx_rt_strcmp(element, "category") && !xx_rt_strcmp(value, "android.intent.category.LAUNCHER")) metadata->launcher = 1;
    }
    return 1;
}

static int axml_metadata_end(AxmlMetadata *metadata, size_t depth)
{
    if (depth == metadata->filter_depth) {
        if (!metadata->launcher_activity && metadata->main_action && metadata->launcher && metadata->activity && *metadata->activity) {
            int relative = metadata->activity[0] == '.' || !xx_rt_strchr(metadata->activity, '.');
            if (!relative || (metadata->package_name && *metadata->package_name)) {
                metadata->launcher_activity = axml_expand_activity(metadata->package_name, metadata->activity);
                if (!metadata->launcher_activity) return 0;
                metadata->launcher_theme = metadata->activity_theme ? metadata->activity_theme : metadata->application_theme;
            }
        }
        metadata->filter_depth = 0;
        metadata->main_action = metadata->launcher = 0;
    }
    if (depth == metadata->activity_depth) {
        metadata->activity_depth = 0;
        xx_mem_free(metadata->activity);
        metadata->activity = NULL;
    }
    if (depth == metadata->application_depth) metadata->application_depth = 0;
    return 1;
}

static void axml_write_attr_name(const AxmlPool *pPool, const AxmlNamespaces *pNs, uint32_t nNsIndex, uint32_t nNameIndex, xx_buf_t *pOut)
{
    int i = 0;

    if (nNsIndex != UINT32_MAX) {
        /* Prefix spelling is not identity: a hostile unrelated namespace
         * may be declared as android, while the real URI uses another name. */
        if (axml_string_equals(pPool, nNsIndex, AXML_ANDROID_URI)) {
            xx_buf_append_str(pOut, "android:");
            axml_append_string(pPool, nNameIndex, pOut);
            return;
        }
        for (i = 0; i < pNs->nCount; i++) {
            if (pNs->nUri[i] == nNsIndex) {
                if (axml_string_equals(pPool, pNs->nPrefix[i], "android")) xx_buf_appendf(pOut, "ns%u", (unsigned)nNsIndex);
                else axml_append_string(pPool, pNs->nPrefix[i], pOut);
                xx_buf_append_char(pOut, ':');

                break;
            }
        }
    }

    axml_append_string(pPool, nNameIndex, pOut);
}

/* Decodes the AXML in pData into element/attribute text. */
static char *axml_decode(const unsigned char *pData, size_t nSize, AxmlMetadata *metadata, xx_pd_struct *pd)
{
    xx_buf_t out;
    AxmlPool pool;
    AxmlNamespaces ns;
    size_t nOffset = 0;
    int bHavePool = 0;
    size_t nAttrBudget = AXML_MAX_ATTRIBUTES;
    uint32_t element_names[AXML_MAX_DEPTH], element_namespaces[AXML_MAX_DEPTH];
    size_t depth = 0;
    int have_root = 0, root_is_manifest = 0;

    xx_rt_memset(&pool, 0, sizeof(pool));
    xx_rt_memset(&ns, 0, sizeof(ns));
    xx_buf_init(&out);

    pool.pData = pData;
    pool.nSize = nSize;

    /* Top chunk must be RES_XML. */
    if ((nSize < 8) || (xx_data_get_u16(pData, nSize, 0, false) != AXML_RES_XML)) {
        xx_buf_free(&out);

        return NULL;
    }

    if (xx_data_get_u16(pData, nSize, 2, false) != 8 || xx_data_get_u32(pData, nSize, 4, false) != nSize) goto invalid;
    nOffset = 8;

    while (nOffset + 8 <= nSize) {
        uint16_t nType = xx_data_get_u16(pData, nSize, nOffset, false);
        uint16_t nHeaderSize = xx_data_get_u16(pData, nSize, nOffset + 2, false);
        uint32_t nChunkSize = xx_data_get_u32(pData, nSize, nOffset + 4, false);

        if (xx_pd_is_stopped(pd) || nHeaderSize < 8 || nChunkSize < nHeaderSize || nChunkSize > nSize - nOffset) goto invalid;

        if (out.size >= AXML_MAX_OUTPUT || !xx_buf_ok(&out)) goto invalid;

        if (nType == AXML_RES_STRING_POOL) {
            if (bHavePool || depth || nHeaderSize < 28 || nChunkSize < 28) goto invalid;
            pool.nEnd = nOffset + nChunkSize;
            pool.nStringCount = xx_data_get_u32(pData, nSize, nOffset + 8, false);
            pool.nFlags = xx_data_get_u32(pData, nSize, nOffset + 16, false);
            pool.nOffsetsBase = nOffset + nHeaderSize;
            pool.nStringsBase = nOffset + xx_data_get_u32(pData, nSize, nOffset + 20, false);
            if (pool.nStringCount > (nChunkSize - nHeaderSize) / 4 || pool.nStringsBase < pool.nOffsetsBase + (size_t)pool.nStringCount * 4 ||
                pool.nStringsBase > pool.nEnd)
                goto invalid;
            bHavePool = 1;
        } else if (nType == AXML_RES_XML_START_NAMESPACE) {
            if (!bHavePool || nChunkSize < 24 || nHeaderSize != 16 || ns.nCount == AXML_MAX_NS) goto invalid;
            {
                ns.nPrefix[ns.nCount] = xx_data_get_u32(pData, nSize, nOffset + 16, false);
                ns.nUri[ns.nCount] = xx_data_get_u32(pData, nSize, nOffset + 20, false);
                if (ns.nPrefix[ns.nCount] >= pool.nStringCount || ns.nUri[ns.nCount] >= pool.nStringCount) goto invalid;
                ns.nCount++;
            }
        } else if (nType == AXML_RES_XML_END_NAMESPACE) {
            if (!bHavePool || nChunkSize < 24 || nHeaderSize != 16 || !ns.nCount) goto invalid;
            if (!axml_pool_strings_equal(&pool, ns.nPrefix[ns.nCount - 1], xx_data_get_u32(pData, nSize, nOffset + 16, false)) ||
                !axml_pool_strings_equal(&pool, ns.nUri[ns.nCount - 1], xx_data_get_u32(pData, nSize, nOffset + 20, false)))
                goto invalid;
            --ns.nCount;
        } else if (nType == AXML_RES_XML_START_ELEMENT) {
            uint32_t nName = xx_data_get_u32(pData, nSize, nOffset + 20, false);
            uint32_t nNamespace = xx_data_get_u32(pData, nSize, nOffset + 16, false);
            uint16_t nAttrCount = xx_data_get_u16(pData, nSize, nOffset + 28, false);
            uint16_t attr_start, attr_size;
            size_t nAttrOffset;
            char *element;
            if (!bHavePool || nHeaderSize != 16 || nChunkSize < 36 || nName >= pool.nStringCount || (nNamespace != UINT32_MAX && nNamespace >= pool.nStringCount) ||
                depth == AXML_MAX_DEPTH)
                goto invalid;
            if (!depth && have_root) goto invalid;
            element = axml_string(&pool, nName);
            if (!element) goto invalid;
            if (!depth) {
                have_root = 1;
                root_is_manifest = nNamespace == UINT32_MAX && !xx_rt_strcmp(element, "manifest");
            }
            element_names[depth] = nName;
            element_namespaces[depth] = nNamespace;
            ++depth;
            if (root_is_manifest) axml_metadata_start(metadata, element, nNamespace, depth);
            attr_start = xx_data_get_u16(pData, nSize, nOffset + 24, false);
            attr_size = xx_data_get_u16(pData, nSize, nOffset + 26, false);
            if (attr_start < 20 || attr_size < 20 || attr_start > nChunkSize - 16) {
                xx_mem_free(element);
                goto invalid;
            }
            nAttrOffset = nOffset + 16 + attr_start;
            if (nAttrCount > (nOffset + nChunkSize - nAttrOffset) / attr_size) {
                xx_mem_free(element);
                goto invalid;
            }
            uint16_t a = 0;

            xx_buf_append_char(&out, '<');
            axml_append_string(&pool, nName, &out);

            for (a = 0; a < nAttrCount; a++) {
                size_t nAt = nAttrOffset + (size_t)a * attr_size;
                uint32_t nAttrNs = 0;
                uint32_t nAttrName = 0;
                uint8_t nDataType = 0;
                uint32_t nAttrData = 0;

                if (nAt + 20 > nOffset + nChunkSize || xx_pd_is_stopped(pd)) {
                    xx_mem_free(element);
                    goto invalid;
                }

                /* Each attribute can emit a string-pool entry of up to
                 * 0x10000 bytes, so the attribute budget alone does not bound
                 * the decoded text. */
                if (out.size >= AXML_MAX_OUTPUT || !xx_buf_ok(&out)) {
                    xx_mem_free(element);
                    goto invalid;
                }

                /* Overlapping START_ELEMENT chunks that each declare 0xFFFF
                 * attributes make this quadratic, so the decode as a whole
                 * gets a budget. Real manifests use a few hundred.          */
                if (nAttrBudget == 0) {
                    xx_mem_free(element);
                    goto invalid;
                }

                nAttrBudget--;

                nAttrNs = xx_data_get_u32(pData, nSize, nAt + 0, false);
                nAttrName = xx_data_get_u32(pData, nSize, nAt + 4, false);
                nDataType = pData[nAt + 15]; /* HEADER_XML_ATTRIBUTE.dataType */
                nAttrData = xx_data_get_u32(pData, nSize, nAt + 16, false);
                if (nAttrName >= pool.nStringCount || (nAttrNs != UINT32_MAX && nAttrNs >= pool.nStringCount) || (nDataType == 3 && nAttrData >= pool.nStringCount)) {
                    xx_mem_free(element);
                    goto invalid;
                }

                xx_buf_append_char(&out, ' ');
                axml_write_attr_name(&pool, &ns, nAttrNs, nAttrName, &out);
                xx_buf_append_str(&out, "=\"");

                if (nDataType == 1) {
                    /* Record theme IDs directly from the typed manifest attribute. */
                    if (root_is_manifest && nNamespace == UINT32_MAX &&
                        axml_string_equals(&pool, nAttrNs, AXML_ANDROID_URI) &&
                        axml_string_equals(&pool, nAttrName, "theme")) {
                        if (metadata->activity_depth == depth) metadata->activity_theme = nAttrData;
                        else if (metadata->application_depth == depth) metadata->application_theme = nAttrData;
                    }
                    /* Reference: @hex. */
                    xx_buf_appendf(&out, "@%x", (unsigned)nAttrData);
                } else if (nDataType == 3) {
                    /* String: escape so the text matches the reference. */
                    xx_buf_t value;

                    xx_buf_init(&value);
                    axml_append_string(&pool, nAttrData, &value);
                    axml_append_escaped(value.data ? value.data : "", value.size, &out);
                    if (!xx_buf_ok(&value)) out.failed = true;
                    if (root_is_manifest && xx_buf_ok(&value)) {
                        char *name = axml_string(&pool, nAttrName);
                        int android_namespace = axml_string_equals(&pool, nAttrNs, AXML_ANDROID_URI);
                        int ok = name && axml_metadata_attribute(metadata, element, nNamespace, depth, name, android_namespace, nAttrNs, value.data ? value.data : "");
                        xx_mem_free(name);
                        if (!ok) {
                            xx_buf_free(&value);
                            xx_mem_free(element);
                            goto invalid;
                        }
                    }
                    xx_buf_free(&value);
                } else if (nDataType == 16) {
                    xx_buf_appendf(&out, "%d", (int)nAttrData);
                } else if (nDataType == 17) {
                    xx_buf_appendf(&out, "0x%x", (unsigned)nAttrData);
                } else if (nDataType == 18) {
                    xx_buf_append_str(&out, nAttrData != 0 ? "true" : "false");
                }

                xx_buf_append_char(&out, '"');
            }

            xx_buf_append_char(&out, '>');
            xx_buf_append_char(&out, '\n');
            xx_mem_free(element);
        } else if (nType == AXML_RES_XML_END_ELEMENT) {
            uint32_t nName;
            if (!bHavePool || nHeaderSize != 16 || nChunkSize < 24 || !depth) goto invalid;
            /* XAndroidBinary::recordToString ignores the END chunk's name and
             * namespace (QXmlStreamWriter::writeEndElement closes the open
             * element), so an obfuscated manifest whose END names do not match
             * still decodes; close the element that was opened. */
            nName = element_names[depth - 1];
            if (root_is_manifest && !axml_metadata_end(metadata, depth)) goto invalid;
            --depth;
            xx_buf_append_str(&out, "</");
            axml_append_string(&pool, nName, &out);
            xx_buf_append_str(&out, ">\n");
        }

        nOffset += nChunkSize;
    }

    if (!bHavePool || !have_root || nOffset != nSize || out.size > AXML_MAX_OUTPUT || !xx_buf_ok(&out) || xx_pd_is_stopped(pd)) goto invalid;
    /* Legacy inspection accepts START-only trees. Text stays available, but
     * the structured metadata requires a completely matched root tree. */
    if (depth) axml_metadata_free(metadata);
    return xx_buf_detach(&out, NULL);
invalid:
    xx_buf_free(&out);
    return NULL;
}

/* A bounded, typed binary-XML visitor for consumers such as layout
 * inflation. The visitor must discard its partial result if this fails. */
bool xx_apk_visit_binary_xml(const uint8_t *bytes, size_t size, xx_apk_xml_visitor visitor, void *context)
{
    AxmlPool pool = {0};
    uint32_t names[64], spaces[64];
    size_t off = 8, depth = 0;
    bool have_pool = false, have_root = false;
    if (!bytes || !visitor || size < 8 || size > AXML_MAX_OUTPUT ||
        xx_data_get_u16(bytes,size,0,false) != AXML_RES_XML || xx_data_get_u16(bytes,size,2,false) != 8 ||
        xx_data_get_u32(bytes,size,4,false) != size) return false;
    pool.pData = bytes; pool.nSize = size;
    while (off <= size && size - off >= 8) {
        uint16_t type = xx_data_get_u16(bytes,size,off,false), header = xx_data_get_u16(bytes,size,off+2,false);
        uint32_t chunk = xx_data_get_u32(bytes,size,off+4,false);
        if (header < 8 || chunk < header || chunk > size-off) return false;
        if (type == AXML_RES_STRING_POOL) {
            uint32_t start;
            if (have_pool || have_root || header < 28 || chunk < 28) return false;
            pool.nEnd=off+chunk; pool.nStringCount=xx_data_get_u32(bytes,size,off+8,false);
            pool.nFlags=xx_data_get_u32(bytes,size,off+16,false); start=xx_data_get_u32(bytes,size,off+20,false);
            pool.nOffsetsBase=off+header;
            if ((pool.nFlags & ~0x101u) || pool.nStringCount > 65536 || pool.nStringCount > (chunk-header)/4 || start > chunk ||
                start < header+(size_t)pool.nStringCount*4) return false;
            pool.nStringsBase=off+start; have_pool=true;
        } else if (type == AXML_RES_XML_START_ELEMENT) {
            uint32_t name, space; uint16_t count, start, stride; size_t at;
            xx_apk_xml_attribute attrs[64] = {{0}}; char *element = NULL; bool ok = false;
            if (!have_pool || header != 16 || chunk < 36 || depth == 64) return false;
            name=xx_data_get_u32(bytes,size,off+20,false); space=xx_data_get_u32(bytes,size,off+16,false);
            count=xx_data_get_u16(bytes,size,off+28,false); start=xx_data_get_u16(bytes,size,off+24,false);
            stride=xx_data_get_u16(bytes,size,off+26,false);
            if (name >= pool.nStringCount || (space != UINT32_MAX && space >= pool.nStringCount) || count > 64 ||
                start < 20 || stride < 20 || start > chunk-16 || count > (chunk-16-start)/stride || (!depth && have_root)) return false;
            element=axml_string(&pool,name); if (!element) return false;
            at=off+16+start;
            for (size_t i=0;i<count;++i) {
                size_t a=at+i*stride; uint32_t ns=xx_data_get_u32(bytes,size,a,false), an=xx_data_get_u32(bytes,size,a+4,false);
                uint8_t value_type=bytes[a+15]; uint32_t value=xx_data_get_u32(bytes,size,a+16,false);
                if (an >= pool.nStringCount || (ns != UINT32_MAX && ns >= pool.nStringCount) ||
                    xx_data_get_u16(bytes,size,a+12,false) != 8 || bytes[a+14] || (value_type == 3 && value >= pool.nStringCount)) goto xml_done;
                attrs[i].name=axml_string(&pool,an); attrs[i].namespace_uri=ns == UINT32_MAX ? NULL : axml_string(&pool,ns);
                attrs[i].type=value_type; attrs[i].data=value; attrs[i].text=value_type == 3 ? axml_string(&pool,value) : NULL;
                if (!attrs[i].name || (ns != UINT32_MAX && !attrs[i].namespace_uri) || (value_type == 3 && !attrs[i].text)) goto xml_done;
            }
            ok=visitor(context,true,element,attrs,count);
            if (ok) { names[depth]=name; spaces[depth]=space; ++depth; have_root=true; }
xml_done:
            for (size_t i=0;i<count;++i) { xx_mem_free((void *)attrs[i].name); xx_mem_free((void *)attrs[i].namespace_uri); xx_mem_free((void *)attrs[i].text); }
            xx_mem_free(element);
            if (!ok) return false;
        } else if (type == AXML_RES_XML_END_ELEMENT) {
            uint32_t name, space; char *element; bool ok;
            if (!have_pool || header != 16 || chunk < 24 || !depth) return false;
            name=xx_data_get_u32(bytes,size,off+20,false); space=xx_data_get_u32(bytes,size,off+16,false);
            if (name != names[depth-1] || space != spaces[depth-1]) return false;
            element=axml_string(&pool,name); if (!element) return false;
            ok=visitor(context,false,element,NULL,0); xx_mem_free(element); if (!ok) return false;
            --depth;
        }
        off += chunk;
    }
    return have_pool && have_root && !depth && off == size;
}

static unsigned apk_ascii_fold(unsigned c)
{
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static bool apk_config_part_valid(const char value[3])
{
    if (!value[0]) return !value[1] && !value[2];
    return value[1] && !value[2] && apk_ascii_fold((unsigned char)value[0]) >= 'a' &&
        apk_ascii_fold((unsigned char)value[0]) <= 'z' && apk_ascii_fold((unsigned char)value[1]) >= 'a' &&
        apk_ascii_fold((unsigned char)value[1]) <= 'z';
}

/* Only the supported qualifier subset participates in selection. Unknown
 * qualifiers exclude that candidate rather than being silently ignored. */
static bool apk_config_match(const uint8_t *wire, size_t size, const xx_apk_resource_config *want,
                             unsigned *locale, unsigned *density, unsigned *sdk)
{
    unsigned lang0 = size > 8 ? wire[8] : 0, lang1 = size > 9 ? wire[9] : 0;
    unsigned region0 = size > 10 ? wire[10] : 0, region1 = size > 11 ? wire[11] : 0;
    unsigned d = size >= 16 ? (unsigned)wire[14] | ((unsigned)wire[15] << 8) : 0;
    unsigned v = size >= 26 ? (unsigned)wire[24] | ((unsigned)wire[25] << 8) : 0;
    for (size_t i = 4; i < size; ++i)
        if (i != 8 && i != 9 && i != 10 && i != 11 && i != 14 && i != 15 && i != 24 && i != 25 && wire[i]) return false;
    if (!!lang0 != !!lang1 || !!region0 != !!region1 || (region0 && !lang0)) return false;
    if (lang0 && (!want->language[0] || apk_ascii_fold(lang0) != apk_ascii_fold((unsigned char)want->language[0]) ||
                  apk_ascii_fold(lang1) != apk_ascii_fold((unsigned char)want->language[1]))) return false;
    if (region0 && (!want->region[0] || apk_ascii_fold(region0) != apk_ascii_fold((unsigned char)want->region[0]) ||
                    apk_ascii_fold(region1) != apk_ascii_fold((unsigned char)want->region[1]))) return false;
    /* Density fallback is deliberately limited to exact or unqualified. */
    if (d && (!want->density || d != want->density)) return false;
    if (v && (!want->sdk_version || v > want->sdk_version)) return false;
    *locale = (lang0 ? 1u : 0u) + (region0 ? 1u : 0u);
    *density = d ? 1u : 0u;
    *sdk = v;
    return true;
}

typedef struct apk_resource_table {
    uint8_t *bytes;
    size_t size, packages;
    AxmlPool pool;
    xx_apk_resource_config config;
} apk_resource_table;

static bool apk_resource_open(apk_resource_table *t, xx_apk *apk, const xx_apk_resource_config *config)
{
    size_t off; uint16_t header; uint32_t chunk, count, start;
    xx_rt_memset(t,0,sizeof(*t));
    if (!apk) return false;
    if (config) t->config=*config;
    if (!apk_config_part_valid(t->config.language) || !apk_config_part_valid(t->config.region) ||
        (t->config.region[0] && !t->config.language[0])) return false;
    if (!xx_zip_read_file(&apk->zip,"resources.arsc",AXML_MAX_OUTPUT,&t->bytes,&t->size,NULL)) return false;
    if (t->size<12 || xx_data_get_u16(t->bytes,t->size,0,false)!=2 || xx_data_get_u16(t->bytes,t->size,2,false)<12 ||
        xx_data_get_u32(t->bytes,t->size,4,false)!=t->size) goto fail;
    off=xx_data_get_u16(t->bytes,t->size,2,false);
    if (off>t->size || t->size-off<28 || xx_data_get_u16(t->bytes,t->size,off,false)!=1) goto fail;
    header=xx_data_get_u16(t->bytes,t->size,off+2,false); chunk=xx_data_get_u32(t->bytes,t->size,off+4,false);
    count=xx_data_get_u32(t->bytes,t->size,off+8,false); start=xx_data_get_u32(t->bytes,t->size,off+20,false);
    if (header<28 || chunk<header || chunk>t->size-off || count>65536 || count>(chunk-header)/4 ||
        start>chunk || start<header+(size_t)count*4) goto fail;
    t->pool.pData=t->bytes; t->pool.nSize=t->size; t->pool.nEnd=off+chunk; t->pool.nStringCount=count;
    t->pool.nFlags=xx_data_get_u32(t->bytes,t->size,off+16,false); if (t->pool.nFlags & ~0x101u) goto fail;
    t->pool.nOffsetsBase=off+header; t->pool.nStringsBase=off+start; t->packages=off+chunk;
    return true;
fail:
    xx_mem_free(t->bytes); t->bytes=NULL; return false;
}

/* Find a validated selected entry; its enclosing chunk end is returned for
 * bounded access to either a scalar value or a style map. */
static bool apk_resource_find(const apk_resource_table *t, uint32_t id, size_t *entry, size_t *end)
{
    const uint8_t *bytes=t->bytes; size_t size=t->size, package=t->packages, best=0, best_end=0;
    unsigned best_locale=0, best_density=0, best_sdk=0; bool found=false;
    if (!id) return false;
    while (package<=size && size-package>=8) {
        uint16_t ptype=xx_data_get_u16(bytes,size,package,false), ph=xx_data_get_u16(bytes,size,package+2,false);
        uint32_t plen=xx_data_get_u32(bytes,size,package+4,false);
        if (ph<8 || plen<ph || plen>size-package) return false;
        if (ptype==0x0200 && ph>=284 && plen>=ph && xx_data_get_u32(bytes,size,package+8,false)==(id>>24)) {
            uint32_t type_offset=ph>=288 ? xx_data_get_u32(bytes,size,package+284,false) : 0;
            size_t child=package+ph, pend=package+plen;
            if (type_offset>255u) return false;
            while (child<=pend && pend-child>=8) {
                uint16_t ct=xx_data_get_u16(bytes,size,child,false), ch=xx_data_get_u16(bytes,size,child+2,false);
                uint32_t clen=xx_data_get_u32(bytes,size,child+4,false);
                if (ch<8 || clen<ch || clen>pend-child) return false;
                if (ct==0x0201 && ch>=24 && clen>=ch && (uint32_t)bytes[child+8]+type_offset==((id>>16)&255u)) {
                    uint32_t n=xx_data_get_u32(bytes,size,child+12,false), start=xx_data_get_u32(bytes,size,child+16,false);
                    uint32_t config_size=xx_data_get_u32(bytes,size,child+20,false), index=id&65535u;
                    unsigned locale,density,sdk;
                    if (bytes[child+9] || config_size<4 || config_size>(uint32_t)ch-20u || n>65536u || n>(clen-ch)/4 ||
                        start>clen || start<(uint32_t)ch+n*4u) return false;
                    if (apk_config_match(bytes+child+20,config_size,&t->config,&locale,&density,&sdk) && index<n) {
                        uint32_t relative=xx_data_get_u32(bytes,size,child+ch+(size_t)index*4,false);
                        if (relative!=UINT32_MAX) {
                            size_t pos, entry_end; uint16_t esize,flags;
                            if ((relative&3u) || relative>clen-start || clen-start-relative<16) return false;
                            pos=child+start+relative;
                            entry_end=child+clen;
                            for (uint32_t j=0;j<n;++j) {
                                uint32_t other=xx_data_get_u32(bytes,size,child+ch+(size_t)j*4,false);
                                if (other!=UINT32_MAX && other>relative && other<=clen-start && child+start+other<entry_end)
                                    entry_end=child+start+other;
                            }
                            if (entry_end-pos<16) return false;
                            esize=xx_data_get_u16(bytes,size,pos,false); flags=xx_data_get_u16(bytes,size,pos+2,false);
                            if ((flags&~7u) || ((flags&1u) ? esize!=16 : esize!=8)) return false;
                            if ((flags&1u) && xx_data_get_u32(bytes,size,pos+12,false)>(entry_end-pos-16)/12) return false;
                            if (!found || locale>best_locale || (locale==best_locale && density>best_density) ||
                                (locale==best_locale && density==best_density && sdk>best_sdk)) {
                                best=pos; best_end=entry_end; best_locale=locale; best_density=density; best_sdk=sdk; found=true;
                            }
                        }
                    }
                }
                child+=clen;
            }
            if (child!=pend) return false;
        }
        package+=plen;
    }
    if (!found || package!=size) return false;
    *entry=best; *end=best_end; return true;
}

static bool apk_resource_scalar(const apk_resource_table *t, size_t at, size_t end, xx_apk_resource_value *value)
{
    uint8_t type;
    if (at>end || end-at<8 || xx_data_get_u16(t->bytes,t->size,at,false)!=8 || t->bytes[at+2]) return false;
    type=t->bytes[at+3];
    if (type>8 && !(type>=16 && type<=18) && !(type>=28 && type<=31)) return false;
    value->type=type; value->data=xx_data_get_u32(t->bytes,t->size,at+4,false);
    return true;
}

static bool apk_resource_resolve_value(const apk_resource_table *t, xx_apk_resource_value *value, char *text, size_t capacity)
{
    for (unsigned hops=0;hops<16;++hops) {
        if (value->type==1) {
            size_t pos,end;
            if (!value->data || !apk_resource_find(t,value->data,&pos,&end) ||
                (xx_data_get_u16(t->bytes,t->size,pos+2,false)&1u) || !apk_resource_scalar(t,pos+8,end,value)) return false;
        } else if (value->type==3) {
            char *s=axml_string(&t->pool,value->data); size_t length;
            if (!s) return false;
            length=xx_rt_strlen(s);
            if (length>=capacity) { xx_mem_free(s); return false; }
            xx_rt_memcpy(text,s,length+1); xx_mem_free(s); return true;
        } else return true;
    }
    return false;
}

bool xx_apk_dimension_to_pixels(const xx_apk_resource_value *value, double density,
                                double scaled_density, double *pixels)
{
    static const double radix_multiplier[4] = { 1.0 / 256.0, 1.0 / 32768.0,
                                                1.0 / 8388608.0, 1.0 / 2147483648.0 };
    uint32_t packed, mantissa, unit, radix;
    double signed_mantissa, result, scale;
    if (!value || !pixels || value->type != 5 || !(density > 0.0) || !(scaled_density > 0.0) ||
        density > DBL_MAX || scaled_density > DBL_MAX) return false;
    packed = value->data; unit = packed & 15u; radix = (packed >> 4) & 3u;
    if (unit > 2 || (packed & 0xc0u)) return false;
    mantissa = packed & 0xffffff00u;
    signed_mantissa = (mantissa & 0x80000000u) ? (double)mantissa - 4294967296.0 : (double)mantissa;
    scale = unit == 1 ? density : unit == 2 ? scaled_density : 1.0;
    result = signed_mantissa * radix_multiplier[radix];
    if ((result > 1.0 || result < -1.0) && scale > DBL_MAX / (result < 0.0 ? -result : result)) return false;
    *pixels = result * scale;
    return true;
}

bool xx_apk_density_to_dpi(double density, uint16_t *dpi)
{
    double scaled;
    if (!dpi || !(density > 0.0) || density > 65533.499999 / 160.0) return false;
    scaled = density * 160.0;
    if (scaled < 0.5) return false;
    *dpi = (uint16_t)(scaled + 0.5);
    return true;
}

bool xx_apk_resolve_resource_value_for_config(xx_apk *apk, uint32_t id, const xx_apk_resource_config *config,
                                               xx_apk_resource_value *value, char *text, size_t capacity)
{
    apk_resource_table t; size_t pos,end; xx_apk_resource_value result={0}; bool ok=false;
    if (!value || !text || !capacity) return false;
    text[0]=0; xx_rt_memset(value,0,sizeof(*value));
    if (!apk_resource_open(&t,apk,config)) return false;
    if (apk_resource_find(&t,id,&pos,&end) && !(xx_data_get_u16(t.bytes,t.size,pos+2,false)&1u) &&
        apk_resource_scalar(&t,pos+8,end,&result) && apk_resource_resolve_value(&t,&result,text,capacity)) {
        *value=result; ok=true;
    }
    xx_mem_free(t.bytes); return ok;
}

bool xx_apk_resolve_style_attribute_for_config(xx_apk *apk, uint32_t style_id, uint32_t attribute_id,
                                               const xx_apk_resource_config *config, xx_apk_resource_value *value,
                                               char *text, size_t capacity)
{
    apk_resource_table t; xx_apk_resource_value result={0}; bool ok=false;
    if (!style_id || !attribute_id || !value || !text || !capacity) return false;
    text[0]=0; xx_rt_memset(value,0,sizeof(*value));
    if (!apk_resource_open(&t,apk,config)) return false;
    for (unsigned hops=0;hops<16 && style_id;++hops) {
        size_t pos,end; uint32_t count,parent;
        if (!apk_resource_find(&t,style_id,&pos,&end) || !(xx_data_get_u16(t.bytes,t.size,pos+2,false)&1u)) break;
        parent=xx_data_get_u32(t.bytes,t.size,pos+8,false); count=xx_data_get_u32(t.bytes,t.size,pos+12,false);
        if (count>4096 || pos>end || end-pos<16 || count>(end-pos-16)/12) break;
        for (uint32_t i=0;i<count;++i) {
            size_t item=pos+16+(size_t)i*12;
            if (xx_data_get_u32(t.bytes,t.size,item,false)==attribute_id) {
                if (apk_resource_scalar(&t,item+4,end,&result) && apk_resource_resolve_value(&t,&result,text,capacity)) {
                    *value=result; ok=true;
                }
                goto done_style;
            }
        }
        if (parent==style_id) break;
        style_id=parent;
    }
done_style:
    xx_mem_free(t.bytes); return ok;
}

bool xx_apk_resolve_resource_string_for_config(xx_apk *apk, uint32_t id, const xx_apk_resource_config *config,
                                                char *out, size_t capacity)
{
    xx_apk_resource_value value;
    return xx_apk_resolve_resource_value_for_config(apk,id,config,&value,out,capacity) && value.type==3;
}

bool xx_apk_resolve_resource_string(xx_apk *apk, uint32_t id, char *out, size_t capacity)
{
    return xx_apk_resolve_resource_string_for_config(apk,id,NULL,out,capacity);
}


/* Selectors are evaluated in declaration order, while validating every item. */
typedef struct {
    unsigned depth, states, items;
    bool selected, closed;
    xx_apk_resource_value value;
} apk_selector_context;

static bool apk_selector_visit(void *opaque, bool start, const char *name,
                               const xx_apk_xml_attribute *attrs, size_t count)
{
    apk_selector_context *c = (apk_selector_context *)opaque;
    if (!start) {
        if (!c->depth) return false;
        if (c->depth == 1) c->closed = true;
        --c->depth;
        return true;
    }
    if (!c->depth) {
        if (xx_rt_strcmp(name,"selector") || count || c->closed) return false;
    } else if (c->depth == 1) {
        bool match = true, have_value = false;
        xx_apk_resource_value value = {0};
        if (xx_rt_strcmp(name,"item") || ++c->items > 256) return false;
        for (size_t i=0;i<count;++i) {
            unsigned flag = 0;
            const xx_apk_xml_attribute *a = &attrs[i];
            if (!a->namespace_uri || xx_rt_strcmp(a->namespace_uri,AXML_ANDROID_URI)) return false;
            if (!xx_rt_strcmp(a->name,"state_enabled")) flag = XX_APK_COLOR_STATE_ENABLED;
            else if (!xx_rt_strcmp(a->name,"state_pressed")) flag = XX_APK_COLOR_STATE_PRESSED;
            else if (!xx_rt_strcmp(a->name,"state_checked")) flag = XX_APK_COLOR_STATE_CHECKED;
            else if (!xx_rt_strcmp(a->name,"color") || !xx_rt_strcmp(a->name,"drawable")) {
                if (have_value || !(a->type == 1 || a->type == 2 || (a->type >= 28 && a->type <= 31))) return false;
                have_value = true; value.type = a->type; value.data = a->data;
            } else return false;
            if (flag) {
                if (a->type != 18) return false;
                if (!!(c->states & flag) != !!a->data) match = false;
            }
        }
        if (!have_value) return false;
        if (match && !c->selected) { c->selected = true; c->value = value; }
    } else return false;
    ++c->depth;
    return true;
}

bool xx_apk_resolve_color_for_state(xx_apk *apk, uint32_t resource_id, const xx_apk_resource_config *config,
                                   uint32_t theme_id, uint32_t states, uint32_t *argb)
{
    xx_apk_resource_value value = {1, resource_id};
    char path[1024] = {0};
    if (!apk || !resource_id || !argb || (states & ~(XX_APK_COLOR_STATE_ENABLED | XX_APK_COLOR_STATE_PRESSED | XX_APK_COLOR_STATE_CHECKED))) return false;
    for (unsigned hops=0;hops<16;++hops) {
        if (value.type == 1) {
            if (!xx_apk_resolve_resource_value_for_config(apk,value.data,config,&value,path,sizeof(path))) return false;
        } else if (value.type == 2) {
            if (!theme_id || !xx_apk_resolve_style_attribute_for_config(apk,theme_id,value.data,config,&value,path,sizeof(path))) return false;
        } else if (value.type == 3) {
            uint8_t *bytes = NULL; size_t size = 0, len = xx_rt_strlen(path);
            apk_selector_context context = {0}; bool ok;
            if (len < 8 || xx_rt_strncmp(path,"res/",4) || xx_rt_strcmp(path+len-4,".xml") ||
                !xx_zip_read_file(&apk->zip,path,1024*1024,&bytes,&size,NULL)) return false;
            context.states=states;
            ok=xx_apk_visit_binary_xml(bytes,size,apk_selector_visit,&context);
            xx_mem_free(bytes);
            if (!ok || !context.closed || !context.items || !context.selected) return false;
            value=context.value;
        } else if (value.type >= 28 && value.type <= 31) {
            /* Compiled Android colors are represented in expanded ARGB form. */
            *argb = (value.type == 29 || value.type == 31) ? (value.data | 0xff000000u) : value.data;
            return true;
        } else return false;
    }
    return false;
}

bool xx_apk_get_launcher_theme(xx_apk *apk, uint32_t *theme_id)
{
    uint8_t *data = NULL; size_t size = 0; AxmlMetadata metadata; char *text;
    bool ok;
    if (!apk || !theme_id || !xx_zip_read_file(&apk->zip,"AndroidManifest.xml",AXML_MAX_OUTPUT,&data,&size,NULL)) return false;
    xx_rt_memset(&metadata,0,sizeof(metadata));
    text=axml_decode(data,size,&metadata,NULL); xx_mem_free(data);
    ok=text && metadata.launcher_activity;
    if (ok) *theme_id=metadata.launcher_theme;
    xx_mem_free(text); axml_metadata_free(&metadata);
    return ok;
}

bool xx_apk_analyze(xx_apk *apk, xx_pd_struct *pd)
{
    uint8_t *data = NULL;
    size_t size = 0;
    AxmlMetadata metadata;
    char *text;
    if (!apk || xx_pd_is_stopped(pd)) return false;
    if (apk->manifest_text) return true;
    if (!xx_zip_read_file(&apk->zip, "AndroidManifest.xml", AXML_MAX_OUTPUT, &data, &size, pd)) return false;
    xx_rt_memset(&metadata, 0, sizeof(metadata));
    text = axml_decode(data, size, &metadata, pd);
    xx_mem_free(data);
    if (text) {
        apk->manifest_text = text;
        apk->package_name = metadata.package_name;
        metadata.package_name = NULL;
        apk->launcher_activity = metadata.launcher_activity;
        metadata.launcher_activity = NULL;
    }
    axml_metadata_free(&metadata);
    return text != NULL;
}
const char *xx_apk_get_manifest(const xx_apk *apk)
{
    return apk && apk->manifest_text ? apk->manifest_text : "";
}
const char *xx_apk_get_package_name(const xx_apk *apk)
{
    return apk && apk->package_name ? apk->package_name : "";
}
const char *xx_apk_get_launcher_activity(const xx_apk *apk)
{
    return apk && apk->launcher_activity ? apk->launcher_activity : "";
}
char *xx_apk_manifest_record(const xx_apk *apk, const char *key)
{
    const char *p = xx_apk_get_manifest(apk), *end = p + xx_rt_strlen(p);
    size_t n;
    if (!key) return xx_str_create("");
    n = xx_rt_strlen(key);
    for (; p < end; ++p) {
        size_t left = (size_t)(end - p);
        if (left >= 2 && n <= left - 2 && !xx_rt_strncmp(p, key, n) && p[n] == '=' && p[n + 1] == '"') {
            const char *start = p + n + 2, *finish = start;
            while (finish < end && *finish != '"') ++finish;
            char *result = xx_str_create_len((size_t)(finish - start));
            if (result) xx_rt_memcpy(result, start, (size_t)(finish - start));
            return result;
        }
    }
    return xx_str_create("");
}
