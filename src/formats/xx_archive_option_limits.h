/* Shared private numeric-option reader (E34). */
#ifndef XX_ARCHIVE_OPTION_LIMITS_H
#define XX_ARCHIVE_OPTION_LIMITS_H

#include "xxfclib/formats/xx_format.h"

/* Keep operation/format precedence in the existing resolver. An invalid
 * operation value returns fallback; it never retries format options. */
static inline uint64_t xx_archive_option_limit(Abstractformat *self, const xx_list_s *options, uint32_t id, uint64_t fallback)
{
    const xx_var *value = xx_format_resolve_extra_parameter(self, options, id);
    if (!value) return fallback;
    switch (value->type) {
        case XX_VAR_TYPE_UINT8:
        case XX_VAR_TYPE_UINT16:
        case XX_VAR_TYPE_UINT32:
        case XX_VAR_TYPE_UINT64: return xx_var_get_u64(value);
        case XX_VAR_TYPE_INT8:
        case XX_VAR_TYPE_INT16:
        case XX_VAR_TYPE_INT32:
        case XX_VAR_TYPE_INT64: {
            int64_t n = xx_var_get_i64(value);
            return n < 0 ? fallback : (uint64_t)n;
        }
        default: return fallback;
    }
}

#endif
