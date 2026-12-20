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

#include "xxfclib/formats/executable/dos16m/xx_dos16m.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/data/xx_data.h"
#include "../../xx_payload_members.h"
#include "../../xx_archive_unique_names.h"
#include <stddef.h>

/* Container signatures. */
#define XX_DOS16M_MZ_SIGNATURE 0x5A4D /* 'MZ' */
#define XX_DOS16M_BW_SIGNATURE 0x5742 /* 'BW', Rational Systems dos16m_exe_header */
#define XX_DOS16M_MF_SIGNATURE 0x464D /* 'MF', spliced info block */

/* Subheader signatures of the trailing MZ payload. */
#define XX_DOS16M_NE_SIGNATURE 0x454E /* 'NE' -> DOS/16M */
#define XX_DOS16M_LE_SIGNATURE 0x454C /* 'LE' -> DOS/4G */
#define XX_DOS16M_LX_SIGNATURE 0x584C /* 'LX' -> DOS/4G */

/* MS-DOS stub field offsets. */
#define XX_DOS16M_OFF_E_MAGIC 0
#define XX_DOS16M_OFF_E_CBLP 2
#define XX_DOS16M_OFF_E_CP 4
#define XX_DOS16M_OFF_E_LFANEW 0x3C

/* dos16m_exe_header field offsets. The reference struct carries no packing
 * pragma; every member there is naturally aligned, so these literals match
 * the C++ offsetof() results exactly. */
#define XX_DOS16M_OFF_SIGNATURE 0
#define XX_DOS16M_OFF_LAST_PAGE_BYTES 2
#define XX_DOS16M_OFF_PAGES_IN_FILE 4
#define XX_DOS16M_OFF_RESERVED1 6
#define XX_DOS16M_OFF_RESERVED2 8
#define XX_DOS16M_OFF_MIN_ALLOC 10
#define XX_DOS16M_OFF_MAX_ALLOC 12
#define XX_DOS16M_OFF_STACK_SEG 14
#define XX_DOS16M_OFF_STACK_PTR 16
#define XX_DOS16M_OFF_FIRST_RELOC_SEL 18
#define XX_DOS16M_OFF_INIT_IP 20
#define XX_DOS16M_OFF_CODE_SEG 22
#define XX_DOS16M_OFF_RUNTIME_GDT_SIZE 24
#define XX_DOS16M_OFF_MAKEPM_VERSION 26
#define XX_DOS16M_OFF_NEXT_HEADER_POS 28
#define XX_DOS16M_OFF_CV_INFO_OFFSET 32
#define XX_DOS16M_OFF_LAST_SEL_USED 36
#define XX_DOS16M_OFF_PMEM_ALLOC 38
#define XX_DOS16M_OFF_ALLOC_INCR 40
#define XX_DOS16M_OFF_OPTIONS 48
#define XX_DOS16M_OFF_TRANS_STACK_SEL 50
#define XX_DOS16M_OFF_EXP_FLAGS 52
#define XX_DOS16M_OFF_PROGRAM_SIZE 54
#define XX_DOS16M_OFF_GDTIMAGE_SIZE 56
#define XX_DOS16M_OFF_FIRST_SELECTOR 58
#define XX_DOS16M_OFF_DEFAULT_MEM_STRATEGY 60
#define XX_DOS16M_OFF_TRANSFER_BUFFER_SIZE 62
#define XX_DOS16M_OFF_EXP_PATH 112
#define XX_DOS16M_HEADER_SIZE 176U

/* The outer stub must at least carry e_cp. */
#define XX_DOS16M_STUB_MIN_SIZE 6U

/* The 'MF' info block carries a 32-bit skip length at +2. */
#define XX_DOS16M_OFF_MF_LENGTH 2

/* Hard cap on chain length, so a crafted cycle-free but pathological chain
 * cannot turn detection into a long scan. Each step must also advance. */
#define XX_DOS16M_MAX_CHAIN_STEPS 4096U

/* Upper bound on the links the archive view follows. It is far above the
 * detection cap: a chain detection cuts short must still be listed whole, or
 * refused, never listed with modules missing. A file with a longer chain is
 * still a valid executable; it only is no archive. */
#define XX_DOS16M_MAX_VIEW_STEPS 65536U

/* A member's name is the `EXP_path` string as XBinary::read_ansiString()
 * reads it: at most this many bytes from the field, up to the first NUL. */
#define XX_DOS16M_NAME_SCAN 256U

static void xx_dos16m_vtable_destroy(Abstractformat *self);
static uint64_t xx_dos16m_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd);

/* ------------------------------------------------------------------ */
/* Chain walk                                                          */
/* ------------------------------------------------------------------ */

/** Result of walking the `BW`/`MF`/`MZ` chain that follows the DOS stub. */
typedef struct xx_dos16m_chain {
    int64_t stub_size;
    int64_t first_header_offset;
    int64_t payload_offset;
    uint16_t payload_subsignature;
    uint32_t number_of_headers;
    bool has_payload;
    xx_dos16m_variant_t variant;
} xx_dos16m_chain;

/** What the archive view found at its position in the chain. */
typedef enum xx_dos16m_found {
    XX_DOS16M_FOUND_END,     /* no further member */
    XX_DOS16M_FOUND_MODULE,  /* a `BW` header */
    XX_DOS16M_FOUND_PAYLOAD, /* the trailing MZ */
    XX_DOS16M_FOUND_REFUSED, /* a read error or too many links */
    XX_DOS16M_FOUND_STOPPED  /* the caller asked to stop */
} xx_dos16m_found;

static xx_dos16m_found xx_dos16m_count_members(Abstractformat *self, const xx_dos16m_chain *chain, int64_t available, uint64_t *count, xx_pd_struct *pd);

/** True when [offset, offset + size) fits entirely inside [0, available). */
static bool xx_dos16m_range_ok(int64_t offset, int64_t available, uint64_t size)
{
    if (offset < 0 || available < 0 || offset > available) {
        return false;
    }
    return size <= (uint64_t)(available - offset);
}

/**
 * Walk the extender chain and resolve the variant.
 *
 * Mirrors XDOS16::getFileType(): a `BW` header alone already means DOS/16M;
 * a trailing `MZ` whose subheader is `NE` keeps it DOS/16M, while `LE` or
 * `LX` promotes it to DOS/4G. Unlike the reference this refuses non-advancing
 * and out-of-range links instead of looping or reading past the device.
 */
