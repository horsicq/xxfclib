/* Internal cached archive-size helper; preserves callback failure policies. */
#ifndef XX_ARCHIVE_READER_COMMON_H
#define XX_ARCHIVE_READER_COMMON_H

#include "xxfclib/formats/xx_format.h"

static inline int64_t xx_archive_size_cached(Abstractformat *self, xx_pd_struct *pd, int64_t failure, bool require_valid)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return failure;
    }
    return (!require_valid || self->is_valid) ? self->format_size : failure;
}

/* Lazy record count: evaluate count_expr after base handling and optional validity.
 * Arguments must be side-effect-free; count_expr may access a concrete reader field. */
#define XX_ARCHIVE_COUNT_CACHED_BODY(object, progress, count_expr, require_valid) \
    { if (!object || (!object->base_info_handled && !xx_format_handle_base_info(object, progress))) return 0U; \
      return (!(require_valid) || object->is_valid) ? (count_expr) : 0U; }

#endif /* XX_ARCHIVE_READER_COMMON_H */
