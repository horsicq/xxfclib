/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * InstallShield Java Edition launcher (Setup.exe that starts a Java VM on
 * the class it carries). Layout measured on F:\ARC_error7 sample
 * 99_waybsmjqbcjtjhic_Setup.Exe:
 *
 *   PE overlay (the end of the furthest section's raw data), then per file
 *     char name[]   NUL-terminated ANSI ("isjCommandLine", "isjURL",
 *                   "isjsetup.class")
 *     u32 0
 *     u32 size
 *     size bytes, stored
 *   and a 4-byte trailer at the end of the file:
 *     u32 overlay   file offset of the first record
 *
 * The first name must start with "isj"; the chain must end exactly at the
 * trailer, whose second word names the overlay. Nothing is executed.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/installer/installshield_java/xx_installshield_java.h"
#include "../../common/xx_carrier_helpers.h"

#ifdef INSTALLSHIELD_JAVA
#define XX_INSTALLSHIELD_JAVA_FILE_TYPE XX_FILE_TYPE_INSTALLSHIELD_JAVA
#else
#define XX_INSTALLSHIELD_JAVA_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define ISJ_MAX_NAME 255U
#define ISJ_MAX_FILES 4096U
#define ISJ_TRAILER 4

/* One record head at `at`: the name (copied to `name`) and the size. */
static bool isj_head(Abstractformat *f, int64_t at, int64_t end, char *name, uint32_t *size, int64_t *data)
{
    uint8_t h[ISJ_MAX_NAME + 1U + 8U];
    size_t n = sizeof(h), i;
    if (end - at < 10) return false;
    if ((int64_t)n > end - at) n = (size_t)(end - at);
    if (!pm_read(f, at, h, n)) return false;
    for (i = 0; i < n && h[i]; ++i)
        if (h[i] < 0x20U || h[i] > 0x7EU || i >= ISJ_MAX_NAME) return false;
    if (i == 0 || i + 9U > n) return false;
    if (xx_data_get_u32(h + i + 1U, 4, 0, false) != 0U) return false;
    xx_rt_memcpy(name, h, i);
    name[i] = 0;
    *size = xx_data_get_u32(h + i + 5U, 4, 0, false);
    *data = at + (int64_t)i + 9;
    return (int64_t)*size <= end - *data;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    int64_t overlay, cabinet, cabinet_end, total = pm_available(f), end, at;
    uint8_t trailer[ISJ_TRAILER];
    char name[ISJ_MAX_NAME + 1U];
    uint32_t i;
    if (!carrier_pe(f, &overlay, &cabinet, &cabinet_end, pd) || overlay <= 0 || total - overlay < 10 + ISJ_TRAILER) return false;
    if (!pm_read(f, total - ISJ_TRAILER, trailer, ISJ_TRAILER) || (int64_t)xx_data_get_u32(trailer, 4, 0, false) != overlay) return false;
    end = total - ISJ_TRAILER;
    at = overlay;
    for (i = 0; at < end; ++i) {
        uint32_t size;
        int64_t data;
        pm_member *m;
        if (carrier_stop(pd) || i >= ISJ_MAX_FILES || !isj_head(f, at, end, name, &size, &data)) return false;
        if (i == 0 && (name[0] != 'i' || name[1] != 's' || name[2] != 'j')) return false;
        if (!pm_add(f, s, name, data, size)) return false;
        m = &s->items[s->count - 1U];
        if (!(m->display_name = xx_str_dup(name))) return false;
        at = data + (int64_t)size;
    }
    s->size = total;
    return s->count > 0 && at == end;
}

void xx_installshield_java_init(xx_installshield_java *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_INSTALLSHIELD_JAVA_FILE_TYPE, "exe")
xx_installshield_java *xx_installshield_java_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_installshield_java, r, xx_installshield_java_init, d, b)
void xx_installshield_java_destroy(xx_installshield_java *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_installshield_java_free(xx_installshield_java *r)
{
    if (r) {
        xx_installshield_java_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_installshield_java_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_installshield_java_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