static bool xx_dos16m_walk(const Abstractformat *self, xx_dos16m_chain *chain, xx_pd_struct *pd)
{
    int64_t total_size;
    int64_t available;
    int64_t base;
    int64_t cursor;
    uint16_t e_magic;
    uint16_t e_cblp;
    uint16_t e_cp;
    uint32_t steps;

    if (!self || !self->device || !chain || self->base_address < 0) {
        return false;
    }
    if (xx_pd_is_stopped(pd)) {
        return false;
    }

    xx_mem_zero(chain, sizeof(*chain));
    chain->payload_offset = -1;
    chain->variant = XX_DOS16M_VARIANT_NONE;

    base = self->base_address;
    total_size = xx_io_total_size(self->device);
    if (total_size < base) {
        return false;
    }
    available = total_size - base;
    if (available < (int64_t)XX_DOS16M_STUB_MIN_SIZE) {
        return false;
    }

    e_magic = xx_io_get_u16(self->device, base + XX_DOS16M_OFF_E_MAGIC, false);
    if (e_magic != XX_DOS16M_MZ_SIGNATURE) {
        return false;
    }

    e_cblp = xx_io_get_u16(self->device, base + XX_DOS16M_OFF_E_CBLP, false);
    e_cp = xx_io_get_u16(self->device, base + XX_DOS16M_OFF_E_CP, false);
    if (e_cp == 0) {
        return false;
    }

    /* (e_cp - 1) * 512 + e_cblp cannot overflow int64_t: both operands are
     * 16-bit, so the product is at most 0x1FFFE00. */
    chain->stub_size = ((int64_t)e_cp - 1) * 512 + (int64_t)e_cblp;
    chain->first_header_offset = chain->stub_size;

    /* The chain must start strictly after the stub and inside the file. */
    if (chain->stub_size <= 0) {
        return false;
    }
    if (!xx_dos16m_range_ok(chain->stub_size, available, 2U)) {
        return false;
    }

    cursor = chain->stub_size;

    for (steps = 0; steps < XX_DOS16M_MAX_CHAIN_STEPS; steps++) {
        uint16_t signature;

        if (xx_pd_is_stopped(pd)) {
            return false;
        }
        if (!xx_dos16m_range_ok(cursor, available, 2U)) {
            break;
        }

        signature = xx_io_get_u16(self->device, base + cursor, false);

        if (signature == XX_DOS16M_BW_SIGNATURE) {
            uint32_t next;
            int64_t next_offset;

            if (!xx_dos16m_range_ok(cursor, available, XX_DOS16M_HEADER_SIZE)) {
                /* A truncated first header is not a credible extender. */
                break;
            }

            chain->number_of_headers++;
            chain->variant = XX_DOS16M_VARIANT_DOS16M;

            next = xx_io_get_u32(self->device, base + cursor + XX_DOS16M_OFF_NEXT_HEADER_POS, false);
            next_offset = (int64_t)next;
            if (next_offset <= cursor || next_offset >= available) {
                /* Terminal header: nothing further to walk. */
                break;
            }
            cursor = next_offset;
        } else if (signature == XX_DOS16M_MF_SIGNATURE) {
            uint32_t skip;

            if (!xx_dos16m_range_ok(cursor, available, (uint64_t)XX_DOS16M_OFF_MF_LENGTH + 4U)) {
                break;
            }
            skip = xx_io_get_u32(self->device, base + cursor + XX_DOS16M_OFF_MF_LENGTH, false);
            if (skip == 0U || (int64_t)skip >= available - cursor) {
                break;
            }
            cursor += (int64_t)skip;
        } else if (signature == XX_DOS16M_MZ_SIGNATURE) {
            uint32_t e_lfanew;
            int64_t sub_offset;

            chain->payload_offset = cursor;
            chain->has_payload = true;

            if (!xx_dos16m_range_ok(cursor, available, (uint64_t)XX_DOS16M_OFF_E_LFANEW + 4U)) {
                break;
            }
            e_lfanew = xx_io_get_u32(self->device, base + cursor + XX_DOS16M_OFF_E_LFANEW, false);
            /* e_lfanew is relative to the payload MZ, not to the file. */
            if ((uint64_t)e_lfanew + 2U > (uint64_t)(available - cursor)) {
                break;
            }
            sub_offset = cursor + (int64_t)e_lfanew;
            chain->payload_subsignature = xx_io_get_u16(self->device, base + sub_offset, false);

            if (chain->number_of_headers > 0) {
                if (chain->payload_subsignature == XX_DOS16M_NE_SIGNATURE) {
                    chain->variant = XX_DOS16M_VARIANT_DOS16M;
                } else if (chain->payload_subsignature == XX_DOS16M_LE_SIGNATURE || chain->payload_subsignature == XX_DOS16M_LX_SIGNATURE) {
                    chain->variant = XX_DOS16M_VARIANT_DOS4G;
                }
            }
            break;
        } else {
            break;
        }
    }

    return chain->variant != XX_DOS16M_VARIANT_NONE;
}

/* ------------------------------------------------------------------ */
/* Shared implementation                                               */
/* ------------------------------------------------------------------ */

static void xx_dos16m_init_common(xx_dos16m *dos16m, xx_io_device *dev, int64_t base_address, xx_file_type_t file_type)
{
    if (!dos16m) {
        return;
    }
    xx_mem_zero(dos16m, sizeof(xx_dos16m));

    xx_format_init(&dos16m->format, dev, base_address);

    dos16m->format.endian = XX_ENDIAN_LITTLE;
    dos16m->format.file_type = file_type;
    dos16m->format.os = XX_OS_DOS;
    dos16m->format.format_type = XX_TYPE_CONSOLE_APPLICATION;
    /* The stub runs in real mode but the extended images are 386 code; the
     * reference reports "386" for both variants. */
    dos16m->format.arch = XX_ARCH_X86;
    dos16m->format.is_executable = true;
    /* The loader and every spliced image are also members, as XDOS16 (an
     * XArchive) lists them: see "Archive view" below. */
    dos16m->format.is_archive = true;
    xx_format_set_mime_type(&dos16m->format, "application/x-dosexec");
    xx_format_set_extension(&dos16m->format, ".exe");

    dos16m->format.get_number_of_archive_records = xx_dos16m_get_number_of_archive_records;
    dos16m->format.create_archive_records_reading = pm_create_records;
    dos16m->format.get_current_archive_record = pm_current;
    dos16m->format.archive_record_move_to_next = pm_next;
    dos16m->format.unpack_current_archive_record = pm_unpack;
    dos16m->format.free_archive_records_reading = pm_free_records;

    dos16m->payload_offset = -1;
    dos16m->variant = XX_DOS16M_VARIANT_NONE;
}

static bool xx_dos16m_check_variant(Abstractformat *self, xx_pd_struct *pd, xx_dos16m_variant_t wanted)
{
    xx_dos16m_chain chain;

    if (!xx_dos16m_walk(self, &chain, pd)) {
        return false;
    }
    return chain.variant == wanted;
}

static bool xx_dos16m_read_first_header(xx_dos16m *dos16m, const xx_dos16m_chain *chain)
{
    Abstractformat *self;
    int64_t at;
    uint32_t i;

    if (!dos16m || !chain) {
        return false;
    }
    self = &dos16m->format;
    at = self->base_address + chain->first_header_offset;

    dos16m->signature = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_SIGNATURE, false);
    dos16m->last_page_bytes = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_LAST_PAGE_BYTES, false);
    dos16m->pages_in_file = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_PAGES_IN_FILE, false);
    dos16m->reserved1 = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_RESERVED1, false);
    dos16m->reserved2 = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_RESERVED2, false);
    dos16m->min_alloc = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_MIN_ALLOC, false);
    dos16m->max_alloc = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_MAX_ALLOC, false);
    dos16m->stack_seg = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_STACK_SEG, false);
    dos16m->stack_ptr = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_STACK_PTR, false);
    dos16m->first_reloc_sel = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_FIRST_RELOC_SEL, false);
    dos16m->init_ip = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_INIT_IP, false);
    dos16m->code_seg = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_CODE_SEG, false);
    dos16m->runtime_gdt_size = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_RUNTIME_GDT_SIZE, false);
    dos16m->MAKEPM_version = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_MAKEPM_VERSION, false);
    dos16m->next_header_pos = xx_io_get_u32(self->device, at + XX_DOS16M_OFF_NEXT_HEADER_POS, false);
    dos16m->cv_info_offset = xx_io_get_u32(self->device, at + XX_DOS16M_OFF_CV_INFO_OFFSET, false);
    dos16m->last_sel_used = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_LAST_SEL_USED, false);
    dos16m->pmem_alloc = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_PMEM_ALLOC, false);
    dos16m->alloc_incr = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_ALLOC_INCR, false);
    dos16m->options = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_OPTIONS, false);
    dos16m->trans_stack_sel = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_TRANS_STACK_SEL, false);
    dos16m->exp_flags = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_EXP_FLAGS, false);
    dos16m->program_size = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_PROGRAM_SIZE, false);
    dos16m->gdtimage_size = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_GDTIMAGE_SIZE, false);
    dos16m->first_selector = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_FIRST_SELECTOR, false);
    dos16m->default_mem_strategy = (uint8_t)(xx_io_get_u16(self->device, at + XX_DOS16M_OFF_DEFAULT_MEM_STRATEGY, false) & 0xFFU);
    dos16m->transfer_buffer_size = xx_io_get_u16(self->device, at + XX_DOS16M_OFF_TRANSFER_BUFFER_SIZE, false);

    /* EXP_path is a fixed 64-byte field that need not be NUL-terminated.
     * Read it byte by byte and terminate it ourselves. */
    if (xx_io_seek64(self->device, at + XX_DOS16M_OFF_EXP_PATH, SEEK_SET) != 0) {
        return false;
    }
    if (xx_io_read(self->device, dos16m->EXP_path, XX_DOS16M_EXP_PATH_SIZE) != (ssize_t)XX_DOS16M_EXP_PATH_SIZE) {
        return false;
    }
    dos16m->EXP_path[XX_DOS16M_EXP_PATH_SIZE] = '\0';
    for (i = 0; i < XX_DOS16M_EXP_PATH_SIZE; i++) {
        unsigned char c = (unsigned char)dos16m->EXP_path[i];
        if (c < 0x20U || c > 0x7EU) {
            dos16m->EXP_path[i] = '\0';
            break;
        }
    }

    return true;
}

static bool xx_dos16m_handle_base_info_common(Abstractformat *self, xx_pd_struct *pd, xx_dos16m_variant_t wanted)
{
    xx_dos16m *dos16m;
    xx_dos16m_chain chain;
    int64_t total_size;
    int64_t available;
    uint64_t members;
    xx_dos16m_found counted;

    if (!self || !self->device || self->base_address < 0 || xx_pd_is_stopped(pd)) {
        return false;
    }

    if (!xx_dos16m_walk(self, &chain, pd) || chain.variant != wanted) {
        self->is_valid = false;
        return false;
    }

    total_size = xx_io_total_size(self->device);
    if (total_size < self->base_address) {
        self->is_valid = false;
        return false;
    }
    available = total_size - self->base_address;

    dos16m = (xx_dos16m *)self;

    dos16m->e_magic = xx_io_get_u16(self->device, self->base_address + XX_DOS16M_OFF_E_MAGIC, false);
    dos16m->e_cblp = xx_io_get_u16(self->device, self->base_address + XX_DOS16M_OFF_E_CBLP, false);
    dos16m->e_cp = xx_io_get_u16(self->device, self->base_address + XX_DOS16M_OFF_E_CP, false);

    dos16m->stub_size = chain.stub_size;
    dos16m->first_header_offset = chain.first_header_offset;
    dos16m->payload_offset = chain.payload_offset;
    dos16m->payload_subsignature = chain.payload_subsignature;
    dos16m->number_of_headers = chain.number_of_headers;
    dos16m->has_payload = chain.has_payload;
    dos16m->variant = chain.variant;

    if (!xx_dos16m_read_first_header(dos16m, &chain)) {
        self->is_valid = false;
        return false;
    }

    /* The number of members the archive view lists (pm_parse below). A chain
     * it does not list leaves a valid executable that is no archive. */
    members = 0U;
    counted = xx_dos16m_count_members(self, &chain, available, &members, pd);
    if (counted == XX_DOS16M_FOUND_STOPPED || xx_pd_is_stopped(pd)) {
        self->is_valid = false;
        return false;
    }
    self->is_archive = counted == XX_DOS16M_FOUND_END;
    self->number_of_archive_records = self->is_archive ? members : 0U;

    /* The extender image always spans the whole file: the chain is spliced,
     * not appended, so there is nothing to call an overlay. */
    self->format_size = available;
    self->overlay_offset = -1;
    self->overlay_size = 0;
    self->format_type = XX_TYPE_CONSOLE_APPLICATION;
    self->is_valid = true;
    self->base_info_handled = true;
    return true;
}

static int64_t xx_dos16m_get_format_size_common(Abstractformat *self, xx_pd_struct *pd, xx_dos16m_variant_t wanted)
{
    if (!self) {
        return -1;
    }
    if (!self->base_info_handled && !xx_dos16m_handle_base_info_common(self, pd, wanted)) {
        return -1;
    }
    return self->format_size;
}

static bool xx_dos16m_get_memory_map_common(Abstractformat *self, xx_memory_map_mode_t mode, xx_memory_map *output, xx_pd_struct *pd)
{
    xx_dos16m *dos16m;
    xx_dos16m_chain chain;
    int64_t total_size;
    int64_t available;
    int64_t base;
    int64_t cursor;
    int32_t index;
    uint32_t steps;

    if (!self || !output || !self->device || !self->base_info_handled || self->base_address < 0 || xx_pd_is_stopped(pd)) {
        return false;
    }
    if (mode == XX_MEMORY_MAP_MODE_UNKNOWN) {
        mode = XX_MEMORY_MAP_MODE_REGIONS;
    }
    if (mode != XX_MEMORY_MAP_MODE_REGIONS) {
        return false;
    }

    dos16m = (xx_dos16m *)self;
    base = self->base_address;
    total_size = xx_io_total_size(self->device);
    if (total_size < base) {
        return false;
    }
    available = total_size - base;

    if (!xx_dos16m_walk(self, &chain, pd) || chain.variant != dos16m->variant) {
        return false;
    }

    output->binary_offset = base;
    output->module_address = self->module_address != XX_INVALID_ADDRESS ? self->module_address : 0U;
    output->is_image = self->is_mapped;
    output->binary_size = available;
    output->entry_point_address = XX_INVALID_ADDRESS;
    output->code_base = -1;
    output->start_load_offset = base;
    output->file_type = self->file_type;
    output->format_type = self->format_type;
    output->endian = self->endian;
    output->arch = self->arch;
    output->mode = mode;

    index = 0;

    /* The real-mode loader stub in front of the first `BW` header. */
    if (!xx_memory_map_add_part(output, base, chain.stub_size, XX_INVALID_ADDRESS, 0, XX_FILE_PART_HEADER, index++, "Loader", false)) {
        return false;
    }

    cursor = chain.stub_size;
    for (steps = 0; steps < XX_DOS16M_MAX_CHAIN_STEPS; steps++) {
        uint16_t signature;

        if (xx_pd_is_stopped(pd)) {
            return false;
        }
        if (!xx_dos16m_range_ok(cursor, available, 2U)) {
            break;
        }

        signature = xx_io_get_u16(self->device, base + cursor, false);

        if (signature == XX_DOS16M_BW_SIGNATURE) {
            uint32_t next;
            int64_t end;

            if (!xx_dos16m_range_ok(cursor, available, XX_DOS16M_HEADER_SIZE)) {
                break;
            }
            next = xx_io_get_u32(self->device, base + cursor + XX_DOS16M_OFF_NEXT_HEADER_POS, false);
            end = (int64_t)next;
            if (end <= cursor || end > available) {
                end = available;
            }

            if (!xx_memory_map_add_part(output, base + cursor, end - cursor, XX_INVALID_ADDRESS, 0, XX_FILE_PART_SEGMENT, index++, "Segment", false)) {
                return false;
            }

            if (end >= available || end <= cursor) {
                break;
            }
            cursor = end;
        } else if (signature == XX_DOS16M_MF_SIGNATURE) {
            uint32_t skip;

            if (!xx_dos16m_range_ok(cursor, available, (uint64_t)XX_DOS16M_OFF_MF_LENGTH + 4U)) {
                break;
            }
            skip = xx_io_get_u32(self->device, base + cursor + XX_DOS16M_OFF_MF_LENGTH, false);
            if (skip == 0U || (int64_t)skip > available - cursor) {
                break;
            }
            if (!xx_memory_map_add_part(output, base + cursor, (int64_t)skip, XX_INVALID_ADDRESS, 0, XX_FILE_PART_REGION, index++, "Info", false)) {
                return false;
            }
            cursor += (int64_t)skip;
        } else if (signature == XX_DOS16M_MZ_SIGNATURE) {
            if (!xx_memory_map_add_part(output, base + cursor, available - cursor, XX_INVALID_ADDRESS, 0, XX_FILE_PART_DATA, index++, "Payload", false)) {
                return false;
            }
            cursor = available;
            break;
        } else {
            break;
        }
    }

    /* Whatever the walk could not account for is trailing data. */
    if ((cursor > 0) && (cursor < available) &&
        !xx_memory_map_add_part(output, base + cursor, available - cursor, XX_INVALID_ADDRESS, 0, XX_FILE_PART_OVERLAY, index++, "Overlay", false)) {
        return false;
    }

    return !xx_pd_is_stopped(pd) && xx_memory_map_finalize(output);
}

/* ------------------------------------------------------------------ */
/* Archive view                                                        */
/* ------------------------------------------------------------------ */

/*
 * The members XDOS16::getRecords() lists, in file order, all stored:
 *
 *   "Loader"     [0, stub_size)             the real-mode MZ image
 *   <EXP_path>   [header, next_header_pos)  one per `BW` header: the spliced
 *                                           .EXP image, named by its field
 *   "Payload"    [MZ, end of file)          a trailing MZ (the bound NE/LE/LX
 *                                           application), when there is one
 *
 * An `MF` info block is skipped and is no member; whatever follows an unknown
 * signature (the 24-byte Watcom trailer of DOS4GW.EXE) is no member either.
 *
 * Validated, where the reference trusts the file: the chain is the one
 * xx_dos16m_walk() accepted for this reader's variant; every member lies
 * inside the file; a `BW` header whose next_header_pos does not advance, or
 * points past the end, is the last one and runs to the end of the file (the
 * reference clamps a link past the end the same way, but loops on a link that
 * does not advance and refuses one that goes back); a chain of more than
 * XX_DOS16M_MAX_VIEW_STEPS links is refused. Members are therefore disjoint
 * and in ascending order.
 *
 * A `BW` header after the first one that the end of the file cuts short (less
 * than XX_DOS16M_HEADER_SIZE bytes) is a member all the same, and its link is
 * followed, because XDOS16::getRecords() does so; only the type detection in
 * xx_dos16m_walk() and the memory map stop in front of it. The reference reads
 * the bytes of the link field that are missing as zeros. When the field is cut
 * and what is left does not advance, it refuses the file; this reader ends the
 * chain there, without a member for the few bytes left.
 */

/*
 * Member names. The reference lists the `EXP_path` string as stored and
 * writes it through XBinary::fixFileName() when it extracts; this reader
 * names each member the way it is written, so that an extraction gives the
 * same files. For a plain module name ("DOS4GW.EXP") the two are the same;
 * the Zortech C++ 3.0 tools store a whole path ("C:\\CBX\\NWC\\ZTC1BR.EXP"),
 * which both write as "C_/CBX/NWC/ZTC1BR.EXP". The mapping, per component
 * ('/' and '\\' both separate):
 *   - an empty or "." component is dropped, ".." becomes "_";
 *   - a control character and any of < > : " | ? * becomes '_' (and DEL,
 *     see xx_dos16m_fix_component);
 *   - trailing dots and spaces go, and an emptied component is "_";
 *   - a DOS device stem (CON, PRN, AUX, NUL, CLOCK$, CONIN$, CONOUT$,
 *     COM1-9, LPT1-9, also with a superscript 1-3 digit) gets a '_' prefix;
 *   - a component over 240 characters or 240 UTF-8 bytes is cut, keeping an
 *     extension of up to 32 characters. The two rules above are then applied
 *     once more, because the cut can end in dots or spaces or leave a device
 *     stem ("CON", 237 spaces, "a"). The reference does not do that and writes
 *     such a name as it is; only components over the limit can differ;
 * a name of nothing but dropped components is "_", and an empty name is
 * "file". A stored name that ends with '/' makes the member a folder, as
 * it does for the reference. Names that are still equal then get "_2",
 * "_3", ... in front of the last dot, in file order (xx_archive_unique_names.h,
 * the reference's duplicate rule for files). The bytes are Latin-1, so every
 * character is one byte and its UTF-8 form at most two; Latin-1 text is
 * already in NFC.
 */

/* Most characters and UTF-8 bytes the reference keeps in one component. */
#define XX_DOS16M_COMPONENT_MAX 240U
/* Longest extension kept when a component is cut. */
#define XX_DOS16M_EXTENSION_MAX 32U

/** UTF-8 size of @p n Latin-1 bytes. */
static size_t xx_dos16m_utf8_size(const uint8_t *p, size_t n)
{
    size_t i, size = n;
    for (i = 0; i < n; ++i) {
        if (p[i] >= 0x80U) {
            ++size;
        }
    }
    return size;
}

/** Whether the Latin-1 component [p, p + n) has a DOS device stem. */
static bool xx_dos16m_reserved_stem(const uint8_t *p, size_t n)
{
    static const char *const devices[] = {"CON", "PRN", "AUX", "NUL", "CLOCK$", "CONIN$", "CONOUT$"};
    uint8_t stem[8];
    size_t length = 0, i;

    while (length < n && p[length] != '.') {
        ++length;
    }
    while (length && (p[length - 1U] == ' ' || p[length - 1U] == '.')) {
        --length;
    }
    if (length < 3U || length > 7U) {
        return false;
    }
    /* Only ASCII letters can make a device name; others stay as they are. */
    for (i = 0; i < length; ++i) {
        stem[i] = (p[i] >= 'a' && p[i] <= 'z') ? (uint8_t)(p[i] - 'a' + 'A') : p[i];
    }
    for (i = 0; i < sizeof(devices) / sizeof(devices[0]); ++i) {
        if (xx_rt_strlen(devices[i]) == length && xx_rt_memcmp(stem, devices[i], length) == 0) {
            return true;
        }
    }
    return length == 4U && (xx_rt_memcmp(stem, "COM", 3U) == 0 || xx_rt_memcmp(stem, "LPT", 3U) == 0) &&
           ((stem[3] >= '1' && stem[3] <= '9') || stem[3] == 0xB9U || stem[3] == 0xB2U || stem[3] == 0xB3U);
}

/**
 * Map the Latin-1 component [p, p + n) (no separator, not "", "." or "..")
 * into @p out, which has room for n + 1 bytes. Returns the length written.
 */
static size_t xx_dos16m_fix_component(const uint8_t *p, size_t n, uint8_t *out)
{
    size_t length = 0, i;

    for (i = 0; i < n; ++i) {
        uint8_t c = p[i];
        /* DEL (0x7F) is no control character to the reference, which keeps
         * it; the console refuses to write a name with one, so it becomes '_'
         * too and the member is still extracted. */
        bool invalid = c < 0x20U || c == 0x7FU || c == '<' || c == '>' || c == ':' || c == '"' || c == '|' || c == '?' || c == '*';
        out[length++] = invalid ? (uint8_t)'_' : c;
    }
    /* A second round only follows a cut, which shortens the component. The
     * prefix is added once at most: a cut keeps the first character, and no
     * device name starts with '_'. So this ends, within n + 1 bytes. */
    for (;;) {
        size_t dot, extension = 0, base, base_bytes, bytes;

        while (length && (out[length - 1U] == '.' || out[length - 1U] == ' ')) {
            --length;
        }
        if (!length) {
            out[length++] = '_';
        }
        if (xx_dos16m_reserved_stem(out, length)) {
            for (i = length; i > 0; --i) {
                out[i] = out[i - 1U];
            }
            out[0] = '_';
            ++length;
        }
        if (length <= XX_DOS16M_COMPONENT_MAX && xx_dos16m_utf8_size(out, length) <= XX_DOS16M_COMPONENT_MAX) {
            return length;
        }

        dot = length;
        for (i = length; i > 0; --i) {
            if (out[i - 1U] == '.') {
                dot = i - 1U;
                break;
            }
        }
        if (dot > 0 && dot < length && length - dot <= XX_DOS16M_EXTENSION_MAX) {
            extension = length - dot;
        }
        /* The base is the start of the whole component, as QString::left(). */
        base = XX_DOS16M_COMPONENT_MAX - extension;
        if (base > length) {
            base = length;
        }
        base_bytes = XX_DOS16M_COMPONENT_MAX - xx_dos16m_utf8_size(out + length - extension, extension);
        bytes = xx_dos16m_utf8_size(out, base);
        while (base && bytes > base_bytes) {
            --base;
            bytes -= out[base] >= 0x80U ? 2U : 1U;
        }
        for (i = 0; i < extension; ++i) {
            out[base + i] = out[length - extension + i];
        }
        length = base + extension;
    }
}

/**
 * The member name of the `BW` header at @p header_offset: the bytes from
 * `EXP_path` up to the first NUL, at most XX_DOS16M_NAME_SCAN of them and
 * never past the end of the file, read as Latin-1 (QString::fromLatin1) and
 * mapped as described above. Returns an owned UTF-8 string, or NULL.
 * @p directory is set when the stored name ends with '/': the reference
 * extracts such a member as a folder (XBinary's unpack loop), not a file.
 */
static char *xx_dos16m_member_name(Abstractformat *self, int64_t header_offset, int64_t available, bool *directory)
{
    uint8_t raw[XX_DOS16M_NAME_SCAN];
    /* A component grows by its '_' prefix at most; components are separated
     * by at least one byte, so twice the input bounds the mapped name. */
    uint8_t fixed[2U * XX_DOS16M_NAME_SCAN + 2U];
    char *name;
    int64_t left = available - header_offset;
    size_t n = 0, i, used = 0, start, length = 0;

    if (left > XX_DOS16M_OFF_EXP_PATH) {
        left -= XX_DOS16M_OFF_EXP_PATH;
        n = (uint64_t)left < XX_DOS16M_NAME_SCAN ? (size_t)left : XX_DOS16M_NAME_SCAN;
        if (!pm_read(self, header_offset + XX_DOS16M_OFF_EXP_PATH, raw, n)) {
            return NULL;
        }
    }
    for (i = 0; i < n && raw[i]; ++i) {
    }
    n = i;
    *directory = n && raw[n - 1U] == '/';
    if (!n) {
        return xx_str_dup("file");
    }

    start = 0;
    for (i = 0; i <= n; ++i) {
        size_t part;
        if (i < n && raw[i] != '/' && raw[i] != '\\') {
            continue;
        }
        part = i - start;
        if (part && !(part == 1U && raw[start] == '.')) {
            if (length) {
                fixed[length++] = '/';
            }
            if (part == 2U && raw[start] == '.' && raw[start + 1U] == '.') {
                fixed[length++] = '_';
            } else {
                length += xx_dos16m_fix_component(raw + start, part, fixed + length);
            }
        }
        start = i + 1U;
    }
    if (!length) {
        fixed[length++] = '_';
    }

    name = (char *)xx_mem_alloc(xx_dos16m_utf8_size(fixed, length) + 1U);
    if (!name) {
        return NULL;
    }
    for (i = 0; i < length; ++i) {
        uint8_t c = fixed[i];
        if (c < 0x80U) {
            name[used++] = (char)c;
        } else {
            name[used++] = (char)(0xC0U | (c >> 6));
            name[used++] = (char)(0x80U | (c & 0x3FU));
        }
    }
    name[used] = '\0';
    return name;
}

/** Position of the archive view in the chain, and the member found last. */
typedef struct xx_dos16m_position {
    int64_t cursor;
    uint32_t links;
    int64_t start;
    int64_t end;
} xx_dos16m_position;

/**
 * Follow the chain from @p p->cursor to the next member behind the loader and
 * store its range. Both the member count of the base information and the list
 * itself come from here, so they cannot disagree.
 */
static xx_dos16m_found xx_dos16m_next_member(Abstractformat *self, int64_t available, xx_dos16m_position *p, xx_pd_struct *pd)
{
    while (xx_dos16m_range_ok(p->cursor, available, 2U)) {
        int64_t left = available - p->cursor;
        uint16_t signature;

        if (xx_pd_is_stopped(pd)) {
            return XX_DOS16M_FOUND_STOPPED;
        }
        if (p->links >= XX_DOS16M_MAX_VIEW_STEPS) {
            return XX_DOS16M_FOUND_REFUSED;
        }
        p->links++;

        signature = xx_io_get_u16(self->device, self->base_address + p->cursor, false);

        if (signature == XX_DOS16M_BW_SIGNATURE) {
            uint8_t link[4] = {0, 0, 0, 0};
            size_t have = 0;
            int64_t next;

            if (left > XX_DOS16M_OFF_NEXT_HEADER_POS) {
                have = left - XX_DOS16M_OFF_NEXT_HEADER_POS < 4 ? (size_t)(left - XX_DOS16M_OFF_NEXT_HEADER_POS) : 4U;
                if (!pm_read(self, p->cursor + XX_DOS16M_OFF_NEXT_HEADER_POS, link, have)) {
                    return XX_DOS16M_FOUND_REFUSED;
                }
            }
            next = (int64_t)((uint32_t)link[0] | (uint32_t)link[1] << 8 | (uint32_t)link[2] << 16 | (uint32_t)link[3] << 24);
            if (have < 4U && next <= p->cursor) {
                /* The end of the file cuts the link off: see above. */
                return XX_DOS16M_FOUND_END;
            }
            p->start = p->cursor;
            p->end = next > p->cursor && next < available ? next : available;
            p->cursor = p->end;
            return XX_DOS16M_FOUND_MODULE;
        }
        if (signature == XX_DOS16M_MZ_SIGNATURE) {
            p->start = p->cursor;
            p->end = available;
            p->cursor = available;
            return XX_DOS16M_FOUND_PAYLOAD;
        }
        if (signature == XX_DOS16M_MF_SIGNATURE && left >= XX_DOS16M_OFF_MF_LENGTH + 4) {
            uint32_t skip = xx_io_get_u32(self->device, self->base_address + p->cursor + XX_DOS16M_OFF_MF_LENGTH, false);
            if (skip != 0U && (int64_t)skip < left) {
                p->cursor += (int64_t)skip;
                continue;
            }
        }
        break;
    }
    return XX_DOS16M_FOUND_END;
}

/**
 * Count the members pm_parse() lists, without building them. Returns
 * XX_DOS16M_FOUND_END when the count is complete, else why it is not.
 */
static xx_dos16m_found xx_dos16m_count_members(Abstractformat *self, const xx_dos16m_chain *chain, int64_t available, uint64_t *count, xx_pd_struct *pd)
{
    xx_dos16m_position position;
    xx_dos16m_found found;
    uint64_t members = 1U; /* the loader */

    xx_mem_zero(&position, sizeof(position));
    position.cursor = chain->stub_size;
    while ((found = xx_dos16m_next_member(self, available, &position, pd)) != XX_DOS16M_FOUND_END) {
        if (found == XX_DOS16M_FOUND_REFUSED || found == XX_DOS16M_FOUND_STOPPED) {
            return found;
        }
        ++members;
    }
    *count = members;
    return found;
}

/** Add the member [at, at + size) named @p name (owned by the member after). */
static bool xx_dos16m_add_member(Abstractformat *self, pm_stream *s, const char *label, int64_t at, int64_t size, char *name)
{
    if (!name || !pm_add(self, s, label, at, size)) {
        xx_mem_free(name);
        return false;
    }
    s->items[s->count - 1U].display_name = name;
    return true;
}

static bool pm_parse(Abstractformat *self, pm_stream *s, xx_pd_struct *pd)
{
    xx_dos16m_chain chain;
    xx_dos16m_variant_t wanted;
    xx_dos16m_position position;
    xx_dos16m_found found;
    int64_t available;

    /* The base information has already found this chain to be no archive. */
    if (self->base_info_handled && !self->is_archive) {
        return false;
    }
    wanted = self->file_type == XX_FILE_TYPE_DOS4G ? XX_DOS16M_VARIANT_DOS4G : XX_DOS16M_VARIANT_DOS16M;
    if (!xx_dos16m_walk(self, &chain, pd) || chain.variant != wanted) {
        return false;
    }
    available = pm_available(self);
    if (available < 0 || chain.stub_size <= 0 || chain.stub_size >= available) {
        return false;
    }

    if (!xx_dos16m_add_member(self, s, "Loader", 0, chain.stub_size, xx_str_dup("Loader"))) {
        return false;
    }

    xx_mem_zero(&position, sizeof(position));
    position.cursor = chain.stub_size;
    while ((found = xx_dos16m_next_member(self, available, &position, pd)) != XX_DOS16M_FOUND_END) {
        int64_t size = position.end - position.start;

        if (found == XX_DOS16M_FOUND_MODULE) {
            bool directory = false;
            char *name = xx_dos16m_member_name(self, position.start, available, &directory);
            if (!xx_dos16m_add_member(self, s, "Segment", position.start, size, name)) {
                return false;
            }
            s->items[s->count - 1U].directory = directory;
        } else if (found == XX_DOS16M_FOUND_PAYLOAD) {
            if (!xx_dos16m_add_member(self, s, "Payload", position.start, size, xx_str_dup("Payload"))) {
                return false;
            }
        } else {
            return false;
        }
    }

    /* Every member has a display name here (xx_dos16m_add_member). */
    if (!xx_archive_unique_names(s->items, s->count, sizeof(pm_member), offsetof(pm_member, display_name))) {
        return false;
    }
    s->size = available;
    return !xx_pd_is_stopped(pd);
}

static uint64_t xx_dos16m_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self) {
        return 0;
    }
    if (!self->base_info_handled && !(self->handle_base_info && self->handle_base_info(self, pd))) {
        return 0;
    }
    return self->number_of_archive_records;
}

/* ------------------------------------------------------------------ */
/* DOS/16M surface                                                     */
/* ------------------------------------------------------------------ */

void xx_dos16m_init(xx_dos16m *dos16m, xx_io_device *dev, int64_t base_address)
{
    if (!dos16m) {
        return;
    }
    xx_dos16m_init_common(dos16m, dev, base_address, XX_FILE_TYPE_DOS16M);

    dos16m->format.check_is_valid = xx_dos16m_check_is_valid;
    dos16m->format.handle_base_info = xx_dos16m_handle_base_info;
    dos16m->format.get_format_size = xx_dos16m_get_format_size;
    dos16m->format.get_memory_map = xx_dos16m_get_memory_map;
    dos16m->format.destroy = xx_dos16m_vtable_destroy;
}

xx_dos16m *xx_dos16m_create(xx_io_device *dev, int64_t base_address)
{
    xx_dos16m *dos16m = (xx_dos16m *)xx_mem_alloc(sizeof(xx_dos16m));
    if (!dos16m) {
        return NULL;
    }
    xx_dos16m_init(dos16m, dev, base_address);
    return dos16m;
}

void xx_dos16m_destroy(xx_dos16m *dos16m)
{
    if (!dos16m) {
        return;
    }
    if (dos16m->format.close) {
        dos16m->format.close(&dos16m->format);
    }
    xx_format_cleanup_extra_parameters(&dos16m->format);
}

static void xx_dos16m_vtable_destroy(Abstractformat *self)
{
    if (self) {
        xx_dos16m_destroy((xx_dos16m *)self);
    }
}

void xx_dos16m_free(xx_dos16m *dos16m)
{
    if (!dos16m) {
        return;
    }
    xx_dos16m_destroy(dos16m);
    xx_mem_free(dos16m);
}

bool xx_dos16m_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_dos16m_check_variant(self, pd, XX_DOS16M_VARIANT_DOS16M);
}

bool xx_dos16m_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_dos16m_handle_base_info_common(self, pd, XX_DOS16M_VARIANT_DOS16M);
}

int64_t xx_dos16m_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_dos16m_get_format_size_common(self, pd, XX_DOS16M_VARIANT_DOS16M);
}

bool xx_dos16m_get_memory_map(Abstractformat *self, xx_memory_map_mode_t mode, xx_memory_map *output, xx_pd_struct *pd)
{
    return xx_dos16m_get_memory_map_common(self, mode, output, pd);
}

/* ------------------------------------------------------------------ */
/* DOS/4G surface                                                      */
/* ------------------------------------------------------------------ */

static void xx_dos4g_vtable_destroy(Abstractformat *self)
{
    if (self) {
        xx_dos4g_destroy((xx_dos4g *)self);
    }
}

void xx_dos4g_init(xx_dos4g *dos4g, xx_io_device *dev, int64_t base_address)
{
    if (!dos4g) {
        return;
    }
    xx_dos16m_init_common(dos4g, dev, base_address, XX_FILE_TYPE_DOS4G);

    dos4g->format.check_is_valid = xx_dos4g_check_is_valid;
    dos4g->format.handle_base_info = xx_dos4g_handle_base_info;
    dos4g->format.get_format_size = xx_dos4g_get_format_size;
    dos4g->format.get_memory_map = xx_dos4g_get_memory_map;
    dos4g->format.destroy = xx_dos4g_vtable_destroy;
}

xx_dos4g *xx_dos4g_create(xx_io_device *dev, int64_t base_address)
{
    xx_dos4g *dos4g = (xx_dos4g *)xx_mem_alloc(sizeof(xx_dos4g));
    if (!dos4g) {
        return NULL;
    }
    xx_dos4g_init(dos4g, dev, base_address);
    return dos4g;
}

void xx_dos4g_destroy(xx_dos4g *dos4g)
{
    if (!dos4g) {
        return;
    }
    if (dos4g->format.close) {
        dos4g->format.close(&dos4g->format);
    }
    xx_format_cleanup_extra_parameters(&dos4g->format);
}

void xx_dos4g_free(xx_dos4g *dos4g)
{
    if (!dos4g) {
        return;
    }
    xx_dos4g_destroy(dos4g);
    xx_mem_free(dos4g);
}

bool xx_dos4g_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_dos16m_check_variant(self, pd, XX_DOS16M_VARIANT_DOS4G);
}

bool xx_dos4g_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_dos16m_handle_base_info_common(self, pd, XX_DOS16M_VARIANT_DOS4G);
}

int64_t xx_dos4g_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_dos16m_get_format_size_common(self, pd, XX_DOS16M_VARIANT_DOS4G);
}

bool xx_dos4g_get_memory_map(Abstractformat *self, xx_memory_map_mode_t mode, xx_memory_map *output, xx_pd_struct *pd)
{
    return xx_dos16m_get_memory_map_common(self, mode, output, pd);
}

/* ------------------------------------------------------------------ */
/* Getters                                                             */
/* ------------------------------------------------------------------ */

uint16_t xx_dos16m_get_e_magic(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->e_magic : 0;
}

uint16_t xx_dos16m_get_e_cblp(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->e_cblp : 0;
}

uint16_t xx_dos16m_get_e_cp(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->e_cp : 0;
}

uint16_t xx_dos16m_get_signature(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->signature : 0;
}

uint16_t xx_dos16m_get_last_page_bytes(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->last_page_bytes : 0;
}

uint16_t xx_dos16m_get_pages_in_file(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->pages_in_file : 0;
}

uint16_t xx_dos16m_get_reserved1(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->reserved1 : 0;
}

uint16_t xx_dos16m_get_reserved2(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->reserved2 : 0;
}

uint16_t xx_dos16m_get_min_alloc(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->min_alloc : 0;
}

uint16_t xx_dos16m_get_max_alloc(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->max_alloc : 0;
}

uint16_t xx_dos16m_get_stack_seg(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->stack_seg : 0;
}

uint16_t xx_dos16m_get_stack_ptr(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->stack_ptr : 0;
}

uint16_t xx_dos16m_get_first_reloc_sel(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->first_reloc_sel : 0;
}

uint16_t xx_dos16m_get_init_ip(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->init_ip : 0;
}

uint16_t xx_dos16m_get_code_seg(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->code_seg : 0;
}

uint16_t xx_dos16m_get_runtime_gdt_size(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->runtime_gdt_size : 0;
}

uint16_t xx_dos16m_get_MAKEPM_version(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->MAKEPM_version : 0;
}

uint32_t xx_dos16m_get_next_header_pos(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->next_header_pos : 0;
}

uint32_t xx_dos16m_get_cv_info_offset(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->cv_info_offset : 0;
}

uint16_t xx_dos16m_get_last_sel_used(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->last_sel_used : 0;
}

uint16_t xx_dos16m_get_pmem_alloc(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->pmem_alloc : 0;
}

uint16_t xx_dos16m_get_alloc_incr(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->alloc_incr : 0;
}

uint16_t xx_dos16m_get_options(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->options : 0;
}

uint16_t xx_dos16m_get_trans_stack_sel(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->trans_stack_sel : 0;
}

uint16_t xx_dos16m_get_exp_flags(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->exp_flags : 0;
}

uint16_t xx_dos16m_get_program_size(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->program_size : 0;
}

uint16_t xx_dos16m_get_gdtimage_size(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->gdtimage_size : 0;
}

uint16_t xx_dos16m_get_first_selector(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->first_selector : 0;
}

uint8_t xx_dos16m_get_default_mem_strategy(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->default_mem_strategy : 0;
}

uint16_t xx_dos16m_get_transfer_buffer_size(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->transfer_buffer_size : 0;
}

const char *xx_dos16m_get_EXP_path(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->EXP_path : NULL;
}

int64_t xx_dos16m_get_stub_size(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->stub_size : 0;
}

int64_t xx_dos16m_get_first_header_offset(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->first_header_offset : -1;
}

int64_t xx_dos16m_get_payload_offset(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->payload_offset : -1;
}

uint16_t xx_dos16m_get_payload_subsignature(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->payload_subsignature : 0;
}

uint32_t xx_dos16m_get_number_of_headers(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->number_of_headers : 0;
}

bool xx_dos16m_has_payload(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->has_payload : false;
}

xx_dos16m_variant_t xx_dos16m_get_variant(const xx_dos16m *dos16m)
{
    return dos16m ? dos16m->variant : XX_DOS16M_VARIANT_NONE;
}

/* DOS/4G getters read the same shared state. */
uint16_t xx_dos4g_get_e_magic(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_e_magic(dos4g);
}

uint16_t xx_dos4g_get_e_cblp(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_e_cblp(dos4g);
}

uint16_t xx_dos4g_get_e_cp(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_e_cp(dos4g);
}

uint16_t xx_dos4g_get_signature(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_signature(dos4g);
}

uint16_t xx_dos4g_get_last_page_bytes(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_last_page_bytes(dos4g);
}

uint16_t xx_dos4g_get_pages_in_file(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_pages_in_file(dos4g);
}

uint16_t xx_dos4g_get_reserved1(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_reserved1(dos4g);
}

uint16_t xx_dos4g_get_reserved2(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_reserved2(dos4g);
}

uint16_t xx_dos4g_get_min_alloc(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_min_alloc(dos4g);
}

uint16_t xx_dos4g_get_max_alloc(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_max_alloc(dos4g);
}

uint16_t xx_dos4g_get_stack_seg(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_stack_seg(dos4g);
}

uint16_t xx_dos4g_get_stack_ptr(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_stack_ptr(dos4g);
}

uint16_t xx_dos4g_get_first_reloc_sel(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_first_reloc_sel(dos4g);
}

uint16_t xx_dos4g_get_init_ip(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_init_ip(dos4g);
}

uint16_t xx_dos4g_get_code_seg(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_code_seg(dos4g);
}

uint16_t xx_dos4g_get_runtime_gdt_size(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_runtime_gdt_size(dos4g);
}

uint16_t xx_dos4g_get_MAKEPM_version(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_MAKEPM_version(dos4g);
}

uint32_t xx_dos4g_get_next_header_pos(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_next_header_pos(dos4g);
}

uint32_t xx_dos4g_get_cv_info_offset(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_cv_info_offset(dos4g);
}

uint16_t xx_dos4g_get_last_sel_used(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_last_sel_used(dos4g);
}

uint16_t xx_dos4g_get_pmem_alloc(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_pmem_alloc(dos4g);
}

uint16_t xx_dos4g_get_alloc_incr(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_alloc_incr(dos4g);
}

uint16_t xx_dos4g_get_options(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_options(dos4g);
}

uint16_t xx_dos4g_get_trans_stack_sel(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_trans_stack_sel(dos4g);
}

uint16_t xx_dos4g_get_exp_flags(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_exp_flags(dos4g);
}

uint16_t xx_dos4g_get_program_size(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_program_size(dos4g);
}

uint16_t xx_dos4g_get_gdtimage_size(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_gdtimage_size(dos4g);
}

uint16_t xx_dos4g_get_first_selector(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_first_selector(dos4g);
}

uint8_t xx_dos4g_get_default_mem_strategy(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_default_mem_strategy(dos4g);
}

uint16_t xx_dos4g_get_transfer_buffer_size(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_transfer_buffer_size(dos4g);
}

const char *xx_dos4g_get_EXP_path(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_EXP_path(dos4g);
}

int64_t xx_dos4g_get_stub_size(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_stub_size(dos4g);
}

int64_t xx_dos4g_get_first_header_offset(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_first_header_offset(dos4g);
}

int64_t xx_dos4g_get_payload_offset(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_payload_offset(dos4g);
}

uint16_t xx_dos4g_get_payload_subsignature(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_payload_subsignature(dos4g);
}

uint32_t xx_dos4g_get_number_of_headers(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_number_of_headers(dos4g);
}

bool xx_dos4g_has_payload(const xx_dos4g *dos4g)
{
    return xx_dos16m_has_payload(dos4g);
}

xx_dos16m_variant_t xx_dos4g_get_variant(const xx_dos4g *dos4g)
{
    return xx_dos16m_get_variant(dos4g);
}
