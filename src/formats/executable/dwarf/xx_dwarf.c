/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Format-neutral DWARF 2-5 reader.  Container loaders (ELF, PE/COFF, Mach-O)
 * only collect the debug sections; the unit, DIE, attribute and line program
 * decoding below is shared by every container and by caller-supplied section
 * sets.  All input is treated as hostile: every read is bounded by its
 * section, every allocation is justified by the input size and every loop is
 * bounded by the remaining bytes.
 */

#include "xxfclib/formats/executable/dwarf/xx_dwarf.h"
#include "xxfclib/formats/executable/elf/xx_elf.h"
#include "../elf/xx_elf_status_private.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/algo/zstd/xx_zstd.h"
#include "xxfclib/memory/xx_memory.h"
#include "xx_dwarf_import_private.h"
#include <limits.h>
#include <string.h>

#define DWARF_SECTION_LIMIT (UINT64_C(512) * UINT64_C(1024) * UINT64_C(1024))
#define DWARF_UNIT_LIMIT UINT32_C(1048576)
#define DWARF_ABBREV_LIMIT UINT32_C(1048576)
#define DWARF_SPEC_LIMIT UINT32_C(4194304)
#define DWARF_DIE_LIMIT UINT32_C(4194304)
#define DWARF_ATTRIBUTE_LIMIT UINT32_C(16777216)
#define DWARF_LINE_FILE_LIMIT UINT32_C(1048576)
#define DWARF_LINE_ROW_LIMIT UINT32_C(16777216)
#define DWARF_SOURCE_FILE_LIMIT UINT32_C(2097152)
#define DWARF_TABLE_FORMAT_LIMIT UINT32_C(64)
#define DWARF_DIRECTORY_LIMIT UINT32_C(1048576)
#define DWARF_RELOCATION_LIMIT UINT32_C(16777216)
#define DWARF_COFF_SECTION_LIMIT UINT32_C(65535)
#define DWARF_MACHO_COMMAND_LIMIT UINT32_C(65536)
#define DWARF_FAT_SLICE_LIMIT UINT32_C(1024)

#define ELF_SECTION_RELA UINT32_C(4)
#define ELF_SECTION_REL UINT32_C(9)
#define ELF_COMPRESS_ZLIB UINT32_C(1)
#define ELF_COMPRESS_ZSTD UINT32_C(2)

#define DW_FORM_ADDR UINT64_C(0x01)
#define DW_FORM_BLOCK2 UINT64_C(0x03)
#define DW_FORM_BLOCK4 UINT64_C(0x04)
#define DW_FORM_DATA2 UINT64_C(0x05)
#define DW_FORM_DATA4 UINT64_C(0x06)
#define DW_FORM_DATA8 UINT64_C(0x07)
#define DW_FORM_STRING UINT64_C(0x08)
#define DW_FORM_BLOCK UINT64_C(0x09)
#define DW_FORM_BLOCK1 UINT64_C(0x0a)
#define DW_FORM_DATA1 UINT64_C(0x0b)
#define DW_FORM_FLAG UINT64_C(0x0c)
#define DW_FORM_SDATA UINT64_C(0x0d)
#define DW_FORM_STRP UINT64_C(0x0e)
#define DW_FORM_UDATA UINT64_C(0x0f)
#define DW_FORM_REF_ADDR UINT64_C(0x10)
#define DW_FORM_REF1 UINT64_C(0x11)
#define DW_FORM_REF2 UINT64_C(0x12)
#define DW_FORM_REF4 UINT64_C(0x13)
#define DW_FORM_REF8 UINT64_C(0x14)
#define DW_FORM_REF_UDATA UINT64_C(0x15)
#define DW_FORM_INDIRECT UINT64_C(0x16)
#define DW_FORM_SEC_OFFSET UINT64_C(0x17)
#define DW_FORM_EXPRLOC UINT64_C(0x18)
#define DW_FORM_FLAG_PRESENT UINT64_C(0x19)
#define DW_FORM_STRX UINT64_C(0x1a)
#define DW_FORM_ADDRX UINT64_C(0x1b)
#define DW_FORM_REF_SUP4 UINT64_C(0x1c)
#define DW_FORM_STRP_SUP UINT64_C(0x1d)
#define DW_FORM_DATA16 UINT64_C(0x1e)
#define DW_FORM_LINE_STRP UINT64_C(0x1f)
#define DW_FORM_REF_SIG8 UINT64_C(0x20)
#define DW_FORM_IMPLICIT_CONST UINT64_C(0x21)
#define DW_FORM_LOCLISTX UINT64_C(0x22)
#define DW_FORM_RNGLISTX UINT64_C(0x23)
#define DW_FORM_REF_SUP8 UINT64_C(0x24)
#define DW_FORM_STRX1 UINT64_C(0x25)
#define DW_FORM_STRX2 UINT64_C(0x26)
#define DW_FORM_STRX3 UINT64_C(0x27)
#define DW_FORM_STRX4 UINT64_C(0x28)
#define DW_FORM_ADDRX1 UINT64_C(0x29)
#define DW_FORM_ADDRX2 UINT64_C(0x2a)
#define DW_FORM_ADDRX3 UINT64_C(0x2b)
#define DW_FORM_ADDRX4 UINT64_C(0x2c)
#define DW_FORM_GNU_ADDR_INDEX UINT64_C(0x1f01)
#define DW_FORM_GNU_STR_INDEX UINT64_C(0x1f02)
#define DW_FORM_GNU_REF_ALT UINT64_C(0x1f20)
#define DW_FORM_GNU_STRP_ALT UINT64_C(0x1f21)

#define DW_UT_COMPILE UINT8_C(0x01)
#define DW_UT_TYPE UINT8_C(0x02)
#define DW_UT_PARTIAL UINT8_C(0x03)
#define DW_UT_SKELETON UINT8_C(0x04)
#define DW_UT_SPLIT_COMPILE UINT8_C(0x05)
#define DW_UT_SPLIT_TYPE UINT8_C(0x06)

#define DW_LNCT_PATH UINT64_C(0x01)
#define DW_LNCT_DIRECTORY_INDEX UINT64_C(0x02)
#define DW_LNCT_TIMESTAMP UINT64_C(0x03)
#define DW_LNCT_SIZE UINT64_C(0x04)
#define DW_LNCT_MD5 UINT64_C(0x05)

#define DW_LNS_COPY UINT8_C(0x01)
#define DW_LNS_ADVANCE_PC UINT8_C(0x02)
#define DW_LNS_ADVANCE_LINE UINT8_C(0x03)
#define DW_LNS_SET_FILE UINT8_C(0x04)
#define DW_LNS_SET_COLUMN UINT8_C(0x05)
#define DW_LNS_NEGATE_STMT UINT8_C(0x06)
#define DW_LNS_SET_BASIC_BLOCK UINT8_C(0x07)
#define DW_LNS_CONST_ADD_PC UINT8_C(0x08)
#define DW_LNS_FIXED_ADVANCE_PC UINT8_C(0x09)
#define DW_LNS_SET_PROLOGUE_END UINT8_C(0x0a)
#define DW_LNS_SET_EPILOGUE_BEGIN UINT8_C(0x0b)
#define DW_LNS_SET_ISA UINT8_C(0x0c)

#define DW_LNE_END_SEQUENCE UINT8_C(0x01)
#define DW_LNE_SET_ADDRESS UINT8_C(0x02)
#define DW_LNE_DEFINE_FILE UINT8_C(0x03)
#define DW_LNE_SET_DISCRIMINATOR UINT8_C(0x04)

/* COFF machine types accepted for bare object files. */
#define DWARF_COFF_MACHINE_I386 UINT16_C(0x014c)
#define DWARF_COFF_MACHINE_AMD64 UINT16_C(0x8664)
#define DWARF_COFF_MACHINE_ARM64 UINT16_C(0xaa64)
#define DWARF_COFF_MACHINE_ARM UINT16_C(0x01c0)
#define DWARF_COFF_MACHINE_ARMNT UINT16_C(0x01c4)
#define DWARF_COFF_MACHINE_PPC UINT16_C(0x01f0)
#define DWARF_COFF_MACHINE_PPC64 UINT16_C(0x01f2)

#define DWARF_IMAGE_FILE_HEADER_SIZE 20U
#define DWARF_COFF_SECTION_HEADER_SIZE 40U
#define DWARF_COFF_SYMBOL_SIZE 18U
#define DWARF_COFF_RELOCATION_SIZE 10U

/* Open flags for the internal container loaders (public entry points
 * combine them): DWARF_OPEN_RELOCATIONS applies container relocations of
 * relocatable files, DWARF_OPEN_FIRST_SECTION keeps the first section of a
 * repeated debug-section name instead of concatenating the contributions
 * (the view the Qt XDWARF reader builds). */
#define DWARF_OPEN_RELOCATIONS 1U
#define DWARF_OPEN_FIRST_SECTION 2U
#define DWARF_OPEN_SKIP_TYPES 4U

/* Image-relative relocations understood inside debug sections. */
#define DWARF_REL_AMD64_ADDR64 UINT16_C(0x0001)
#define DWARF_REL_AMD64_ADDR32 UINT16_C(0x0002)
#define DWARF_REL_AMD64_REL32 UINT16_C(0x0004)
#define DWARF_REL_I386_DIR32 UINT16_C(0x0006)
#define DWARF_REL_I386_REL32 UINT16_C(0x0014)
#define DWARF_REL_ARM64_ADDR32 UINT16_C(0x0002)
#define DWARF_REL_ARM64_ADDR64 UINT16_C(0x000e)

#define DWARF_MACHO_LC_SEGMENT UINT32_C(0x01)
#define DWARF_MACHO_LC_SYMTAB UINT32_C(0x02)
#define DWARF_MACHO_LC_SEGMENT_64 UINT32_C(0x19)
#define DWARF_MACHO_MH_OBJECT UINT32_C(0x01)

/* Section slots filled by the container loaders. */
enum {
    DWARF_SLOT_INFO = XX_DWARF_SECTION_INFO,
    DWARF_SLOT_TYPES = XX_DWARF_SECTION_TYPES,
    DWARF_SLOT_ABBREV = XX_DWARF_SECTION_ABBREV,
    DWARF_SLOT_STR = XX_DWARF_SECTION_STR,
    DWARF_SLOT_LINE = XX_DWARF_SECTION_LINE,
    DWARF_SLOT_LINE_STR = XX_DWARF_SECTION_LINE_STR,
    DWARF_SLOT_STR_OFFSETS = XX_DWARF_SECTION_STR_OFFSETS,
    DWARF_SLOT_ADDR = XX_DWARF_SECTION_ADDR,
    DWARF_SLOT_LOC = XX_DWARF_SECTION_LOC,
    DWARF_SLOT_LOCLISTS = XX_DWARF_SECTION_LOCLISTS,
    DWARF_SLOT_RANGES = XX_DWARF_SECTION_RANGES,
    DWARF_SLOT_RNGLISTS = XX_DWARF_SECTION_RNGLISTS,
    DWARF_SLOT_FRAME = XX_DWARF_SECTION_FRAME,
    DWARF_SLOT_COUNT = XX_DWARF_SECTION_COUNT
};

typedef struct dwarf_section {
    uint8_t *data;
    uint64_t size;
    uint64_t address;
} dwarf_section;

typedef struct dwarf_cursor {
    const uint8_t *data;
    uint64_t size;
    uint64_t position;
    bool big_endian;
} dwarf_cursor;

typedef struct dwarf_import_storage {
    struct dwarf_import_storage *next;
} dwarf_import_storage;

struct xx_dwarf {
    dwarf_import_storage *imports;
    bool invalid_types;
    uint64_t import_string_bytes;
    bool big_endian;
    bool out_of_memory; /* sticky, only this reader and its nested loaders */
    bool shared_lines;
    uint8_t default_address_size;
    dwarf_section sections[DWARF_SLOT_COUNT];
    uint64_t unhandled_relocations;
    unsigned open_flags;
    uint32_t shared_sections; /* borrowed immutable storage, owned by caller */
    xx_dwarf_unit *units;
    uint32_t unit_count;
    uint32_t unit_capacity;
    xx_dwarf_abbreviation *abbreviations;
    uint32_t abbreviation_count;
    uint32_t abbreviation_capacity;
    uint32_t *abbreviation_slots;
    uint32_t abbreviation_slot_capacity;
    uint32_t *line_unit_slots;
    uint32_t line_unit_capacity;
    xx_dwarf_attribute_spec *specifications;
    uint32_t specification_count;
    uint32_t specification_capacity;
    xx_dwarf_die *dies;
    uint32_t die_count;
    uint32_t die_capacity;
    xx_dwarf_attribute *attributes;
    uint32_t attribute_count;
    uint32_t attribute_capacity;
    uint32_t *signature_slots;
    uint32_t signature_capacity;
    xx_dwarf_line_file *line_files;
    uint32_t line_file_count;
    uint32_t line_file_capacity;
    xx_dwarf_line_row *line_rows;
    uint32_t line_row_count;
    uint32_t line_row_capacity;
    uint32_t *address_line_row_indices;
    uint32_t address_line_row_count;
    char **source_files;
    uint32_t source_file_count;
    uint32_t source_file_capacity;
    bool line_table_valid;
    uint64_t record_limit;
    uint64_t string_budget;
};

static uint16_t dwarf_u16(const uint8_t *data, bool big_endian)
{
    return big_endian ? (uint16_t)(((uint16_t)data[0] << 8) | data[1]) : (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t dwarf_u32(const uint8_t *data, bool big_endian)
{
    if (big_endian) {
        return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) | ((uint32_t)data[2] << 8) | data[3];
    }
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static uint64_t dwarf_u64(const uint8_t *data, bool big_endian)
{
    uint64_t value = 0U;
    unsigned index;
    if (big_endian) {
        for (index = 0U; index < 8U; ++index) value = (value << 8) | data[index];
    } else {
        for (index = 0U; index < 8U; ++index) value |= (uint64_t)data[index] << (index * 8U);
    }
    return value;
}

static uint64_t dwarf_decode_uint(const uint8_t *bytes, unsigned width, bool big_endian)
{
    uint64_t value = 0U;
    unsigned index;
    if (big_endian) {
        for (index = 0U; index < width; ++index) value = (value << 8) | bytes[index];
    } else {
        for (index = 0U; index < width; ++index) value |= (uint64_t)bytes[index] << (index * 8U);
    }
    return value;
}

static bool dwarf_add_u64(uint64_t left, uint64_t right, uint64_t *result)
{
    if (!result || left > UINT64_MAX - right) return false;
    *result = left + right;
    return true;
}

/* All reader allocations feed this flag; caller callbacks cannot affect it. */
static void *dwarf_alloc(xx_dwarf *dwarf, size_t size)
{
    void *result = xx_mem_alloc(size);
    if (!result && size) dwarf->out_of_memory = true;
    return result;
}

static void *dwarf_realloc(xx_dwarf *dwarf, void *old, size_t size)
{
    void *result = xx_mem_realloc(old, size);
    if (!result && size) dwarf->out_of_memory = true;
    return result;
}

static xx_dwarf *dwarf_new(xx_dwarf_open_status *status)
{
    xx_dwarf *dwarf = (xx_dwarf *)xx_mem_alloc(sizeof(*dwarf));
    if (!dwarf) {
        if (status) *status = XX_DWARF_OPEN_OUT_OF_MEMORY;
        return NULL;
    }
    memset(dwarf, 0, sizeof(*dwarf));
    return dwarf;
}

static xx_dwarf *dwarf_finish_open(xx_dwarf *dwarf, bool valid, xx_dwarf_open_status *status)
{
    if (status) *status = dwarf->out_of_memory ? XX_DWARF_OPEN_OUT_OF_MEMORY :
                         valid ? XX_DWARF_OPEN_OK : XX_DWARF_OPEN_BAD_FORMAT;
    if (!valid || (status && dwarf->out_of_memory)) {
        xx_dwarf_free(dwarf);
        return NULL;
    }
    return dwarf;
}

static bool dwarf_grow(xx_dwarf *dwarf, void **pointer, uint32_t *capacity, uint32_t needed, size_t element_size, uint32_t limit)
{
    uint32_t next;
    void *allocation;
    if (!pointer || !capacity || !element_size || needed > limit) return false;
    if (needed <= *capacity) return true;
    next = *capacity ? *capacity : 16U;
    while (next < needed) {
        if (next > limit / 2U) {
            next = limit;
            break;
        }
        next *= 2U;
    }
    if ((size_t)next > SIZE_MAX / element_size) return false;
    allocation = dwarf_realloc(dwarf, *pointer, (size_t)next * element_size);
    if (!allocation) return false;
    *pointer = allocation;
    *capacity = next;
    return true;
}

static bool dwarf_cursor_bytes(dwarf_cursor *cursor, uint64_t count, const uint8_t **output)
{
    if (!cursor || cursor->position > cursor->size || count > cursor->size - cursor->position) return false;
    if (output) *output = cursor->data + cursor->position;
    cursor->position += count;
    return true;
}

static bool dwarf_cursor_uint(dwarf_cursor *cursor, unsigned width, uint64_t *output)
{
    const uint8_t *bytes;
    if (!output || width == 0U || width > 8U || !dwarf_cursor_bytes(cursor, width, &bytes)) return false;
    *output = dwarf_decode_uint(bytes, width, cursor->big_endian);
    return true;
}

static bool dwarf_cursor_uleb(dwarf_cursor *cursor, uint64_t *output)
{
    uint64_t value = 0U;
    unsigned shift = 0U;
    unsigned count;
    if (!cursor || !output) return false;
    for (count = 0U; count < 10U; ++count) {
        uint8_t byte;
        if (cursor->position >= cursor->size) return false;
        byte = cursor->data[cursor->position++];
        if (shift == 63U && (byte & UINT8_C(0x7e)) != 0U) return false;
        value |= (uint64_t)(byte & UINT8_C(0x7f)) << shift;
        if ((byte & UINT8_C(0x80)) == 0U) {
            *output = value;
            return true;
        }
        shift += 7U;
    }
    return false;
}

static bool dwarf_cursor_sleb(dwarf_cursor *cursor, int64_t *output)
{
    uint64_t value = 0U;
    unsigned shift = 0U;
    unsigned count;
    uint8_t byte = 0U;
    if (!cursor || !output) return false;
    for (count = 0U; count < 10U; ++count) {
        if (cursor->position >= cursor->size) return false;
        byte = cursor->data[cursor->position++];
        if (shift == 63U && (byte & UINT8_C(0x7f)) != 0U && (byte & UINT8_C(0x7f)) != UINT8_C(0x7f)) return false;
        value |= (uint64_t)(byte & UINT8_C(0x7f)) << shift;
        shift += 7U;
        if ((byte & UINT8_C(0x80)) == 0U) break;
    }
    if ((byte & UINT8_C(0x80)) != 0U) return false;
    if (shift < 64U && (byte & UINT8_C(0x40)) != 0U) value |= UINT64_MAX << shift;
    *output = (int64_t)value;
    return true;
}

static const char *dwarf_cursor_string(dwarf_cursor *cursor)
{
    uint64_t start;
    if (!cursor) return NULL;
    start = cursor->position;
    while (cursor->position < cursor->size && cursor->data[cursor->position] != 0U) ++cursor->position;
    if (cursor->position >= cursor->size) return NULL;
    ++cursor->position;
    return (const char *)(cursor->data + start);
}

static const char *dwarf_section_string(const dwarf_section *section, uint64_t offset)
{
    uint64_t index;
    if (!section || !section->data || offset >= section->size) return NULL;
    for (index = offset; index < section->size; ++index) {
        if (section->data[index] == 0U) return (const char *)(section->data + offset);
    }
    return NULL;
}

static char *dwarf_strdup(xx_dwarf *dwarf, const char *value)
{
    size_t length;
    char *copy;
    if (!value) return NULL;
    length = strlen(value);
    if (length == SIZE_MAX) return NULL;
    copy = (char *)dwarf_alloc(dwarf, length + 1U);
    if (!copy) return NULL;
    memcpy(copy, value, length + 1U);
    return copy;
}

static void dwarf_store_uint(uint8_t *bytes, unsigned width, bool big_endian, uint64_t value)
{
    unsigned index;
    if (big_endian) {
        for (index = 0U; index < width; ++index) bytes[index] = (uint8_t)(value >> ((width - 1U - index) * 8U));
    } else {
        for (index = 0U; index < width; ++index) bytes[index] = (uint8_t)(value >> (index * 8U));
    }
}

static int64_t dwarf_signed_uint(uint64_t value, unsigned width)
{
    uint64_t sign;
    int64_t result;
    if (width < 8U) {
        sign = UINT64_C(1) << (width * 8U - 1U);
        if ((value & sign) != 0U) value |= UINT64_MAX << (width * 8U);
    }
    memcpy(&result, &value, sizeof(result));
    return result;
}

/* ------------------------------------------------------------------ */
/* Device access                                                       */
/* ------------------------------------------------------------------ */

static bool dwarf_device_read(xx_io_device *device, uint64_t offset, void *output, uint64_t size)
{
    int64_t total;
    if (!device || (!output && size != 0U) || size > SIZE_MAX || offset > (uint64_t)INT64_MAX) return false;
    total = xx_io_total_size(device);
    if (total < 0) return false;
    if (offset > (uint64_t)total || size > (uint64_t)total - offset) return false;
    if (size == 0U) return true;
    return xx_io_read_at(device, (int64_t)offset, output, (size_t)size);
}

static bool dwarf_device_span(xx_io_device *device, uint64_t offset, uint64_t size)
{
    int64_t total = device ? xx_io_total_size(device) : -1;
    return total >= 0 && offset <= (uint64_t)total && size <= (uint64_t)total - offset;
}

/* Bound expansion before trusting a compression header's advertised size. */
static bool dwarf_decoded_size_valid(uint64_t encoded, uint64_t decoded)
{
    return decoded != 0U && decoded <= DWARF_SECTION_LIMIT && decoded <= SIZE_MAX &&
           decoded <= encoded * UINT64_C(1024) + UINT64_C(1048576);
}

static bool dwarf_device_uint(xx_io_device *device, uint64_t offset, unsigned width, bool big_endian, uint64_t *output)
{
    uint8_t bytes[8];
    if (width == 0U || width > 8U || !output || !dwarf_device_read(device, offset, bytes, width)) return false;
    *output = dwarf_decode_uint(bytes, width, big_endian);
    return true;
}

/* ------------------------------------------------------------------ */
/* Section name handling and decompression                             */
/* ------------------------------------------------------------------ */

/** Map a container section name to a slot.  Accepts ".debug_*", GNU
 * compressed ".zdebug_*", split DWARF "*.dwo", the Mach-O "__debug_*"
 * spellings (including the truncated "__debug_str_offs") and the Mach-O
 * zlib-gnu "__zdebug_*" spellings, whose 16 character section names cut
 * "str_offsets", "line_str", "loclists" and "rnglists" one byte shorter. */
static int dwarf_debug_section_slot(const char *name, bool *is_zlib)
{
    static const struct {
        const char *suffix;
        int slot;
    } names[] = {
        {"str_offsets", DWARF_SLOT_STR_OFFSETS},
        {"str_offs", DWARF_SLOT_STR_OFFSETS}, /* Mach-O 16 character truncation */
        {"line_str", DWARF_SLOT_LINE_STR},
        {"abbrev", DWARF_SLOT_ABBREV},
        {"types", DWARF_SLOT_TYPES},
        {"info", DWARF_SLOT_INFO},
        {"line", DWARF_SLOT_LINE},
        {"addr", DWARF_SLOT_ADDR},
        {"str", DWARF_SLOT_STR},
        {"loc", DWARF_SLOT_LOC},
        {"loclists", DWARF_SLOT_LOCLISTS},
        {"ranges", DWARF_SLOT_RANGES},
        {"rnglists", DWARF_SLOT_RNGLISTS},
        {"frame", DWARF_SLOT_FRAME},
    };
    static const struct {
        const char *suffix;
        int slot;
    } macho_z_names[] = {
        /* "__zdebug_" leaves 7 of the 16 Mach-O name bytes for the suffix. */
        {"str_off", DWARF_SLOT_STR_OFFSETS},
        {"line_st", DWARF_SLOT_LINE_STR},
        {"loclist", DWARF_SLOT_LOCLISTS},
        {"rnglist", DWARF_SLOT_RNGLISTS},
    };
    const char *suffix;
    size_t length;
    size_t index;
    bool compressed = false;
    bool macho_z = false;
    if (is_zlib) *is_zlib = false;
    if (name && strncmp(name, ".gnu.linkonce.wt.", 16U) == 0) return DWARF_SLOT_TYPES;
    if (!name) return -1;
    if (strncmp(name, ".debug_", 7U) == 0) {
        suffix = name + 7U;
    } else if (strncmp(name, ".zdebug_", 8U) == 0) {
        suffix = name + 8U;
        compressed = true;
    } else if (strncmp(name, "__debug_", 8U) == 0) {
        suffix = name + 8U;
    } else if (strncmp(name, "__zdebug_", 9U) == 0) {
        suffix = name + 9U;
        compressed = true;
        macho_z = true;
    } else {
        return -1;
    }
    length = strlen(suffix);
    if (length > 4U && memcmp(suffix + length - 4U, ".dwo", 4U) == 0) length -= 4U;
    for (index = 0U; index < sizeof(names) / sizeof(names[0]); ++index) {
        if (strlen(names[index].suffix) == length && memcmp(suffix, names[index].suffix, length) == 0) {
            if (is_zlib) *is_zlib = compressed;
            return names[index].slot;
        }
    }
    if (macho_z && length == 7U) {
        for (index = 0U; index < sizeof(macho_z_names) / sizeof(macho_z_names[0]); ++index) {
            if (memcmp(suffix, macho_z_names[index].suffix, 7U) == 0) {
                if (is_zlib) *is_zlib = true;
                return macho_z_names[index].slot;
            }
        }
    }
    return -1;
}

/** Decode a zlib-gnu payload of an ELF ".zdebug_*" or Mach-O "__zdebug_*"
 * section ("ZLIB" + big-endian uint64 decoded size + zlib stream).  The size is
 * bounded by dwarf_decoded_size_valid() before anything is allocated and the
 * stream must decode to exactly that many bytes. */
static bool dwarf_zlib_decode(xx_dwarf *dwarf, const uint8_t *input, uint64_t input_size, uint8_t **output, uint64_t *output_size)
{
    uint64_t decoded_size;
    uint8_t *decoded;
    size_t written = 0U;
    xx_deflate_decode_status decode_status;
    if (!input || !output || !output_size || input_size < 12U || memcmp(input, "ZLIB", 4U) != 0) return false;
    decoded_size = dwarf_u64(input + 4U, true);
    if (!dwarf_decoded_size_valid(input_size, decoded_size)) return false;
    decoded = (uint8_t *)dwarf_alloc(dwarf, (size_t)decoded_size);
    if (!decoded) return false;
    if (!xx_zlib_stream_decode_memory_ex(input + 12U, (size_t)(input_size - 12U), decoded, (size_t)decoded_size, &written, &decode_status) || written != decoded_size) {
        if (decode_status == XX_DEFLATE_DECODE_OUT_OF_MEMORY) dwarf->out_of_memory = true;
        xx_mem_free(decoded);
        return false;
    }
    *output = decoded;
    *output_size = decoded_size;
    return true;
}

/** Store an owned buffer in a section slot. Unit sections are concatenated
 * in container order; other slots retain the first contribution. */
static bool dwarf_store_section(xx_dwarf *dwarf, int slot, uint8_t *data, uint64_t size, uint64_t address)
{
    if (!dwarf || slot < 0 || slot >= DWARF_SLOT_COUNT) {
        xx_mem_free(data);
        return false;
    }
    if (dwarf->sections[slot].data && (slot == DWARF_SLOT_TYPES || slot == DWARF_SLOT_INFO) && !(dwarf->open_flags & DWARF_OPEN_FIRST_SECTION)) {
        dwarf_section *previous = &dwarf->sections[slot];
        /* A later copied/compressed contribution must never realloc a borrow. */
        if (dwarf->shared_sections & (UINT32_C(1) << (unsigned)slot)) {
            xx_mem_free(data);
            return false;
        }
        uint8_t *joined;
        if (size > DWARF_SECTION_LIMIT - previous->size) {
            xx_mem_free(data);
            return false;
        }
        joined = (uint8_t *)dwarf_realloc(dwarf, previous->data, (size_t)(previous->size + size));
        if (!joined) {
            xx_mem_free(data);
            return false;
        }
        memcpy(joined + previous->size, data, (size_t)size);
        previous->data = joined;
        previous->size += size;
        xx_mem_free(data);
        return true;
    }
    if (dwarf->sections[slot].data) {
        xx_mem_free(data);
        return true;
    }
    dwarf->sections[slot].data = data;
    dwarf->sections[slot].size = size;
    dwarf->sections[slot].address = address;
    return true;
}

/** Copy caller-owned bytes into a slot, decoding .zdebug_ when flagged. */
static bool dwarf_add_raw_section(xx_dwarf *dwarf, int slot, bool zlib, const uint8_t *data, uint64_t size, uint64_t address)
{
    uint8_t *copy;
    if (!dwarf || slot < 0 || slot >= DWARF_SLOT_COUNT) return false;
    if (dwarf->sections[slot].data && slot != DWARF_SLOT_TYPES && slot != DWARF_SLOT_INFO) return true;
    if (size == 0U || size > DWARF_SECTION_LIMIT || size > SIZE_MAX || !data) return false;
    if (zlib) {
        uint8_t *decoded = NULL;
        uint64_t decoded_size = 0U;
        if (!dwarf_zlib_decode(dwarf, data, size, &decoded, &decoded_size)) return false;
        return dwarf_store_section(dwarf, slot, decoded, decoded_size, address);
    }
    copy = (uint8_t *)dwarf_alloc(dwarf, (size_t)size);
    if (!copy) return false;
    memcpy(copy, data, (size_t)size);
    return dwarf_store_section(dwarf, slot, copy, size, address);
}

/* ------------------------------------------------------------------ */
/* ELF container                                                       */
/* ------------------------------------------------------------------ */

static bool dwarf_elf_read(const xx_elf *elf, uint64_t relative, uint8_t *output, uint64_t size)
{
    uint64_t absolute;
    if (!elf || !elf->format.device || elf->format.base_address < 0) return false;
    if ((uint64_t)elf->format.base_address > UINT64_MAX - relative) return false;
    absolute = (uint64_t)elf->format.base_address + relative;
    return dwarf_device_read(elf->format.device, absolute, output, size);
}

static bool dwarf_elf_section_name(const xx_elf *elf, const xx_elf_section_header *section, char *output, size_t output_size)
{
    const xx_elf_section_header *names;
    uint64_t available;
    uint64_t count;
    if (!elf || !section || !output || output_size == 0U || !elf->section_headers || elf->section_name_index >= elf->section_header_count) return false;
    names = &elf->section_headers[elf->section_name_index];
    if (names->type == XX_ELF_SECTION_NOBITS || section->name_offset >= names->size) return false;
    available = names->size - section->name_offset;
    count = available < (uint64_t)(output_size - 1U) ? available : (uint64_t)(output_size - 1U);
    if (!dwarf_elf_read(elf, names->offset + section->name_offset, (uint8_t *)output, count)) return false;
    output[count] = '\0';
    return memchr(output, '\0', (size_t)count) != NULL;
}

static bool dwarf_relocation_shape(uint16_t machine, uint64_t type, unsigned *width, bool *pc_relative)
{
    if (!width || !pc_relative) return false;
    *pc_relative = false;
    switch (machine) {
        case 3U: /* EM_386 */
            if (type == 1U) {
                *width = 4U;
                return true;
            }
            if (type == 2U) {
                *width = 4U;
                *pc_relative = true;
                return true;
            }
            break;
        case 8U: /* EM_MIPS */
        case 10U: /* EM_MIPS_RS3_LE */
            if (type == 2U || type == 18U) { /* R_MIPS_32 / R_MIPS_64 */
                *width = type == 2U ? 4U : 8U;
                return true;
            }
            break;
        case 20U: /* EM_PPC */
            if (type == 1U) {
                *width = 4U;
                return true;
            }
            if (type == 26U) {
                *width = 4U;
                *pc_relative = true;
                return true;
            }
            break;
        case 21U: /* EM_PPC64 */
            if (type == 38U) {
                *width = 8U;
                return true;
            }
            if (type == 1U) {
                *width = 4U;
                return true;
            }
            if (type == 44U) {
                *width = 8U;
                *pc_relative = true;
                return true;
            }
            if (type == 26U) {
                *width = 4U;
                *pc_relative = true;
                return true;
            }
            break;
        case 40U: /* EM_ARM */
            if (type == 2U) {
                *width = 4U;
                return true;
            }
            if (type == 3U) {
                *width = 4U;
                *pc_relative = true;
                return true;
            }
            break;
        case 62U: /* EM_X86_64 */
            if (type == 1U) {
                *width = 8U;
                return true;
            }
            if (type == 10U || type == 11U) {
                *width = 4U;
                return true;
            }
            if (type == 2U) {
                *width = 4U;
                *pc_relative = true;
                return true;
            }
            break;
        case 183U: /* EM_AARCH64 */
            if (type == 257U) {
                *width = 8U;
                return true;
            }
            if (type == 258U) {
                *width = 4U;
                return true;
            }
            if (type == 259U) {
                *width = 2U;
                return true;
            }
            if (type == 260U) {
                *width = 8U;
                *pc_relative = true;
                return true;
            }
            if (type == 261U) {
                *width = 4U;
                *pc_relative = true;
                return true;
            }
            if (type == 262U) {
                *width = 2U;
                *pc_relative = true;
                return true;
            }
            break;
        case 243U: /* EM_RISCV */
            if (type == 1U) {
                *width = 4U;
                return true;
            }
            if (type == 2U) {
                *width = 8U;
                return true;
            }
            break;
        default: break;
    }
    return false;
}

static bool dwarf_add_signed(uint64_t value, int64_t addend, uint64_t *result)
{
    uint64_t magnitude;
    if (!result) return false;
    if (addend >= 0) {
        if (value > UINT64_MAX - (uint64_t)addend) return false;
        *result = value + (uint64_t)addend;
        return true;
    }
    magnitude = (uint64_t)(-(addend + 1)) + 1U;
    if (value < magnitude) return false;
    *result = value - magnitude;
    return true;
}

static bool dwarf_elf_apply_relocations(const xx_elf *elf, uint64_t target_index, dwarf_section *target, uint64_t *unhandled)
{
    uint64_t section_index;
    bool big_endian;
    bool wide;
    if (!elf || !target || !target->data) return false;
    big_endian = elf->data_encoding == XX_ELF_DATA_MSB;
    wide = elf->elf_class == XX_ELF_CLASS_64;
    for (section_index = 0U; section_index < elf->section_header_count; ++section_index) {
        const xx_elf_section_header *relocations = &elf->section_headers[section_index];
        const xx_elf_section_header *symbols;
        uint64_t canonical_relocation_size;
        uint64_t canonical_symbol_size;
        uint64_t relocation_count;
        uint64_t relocation_index;
        if ((relocations->type != ELF_SECTION_RELA && relocations->type != ELF_SECTION_REL) || relocations->info != target_index) continue;
        if (relocations->link >= elf->section_header_count) return false;
        symbols = &elf->section_headers[relocations->link];
        canonical_relocation_size = wide ? (relocations->type == ELF_SECTION_RELA ? 24U : 16U) : (relocations->type == ELF_SECTION_RELA ? 12U : 8U);
        canonical_symbol_size = wide ? 24U : 16U;
        if (relocations->entry_size < canonical_relocation_size || symbols->entry_size < canonical_symbol_size || relocations->size % relocations->entry_size != 0U ||
            symbols->size % symbols->entry_size != 0U)
            return false;
        relocation_count = relocations->size / relocations->entry_size;
        if (relocation_count > DWARF_RELOCATION_LIMIT) return false;
        for (relocation_index = 0U; relocation_index < relocation_count; ++relocation_index) {
            uint8_t relocation_bytes[24];
            uint8_t symbol_bytes[24];
            uint64_t relocation_offset;
            uint64_t relocation_info;
            uint64_t symbol_index;
            uint64_t relocation_type;
            uint64_t symbol_value;
            uint64_t relocated_value;
            int64_t addend;
            unsigned width;
            bool pc_relative;
            uint64_t entry_offset = relocations->offset + relocation_index * relocations->entry_size;
            if (entry_offset < relocations->offset || !dwarf_elf_read(elf, entry_offset, relocation_bytes, canonical_relocation_size)) return false;
            if (wide) {
                relocation_offset = dwarf_u64(relocation_bytes, big_endian);
                relocation_info = dwarf_u64(relocation_bytes + 8U, big_endian);
                symbol_index = relocation_info >> 32;
                relocation_type = relocation_info & UINT32_MAX;
                if (elf->machine == 8U || elf->machine == 10U) {
                    /* n64 stores r_sym, r_ssym, r_type3, r_type2, r_type
                     * separately, including on little-endian targets. */
                    symbol_index = dwarf_u32(relocation_bytes + 8U, big_endian);
                    /* r_ssym is unused unless a secondary relocation consumes it. */
                    if (relocation_bytes[13] || relocation_bytes[14]) {
                        ++*unhandled;
                        continue; /* compound relocations are not scalar */
                    }
                    relocation_type = relocation_bytes[15];
                }
                addend = relocations->type == ELF_SECTION_RELA ? dwarf_signed_uint(dwarf_u64(relocation_bytes + 16U, big_endian), 8U) : 0;
            } else {
                relocation_offset = dwarf_u32(relocation_bytes, big_endian);
                relocation_info = dwarf_u32(relocation_bytes + 4U, big_endian);
                symbol_index = relocation_info >> 8;
                relocation_type = relocation_info & UINT8_MAX;
                addend = relocations->type == ELF_SECTION_RELA ? dwarf_signed_uint(dwarf_u32(relocation_bytes + 8U, big_endian), 4U) : 0;
            }
            pc_relative = false;
            if (elf->machine == 243U && relocation_type >= 33U && relocation_type <= 40U) {
                width = 1U << ((unsigned)(relocation_type - 33U) % 4U);
            } else if (!dwarf_relocation_shape(elf->machine, relocation_type, &width, &pc_relative)) {
                ++*unhandled;
                continue;
            }
            if (relocation_offset > target->size ||
                width > target->size - relocation_offset || symbol_index >= symbols->size / symbols->entry_size)
                return false;
            entry_offset = symbols->offset + symbol_index * symbols->entry_size;
            if (entry_offset < symbols->offset || !dwarf_elf_read(elf, entry_offset, symbol_bytes, canonical_symbol_size)) return false;
            symbol_value = wide ? dwarf_u64(symbol_bytes + 8U, big_endian) : dwarf_u32(symbol_bytes + 4U, big_endian);
            if (elf->machine == 243U && relocation_type >= 33U && relocation_type <= 40U) {
                uint64_t raw = dwarf_decode_uint(target->data + relocation_offset, width, big_endian);
                uint64_t operand = symbol_value + (uint64_t)addend;
                /* R_RISCV_ADD/SUB fields use modular arithmetic. */
                relocated_value = relocation_type <= 36U ? raw + operand : raw - operand;
                dwarf_store_uint(target->data + relocation_offset, width, big_endian, relocated_value);
                continue;
            }
            if (relocations->type == ELF_SECTION_REL) {
                uint64_t raw = width == 8U   ? dwarf_u64(target->data + relocation_offset, big_endian)
                               : width == 4U ? dwarf_u32(target->data + relocation_offset, big_endian)
                                             : dwarf_u16(target->data + relocation_offset, big_endian);
                addend = dwarf_signed_uint(raw, width);
            }
            if (!dwarf_add_signed(symbol_value, addend, &relocated_value)) return false;
            if (pc_relative) {
                if (relocated_value < relocation_offset) return false;
                relocated_value -= relocation_offset;
            }
            if ((width == 2U && relocated_value > UINT16_MAX) || (width == 4U && relocated_value > UINT32_MAX)) return false;
            dwarf_store_uint(target->data + relocation_offset, width, big_endian, relocated_value);
        }
    }
    return true;
}

/** SHF_COMPRESSED payload: Elf32/64_Chdr followed by a zlib or zstd stream. */
static bool dwarf_elf_decode_compressed(xx_dwarf *dwarf, const xx_elf *elf, const uint8_t *raw, uint64_t raw_size, uint8_t **output, uint64_t *output_size)
{
    bool big_endian;
    uint64_t type;
    uint64_t decoded_size;
    uint64_t header_size;
    uint8_t *decoded;
    size_t written = 0U;
    bool ok;
    if (!elf || !raw || !output || !output_size) return false;
    big_endian = elf->data_encoding == XX_ELF_DATA_MSB;
    if (elf->elf_class == XX_ELF_CLASS_64) {
        if (raw_size < 24U) return false;
        type = dwarf_u32(raw, big_endian);
        decoded_size = dwarf_u64(raw + 8U, big_endian);
        header_size = 24U;
    } else {
        if (raw_size < 12U) return false;
        type = dwarf_u32(raw, big_endian);
        decoded_size = dwarf_u32(raw + 4U, big_endian);
        header_size = 12U;
    }
    if (!dwarf_decoded_size_valid(raw_size, decoded_size)) return false;
    decoded = (uint8_t *)dwarf_alloc(dwarf, (size_t)decoded_size);
    if (!decoded) return false;
    if (type == ELF_COMPRESS_ZLIB) {
        xx_deflate_decode_status decode_status;
        ok = xx_zlib_stream_decode_memory_ex(raw + header_size, (size_t)(raw_size - header_size), decoded, (size_t)decoded_size, &written, &decode_status) && written == decoded_size;
        if (decode_status == XX_DEFLATE_DECODE_OUT_OF_MEMORY) dwarf->out_of_memory = true;
    } else if (type == ELF_COMPRESS_ZSTD) {
        xx_zstd_decode_status decode_status;
        written = 0U;
        ok = xx_zstd_decompress_memory_ex(raw + header_size, (size_t)(raw_size - header_size), decoded, (size_t)decoded_size, &written, &decode_status) && written == decoded_size;
        if (decode_status == XX_ZSTD_DECODE_OUT_OF_MEMORY) dwarf->out_of_memory = true;
    } else {
        ok = false;
    }
    if (!ok) {
        xx_mem_free(decoded);
        return false;
    }
    *output = decoded;
    *output_size = decoded_size;
    return true;
}

/** Collect the debug sections of an ELF image.  The seven classic sections
 * keep the historic strictness (a malformed match fails the load); a malformed
 * .debug_types is skipped because older readers ignored that section. */
static bool dwarf_load_elf_sections(const xx_elf *elf, xx_dwarf *dwarf, unsigned open_flags)
{
    uint64_t index;
    if (!elf || !dwarf) return false;
    for (index = 0U; index < elf->section_header_count; ++index) {
        const xx_elf_section_header *header = &elf->section_headers[index];
        char name[128];
        int slot;
        bool zlib;
        uint8_t *raw;
        uint8_t *decoded = NULL;
        uint64_t decoded_size = 0U;
        dwarf_section view;
        if (!dwarf_elf_section_name(elf, header, name, sizeof(name))) continue;
        slot = dwarf_debug_section_slot(name, &zlib);
        if (slot < 0 || (dwarf->sections[slot].data && slot != DWARF_SLOT_TYPES && slot != DWARF_SLOT_INFO)) continue;
        if (header->type == XX_ELF_SECTION_NOBITS || header->size == 0U || header->size > DWARF_SECTION_LIMIT || header->size > SIZE_MAX) {
            if (slot == DWARF_SLOT_TYPES) { dwarf->invalid_types = true; continue; }
            return false;
        }
        if (elf->format.base_address < 0 || !dwarf_device_span(elf->format.device, (uint64_t)elf->format.base_address, header->offset) ||
            !dwarf_device_span(elf->format.device, (uint64_t)elf->format.base_address + header->offset, header->size)) return false;
        raw = (uint8_t *)dwarf_alloc(dwarf, (size_t)header->size);
        if (!raw || !dwarf_elf_read(elf, header->offset, raw, header->size)) {
            xx_mem_free(raw);
            return false;
        }
        if ((header->flags & XX_ELF_SECTION_FLAG_COMPRESSED) != 0U) {
            if (!dwarf_elf_decode_compressed(dwarf, elf, raw, header->size, &decoded, &decoded_size)) {
                xx_mem_free(raw);
                if (slot == DWARF_SLOT_TYPES) { dwarf->invalid_types = true; continue; }
                return false;
            }
            xx_mem_free(raw);
            raw = decoded;
        } else if (zlib) {
            if (!dwarf_zlib_decode(dwarf, raw, header->size, &decoded, &decoded_size)) {
                xx_mem_free(raw);
                if (slot == DWARF_SLOT_TYPES) { dwarf->invalid_types = true; continue; }
                return false;
            }
            xx_mem_free(raw);
            raw = decoded;
        }
        view.data = raw;
        view.size = decoded ? decoded_size : header->size;
        view.address = header->address;
        if ((open_flags & DWARF_OPEN_RELOCATIONS) && !dwarf_elf_apply_relocations(elf, index, &view, &dwarf->unhandled_relocations)) {
            xx_mem_free(raw);
            if (slot == DWARF_SLOT_TYPES) { dwarf->invalid_types = true; continue; }
            return false;
        }
        if (!dwarf_store_section(dwarf, slot, raw, view.size, header->address)) return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* PE image / COFF object container                                    */
/* ------------------------------------------------------------------ */

static bool dwarf_coff_machine_supported(uint16_t machine)
{
    switch (machine) {
        case DWARF_COFF_MACHINE_I386:
        case DWARF_COFF_MACHINE_AMD64:
        case DWARF_COFF_MACHINE_ARM64:
        case DWARF_COFF_MACHINE_ARM:
        case DWARF_COFF_MACHINE_ARMNT:
        case DWARF_COFF_MACHINE_PPC:
        case DWARF_COFF_MACHINE_PPC64: return true;
        default: return false;
    }
}

static uint8_t dwarf_coff_address_size(uint16_t machine)
{
    return (machine == DWARF_COFF_MACHINE_AMD64 || machine == DWARF_COFF_MACHINE_ARM64 || machine == DWARF_COFF_MACHINE_PPC64) ? 8U : 4U;
}

/** Resolve a COFF section name; "/<n>" spellings use the string table that
 * follows the symbol table. */
static bool dwarf_coff_section_name(xx_io_device *device, const uint8_t *raw_name, uint64_t string_table, char *output, size_t output_size)
{
    if (!device || !raw_name || !output || output_size == 0U) return false;
    if (raw_name[0] == '/') {
        uint64_t offset = 0U;
        unsigned index;
        uint64_t total;
        uint64_t table_size;
        uint64_t position;
        for (index = 1U; index < 8U && raw_name[index] != 0U; ++index) {
            if (raw_name[index] < '0' || raw_name[index] > '9') return false;
            if (offset > (UINT64_MAX - 9U) / 10U) return false;
            offset = offset * 10U + (uint64_t)(raw_name[index] - '0');
        }
        if (string_table == 0U) return false;
        if (!dwarf_device_uint(device, string_table, 4U, false, &table_size) || table_size < 4U ||
            offset < 4U || offset >= table_size || !dwarf_device_span(device, string_table, table_size)) return false;
        total = xx_io_total_size(device) < 0 ? 0U : (uint64_t)xx_io_total_size(device);
        if (total > string_table + table_size) total = string_table + table_size;
        position = string_table + offset;
        if (position < string_table || position >= total) return false;
        for (offset = 0U; offset + 1U < output_size && position + offset < total; ++offset) {
            uint8_t value;
            if (!dwarf_device_read(device, position + offset, &value, 1U)) return false;
            output[offset] = (char)value;
            if (value == 0U) return true;
        }
        output[output_size - 1U] = '\0';
        return false;
    }
    memcpy(output, raw_name, 8U);
    output[8U] = '\0';
    return true;
}

/** Apply the absolute (and simple pc-relative) COFF relocations of a
 * relocatable object to one decoded debug section.  Individual malformed or
 * unsupported entries are skipped and counted, never fatal. */
static void dwarf_coff_apply_relocations(xx_io_device *device, uint16_t machine, uint64_t reloc_offset, uint64_t reloc_count, uint64_t symbol_table,
                                         uint32_t symbol_count, uint8_t *data, uint64_t data_size, uint64_t *unhandled)
{
    uint64_t index;
    for (index = 0U; index < reloc_count; ++index) {
        uint8_t entry[DWARF_COFF_RELOCATION_SIZE];
        uint8_t symbol[DWARF_COFF_SYMBOL_SIZE];
        uint64_t field_offset;
        uint64_t symbol_index;
        uint16_t type;
        uint64_t symbol_value;
        uint64_t relocated;
        unsigned width = 0U;
        bool pc_relative = false;
        bool section_number = false;
        if (!dwarf_device_read(device, reloc_offset + index * DWARF_COFF_RELOCATION_SIZE, entry, sizeof(entry))) {
            ++*unhandled;
            continue;
        }
        field_offset = dwarf_u32(entry, false);
        symbol_index = dwarf_u32(entry + 4U, false);
        type = dwarf_u16(entry + 8U, false);
        if (type == 0U) continue; /* IMAGE_REL_*_ABSOLUTE padding */
        switch (machine) {
            case DWARF_COFF_MACHINE_AMD64:
                if (type == DWARF_REL_AMD64_ADDR64) width = 8U;
                else if (type == DWARF_REL_AMD64_ADDR32 || type == 3U || type == 0xbU) width = 4U; /* ADDR32NB, SECREL */
                else if (type == 0xaU) { width = 2U; section_number = true; }
                else if (type == DWARF_REL_AMD64_REL32) {
                    width = 4U;
                    pc_relative = true;
                }
                break;
            case DWARF_COFF_MACHINE_I386:
                if (type == DWARF_REL_I386_DIR32 || type == 7U || type == 0xbU) width = 4U; /* DIR32NB, SECREL */
                else if (type == 0xaU) { width = 2U; section_number = true; }
                else if (type == DWARF_REL_I386_REL32) {
                    width = 4U;
                    pc_relative = true;
                }
                break;
            case DWARF_COFF_MACHINE_ARM64:
                if (type == 1U || type == DWARF_REL_ARM64_ADDR32 || type == 8U) width = 4U; /* ADDR32, ADDR32NB, SECREL */
                else if (type == DWARF_REL_ARM64_ADDR64) width = 8U;
                else if (type == 0xdU) { width = 2U; section_number = true; }
                break;
            default: break;
        }
        if (width == 0U || field_offset > data_size || width > data_size - field_offset || symbol_index >= symbol_count || symbol_table == 0U ||
            !dwarf_device_read(device, symbol_table + symbol_index * DWARF_COFF_SYMBOL_SIZE, symbol, sizeof(symbol))) {
            ++*unhandled;
            continue;
        }
        symbol_value = section_number ? dwarf_u16(symbol + 12U, false) : dwarf_u32(symbol + 8U, false);
        if (!section_number && dwarf_u16(symbol + 12U, false) == 0U) symbol_value = 0U;
        if (pc_relative) {
            int64_t addend = dwarf_signed_uint(dwarf_decode_uint(data + field_offset, width, false), width);
            if (!dwarf_add_signed(symbol_value, addend, &relocated)) {
                ++*unhandled;
                continue;
            }
            /* relative to the byte following the field; wrap to 32 bits */
            relocated = relocated - field_offset - 4U;
            dwarf_store_uint(data + field_offset, width, false, relocated & UINT32_MAX);
        } else {
            uint64_t addend = dwarf_decode_uint(data + field_offset, width, false);
            if (!dwarf_add_u64(symbol_value, addend, &relocated) || (width == 4U && relocated > UINT32_MAX) || (width == 2U && relocated > UINT16_MAX)) {
                ++*unhandled;
                continue;
            }
            dwarf_store_uint(data + field_offset, width, false, relocated);
        }
    }
}

/** Shared COFF reader: coff_offset addresses the COFF file header (0 for
 * objects, after the PE signature for images). */
static bool dwarf_load_coff(xx_dwarf *dwarf, xx_io_device *device, uint64_t coff_offset, bool is_image, xx_pd_struct *pd, unsigned open_flags)
{
    uint8_t header[DWARF_IMAGE_FILE_HEADER_SIZE];
    uint16_t machine;
    uint32_t section_count;
    uint64_t symbol_table = 0U;
    uint32_t symbol_count = 0U;
    uint64_t string_table = 0U;
    uint64_t section_table;
    if (xx_pd_is_stopped(pd)) return false;
    uint32_t index;
    if (!device || !dwarf_device_read(device, coff_offset, header, sizeof(header))) return false;
    machine = dwarf_u16(header, false);
    section_count = dwarf_u16(header + 2U, false);
    if (!is_image && !dwarf_coff_machine_supported(machine)) return false;
    if (section_count == 0U || section_count > DWARF_COFF_SECTION_LIMIT) return false;
    if (dwarf_u32(header + 8U, false) != 0U) {
        symbol_table = dwarf_u32(header + 8U, false);
        symbol_count = dwarf_u32(header + 12U, false);
        if (symbol_count > DWARF_RELOCATION_LIMIT || !dwarf_add_u64(symbol_table, (uint64_t)symbol_count * DWARF_COFF_SYMBOL_SIZE, &string_table))
            string_table = 0U;
    }
    section_table = coff_offset + DWARF_IMAGE_FILE_HEADER_SIZE + dwarf_u16(header + 16U, false);
    if (section_table < coff_offset) return false;
    {
        uint64_t table_end;
        int64_t total = xx_io_total_size(device);
        if (total < 0 || !dwarf_add_u64(section_table, (uint64_t)section_count * DWARF_COFF_SECTION_HEADER_SIZE, &table_end) || table_end > (uint64_t)total) return false;
    }
    dwarf->big_endian = false;
    dwarf->default_address_size = dwarf_coff_address_size(machine);
    dwarf->open_flags = open_flags;
    for (index = 0U; index < section_count; ++index) {
        uint8_t entry[DWARF_COFF_SECTION_HEADER_SIZE];
        char name[64];
        int slot;
        bool zlib;
        uint64_t raw_offset;
        uint64_t raw_size;
        uint64_t reloc_offset;
        uint64_t reloc_count;
        uint64_t address;
        uint8_t *data;
        if (!dwarf_device_read(device, section_table + (uint64_t)index * DWARF_COFF_SECTION_HEADER_SIZE, entry, sizeof(entry))) goto fail;
        if (!dwarf_coff_section_name(device, entry, string_table, name, sizeof(name))) continue;
        slot = dwarf_debug_section_slot(name, &zlib);
        if (slot < 0 || (dwarf->sections[slot].data && slot != DWARF_SLOT_TYPES && slot != DWARF_SLOT_INFO)) continue;
        raw_size = dwarf_u32(entry + 16U, false);
        if (is_image && dwarf_u32(entry + 8U, false) != 0U && dwarf_u32(entry + 8U, false) < raw_size)
            raw_size = dwarf_u32(entry + 8U, false);
        raw_offset = dwarf_u32(entry + 20U, false);
        reloc_offset = dwarf_u32(entry + 24U, false);
        reloc_count = dwarf_u16(entry + 32U, false);
        address = is_image ? dwarf_u32(entry + 12U, false) : 0U;
        if (raw_size == 0U) continue;
        if (raw_size > DWARF_SECTION_LIMIT || raw_size > SIZE_MAX || !dwarf_device_span(device, raw_offset, raw_size)) goto fail;
        data = (uint8_t *)dwarf_alloc(dwarf, (size_t)raw_size);
        if (!data || !dwarf_device_read(device, raw_offset, data, raw_size)) {
            xx_mem_free(data);
            goto fail;
        }
        if (zlib) {
            uint8_t *decoded = NULL;
            uint64_t decoded_size = 0U;
            if (!dwarf_zlib_decode(dwarf, data, raw_size, &decoded, &decoded_size)) {
                xx_mem_free(data);
                goto fail;
            }
            xx_mem_free(data);
            data = decoded;
            raw_size = decoded_size;
        }
        if (slot == DWARF_SLOT_TYPES && strncmp(name, ".gnu.linkonce.wt.", 16U) == 0 && raw_size >= 4U) {
            uint64_t length = dwarf_u32(data, false);
            uint64_t header_size = 4U;
            if (length == UINT32_MAX) {
                if (raw_size < 12U) { xx_mem_free(data); goto fail; }
                length = dwarf_u64(data + 4U, false);
                header_size = 12U;
            }
            if (length > raw_size - header_size) { xx_mem_free(data); goto fail; }
            raw_size = header_size + length; /* exclude COFF alignment padding */
        }
        if (reloc_count == 0xffffU && reloc_offset != 0U && (dwarf_u32(entry + 36U, false) & UINT32_C(0x01000000)) != 0U) {
            /* IMAGE_SCN_LNK_NRELOC_OVFL: the count includes the first entry. */
            uint8_t first[DWARF_COFF_RELOCATION_SIZE];
            if (dwarf_device_read(device, reloc_offset, first, sizeof(first))) {
                reloc_count = dwarf_u32(first, false);
                if (reloc_count == 0U) {
                    xx_mem_free(data);
                    goto fail;
                }
                --reloc_count;
                reloc_offset += DWARF_COFF_RELOCATION_SIZE;
            }
        }
        if (!is_image && reloc_count != 0U && (reloc_offset == 0U || reloc_count > DWARF_RELOCATION_LIMIT ||
            !dwarf_device_span(device, reloc_offset, reloc_count * DWARF_COFF_RELOCATION_SIZE))) {
            xx_mem_free(data);
            goto fail;
        }
        if (!is_image && reloc_count != 0U) {
            if (open_flags & DWARF_OPEN_RELOCATIONS)
                dwarf_coff_apply_relocations(device, machine, reloc_offset, reloc_count, symbol_table, symbol_count, data, raw_size, &dwarf->unhandled_relocations);
        }
        if (!dwarf_store_section(dwarf, slot, data, raw_size, address)) goto fail;
    }
    return true;
fail:
    return false;
}

static bool dwarf_open_pe(xx_dwarf *dwarf, xx_io_device *device, xx_pd_struct *pd, unsigned open_flags)
{
    uint64_t pe_offset;
    uint8_t signature[4];
    if (!dwarf_device_uint(device, 0x3cU, 4U, false, &pe_offset) || pe_offset < 0x40U) return false;
    if (!dwarf_device_read(device, pe_offset, signature, sizeof(signature)) || memcmp(signature, "PE\0\0", 4U) != 0) return false;
    return dwarf_load_coff(dwarf, device, pe_offset + 4U, true, pd, open_flags);
}

/* ------------------------------------------------------------------ */
/* Mach-O container                                                    */
/* ------------------------------------------------------------------ */

typedef struct dwarf_macho_section {
    uint64_t offset;
    uint64_t size;
    uint64_t address;
    uint64_t reloc_offset;
    uint64_t reloc_count;
    int slot;
    bool zlib; /* "__zdebug_*": zlib-gnu payload, relocations address the decoded bytes */
} dwarf_macho_section;

/** Apply simple Mach-O object relocations: absolute, non-scattered,
 * non-pc-relative type 0 entries (X86_64_RELOC_UNSIGNED and friends). */
static void dwarf_macho_apply_relocations(xx_io_device *device, bool big_endian, bool is64, const uint8_t *entry_bytes, uint64_t reloc_count,
                                          uint64_t symbol_table, uint32_t symbol_count, const uint64_t *section_addresses, uint32_t section_address_count,
                                          uint8_t *data, uint64_t data_size, uint64_t *unhandled)
{
    uint64_t index;
    uint32_t section_index;
    bool nonzero_section_address = false;
    for (section_index = 0U; section_index < section_address_count; ++section_index) {
        if (section_addresses[section_index] != 0U) nonzero_section_address = true;
    }
    for (index = 0U; index < reloc_count; ++index) {
        const uint8_t *entry = entry_bytes + index * 8U;
        uint32_t address_field = dwarf_u32(entry, big_endian);
        uint32_t info = dwarf_u32(entry + 4U, big_endian);
        uint32_t symbol_number = big_endian ? info >> 8U : info & UINT32_C(0xffffff);
        bool pc_relative = ((info >> (big_endian ? 7U : 24U)) & 1U) != 0U;
        unsigned width = 1U << ((info >> (big_endian ? 5U : 25U)) & 3U);
        bool external = ((info >> (big_endian ? 4U : 27U)) & 1U) != 0U;
        uint32_t type = big_endian ? info & 0xfU : (info >> 28U) & 0xfU;
        uint64_t field_offset;
        uint64_t symbol_value = 0U;
        uint64_t relocated;
        if ((address_field & UINT32_C(0x80000000)) != 0U || type != 0U || pc_relative || (width != 4U && width != 8U)) {
            ++*unhandled;
            continue;
        }
        field_offset = address_field;
        if (field_offset > data_size || width > data_size - field_offset) {
            ++*unhandled;
            continue;
        }
        if (external) {
            uint8_t symbol[16];
            uint64_t symbol_size = is64 ? 16U : 12U;
            uint64_t value;
            if (symbol_number >= symbol_count || symbol_table == 0U ||
                !dwarf_device_read(device, symbol_table + (uint64_t)symbol_number * symbol_size, symbol, symbol_size)) {
                ++*unhandled;
                continue;
            }
            /* n_type & N_TYPE: N_UNDF (including common symbols) resolves to 0 */
            value = is64 ? dwarf_u64(symbol + 8U, big_endian) : dwarf_u32(symbol + 8U, big_endian);
            symbol_value = (symbol[4] & 0x0eU) == 0U ? 0U : value;
        } else {
            if (symbol_number > section_address_count || nonzero_section_address) {
                ++*unhandled;
                continue;
            }
            /* With all section addresses zero, a local addend is already
             * section-relative. Non-zero layouts need a rebasing policy;
             * leave those local relocations stored and count them above. */
            symbol_value = 0U;
        }
        if (!dwarf_add_u64(dwarf_decode_uint(data + field_offset, width, big_endian), symbol_value, &relocated) ||
            (width == 4U && relocated > UINT32_MAX)) {
            ++*unhandled;
            continue;
        }
        dwarf_store_uint(data + field_offset, width, big_endian, relocated);
    }
}

static bool dwarf_open_macho(xx_dwarf *dwarf, xx_io_device *device, uint64_t base, xx_pd_struct *pd, unsigned open_flags)
{
    uint8_t header[32];
    uint32_t magic;
    bool is64;
    if (xx_pd_is_stopped(pd)) return false;
    bool big_endian;
    uint32_t file_type;
    uint32_t command_count;
    uint64_t command_offset;
    uint64_t commands_end;
    uint32_t command_index;
    dwarf_macho_section *sections = NULL;
    uint32_t section_count = 0U;
    uint32_t section_capacity = 0U;
    uint64_t *section_addresses = NULL;
    uint32_t section_address_count = 0U;
    uint32_t section_address_capacity = 0U;
    uint64_t symbol_table = 0U;
    uint32_t symbol_count = 0U;
    bool is_object = false;
    uint32_t index;
    if (!device) return false;
    memset(header, 0, sizeof(header));
    if (!dwarf_device_read(device, base, header, 4U)) return false;
    magic = dwarf_u32(header, false);
    if (magic == UINT32_C(0xfeedface)) {
        is64 = false;
        big_endian = false;
    } else if (magic == UINT32_C(0xfeedfacf)) {
        is64 = true;
        big_endian = false;
    } else if (magic == UINT32_C(0xcefaedfe)) {
        is64 = false;
        big_endian = true;
    } else if (magic == UINT32_C(0xcffaedfe)) {
        is64 = true;
        big_endian = true;
    } else {
        return false;
    }
    if (!dwarf_device_read(device, base, header, is64 ? 32U : 28U)) return false;
    file_type = dwarf_u32(header + 12U, big_endian);
    command_count = dwarf_u32(header + 16U, big_endian);
    if (command_count > DWARF_MACHO_COMMAND_LIMIT) return false;
    is_object = file_type == DWARF_MACHO_MH_OBJECT;
    command_offset = base + (is64 ? 32U : 28U);
    commands_end = command_offset + dwarf_u32(header + 20U, big_endian);
    if (commands_end < command_offset || !dwarf_device_span(device, command_offset, commands_end - command_offset) ||
        command_count > (commands_end - command_offset) / 8U) return false;
    for (command_index = 0U; command_index < command_count; ++command_index) {
        uint8_t command[8];
        uint32_t cmd;
        uint32_t cmd_size;
        if (!dwarf_device_read(device, command_offset, command, sizeof(command))) goto fail;
        cmd = dwarf_u32(command, big_endian);
        cmd_size = dwarf_u32(command + 4U, big_endian);
        if (cmd_size < 8U || command_offset + cmd_size > commands_end || command_offset + cmd_size < command_offset) goto fail;
        if ((cmd == DWARF_MACHO_LC_SEGMENT && !is64) || (cmd == DWARF_MACHO_LC_SEGMENT_64 && is64)) {
            uint64_t header_size = is64 ? 72U : 56U;
            uint64_t section_size = is64 ? 80U : 68U;
            uint64_t nsects_value = 0U;
            uint32_t nsects;
            uint32_t section_index;
            if (cmd_size < header_size) goto fail;
            if (!dwarf_device_uint(device, command_offset + (is64 ? 64U : 48U), 4U, big_endian, &nsects_value)) goto fail;
            nsects = (uint32_t)nsects_value;
            if (nsects > (cmd_size - header_size) / section_size) goto fail;
            for (section_index = 0U; section_index < nsects; ++section_index) {
                uint8_t raw[80];
                uint64_t at = command_offset + header_size + (uint64_t)section_index * section_size;
                char name[17];
                int slot;
                bool zlib = false;
                dwarf_macho_section record;
                if (!dwarf_device_read(device, at, raw, (size_t)section_size)) goto fail;
                memcpy(name, raw, 16U);
                name[16] = '\0';
                if (is64) {
                    record.address = dwarf_u64(raw + 32U, big_endian);
                    record.size = dwarf_u64(raw + 40U, big_endian);
                    record.offset = dwarf_u32(raw + 48U, big_endian);
                    record.reloc_offset = dwarf_u32(raw + 56U, big_endian);
                    record.reloc_count = dwarf_u32(raw + 60U, big_endian);
                } else {
                    record.address = dwarf_u32(raw + 32U, big_endian);
                    record.size = dwarf_u32(raw + 36U, big_endian);
                    record.offset = dwarf_u32(raw + 40U, big_endian);
                    record.reloc_offset = dwarf_u32(raw + 48U, big_endian);
                    record.reloc_count = dwarf_u32(raw + 52U, big_endian);
                }
                if (!dwarf_grow(dwarf, (void **)&section_addresses, &section_address_capacity, section_address_count + 1U, sizeof(*section_addresses),
                                DWARF_COFF_SECTION_LIMIT * 16U))
                    goto fail;
                section_addresses[section_address_count++] = record.address;
                slot = memcmp(raw + 16U, "__DWARF\0", 8U) == 0 ? dwarf_debug_section_slot(name, &zlib) : -1;
                if (slot < 0 || record.size == 0U) continue;
                record.slot = slot;
                record.zlib = zlib;
                if (!dwarf_grow(dwarf, (void **)&sections, &section_capacity, section_count + 1U, sizeof(*sections), DWARF_COFF_SECTION_LIMIT * 16U)) goto fail;
                sections[section_count++] = record;
            }
        } else if (cmd == DWARF_MACHO_LC_SYMTAB) {
            uint8_t symtab[24];
            if (cmd_size < 24U || !dwarf_device_read(device, command_offset, symtab, sizeof(symtab))) goto fail;
            symbol_table = base + dwarf_u32(symtab + 8U, big_endian);
            symbol_count = dwarf_u32(symtab + 12U, big_endian);
            if (symbol_count > DWARF_RELOCATION_LIMIT) goto fail;
        }
        command_offset += cmd_size;
    }
    dwarf->big_endian = big_endian;
    dwarf->default_address_size = is64 ? 8U : 4U;
    dwarf->open_flags = open_flags;
    for (index = 0U; index < section_count; ++index) {
        const dwarf_macho_section *section = &sections[index];
        uint8_t *data;
        uint64_t size = section->size;
        if (dwarf->sections[section->slot].data && section->slot != DWARF_SLOT_TYPES && section->slot != DWARF_SLOT_INFO) continue;
        if (size > DWARF_SECTION_LIMIT || size > SIZE_MAX || !dwarf_device_span(device, base, section->offset) ||
            !dwarf_device_span(device, base + section->offset, size)) goto fail;
        data = (uint8_t *)dwarf_alloc(dwarf, (size_t)size);
        if (!data || !dwarf_device_read(device, base + section->offset, data, size)) {
            xx_mem_free(data);
            goto fail;
        }
        if (section->zlib) {
            uint8_t *decoded = NULL;
            uint64_t decoded_size = 0U;
            bool decoded_ok;
            if (dwarf->sections[section->slot].data && (open_flags & DWARF_OPEN_FIRST_SECTION)) {
                /* Keep-first mode drops this repeated .debug_info/.debug_types
                 * contribution in dwarf_store_section(); do not decode (or fail
                 * on) a payload that would be discarded. The raw bytes were
                 * bounds-checked and read exactly as for an uncompressed twin. */
                xx_mem_free(data);
                continue;
            }
            decoded_ok = dwarf_zlib_decode(dwarf, data, size, &decoded, &decoded_size);
            xx_mem_free(data);
            if (!decoded_ok) goto fail;
            data = decoded;
            size = decoded_size;
        }
        if ((open_flags & DWARF_OPEN_RELOCATIONS) && is_object && section->reloc_count != 0U) {
            uint8_t *entries;
            if (section->reloc_offset == 0U || section->reloc_count > DWARF_RELOCATION_LIMIT ||
                !dwarf_device_span(device, base, section->reloc_offset) ||
                !dwarf_device_span(device, base + section->reloc_offset, section->reloc_count * 8U)) {
                xx_mem_free(data);
                goto fail;
            }
            entries = (uint8_t *)dwarf_alloc(dwarf, (size_t)(section->reloc_count * 8U));
            if (!entries || !dwarf_device_read(device, base + section->reloc_offset, entries, section->reloc_count * 8U)) {
                xx_mem_free(entries);
                xx_mem_free(data);
                goto fail;
            }
            dwarf_macho_apply_relocations(device, big_endian, is64, entries, section->reloc_count, symbol_table, symbol_count, section_addresses,
                                          section_address_count, data, size, &dwarf->unhandled_relocations);
            xx_mem_free(entries);
        }
        if (!dwarf_store_section(dwarf, section->slot, data, size, section->address)) goto fail;
    }
    xx_mem_free(sections);
    xx_mem_free(section_addresses);
    return true;
fail:
    xx_mem_free(sections);
    xx_mem_free(section_addresses);
    return false;
}

/* ------------------------------------------------------------------ */
/* Abbreviations                                                       */
/* ------------------------------------------------------------------ */

static bool dwarf_parse_abbreviations(xx_dwarf *dwarf)
{
    dwarf_cursor cursor;
    const dwarf_section *abbrev = &dwarf->sections[DWARF_SLOT_ABBREV];
    uint64_t table_offset = 0U;
    if (!abbrev->data) return dwarf->sections[DWARF_SLOT_INFO].data == NULL && dwarf->sections[DWARF_SLOT_TYPES].data == NULL;
    cursor.data = abbrev->data;
    cursor.size = abbrev->size;
    cursor.position = 0U;
    cursor.big_endian = dwarf->big_endian;
    while (cursor.position < cursor.size) {
        uint64_t entry_offset = cursor.position;
        uint64_t code;
        uint64_t tag;
        uint64_t children;
        xx_dwarf_abbreviation *abbreviation;
        if (!dwarf_cursor_uleb(&cursor, &code)) return false;
        if (code == 0U) {
            table_offset = cursor.position;
            continue;
        }
        if (!dwarf_cursor_uleb(&cursor, &tag) || !dwarf_cursor_uint(&cursor, 1U, &children) || children > 1U ||
            !dwarf_grow(dwarf, (void **)&dwarf->abbreviations, &dwarf->abbreviation_capacity, dwarf->abbreviation_count + 1U, sizeof(*dwarf->abbreviations),
                        DWARF_ABBREV_LIMIT))
            return false;
        abbreviation = &dwarf->abbreviations[dwarf->abbreviation_count++];
        abbreviation->table_offset = table_offset;
        abbreviation->offset = entry_offset;
        abbreviation->code = code;
        abbreviation->tag = tag;
        abbreviation->has_children = children != 0U;
        abbreviation->attribute_spec_index = dwarf->specification_count;
        abbreviation->attribute_spec_count = 0U;
        for (;;) {
            uint64_t name;
            uint64_t form;
            xx_dwarf_attribute_spec *specification;
            if (!dwarf_cursor_uleb(&cursor, &name) || !dwarf_cursor_uleb(&cursor, &form)) return false;
            if (name == 0U && form == 0U) break;
            if (name == 0U || form == 0U ||
                !dwarf_grow(dwarf, (void **)&dwarf->specifications, &dwarf->specification_capacity, dwarf->specification_count + 1U, sizeof(*dwarf->specifications),
                            DWARF_SPEC_LIMIT))
                return false;
            specification = &dwarf->specifications[dwarf->specification_count++];
            specification->name = name;
            specification->form = form;
            specification->implicit_constant = 0;
            if (form == DW_FORM_IMPLICIT_CONST && !dwarf_cursor_sleb(&cursor, &specification->implicit_constant)) return false;
            ++abbreviation->attribute_spec_count;
        }
    }
    return true;
}

static uint64_t dwarf_hash_u64(uint64_t value);
static bool dwarf_hash_capacity(uint64_t candidates, uint32_t *capacity);

static uint64_t dwarf_abbreviation_hash(uint64_t table_offset, uint64_t code)
{
    return dwarf_hash_u64(table_offset) ^ dwarf_hash_u64(code + UINT64_C(0x9e3779b97f4a7c15));
}

static bool dwarf_build_abbreviation_index(xx_dwarf *dwarf)
{
    uint32_t index;
    uint32_t capacity;
    uint32_t mask;
    if (dwarf->abbreviation_count == 0U) return true;
    if (!dwarf_hash_capacity(dwarf->abbreviation_count, &capacity)) return false;
    dwarf->abbreviation_slots = (uint32_t *)dwarf_alloc(dwarf, (size_t)capacity * sizeof(*dwarf->abbreviation_slots));
    if (!dwarf->abbreviation_slots) return false;
    memset(dwarf->abbreviation_slots, 0, (size_t)capacity * sizeof(*dwarf->abbreviation_slots));
    dwarf->abbreviation_slot_capacity = capacity;
    mask = capacity - 1U;
    for (index = 0U; index < dwarf->abbreviation_count; ++index) {
        const xx_dwarf_abbreviation *value = &dwarf->abbreviations[index];
        uint32_t slot = (uint32_t)dwarf_abbreviation_hash(value->table_offset, value->code) & mask;
        while (dwarf->abbreviation_slots[slot] != 0U) {
            const xx_dwarf_abbreviation *previous = &dwarf->abbreviations[dwarf->abbreviation_slots[slot] - 1U];
            if (previous->table_offset == value->table_offset && previous->code == value->code) break;
            slot = (slot + 1U) & mask;
        }
        /* Preserve the first entry for a duplicate key, as the old scan did. */
        if (dwarf->abbreviation_slots[slot] == 0U) dwarf->abbreviation_slots[slot] = index + 1U;
    }
    return true;
}

static const xx_dwarf_abbreviation *dwarf_find_abbreviation(const xx_dwarf *dwarf, uint64_t table_offset, uint64_t code)
{
    uint32_t slot;
    uint32_t mask;
    if (!dwarf || dwarf->abbreviation_slot_capacity == 0U) return NULL;
    mask = dwarf->abbreviation_slot_capacity - 1U;
    slot = (uint32_t)dwarf_abbreviation_hash(table_offset, code) & mask;
    while (dwarf->abbreviation_slots[slot] != 0U) {
        const xx_dwarf_abbreviation *value = &dwarf->abbreviations[dwarf->abbreviation_slots[slot] - 1U];
        if (value->table_offset == table_offset && value->code == code) return value;
        slot = (slot + 1U) & mask;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Attribute forms                                                     */
/* ------------------------------------------------------------------ */

static bool dwarf_parse_form(xx_dwarf *dwarf, dwarf_cursor *cursor, const xx_dwarf_unit *unit, uint64_t form, int64_t implicit_constant, unsigned recursion,
                             xx_dwarf_attribute *attribute)
{
    uint64_t value = 0U;
    uint64_t count = 0U;
    int64_t signed_value = 0;
    const char *string_value;
    unsigned width = 0U;
    if (!dwarf || !cursor || !unit || !attribute || recursion > 4U) return false;
    attribute->form = form;
    attribute->kind = XX_DWARF_VALUE_NONE;
    attribute->data_offset = cursor->position;
    switch (form) {
        case DW_FORM_ADDR:
            width = unit->address_size;
            attribute->kind = XX_DWARF_VALUE_UNSIGNED;
            break;
        case DW_FORM_DATA1:
        case DW_FORM_FLAG:
        case DW_FORM_REF1:
        case DW_FORM_STRX1:
        case DW_FORM_ADDRX1: width = 1U; break;
        case DW_FORM_DATA2:
        case DW_FORM_REF2:
        case DW_FORM_STRX2:
        case DW_FORM_ADDRX2: width = 2U; break;
        case DW_FORM_DATA4:
        case DW_FORM_REF4:
        case DW_FORM_REF_SUP4:
        case DW_FORM_STRX4:
        case DW_FORM_ADDRX4: width = 4U; break;
        case DW_FORM_DATA8:
        case DW_FORM_REF8:
        case DW_FORM_REF_SIG8:
        case DW_FORM_REF_SUP8: width = 8U; break;
        case DW_FORM_STRX3:
        case DW_FORM_ADDRX3: width = 3U; break;
        case DW_FORM_STRP:
        case DW_FORM_STRP_SUP:
        case DW_FORM_LINE_STRP:
        case DW_FORM_SEC_OFFSET:
        case DW_FORM_GNU_REF_ALT:
        case DW_FORM_GNU_STRP_ALT: width = unit->offset_size; break;
        case DW_FORM_REF_ADDR: width = unit->version == 2U ? unit->address_size : unit->offset_size; break;
        default: break;
    }
    if (width != 0U) {
        if (!dwarf_cursor_uint(cursor, width, &value)) return false;
        attribute->unsigned_value = value;
        attribute->data_size = width;
        if (form == DW_FORM_STRP) {
            attribute->kind = XX_DWARF_VALUE_STRING;
            attribute->string_value = dwarf_section_string(&dwarf->sections[DWARF_SLOT_STR], value);
            return attribute->string_value != NULL;
        }
        if (form == DW_FORM_LINE_STRP) {
            attribute->kind = XX_DWARF_VALUE_STRING;
            attribute->string_value = dwarf_section_string(&dwarf->sections[DWARF_SLOT_LINE_STR], value);
            return attribute->string_value != NULL;
        }
        if (form == DW_FORM_STRP_SUP || form == DW_FORM_GNU_STRP_ALT) {
            attribute->kind = XX_DWARF_VALUE_UNSIGNED;
            return true;
        }
        if (form >= DW_FORM_STRX1 && form <= DW_FORM_STRX4) {
            attribute->kind = XX_DWARF_VALUE_STRING_INDEX;
            return true;
        }
        if (form >= DW_FORM_ADDRX1 && form <= DW_FORM_ADDRX4) {
            attribute->kind = XX_DWARF_VALUE_ADDRESS_INDEX;
            return true;
        }
        if ((form >= DW_FORM_REF1 && form <= DW_FORM_REF8) || form == DW_FORM_REF_UDATA) {
            if (value > UINT64_MAX - unit->offset) return false;
            attribute->kind = XX_DWARF_VALUE_REFERENCE;
            attribute->unsigned_value = unit->offset + value;
            return true;
        }
        if (form == DW_FORM_REF_SIG8) {
            attribute->kind = XX_DWARF_VALUE_TYPE_SIGNATURE;
            return true;
        }
        if (form == DW_FORM_REF_ADDR || form == DW_FORM_REF_SUP4 || form == DW_FORM_REF_SUP8 || form == DW_FORM_GNU_REF_ALT) {
            attribute->kind = XX_DWARF_VALUE_REFERENCE;
            return true;
        }
        if (attribute->kind == XX_DWARF_VALUE_NONE) attribute->kind = XX_DWARF_VALUE_UNSIGNED;
        return true;
    }
    switch (form) {
        case DW_FORM_STRING:
            attribute->data_offset = cursor->position;
            string_value = dwarf_cursor_string(cursor);
            if (!string_value) return false;
            attribute->kind = XX_DWARF_VALUE_STRING;
            attribute->string_value = string_value;
            attribute->data_size = strlen(string_value) + 1U;
            return true;
        case DW_FORM_UDATA:
        case DW_FORM_REF_UDATA:
        case DW_FORM_STRX:
        case DW_FORM_ADDRX:
        case DW_FORM_LOCLISTX:
        case DW_FORM_RNGLISTX:
        case DW_FORM_GNU_ADDR_INDEX:
        case DW_FORM_GNU_STR_INDEX:
            if (!dwarf_cursor_uleb(cursor, &value)) return false;
            attribute->unsigned_value = value;
            if (form == DW_FORM_REF_UDATA) {
                if (value > UINT64_MAX - unit->offset) return false;
                attribute->unsigned_value = unit->offset + value;
                attribute->kind = XX_DWARF_VALUE_REFERENCE;
            } else if (form == DW_FORM_STRX || form == DW_FORM_GNU_STR_INDEX) {
                attribute->kind = XX_DWARF_VALUE_STRING_INDEX;
            } else if (form == DW_FORM_ADDRX || form == DW_FORM_GNU_ADDR_INDEX) {
                attribute->kind = XX_DWARF_VALUE_ADDRESS_INDEX;
            } else if (form == DW_FORM_LOCLISTX) {
                attribute->kind = XX_DWARF_VALUE_LOCLIST_INDEX;
            } else if (form == DW_FORM_RNGLISTX) {
                attribute->kind = XX_DWARF_VALUE_RNGLIST_INDEX;
            } else {
                attribute->kind = XX_DWARF_VALUE_UNSIGNED;
            }
            attribute->data_size = cursor->position - attribute->data_offset;
            return true;
        case DW_FORM_SDATA:
            if (!dwarf_cursor_sleb(cursor, &signed_value)) return false;
            attribute->kind = XX_DWARF_VALUE_SIGNED;
            attribute->signed_value = signed_value;
            attribute->data_size = cursor->position - attribute->data_offset;
            return true;
        case DW_FORM_FLAG_PRESENT:
            attribute->kind = XX_DWARF_VALUE_UNSIGNED;
            attribute->unsigned_value = 1U;
            return true;
        case DW_FORM_IMPLICIT_CONST:
            attribute->kind = XX_DWARF_VALUE_SIGNED;
            attribute->signed_value = implicit_constant;
            return true;
        case DW_FORM_BLOCK1:
            if (!dwarf_cursor_uint(cursor, 1U, &count)) return false;
            break;
        case DW_FORM_BLOCK2:
            if (!dwarf_cursor_uint(cursor, 2U, &count)) return false;
            break;
        case DW_FORM_BLOCK4:
            if (!dwarf_cursor_uint(cursor, 4U, &count)) return false;
            break;
        case DW_FORM_BLOCK:
        case DW_FORM_EXPRLOC:
            if (!dwarf_cursor_uleb(cursor, &count)) return false;
            break;
        case DW_FORM_DATA16: count = 16U; break;
        case DW_FORM_INDIRECT:
            if (!dwarf_cursor_uleb(cursor, &value)) return false;
            return dwarf_parse_form(dwarf, cursor, unit, value, 0, recursion + 1U, attribute);
        default: return false;
    }
    attribute->data_offset = cursor->position;
    attribute->data_size = count;
    attribute->kind = XX_DWARF_VALUE_BLOCK;
    return dwarf_cursor_bytes(cursor, count, NULL);
}

/* ------------------------------------------------------------------ */
/* Units and DIEs                                                      */
/* ------------------------------------------------------------------ */

static bool dwarf_read_initial_length(dwarf_cursor *cursor, uint64_t *unit_end, uint8_t *offset_size, uint64_t *length)
{
    uint64_t initial;
    uint64_t value;
    if (!cursor || !unit_end || !offset_size || !length || !dwarf_cursor_uint(cursor, 4U, &initial)) return false;
    if (initial == UINT32_C(0xffffffff)) {
        if (!dwarf_cursor_uint(cursor, 8U, &value)) return false;
        *offset_size = 8U;
    } else if (initial >= UINT32_C(0xfffffff0)) {
        return false;
    } else {
        value = initial;
        *offset_size = 4U;
    }
    if (!dwarf_add_u64(cursor->position, value, unit_end) || *unit_end > cursor->size) return false;
    *length = value;
    return true;
}

static bool dwarf_parse_unit_header(dwarf_cursor *cursor, xx_dwarf_unit *unit, uint64_t *unit_end, uint8_t section_kind)
{
    uint64_t value;
    uint64_t length;
    uint8_t offset_size;
    if (!cursor || !unit || !unit_end) return false;
    memset(unit, 0, sizeof(*unit));
    unit->offset = cursor->position;
    unit->statement_list = UINT64_MAX;
    unit->section = section_kind;
    if (!dwarf_read_initial_length(cursor, unit_end, &offset_size, &length) || !dwarf_cursor_uint(cursor, 2U, &value) || value < 2U || value > 5U) return false;
    unit->length = length;
    unit->offset_size = offset_size;
    unit->version = (uint16_t)value;
    if (section_kind == XX_DWARF_SECTION_TYPES) {
        /* DWARF 4 type unit header */
        if (unit->version != 4U) return false;
        unit->unit_type = DW_UT_TYPE;
        if (!dwarf_cursor_uint(cursor, unit->offset_size, &unit->abbreviation_offset) || !dwarf_cursor_uint(cursor, 1U, &value) ||
            (value != 1U && value != 2U && value != 4U && value != 8U))
            return false;
        unit->address_size = (uint8_t)value;
        if (!dwarf_cursor_uint(cursor, 8U, &unit->type_signature) || !dwarf_cursor_uint(cursor, unit->offset_size, &unit->type_offset)) return false;
    } else if (unit->version >= 5U) {
        if (!dwarf_cursor_uint(cursor, 1U, &value)) return false;
        unit->unit_type = (uint8_t)value;
        if (unit->unit_type < DW_UT_COMPILE || unit->unit_type > DW_UT_SPLIT_TYPE || !dwarf_cursor_uint(cursor, 1U, &value) ||
            (value != 1U && value != 2U && value != 4U && value != 8U))
            return false;
        unit->address_size = (uint8_t)value;
        if (!dwarf_cursor_uint(cursor, unit->offset_size, &unit->abbreviation_offset)) return false;
        if (unit->unit_type == DW_UT_TYPE || unit->unit_type == DW_UT_SPLIT_TYPE) {
            if (!dwarf_cursor_uint(cursor, 8U, &unit->type_signature) || !dwarf_cursor_uint(cursor, unit->offset_size, &unit->type_offset)) return false;
        } else if (unit->unit_type == DW_UT_SKELETON || unit->unit_type == DW_UT_SPLIT_COMPILE) {
            if (!dwarf_cursor_uint(cursor, 8U, &unit->dwo_id)) return false;
        }
    } else {
        unit->unit_type = DW_UT_COMPILE;
        if (!dwarf_cursor_uint(cursor, unit->offset_size, &unit->abbreviation_offset) || !dwarf_cursor_uint(cursor, 1U, &value) ||
            (value != 1U && value != 2U && value != 4U && value != 8U))
            return false;
        unit->address_size = (uint8_t)value;
    }
    return cursor->position <= *unit_end;
}

static void dwarf_update_unit_from_attribute(xx_dwarf_unit *unit, const xx_dwarf_attribute *attribute)
{
    if (!unit || !attribute) return;
    if (attribute->name == XX_DW_AT_STMT_LIST && attribute->kind == XX_DWARF_VALUE_UNSIGNED) unit->statement_list = attribute->unsigned_value;
    else if (attribute->name == XX_DW_AT_STR_OFFSETS_BASE && attribute->kind == XX_DWARF_VALUE_UNSIGNED) unit->string_offsets_base = attribute->unsigned_value;
    else if (attribute->name == XX_DW_AT_ADDR_BASE && attribute->kind == XX_DWARF_VALUE_UNSIGNED) unit->address_base = attribute->unsigned_value;
    else if (attribute->name == XX_DW_AT_RNGLISTS_BASE && attribute->kind == XX_DWARF_VALUE_UNSIGNED) unit->range_lists_base = attribute->unsigned_value;
    else if (attribute->name == XX_DW_AT_LOCLISTS_BASE && attribute->kind == XX_DWARF_VALUE_UNSIGNED) unit->location_lists_base = attribute->unsigned_value;
    else if (attribute->name == XX_DW_AT_NAME && attribute->string_value) unit->name = attribute->string_value;
    else if (attribute->name == XX_DW_AT_COMP_DIR && attribute->string_value) unit->compilation_directory = attribute->string_value;
    else if (attribute->name == XX_DW_AT_PRODUCER && attribute->string_value) unit->producer = attribute->string_value;
}

/** Parse the units of one section.  DIE parent/child/sibling links are built
 * with a per-depth stack: last_at_depth[d] is the most recent DIE seen at
 * depth d and last_parent[d] its parent, so a new DIE at depth d is the next
 * sibling exactly when last_parent[d] matches its own parent. */
static bool dwarf_parse_units(xx_dwarf *dwarf, int slot, uint8_t section_kind)
{
    const dwarf_section *section = &dwarf->sections[slot];
    dwarf_cursor cursor;
    uint32_t *last_at_depth = NULL;
    uint32_t *last_parent = NULL;
    uint32_t depth_capacity = 0U;
    uint32_t parent_capacity = 0U;
    bool result = false;
    if (!section->data) return true;
    cursor.data = section->data;
    cursor.size = section->size;
    cursor.position = 0U;
    cursor.big_endian = dwarf->big_endian;
    while (cursor.position < cursor.size) {
        xx_dwarf_unit parsed;
        xx_dwarf_unit *unit;
        uint64_t unit_end;
        uint32_t depth = 0U;
        uint32_t unit_index;
        /* COFF sections may end with alignment zeroes. */
        if (cursor.data[cursor.position] == 0U) {
            uint64_t tail = cursor.position;
            while (tail < cursor.size && cursor.data[tail] == 0U) ++tail;
            if (tail == cursor.size) break;
        }
        if (!dwarf_parse_unit_header(&cursor, &parsed, &unit_end, section_kind)) goto cleanup;
        if ((dwarf->open_flags & DWARF_OPEN_SKIP_TYPES) &&
            (parsed.unit_type == DW_UT_TYPE || parsed.unit_type == DW_UT_SPLIT_TYPE)) {
            cursor.position = unit_end;
            continue;
        }
        if (parsed.abbreviation_offset >= dwarf->sections[DWARF_SLOT_ABBREV].size ||
            !dwarf_grow(dwarf, (void **)&dwarf->units, &dwarf->unit_capacity, dwarf->unit_count + 1U, sizeof(*dwarf->units), DWARF_UNIT_LIMIT))
            goto cleanup;
        parsed.die_index = dwarf->die_count;
        unit_index = dwarf->unit_count;
        dwarf->units[dwarf->unit_count++] = parsed;
        unit = &dwarf->units[unit_index];
        cursor.size = unit_end;
        while (cursor.position < unit_end) {
            uint64_t code;
            const xx_dwarf_abbreviation *abbreviation;
            xx_dwarf_die *die;
            uint32_t die_index;
            uint32_t spec_index;
            uint64_t code_offset = cursor.position;
            if (!dwarf_cursor_uleb(&cursor, &code)) goto cleanup;
            if (code == 0U) {
                if (depth > 0U) --depth;
                continue;
            }
            abbreviation = dwarf_find_abbreviation(dwarf, unit->abbreviation_offset, code);
            if (!abbreviation || !dwarf_grow(dwarf, (void **)&dwarf->dies, &dwarf->die_capacity, dwarf->die_count + 1U, sizeof(*dwarf->dies), DWARF_DIE_LIMIT))
                goto cleanup;
            die_index = dwarf->die_count++;
            die = &dwarf->dies[die_index];
            memset(die, 0, sizeof(*die));
            die->offset = code_offset;
            die->abbreviation_code = code;
            die->tag = abbreviation->tag;
            die->unit_index = unit_index;
            die->depth = depth;
            die->has_children = abbreviation->has_children;
            die->attribute_index = dwarf->attribute_count;
            die->parent_index = XX_DWARF_INDEX_NONE;
            die->first_child_index = XX_DWARF_INDEX_NONE;
            die->next_sibling_index = XX_DWARF_INDEX_NONE;
            die->section = section_kind;
            if (depth + 1U > depth_capacity) {
                uint32_t previous = depth_capacity;
                if (!dwarf_grow(dwarf, (void **)&last_at_depth, &depth_capacity, depth + 1U, sizeof(*last_at_depth), DWARF_DIE_LIMIT)) goto cleanup;
                memset(last_at_depth + previous, 0xff, (size_t)(depth_capacity - previous) * sizeof(*last_at_depth));
            }
            if (depth + 1U > parent_capacity) {
                uint32_t previous = parent_capacity;
                if (!dwarf_grow(dwarf, (void **)&last_parent, &parent_capacity, depth + 1U, sizeof(*last_parent), DWARF_DIE_LIMIT)) goto cleanup;
                memset(last_parent + previous, 0xff, (size_t)(parent_capacity - previous) * sizeof(*last_parent));
            }
            if (depth > 0U) {
                uint32_t parent_index = last_at_depth[depth - 1U];
                xx_dwarf_die *parent;
                if (parent_index >= dwarf->die_count) goto cleanup;
                parent = &dwarf->dies[parent_index];
                die->parent_index = parent_index;
                if (parent->first_child_index == XX_DWARF_INDEX_NONE) {
                    parent->first_child_index = die_index;
                } else if (last_parent[depth] == parent_index && last_at_depth[depth] < dwarf->die_count) {
                    dwarf->dies[last_at_depth[depth]].next_sibling_index = die_index;
                }
            }
            last_at_depth[depth] = die_index;
            last_parent[depth] = die->parent_index;
            for (spec_index = 0U; spec_index < abbreviation->attribute_spec_count; ++spec_index) {
                const xx_dwarf_attribute_spec *specification = &dwarf->specifications[abbreviation->attribute_spec_index + spec_index];
                xx_dwarf_attribute *attribute;
                if (dwarf->attribute_count >= dwarf->record_limit || !dwarf_grow(dwarf, (void **)&dwarf->attributes, &dwarf->attribute_capacity, dwarf->attribute_count + 1U, sizeof(*dwarf->attributes),
                                DWARF_ATTRIBUTE_LIMIT))
                    goto cleanup;
                attribute = &dwarf->attributes[dwarf->attribute_count];
                memset(attribute, 0, sizeof(*attribute));
                attribute->name = specification->name;
                attribute->unit_index = unit_index;
                attribute->section = section_kind;
                if (!dwarf_parse_form(dwarf, &cursor, unit, specification->form, specification->implicit_constant, 0U, attribute) || cursor.position > unit_end)
                    goto cleanup;
                ++dwarf->attribute_count;
                ++die->attribute_count;
                if (die->depth == 0U) dwarf_update_unit_from_attribute(unit, attribute);
            }
            if (abbreviation->has_children) {
                if (depth == UINT32_MAX) goto cleanup;
                ++depth;
            }
        }
        if (cursor.position != unit_end || depth != 0U) goto cleanup;
        unit->die_count = dwarf->die_count - unit->die_index;
        cursor.size = section->size;
    }
    result = true;
cleanup:
    xx_mem_free(last_at_depth);
    xx_mem_free(last_parent);
    return result;
}

/** .debug_types is optional: a malformed type section is dropped as a whole
 * (rolled back) instead of failing the reader, matching how older readers
 * ignored the section entirely. */
static bool dwarf_parse_types_section(xx_dwarf *dwarf)
{
    uint32_t unit_count;
    uint32_t die_count;
    uint32_t attribute_count;
    if (!dwarf->sections[DWARF_SLOT_TYPES].data) return true;
    unit_count = dwarf->unit_count;
    die_count = dwarf->die_count;
    attribute_count = dwarf->attribute_count;
    if (!dwarf_parse_units(dwarf, DWARF_SLOT_TYPES, XX_DWARF_SECTION_TYPES)) {
        dwarf->invalid_types = true;
        dwarf->unit_count = unit_count;
        dwarf->die_count = die_count;
        dwarf->attribute_count = attribute_count;
    }
    return true;
}

static bool dwarf_read_section_uint(const dwarf_section *section, uint64_t offset, unsigned width, bool big_endian, uint64_t *output)
{
    dwarf_cursor cursor;
    if (!section || !output || offset > section->size) return false;
    cursor.data = section->data;
    cursor.size = section->size;
    cursor.position = offset;
    cursor.big_endian = big_endian;
    return dwarf_cursor_uint(&cursor, width, output);
}

/** Resolve DW_FORM_strx and DW_FORM_addrx style references through the unit
 * bases.  Unresolvable entries (missing sections or out-of-range indexes)
 * keep their raw index so partially stripped files still open. */
static bool dwarf_resolve_indexed_values(xx_dwarf *dwarf)
{
    uint32_t die_index;
    if (!dwarf) return false;
    for (die_index = 0U; die_index < dwarf->die_count; ++die_index) {
        xx_dwarf_die *die = &dwarf->dies[die_index];
        xx_dwarf_unit *unit;
        uint32_t attribute_index;
        if (die->unit_index >= dwarf->unit_count) return false;
        unit = &dwarf->units[die->unit_index];
        /* Split v5 contributions omit DW_AT_str_offsets_base; their entries
         * start after the contribution header. GNU v4 split tables are bare. */
        if (unit->version == 5U && (unit->unit_type == DW_UT_SPLIT_COMPILE || unit->unit_type == DW_UT_SPLIT_TYPE) && unit->string_offsets_base == 0U) {
            const dwarf_section *offsets = &dwarf->sections[DWARF_SLOT_STR_OFFSETS];
            if (offsets->size >= 8U) {
                uint64_t header_size = dwarf_u32(offsets->data, dwarf->big_endian) == UINT32_MAX ? 16U : 8U;
                if (offsets->size >= header_size && dwarf_u16(offsets->data + header_size - 4U, dwarf->big_endian) == 5U)
                    unit->string_offsets_base = header_size;
            }
        }
        for (attribute_index = 0U; attribute_index < die->attribute_count; ++attribute_index) {
            xx_dwarf_attribute *attribute = &dwarf->attributes[die->attribute_index + attribute_index];
            if (attribute->kind == XX_DWARF_VALUE_STRING_INDEX) {
                uint64_t entry_offset;
                uint64_t string_offset;
                uint64_t index = attribute->unsigned_value;
                if (index <= (UINT64_MAX - unit->string_offsets_base) / unit->offset_size) {
                    entry_offset = unit->string_offsets_base + index * unit->offset_size;
                    if (dwarf_read_section_uint(&dwarf->sections[DWARF_SLOT_STR_OFFSETS], entry_offset, unit->offset_size, dwarf->big_endian, &string_offset)) {
                        const char *resolved = dwarf_section_string(&dwarf->sections[DWARF_SLOT_STR], string_offset);
                        if (resolved) attribute->string_value = resolved;
                    }
                }
            } else if (attribute->kind == XX_DWARF_VALUE_ADDRESS_INDEX) {
                uint64_t entry_offset;
                uint64_t address;
                uint64_t index = attribute->unsigned_value;
                if (index <= (UINT64_MAX - unit->address_base) / unit->address_size) {
                    entry_offset = unit->address_base + index * unit->address_size;
                    if (dwarf_read_section_uint(&dwarf->sections[DWARF_SLOT_ADDR], entry_offset, unit->address_size, dwarf->big_endian, &address)) {
                        attribute->data_offset = index;
                        attribute->unsigned_value = address;
                        attribute->kind = XX_DWARF_VALUE_UNSIGNED;
                    }
                }
            }
            if (die->depth == 0U) dwarf_update_unit_from_attribute(unit, attribute);
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Type signatures                                                     */
/* ------------------------------------------------------------------ */

static uint64_t dwarf_hash_u64(uint64_t value)
{
    value ^= value >> 30U;
    value *= UINT64_C(0xbf58476d1ce4e5b9);
    value ^= value >> 27U;
    value *= UINT64_C(0x94d049bb133111eb);
    return value ^ (value >> 31U);
}

static uint64_t dwarf_hash_string(const char *string)
{
    uint64_t hash = UINT64_C(1469598103934665603);
    const unsigned char *cursor = (const unsigned char *)string;
    while (cursor && *cursor) {
        hash ^= *cursor++;
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static bool dwarf_hash_capacity(uint64_t candidates, uint32_t *capacity)
{
    uint64_t needed;
    uint32_t result = 16U;
    if (!capacity || candidates > UINT32_MAX / 2U) return false;
    needed = candidates ? candidates * 2U : 1U;
    while ((uint64_t)result < needed) {
        if (result > UINT32_MAX / 2U) return false;
        result *= 2U;
    }
    *capacity = result;
    return true;
}

static bool dwarf_build_signatures(xx_dwarf *dwarf)
{
    uint64_t candidates = 0U;
    uint32_t capacity;
    uint32_t mask;
    uint32_t index;
    if (!dwarf) return false;
    for (index = 0U; index < dwarf->unit_count; ++index) {
        if (dwarf->units[index].unit_type == DW_UT_TYPE || dwarf->units[index].unit_type == DW_UT_SPLIT_TYPE) ++candidates;
    }
    if (candidates == 0U) return true;
    if (!dwarf_hash_capacity(candidates, &capacity)) return false;
    dwarf->signature_slots = (uint32_t *)dwarf_alloc(dwarf, (size_t)capacity * sizeof(*dwarf->signature_slots));
    if (!dwarf->signature_slots) return false;
    memset(dwarf->signature_slots, 0, (size_t)capacity * sizeof(*dwarf->signature_slots));
    dwarf->signature_capacity = capacity;
    mask = capacity - 1U;
    for (index = 0U; index < dwarf->unit_count; ++index) {
        uint64_t signature = dwarf->units[index].type_signature;
        uint32_t slot;
        if (dwarf->units[index].unit_type != DW_UT_TYPE && dwarf->units[index].unit_type != DW_UT_SPLIT_TYPE) continue;
        slot = (uint32_t)dwarf_hash_u64(signature) & mask;
        while (dwarf->signature_slots[slot] != 0U) {
            if (dwarf->units[dwarf->signature_slots[slot] - 1U].type_signature == signature) break;
            slot = (slot + 1U) & mask;
        }
        if (dwarf->signature_slots[slot] == 0U) dwarf->signature_slots[slot] = index + 1U;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Line programs                                                       */
/* ------------------------------------------------------------------ */

typedef struct dwarf_line_format {
    uint64_t content;
    uint64_t form;
} dwarf_line_format;

typedef struct dwarf_line_value {
    uint64_t number;
    const char *string;
    const uint8_t *bytes;
    uint64_t size;
} dwarf_line_value;

typedef struct dwarf_line_state {
    uint64_t address;
    uint64_t operation_index;
    uint64_t file;
    int64_t line;
    uint64_t column;
    uint64_t isa;
    uint64_t discriminator;
    bool is_statement;
    bool basic_block;
    bool end_sequence;
    bool prologue_end;
    bool epilogue_begin;
} dwarf_line_state;

static bool dwarf_build_line_unit_index(xx_dwarf *dwarf)
{
    uint32_t index;
    uint32_t candidates = 0U;
    uint32_t capacity;
    uint32_t mask;
    for (index = 0U; index < dwarf->unit_count; ++index) {
        if (dwarf->units[index].statement_list != UINT64_MAX) ++candidates;
    }
    if (candidates == 0U) return true;
    if (!dwarf_hash_capacity(candidates, &capacity)) return false;
    dwarf->line_unit_slots = (uint32_t *)dwarf_alloc(dwarf, (size_t)capacity * sizeof(*dwarf->line_unit_slots));
    if (!dwarf->line_unit_slots) return false;
    memset(dwarf->line_unit_slots, 0, (size_t)capacity * sizeof(*dwarf->line_unit_slots));
    dwarf->line_unit_capacity = capacity;
    mask = capacity - 1U;
    for (index = 0U; index < dwarf->unit_count; ++index) {
        uint64_t offset = dwarf->units[index].statement_list;
        uint32_t slot;
        if (offset == UINT64_MAX) continue;
        slot = (uint32_t)dwarf_hash_u64(offset) & mask;
        while (dwarf->line_unit_slots[slot] != 0U) {
            if (dwarf->units[dwarf->line_unit_slots[slot] - 1U].statement_list == offset) break;
            slot = (slot + 1U) & mask;
        }
        if (dwarf->line_unit_slots[slot] == 0U) dwarf->line_unit_slots[slot] = index + 1U;
    }
    return true;
}

static const xx_dwarf_unit *dwarf_unit_for_line(const xx_dwarf *dwarf, uint64_t line_offset)
{
    uint32_t slot;
    uint32_t mask;
    if (!dwarf || line_offset == UINT64_MAX || dwarf->line_unit_capacity == 0U) return NULL;
    mask = dwarf->line_unit_capacity - 1U;
    slot = (uint32_t)dwarf_hash_u64(line_offset) & mask;
    while (dwarf->line_unit_slots[slot] != 0U) {
        const xx_dwarf_unit *unit = &dwarf->units[dwarf->line_unit_slots[slot] - 1U];
        if (unit->statement_list == line_offset) return unit;
        slot = (slot + 1U) & mask;
    }
    return NULL;
}

static bool dwarf_path_is_absolute(const char *path)
{
    if (!path || !path[0]) return false;
    return path[0] == '/' || path[0] == '\\' || (path[0] != '\0' && path[1] == ':');
}

static bool dwarf_path_has_directory_prefix(const char *path, const char *directory)
{
    size_t length;
    if (!path || !directory || !directory[0]) return false;
    length = strlen(directory);
    while (length > 1U && (directory[length - 1U] == '/' || directory[length - 1U] == '\\')) --length;
    return strncmp(path, directory, length) == 0 && (path[length] == '\0' || path[length] == '/' || path[length] == '\\');
}

static char *dwarf_join_path(xx_dwarf *dwarf, const char *directory, const char *name)
{
    size_t directory_length;
    size_t name_length;
    size_t total;
    bool separator;
    char *result;
    if (!name) return NULL;
    if (!directory || !directory[0] || dwarf_path_is_absolute(name)) return dwarf_strdup(dwarf, name);
    directory_length = strlen(directory);
    name_length = strlen(name);
    separator = directory[directory_length - 1U] != '/' && directory[directory_length - 1U] != '\\';
    if (directory_length > SIZE_MAX - name_length - (separator ? 2U : 1U)) return NULL;
    total = directory_length + name_length + (separator ? 2U : 1U);
    result = (char *)dwarf_alloc(dwarf, total);
    if (!result) return NULL;
    memcpy(result, directory, directory_length);
    if (separator) result[directory_length++] = '/';
    memcpy(result + directory_length, name, name_length + 1U);
    return result;
}

/* Indexed line strings may name the same long path many times. Charge their
 * copies to the section bytes rather than only imposing a row-count cap. */
static bool dwarf_take_string_budget(xx_dwarf *dwarf, const char *base, const char *name, unsigned copies)
{
    uint64_t length = (base ? strlen(base) : 0U) + (name ? strlen(name) : 0U) + 2U;
    if (length > dwarf->string_budget / copies) return false;
    dwarf->string_budget -= length * copies;
    return true;
}

static bool dwarf_line_form_value(xx_dwarf *dwarf, dwarf_cursor *cursor, uint64_t form, uint8_t offset_size, uint8_t address_size, dwarf_line_value *output)
{
    uint64_t width = 0U;
    uint64_t value;
    const char *string;
    if (!dwarf || !cursor || !output) return false;
    memset(output, 0, sizeof(*output));
    switch (form) {
        case DW_FORM_DATA1: width = 1U; break;
        case DW_FORM_DATA2: width = 2U; break;
        case DW_FORM_DATA4: width = 4U; break;
        case DW_FORM_DATA8: width = 8U; break;
        case DW_FORM_ADDR: width = address_size; break;
        case DW_FORM_STRP:
        case DW_FORM_LINE_STRP:
        case DW_FORM_SEC_OFFSET: width = offset_size; break;
        default: break;
    }
    if (width != 0U) {
        if (!dwarf_cursor_uint(cursor, (unsigned)width, &value)) return false;
        output->number = value;
        if (form == DW_FORM_STRP) {
            output->string = dwarf_section_string(&dwarf->sections[DWARF_SLOT_STR], value);
            return output->string != NULL;
        }
        if (form == DW_FORM_LINE_STRP) {
            output->string = dwarf_section_string(&dwarf->sections[DWARF_SLOT_LINE_STR], value);
            return output->string != NULL;
        }
        return true;
    }
    switch (form) {
        case DW_FORM_STRING:
            string = dwarf_cursor_string(cursor);
            if (!string) return false;
            output->string = string;
            return true;
        case DW_FORM_UDATA: return dwarf_cursor_uleb(cursor, &output->number);
        case DW_FORM_SDATA: {
            int64_t signed_value;
            if (!dwarf_cursor_sleb(cursor, &signed_value)) return false;
            output->number = (uint64_t)signed_value;
            return true;
        }
        case DW_FORM_FLAG_PRESENT: output->number = 1U; return true;
        case DW_FORM_DATA16: output->size = 16U; return dwarf_cursor_bytes(cursor, 16U, &output->bytes);
        case DW_FORM_BLOCK1:
            if (!dwarf_cursor_uint(cursor, 1U, &output->size)) return false;
            return dwarf_cursor_bytes(cursor, output->size, &output->bytes);
        case DW_FORM_BLOCK2:
            if (!dwarf_cursor_uint(cursor, 2U, &output->size)) return false;
            return dwarf_cursor_bytes(cursor, output->size, &output->bytes);
        case DW_FORM_BLOCK4:
            if (!dwarf_cursor_uint(cursor, 4U, &output->size)) return false;
            return dwarf_cursor_bytes(cursor, output->size, &output->bytes);
        case DW_FORM_BLOCK:
            if (!dwarf_cursor_uleb(cursor, &output->size)) return false;
            return dwarf_cursor_bytes(cursor, output->size, &output->bytes);
        default: return false;
    }
}

static bool dwarf_add_line_file(xx_dwarf *dwarf, uint64_t program_offset, uint16_t version, const xx_dwarf_unit *unit, char *const *directories,
                                uint32_t directory_count, const char *name, uint64_t directory_index, uint64_t timestamp, uint64_t size, const uint8_t *md5)
{
    xx_dwarf_line_file *file;
    const char *directory = NULL;
    char *name_copy;
    char *path;
    if (!dwarf || !name ||
        !dwarf_grow(dwarf, (void **)&dwarf->line_files, &dwarf->line_file_capacity, dwarf->line_file_count + 1U, sizeof(*dwarf->line_files), DWARF_LINE_FILE_LIMIT))
        return false;
    if (version >= 5U) {
        if (directory_index < directory_count) directory = directories[directory_index];
    } else if (directory_index == 0U) {
        if (unit) directory = unit->compilation_directory;
    } else if (directory_index - 1U < directory_count) {
        directory = directories[directory_index - 1U];
    }
    if (!dwarf_take_string_budget(dwarf, directory, name, 2U)) return false;
    name_copy = dwarf_strdup(dwarf, name);
    path = dwarf_join_path(dwarf, directory, name);
    if (!name_copy || !path) {
        xx_mem_free(name_copy);
        xx_mem_free(path);
        return false;
    }
    file = &dwarf->line_files[dwarf->line_file_count++];
    memset(file, 0, sizeof(*file));
    file->line_program_offset = program_offset;
    file->directory_index = directory_index;
    file->timestamp = timestamp;
    file->size = size;
    file->name = name_copy;
    file->path = path;
    if (md5) {
        memcpy(file->md5, md5, sizeof(file->md5));
        file->has_md5 = true;
    }
    return true;
}

static bool dwarf_add_directory(xx_dwarf *dwarf, char ***directories, uint32_t *count, uint32_t *capacity, const char *base, const char *path)
{
    char *copy;
    if (!directories || !count || !capacity || !path || !dwarf_grow(dwarf, (void **)directories, capacity, *count + 1U, sizeof(**directories), DWARF_DIRECTORY_LIMIT))
        return false;
    if (!dwarf_take_string_budget(dwarf, base, path, 1U)) return false;
    copy = dwarf_path_has_directory_prefix(path, base) ? dwarf_strdup(dwarf, path) : dwarf_join_path(dwarf, base, path);
    if (!copy) return false;
    (*directories)[(*count)++] = copy;
    return true;
}

static void dwarf_free_directories(char **directories, uint32_t count)
{
    uint32_t index;
    for (index = 0U; index < count; ++index) xx_mem_free(directories[index]);
    xx_mem_free(directories);
}

static void dwarf_line_state_reset(dwarf_line_state *state, bool default_is_statement)
{
    if (!state) return;
    memset(state, 0, sizeof(*state));
    state->file = 1U;
    state->line = 1;
    state->is_statement = default_is_statement;
}

static bool dwarf_line_advance_address(dwarf_line_state *state, uint64_t operation_advance, uint8_t minimum_instruction_length, uint8_t maximum_operations)
{
    uint64_t total;
    uint64_t instruction_advance;
    uint64_t byte_advance;
    if (!state || maximum_operations == 0U || state->operation_index > UINT64_MAX - operation_advance) return false;
    total = state->operation_index + operation_advance;
    instruction_advance = total / maximum_operations;
    if (instruction_advance > UINT64_MAX / minimum_instruction_length) return false;
    byte_advance = instruction_advance * minimum_instruction_length;
    if (state->address > UINT64_MAX - byte_advance) return false;
    state->address += byte_advance;
    state->operation_index = total % maximum_operations;
    return true;
}

static bool dwarf_append_line_row(xx_dwarf *dwarf, uint64_t program_offset, uint16_t version, uint32_t file_base, uint32_t local_file_count,
                                  const dwarf_line_state *state)
{
    xx_dwarf_line_row *row;
    uint64_t local_index;
    if (!dwarf || !state || state->line < 0 || (uint64_t)state->line > UINT32_MAX || state->column > UINT32_MAX || state->isa > UINT32_MAX ||
        !dwarf_grow(dwarf, (void **)&dwarf->line_rows, &dwarf->line_row_capacity, dwarf->line_row_count + 1U, sizeof(*dwarf->line_rows), DWARF_LINE_ROW_LIMIT))
        return false;
    if (version >= 5U) local_index = state->file;
    else if (state->file != 0U) local_index = state->file - 1U;
    else local_index = UINT64_MAX;
    row = &dwarf->line_rows[dwarf->line_row_count++];
    memset(row, 0, sizeof(*row));
    row->line_program_offset = program_offset;
    row->address = state->address;
    row->discriminator = state->discriminator;
    row->file_index = local_index < local_file_count ? file_base + (uint32_t)local_index : UINT32_MAX;
    row->line = (uint32_t)state->line;
    row->column = (uint32_t)state->column;
    row->isa = (uint32_t)state->isa;
    row->is_statement = state->is_statement;
    row->basic_block = state->basic_block;
    row->end_sequence = state->end_sequence;
    row->prologue_end = state->prologue_end;
    row->epilogue_begin = state->epilogue_begin;
    return true;
}

static void dwarf_line_after_row(dwarf_line_state *state)
{
    if (!state) return;
    state->basic_block = false;
    state->prologue_end = false;
    state->epilogue_begin = false;
    state->discriminator = 0U;
}

static bool dwarf_parse_v5_table(xx_dwarf *dwarf, dwarf_cursor *cursor, uint64_t program_offset, const xx_dwarf_unit *unit, uint16_t version, uint8_t offset_size,
                                 uint8_t address_size, bool is_directory, char ***directories, uint32_t *directory_count, uint32_t *directory_capacity)
{
    dwarf_line_format formats[DWARF_TABLE_FORMAT_LIMIT];
    uint64_t format_count;
    uint64_t row_count;
    uint64_t row_index;
    uint64_t format_index;
    if (!dwarf_cursor_uint(cursor, 1U, &format_count) || format_count > DWARF_TABLE_FORMAT_LIMIT) return false;
    for (format_index = 0U; format_index < format_count; ++format_index) {
        if (!dwarf_cursor_uleb(cursor, &formats[format_index].content) || !dwarf_cursor_uleb(cursor, &formats[format_index].form)) return false;
    }
    if (!dwarf_cursor_uleb(cursor, &row_count) || row_count > (is_directory ? DWARF_DIRECTORY_LIMIT : DWARF_LINE_FILE_LIMIT)) return false;
    for (row_index = 0U; row_index < row_count; ++row_index) {
        const char *path = NULL;
        uint64_t directory_index = 0U;
        uint64_t timestamp = 0U;
        uint64_t size = 0U;
        uint8_t md5[16];
        bool has_md5 = false;
        memset(md5, 0, sizeof(md5));
        for (format_index = 0U; format_index < format_count; ++format_index) {
            dwarf_line_value value;
            if (!dwarf_line_form_value(dwarf, cursor, formats[format_index].form, offset_size, address_size, &value)) return false;
            switch (formats[format_index].content) {
                case DW_LNCT_PATH: path = value.string; break;
                case DW_LNCT_DIRECTORY_INDEX: directory_index = value.number; break;
                case DW_LNCT_TIMESTAMP: timestamp = value.number; break;
                case DW_LNCT_SIZE: size = value.number; break;
                case DW_LNCT_MD5:
                    if (value.size != 16U || !value.bytes) return false;
                    memcpy(md5, value.bytes, sizeof(md5));
                    has_md5 = true;
                    break;
                default: break;
            }
        }
        if (!path) return false;
        if (is_directory) {
            if (!dwarf_add_directory(dwarf, directories, directory_count, directory_capacity, unit ? unit->compilation_directory : NULL, path)) return false;
        } else if (!dwarf_add_line_file(dwarf, program_offset, version, unit, *directories, *directory_count, path, directory_index, timestamp, size,
                                        has_md5 ? md5 : NULL))
            return false;
    }
    return true;
}

static bool dwarf_parse_line_program(xx_dwarf *dwarf, dwarf_cursor *cursor)
{
    uint64_t program_offset = cursor->position;
    uint64_t program_end;
    uint64_t declared_length;
    uint64_t value;
    uint64_t header_length;
    uint64_t header_end;
    uint8_t offset_size;
    uint16_t version;
    uint8_t address_size;
    uint8_t segment_selector_size = 0U;
    uint8_t minimum_instruction_length;
    uint8_t maximum_operations = 1U;
    bool default_is_statement;
    int8_t line_base;
    uint8_t line_range;
    uint8_t opcode_base;
    uint8_t standard_lengths[256];
    char **directories = NULL;
    uint32_t directory_count = 0U;
    uint32_t directory_capacity = 0U;
    uint32_t file_base = dwarf->line_file_count;
    uint32_t local_file_count;
    const xx_dwarf_unit *unit = dwarf_unit_for_line(dwarf, program_offset);
    dwarf_line_state state;
    bool result = false;
    uint64_t index;
    if (!dwarf_read_initial_length(cursor, &program_end, &offset_size, &declared_length) || declared_length == 0U || !dwarf_cursor_uint(cursor, 2U, &value) ||
        value < 2U || value > 5U)
        goto cleanup;
    version = (uint16_t)value;
    address_size = unit ? unit->address_size : dwarf->default_address_size;
    if (version >= 5U) {
        if (!dwarf_cursor_uint(cursor, 1U, &value) || (value != 1U && value != 2U && value != 4U && value != 8U)) goto cleanup;
        address_size = (uint8_t)value;
        if (!dwarf_cursor_uint(cursor, 1U, &value) || value > 8U) goto cleanup;
        segment_selector_size = (uint8_t)value;
    }
    if (!dwarf_cursor_uint(cursor, offset_size, &header_length) || !dwarf_add_u64(cursor->position, header_length, &header_end) || header_end > program_end ||
        !dwarf_cursor_uint(cursor, 1U, &value) || value == 0U)
        goto cleanup;
    minimum_instruction_length = (uint8_t)value;
    if (version >= 4U) {
        if (!dwarf_cursor_uint(cursor, 1U, &value) || value == 0U) goto cleanup;
        maximum_operations = (uint8_t)value;
    }
    if (!dwarf_cursor_uint(cursor, 1U, &value) || value > 1U) goto cleanup;
    default_is_statement = value != 0U;
    if (!dwarf_cursor_uint(cursor, 1U, &value)) goto cleanup;
    line_base = (int8_t)(uint8_t)value;
    if (!dwarf_cursor_uint(cursor, 1U, &value) || value == 0U) goto cleanup;
    line_range = (uint8_t)value;
    if (!dwarf_cursor_uint(cursor, 1U, &value) || value == 0U || value > 255U) goto cleanup;
    opcode_base = (uint8_t)value;
    memset(standard_lengths, 0, sizeof(standard_lengths));
    for (index = 1U; index < opcode_base; ++index) {
        if (!dwarf_cursor_uint(cursor, 1U, &value) || value > UINT8_MAX) goto cleanup;
        standard_lengths[index] = (uint8_t)value;
    }
    if (version >= 5U) {
        if (!dwarf_parse_v5_table(dwarf, cursor, program_offset, unit, version, offset_size, address_size, true, &directories, &directory_count, &directory_capacity) ||
            !dwarf_parse_v5_table(dwarf, cursor, program_offset, unit, version, offset_size, address_size, false, &directories, &directory_count, &directory_capacity))
            goto cleanup;
    } else {
        while (cursor->position < header_end && cursor->data[cursor->position] != 0U) {
            const char *directory = dwarf_cursor_string(cursor);
            if (!directory || !dwarf_add_directory(dwarf, &directories, &directory_count, &directory_capacity, unit ? unit->compilation_directory : NULL, directory))
                goto cleanup;
        }
        if (cursor->position >= header_end) goto cleanup;
        ++cursor->position;
        while (cursor->position < header_end && cursor->data[cursor->position] != 0U) {
            const char *name = dwarf_cursor_string(cursor);
            uint64_t directory_index;
            uint64_t timestamp;
            uint64_t size;
            if (!name || !dwarf_cursor_uleb(cursor, &directory_index) || !dwarf_cursor_uleb(cursor, &timestamp) || !dwarf_cursor_uleb(cursor, &size) ||
                !dwarf_add_line_file(dwarf, program_offset, version, unit, directories, directory_count, name, directory_index, timestamp, size, NULL))
                goto cleanup;
        }
        if (cursor->position >= header_end) goto cleanup;
        ++cursor->position;
    }
    if (cursor->position > header_end) goto cleanup;
    cursor->position = header_end;
    local_file_count = dwarf->line_file_count - file_base;
    dwarf_line_state_reset(&state, default_is_statement);
    while (cursor->position < program_end) {
        uint8_t opcode = cursor->data[cursor->position++];
        if (opcode == 0U) {
            uint64_t extended_length;
            uint64_t extended_end;
            uint8_t extended_opcode;
            if (!dwarf_cursor_uleb(cursor, &extended_length) || extended_length == 0U || !dwarf_add_u64(cursor->position, extended_length, &extended_end) ||
                extended_end > program_end || !dwarf_cursor_uint(cursor, 1U, &value))
                goto cleanup;
            extended_opcode = (uint8_t)value;
            if (extended_opcode == DW_LNE_END_SEQUENCE) {
                state.end_sequence = true;
                if (!dwarf_append_line_row(dwarf, program_offset, version, file_base, local_file_count, &state)) goto cleanup;
                dwarf_line_state_reset(&state, default_is_statement);
            } else if (extended_opcode == DW_LNE_SET_ADDRESS) {
                if (segment_selector_size != 0U && !dwarf_cursor_bytes(cursor, segment_selector_size, NULL)) goto cleanup;
                if (!dwarf_cursor_uint(cursor, address_size, &state.address)) goto cleanup;
                state.operation_index = 0U;
            } else if (extended_opcode == DW_LNE_DEFINE_FILE && version < 5U) {
                const char *name = dwarf_cursor_string(cursor);
                uint64_t directory_index;
                uint64_t timestamp;
                uint64_t size;
                if (!name || !dwarf_cursor_uleb(cursor, &directory_index) || !dwarf_cursor_uleb(cursor, &timestamp) || !dwarf_cursor_uleb(cursor, &size) ||
                    !dwarf_add_line_file(dwarf, program_offset, version, unit, directories, directory_count, name, directory_index, timestamp, size, NULL))
                    goto cleanup;
                local_file_count = dwarf->line_file_count - file_base;
            } else if (extended_opcode == DW_LNE_SET_DISCRIMINATOR) {
                if (!dwarf_cursor_uleb(cursor, &state.discriminator)) goto cleanup;
            }
            if (cursor->position > extended_end) goto cleanup;
            cursor->position = extended_end;
        } else if (opcode < opcode_base) {
            switch (opcode) {
                case DW_LNS_COPY:
                    if (!dwarf_append_line_row(dwarf, program_offset, version, file_base, local_file_count, &state)) goto cleanup;
                    dwarf_line_after_row(&state);
                    break;
                case DW_LNS_ADVANCE_PC:
                    if (!dwarf_cursor_uleb(cursor, &value) || !dwarf_line_advance_address(&state, value, minimum_instruction_length, maximum_operations)) goto cleanup;
                    break;
                case DW_LNS_ADVANCE_LINE: {
                    int64_t delta;
                    if (!dwarf_cursor_sleb(cursor, &delta) || (delta > 0 && state.line > INT64_MAX - delta) || (delta < 0 && state.line < INT64_MIN - delta))
                        goto cleanup;
                    state.line += delta;
                    break;
                }
                case DW_LNS_SET_FILE:
                    if (!dwarf_cursor_uleb(cursor, &state.file)) goto cleanup;
                    break;
                case DW_LNS_SET_COLUMN:
                    if (!dwarf_cursor_uleb(cursor, &state.column)) goto cleanup;
                    break;
                case DW_LNS_NEGATE_STMT: state.is_statement = !state.is_statement; break;
                case DW_LNS_SET_BASIC_BLOCK: state.basic_block = true; break;
                case DW_LNS_CONST_ADD_PC:
                    value = (UINT8_MAX - opcode_base) / line_range;
                    if (!dwarf_line_advance_address(&state, value, minimum_instruction_length, maximum_operations)) goto cleanup;
                    break;
                case DW_LNS_FIXED_ADVANCE_PC:
                    if (!dwarf_cursor_uint(cursor, 2U, &value) || state.address > UINT64_MAX - value) goto cleanup;
                    state.address += value;
                    state.operation_index = 0U;
                    break;
                case DW_LNS_SET_PROLOGUE_END: state.prologue_end = true; break;
                case DW_LNS_SET_EPILOGUE_BEGIN: state.epilogue_begin = true; break;
                case DW_LNS_SET_ISA:
                    if (!dwarf_cursor_uleb(cursor, &state.isa)) goto cleanup;
                    break;
                default:
                    for (index = 0U; index < standard_lengths[opcode]; ++index) {
                        if (!dwarf_cursor_uleb(cursor, &value)) goto cleanup;
                    }
                    break;
            }
        } else {
            uint8_t adjusted = (uint8_t)(opcode - opcode_base);
            uint64_t operation_advance = adjusted / line_range;
            int64_t line_increment = (int64_t)line_base + (adjusted % line_range);
            if (!dwarf_line_advance_address(&state, operation_advance, minimum_instruction_length, maximum_operations) ||
                (line_increment > 0 && state.line > INT64_MAX - line_increment) || (line_increment < 0 && state.line < INT64_MIN - line_increment))
                goto cleanup;
            state.line += line_increment;
            if (!dwarf_append_line_row(dwarf, program_offset, version, file_base, local_file_count, &state)) goto cleanup;
            dwarf_line_after_row(&state);
        }
    }
    if (cursor->position != program_end) goto cleanup;
    result = true;
cleanup:
    dwarf_free_directories(directories, directory_count);
    return result;
}

static bool dwarf_parse_lines(xx_dwarf *dwarf)
{
    dwarf_cursor cursor;
    const dwarf_section *line;
    if (!dwarf) return false;
    line = &dwarf->sections[DWARF_SLOT_LINE];
#ifdef XXFC_DWARF_TEST_HOOKS
    {
        extern void oom_test_dwarf_line_parse(uint64_t bytes);
        if (line->size) oom_test_dwarf_line_parse(line->size);
    }
#endif
    if (!line->data) return true;
    cursor.data = line->data;
    cursor.size = line->size;
    cursor.position = 0U;
    cursor.big_endian = dwarf->big_endian;
    while (cursor.position < cursor.size) {
        if (cursor.data[cursor.position] == 0U) {
            uint64_t tail = cursor.position;
            while (tail < cursor.size && cursor.data[tail] == 0U) ++tail;
            if (tail == cursor.size) break;
        }
        if (!dwarf_parse_line_program(dwarf, &cursor)) return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Derived address and source views                                    */
/* ------------------------------------------------------------------ */

static bool dwarf_build_address_line_rows(xx_dwarf *dwarf)
{
    uint32_t *slots;
    uint32_t capacity;
    uint32_t mask;
    uint32_t index;
    if (!dwarf) return false;
    if (dwarf->line_row_count == 0U) return true;
    if (!dwarf_hash_capacity(dwarf->line_row_count, &capacity)) return false;
    dwarf->address_line_row_indices = (uint32_t *)dwarf_alloc(dwarf, (size_t)dwarf->line_row_count * sizeof(*dwarf->address_line_row_indices));
    slots = (uint32_t *)dwarf_alloc(dwarf, (size_t)capacity * sizeof(*slots));
    if (!dwarf->address_line_row_indices || !slots) {
        xx_mem_free(slots);
        return false;
    }
    memset(slots, 0, (size_t)capacity * sizeof(*slots));
    mask = capacity - 1U;
    for (index = 0U; index < dwarf->line_row_count; ++index) {
        const xx_dwarf_line_row *row = &dwarf->line_rows[index];
        uint32_t slot = (uint32_t)dwarf_hash_u64(row->address) & mask;
        while (slots[slot] != 0U && dwarf->line_rows[slots[slot] - 1U].address != row->address) {
            slot = (slot + 1U) & mask;
        }
        if (slots[slot] != 0U && dwarf->line_rows[slots[slot] - 1U].line == row->line) continue;
        if (slots[slot] == 0U) slots[slot] = index + 1U;
        dwarf->address_line_row_indices[dwarf->address_line_row_count++] = index;
    }
    xx_mem_free(slots);
    return true;
}

static bool dwarf_add_source_file(xx_dwarf *dwarf, uint32_t *slots, uint32_t mask, const char *path)
{
    uint32_t slot;
    char *copy;
    if (!dwarf || !slots || !path || !path[0]) return true;
    slot = (uint32_t)dwarf_hash_string(path) & mask;
    while (slots[slot] != 0U) {
        if (strcmp(dwarf->source_files[slots[slot] - 1U], path) == 0) return true;
        slot = (slot + 1U) & mask;
    }
    if (!dwarf_grow(dwarf, (void **)&dwarf->source_files, &dwarf->source_file_capacity, dwarf->source_file_count + 1U, sizeof(*dwarf->source_files), DWARF_SOURCE_FILE_LIMIT))
        return false;
    if (!dwarf_take_string_budget(dwarf, NULL, path, 1U)) return false;
    copy = dwarf_strdup(dwarf, path);
    if (!copy) return false;
    dwarf->source_files[dwarf->source_file_count] = copy;
    slots[slot] = ++dwarf->source_file_count;
    return true;
}

static bool dwarf_build_source_files(xx_dwarf *dwarf)
{
    uint64_t candidates;
    uint32_t capacity;
    uint32_t *slots;
    uint32_t index;
    if (!dwarf) return false;
    candidates = (uint64_t)dwarf->unit_count + dwarf->line_file_count;
    if (candidates == 0U) return true;
    if (!dwarf_hash_capacity(candidates, &capacity)) return false;
    slots = (uint32_t *)dwarf_alloc(dwarf, (size_t)capacity * sizeof(*slots));
    if (!slots) return false;
    memset(slots, 0, (size_t)capacity * sizeof(*slots));
    for (index = 0U; index < dwarf->unit_count; ++index) {
        const xx_dwarf_unit *unit = &dwarf->units[index];
        char *path;
        bool added;
        if (!unit->name) continue;
        if (!dwarf_take_string_budget(dwarf, unit->compilation_directory, unit->name, 1U)) {
            xx_mem_free(slots);
            return false;
        }
        path = dwarf_join_path(dwarf, unit->compilation_directory, unit->name);
        if (!path) {
            xx_mem_free(slots);
            return false;
        }
        added = dwarf_add_source_file(dwarf, slots, capacity - 1U, path);
        xx_mem_free(path);
        if (!added) {
            xx_mem_free(slots);
            return false;
        }
    }
    /* A shared-lines reader borrows the whole skeleton row table; walking it per
     * split CU would be quadratic and list other units' files. */
    for (index = 0U; !dwarf->shared_lines && index < dwarf->address_line_row_count; ++index) {
        const xx_dwarf_line_row *row = &dwarf->line_rows[dwarf->address_line_row_indices[index]];
        if (row->file_index != UINT32_MAX && row->file_index < dwarf->line_file_count &&
            !dwarf_add_source_file(dwarf, slots, capacity - 1U, dwarf->line_files[row->file_index].path)) {
            xx_mem_free(slots);
            return false;
        }
    }
    xx_mem_free(slots);
    return true;
}

/* ------------------------------------------------------------------ */
/* Construction and container detection                                */
/* ------------------------------------------------------------------ */

static bool dwarf_parse_all(xx_dwarf *dwarf, xx_pd_struct *pd)
{
    unsigned section_index;
    dwarf->string_budget = UINT64_C(1048576);
    for (section_index = 0U; section_index < DWARF_SLOT_COUNT; ++section_index)
        dwarf->string_budget += dwarf->sections[section_index].size * 16U;
    dwarf->record_limit = (dwarf->sections[DWARF_SLOT_INFO].size + dwarf->sections[DWARF_SLOT_TYPES].size +
                           dwarf->sections[DWARF_SLOT_ABBREV].size) * 8U + 16U;
    if (!dwarf_parse_abbreviations(dwarf) || !dwarf_build_abbreviation_index(dwarf) ||
        !dwarf_parse_units(dwarf, DWARF_SLOT_INFO, XX_DWARF_SECTION_INFO) ||
        (!(dwarf->open_flags & DWARF_OPEN_SKIP_TYPES) && !dwarf_parse_types_section(dwarf)) ||
        !dwarf_build_signatures(dwarf) || !dwarf_resolve_indexed_values(dwarf) || xx_pd_is_stopped(pd))
        return false;
    if (dwarf->shared_lines) return dwarf_build_source_files(dwarf);
    if (!dwarf_build_line_unit_index(dwarf)) return false;
    dwarf->line_table_valid = dwarf_parse_lines(dwarf);
    if (!dwarf->line_table_valid) {
        uint32_t index;
        for (index = 0U; index < dwarf->line_file_count; ++index) {
            xx_mem_free((void *)dwarf->line_files[index].name);
            xx_mem_free((void *)dwarf->line_files[index].path);
        }
        xx_mem_free(dwarf->line_rows);
        xx_mem_free(dwarf->line_files);
        dwarf->line_rows = NULL;
        dwarf->line_files = NULL;
        dwarf->line_row_count = 0U;
        dwarf->line_file_count = 0U;
        dwarf->line_row_capacity = 0U;
        dwarf->line_file_capacity = 0U;
    }
    return dwarf_build_address_line_rows(dwarf) && dwarf_build_source_files(dwarf);
}

static bool dwarf_load_elf(const struct xx_elf *elf, xx_dwarf *dwarf, xx_pd_struct *pd, unsigned open_flags)
{
    if (!elf || !elf->format.device || !elf->format.is_valid || !elf->format.base_info_handled || !elf->section_headers || xx_pd_is_stopped(pd)) return false;
    dwarf->big_endian = elf->data_encoding == XX_ELF_DATA_MSB;
    dwarf->default_address_size = elf->elf_class == XX_ELF_CLASS_64 ? 8U : 4U;
    dwarf->open_flags = open_flags;
    return dwarf_load_elf_sections(elf, dwarf, open_flags) &&
           !(dwarf->sections[DWARF_SLOT_INFO].data != NULL && dwarf->sections[DWARF_SLOT_ABBREV].data == NULL);
}

xx_dwarf *xx_dwarf_open_elf(const struct xx_elf *elf, xx_pd_struct *pd)
{
    xx_dwarf *dwarf;
    bool valid;
    if (!elf || xx_pd_is_stopped(pd)) return NULL;
    dwarf = dwarf_new(NULL);
    if (!dwarf) return NULL;
    valid = dwarf_load_elf(elf, dwarf, pd, DWARF_OPEN_RELOCATIONS) && dwarf_parse_all(dwarf, pd);
    return dwarf_finish_open(dwarf, valid, NULL);
}

static xx_dwarf *dwarf_open_sections_shared(const xx_dwarf_section_set *sections, xx_pd_struct *pd, uint32_t shared,
                                           const xx_dwarf *lines, xx_dwarf_open_status *status)
{
    xx_dwarf *dwarf;
    uint64_t index;
    bool valid;
    if (status) *status = XX_DWARF_OPEN_BAD_FORMAT;
    if (!sections || (sections->section_count != 0U && !sections->sections) || sections->section_count > DWARF_COFF_SECTION_LIMIT * 16U ||
        (sections->address_size != 0U && sections->address_size != 1U && sections->address_size != 2U && sections->address_size != 4U && sections->address_size != 8U) || xx_pd_is_stopped(pd))
        return NULL;
    dwarf = dwarf_new(status);
    if (!dwarf) return NULL;
    dwarf->big_endian = sections->big_endian;
    dwarf->default_address_size = sections->address_size ? sections->address_size : 8U;
    for (index = 0U; index < sections->section_count; ++index) {
        const xx_dwarf_section *section = &sections->sections[index];
        int slot;
        bool zlib;
        slot = dwarf_debug_section_slot(section->name, &zlib);
        if (slot < 0 || (dwarf->sections[slot].data && slot != DWARF_SLOT_TYPES && slot != DWARF_SLOT_INFO)) continue;
        if (section->size == 0U) continue;
        /* Compressed sections always take the copy/decode path, even masked. */
        if (!zlib && (shared & (UINT32_C(1) << (unsigned)slot))) {
            if (!section->data || section->size > DWARF_SECTION_LIMIT || section->size > SIZE_MAX || dwarf->sections[slot].data)
                return dwarf_finish_open(dwarf, false, status);
            dwarf->sections[slot].data = (uint8_t *)section->data;
            dwarf->sections[slot].size = section->size;
            dwarf->sections[slot].address = section->address;
            dwarf->shared_sections |= UINT32_C(1) << (unsigned)slot;
            continue;
        }
        if (!dwarf_add_raw_section(dwarf, slot, zlib, section->data, section->size, section->address))
            return dwarf_finish_open(dwarf, false, status);
    }
    if (lines) {
        dwarf->shared_lines = true;
        dwarf->line_table_valid = lines->line_table_valid;
        dwarf->line_files = lines->line_files;
        dwarf->line_file_count = lines->line_file_count;
        dwarf->line_rows = lines->line_rows;
        dwarf->line_row_count = lines->line_row_count;
        dwarf->address_line_row_indices = lines->address_line_row_indices;
        dwarf->address_line_row_count = lines->address_line_row_count;
    }
    valid = !(dwarf->sections[DWARF_SLOT_INFO].data != NULL && dwarf->sections[DWARF_SLOT_ABBREV].data == NULL) && dwarf_parse_all(dwarf, pd);
    return dwarf_finish_open(dwarf, valid, status);
}

xx_dwarf *xx_dwarf_open_sections(const xx_dwarf_section_set *sections, xx_pd_struct *pd)
{
    return dwarf_open_sections_shared(sections, pd, 0, NULL, NULL);
}

xx_dwarf *xx_dwarf_open_sections_shared(const xx_dwarf_section_set *sections, xx_pd_struct *pd,
                                       uint32_t shared_sections, xx_dwarf_open_status *status)
{
    return dwarf_open_sections_shared(sections, pd, shared_sections, NULL, status);
}

xx_dwarf *xx_dwarf_open_sections_shared_lines(const xx_dwarf_section_set *sections, xx_pd_struct *pd,
                                             uint32_t shared_sections, const xx_dwarf *lines, xx_dwarf_open_status *status)
{
    return dwarf_open_sections_shared(sections, pd, shared_sections, lines, status);
}

/** Locate one slice of a fat Mach-O; the fat headers are big-endian. */
static bool dwarf_fat_slice(xx_io_device *device, uint32_t slice_index, uint64_t *slice_offset, uint64_t *slice_size)
{
    uint8_t header[8];
    uint32_t magic;
    uint32_t count;
    uint64_t entry_size;
    uint64_t entry_offset;
    uint8_t entry[32];
    uint64_t offset;
    uint64_t size;
    int64_t total;
    bool big_endian;
    if (!device || !slice_offset || !dwarf_device_read(device, 0U, header, sizeof(header))) return false;
    magic = dwarf_u32(header, true);
    big_endian = magic == UINT32_C(0xcafebabe) || magic == UINT32_C(0xcafebabf);
    if (!big_endian && magic != UINT32_C(0xbebafeca) && magic != UINT32_C(0xbfbafeca)) return false;
    count = dwarf_u32(header + 4U, big_endian);
    if (count == 0U || count > DWARF_FAT_SLICE_LIMIT || slice_index >= count) return false;
    entry_size = magic == UINT32_C(0xcafebabf) || magic == UINT32_C(0xbfbafeca) ? 32U : 20U;
    if (!dwarf_device_span(device, 8U, (uint64_t)count * entry_size)) return false;
    entry_offset = 8U + (uint64_t)slice_index * entry_size;
    if (!dwarf_device_read(device, entry_offset, entry, (size_t)entry_size)) return false;
    if (entry_size == 32U) {
        offset = dwarf_u64(entry + 8U, big_endian);
        size = dwarf_u64(entry + 16U, big_endian);
    } else {
        offset = dwarf_u32(entry + 8U, big_endian);
        size = dwarf_u32(entry + 12U, big_endian);
    }
    total = xx_io_total_size(device);
    if (total < 0 || offset > (uint64_t)total || size > (uint64_t)total - offset || size < 28U) return false;
    *slice_offset = offset;
    *slice_size = size;
    return true;
}

static xx_dwarf *dwarf_open_slice_ex(xx_io_device *device, uint32_t slice_index, xx_pd_struct *pd,
                                    unsigned open_flags, xx_dwarf_open_status *status)
{
    uint8_t magic[4];
    uint32_t little, big;
    xx_dwarf *dwarf;
    bool valid = false;
    if (status) *status = XX_DWARF_OPEN_BAD_FORMAT;
    if (!device || xx_pd_is_stopped(pd) || !dwarf_device_read(device, 0U, magic, sizeof(magic))) return NULL;
    little = dwarf_u32(magic, false);
    big = dwarf_u32(magic, true);
    dwarf = dwarf_new(status);
    if (!dwarf) return NULL;
    if (magic[0] == 0x7fU && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F') {
        xx_elf *elf;
        bool oom = false;
        if (slice_index != 0U) goto done;
        elf = xx_elf_create(device, 0);
        if (!elf) { dwarf->out_of_memory = true; goto done; }
        valid = xx_elf_handle_base_info_status(&elf->format, pd, &oom) && dwarf_load_elf(elf, dwarf, pd, open_flags);
        if (oom) dwarf->out_of_memory = true;
        xx_elf_free(elf);
    }
    else if (little == UINT32_C(0xfeedface) || little == UINT32_C(0xfeedfacf) || little == UINT32_C(0xcefaedfe) || little == UINT32_C(0xcffaedfe)) {
        if (slice_index != 0U) goto done;
        valid = dwarf_open_macho(dwarf, device, 0U, pd, open_flags);
    }
    else if (big == UINT32_C(0xcafebabe) || big == UINT32_C(0xcafebabf) || big == UINT32_C(0xbebafeca) || big == UINT32_C(0xbfbafeca)) {
        uint64_t slice_offset, slice_size;
        xx_io_device *slice;
        if (!dwarf_fat_slice(device, slice_index, &slice_offset, &slice_size)) goto done;
        if ((!device->seek64 && !device->seek) || !device->read) goto done;
        slice = xx_io_sub_open_ro(device, (int64_t)slice_offset, (int64_t)slice_size);
        /* Bounds/device have been validated; sub-open only allocates. */
        if (!slice) { dwarf->out_of_memory = true; goto done; }
        valid = dwarf_open_macho(dwarf, slice, 0U, pd, open_flags);
        xx_io_close(slice);
    }
    else if (magic[0] == 'M' && magic[1] == 'Z') {
        if (slice_index != 0U) goto done;
        valid = dwarf_open_pe(dwarf, device, pd, open_flags);
    }
    else {
        if (slice_index != 0U) goto done;
        valid = dwarf_load_coff(dwarf, device, 0U, false, pd, open_flags);
    }
    if (valid) valid = dwarf_parse_all(dwarf, pd);
done:
    return dwarf_finish_open(dwarf, valid, status);
}

xx_dwarf *xx_dwarf_open(xx_io_device *device, xx_pd_struct *pd)
{
    return dwarf_open_slice_ex(device, 0U, pd, DWARF_OPEN_RELOCATIONS, NULL);
}

xx_dwarf *xx_dwarf_open_unrelocated(xx_io_device *device, xx_pd_struct *pd)
{
    return dwarf_open_slice_ex(device, 0U, pd, DWARF_OPEN_FIRST_SECTION, NULL);
}

xx_dwarf *xx_dwarf_open_fat_slice(xx_io_device *device, uint32_t slice_index, xx_pd_struct *pd)
{
    return dwarf_open_slice_ex(device, slice_index, pd, DWARF_OPEN_RELOCATIONS, NULL);
}

xx_dwarf *xx_dwarf_open_checked(xx_io_device *device, xx_pd_struct *pd, xx_dwarf_open_status *status)
{
    return dwarf_open_slice_ex(device, 0U, pd, DWARF_OPEN_RELOCATIONS, status);
}

xx_dwarf *xx_dwarf_open_unrelocated_checked(xx_io_device *device, xx_pd_struct *pd, xx_dwarf_open_status *status)
{
    return dwarf_open_slice_ex(device, 0U, pd, DWARF_OPEN_FIRST_SECTION, status);
}

xx_dwarf *xx_dwarf_open_fat_slice_checked(xx_io_device *device, uint32_t slice_index,
                                         xx_pd_struct *pd, xx_dwarf_open_status *status)
{
    return dwarf_open_slice_ex(device, slice_index, pd, DWARF_OPEN_RELOCATIONS, status);
}

bool xx_dwarf_type_units_valid(const xx_dwarf *dwarf)
{
    return dwarf && !dwarf->invalid_types;
}

xx_dwarf *xx_dwarf_open_compile_units_checked(xx_io_device *device, xx_dwarf_open_status *status)
{
    return dwarf_open_slice_ex(device, 0U, NULL, DWARF_OPEN_RELOCATIONS | DWARF_OPEN_SKIP_TYPES, status);
}

void xx_dwarf_free(xx_dwarf *dwarf)
{
    uint32_t index;
    if (!dwarf) return;
    for (index = 0U; index < dwarf->source_file_count; ++index) xx_mem_free(dwarf->source_files[index]);
    if (!dwarf->shared_lines) {
        for (index = 0U; index < dwarf->line_file_count; ++index) {
            xx_mem_free((void *)dwarf->line_files[index].name);
            xx_mem_free((void *)dwarf->line_files[index].path);
        }
        xx_mem_free(dwarf->address_line_row_indices);
        xx_mem_free(dwarf->line_rows);
        xx_mem_free(dwarf->line_files);
    }
    xx_mem_free(dwarf->source_files);
    xx_mem_free(dwarf->signature_slots);
    xx_mem_free(dwarf->line_unit_slots);
    xx_mem_free(dwarf->abbreviation_slots);
    xx_mem_free(dwarf->attributes);
    xx_mem_free(dwarf->dies);
    xx_mem_free(dwarf->specifications);
    xx_mem_free(dwarf->abbreviations);
    xx_mem_free(dwarf->units);
    for (index = 0U; index < DWARF_SLOT_COUNT; ++index)
        if (!(dwarf->shared_sections & (UINT32_C(1) << index))) xx_mem_free(dwarf->sections[index].data);
    while (dwarf->imports) {
        dwarf_import_storage *next = dwarf->imports->next;
        xx_mem_free(dwarf->imports);
        dwarf->imports = next;
    }
    xx_mem_free(dwarf);
}

/* ------------------------------------------------------------------ */
/* Accessors                                                           */
/* ------------------------------------------------------------------ */

bool xx_dwarf_has_valid_line_table(const xx_dwarf *dwarf)
{
    return dwarf && dwarf->line_table_valid;
}

bool xx_dwarf_is_big_endian(const xx_dwarf *dwarf)
{
    return dwarf && dwarf->big_endian;
}

const uint8_t *xx_dwarf_get_section_data(const xx_dwarf *dwarf, uint32_t section, uint64_t *size)
{
    if (size) *size = 0U;
    if (!dwarf || section >= DWARF_SLOT_COUNT) return NULL;
    if (size) *size = dwarf->sections[section].size;
    return dwarf->sections[section].data;
}

uint64_t xx_dwarf_get_number_of_unhandled_relocations(const xx_dwarf *dwarf)
{
    return dwarf ? dwarf->unhandled_relocations : 0U;
}

uint64_t xx_dwarf_get_number_of_units(const xx_dwarf *dwarf)
{
    return dwarf ? dwarf->unit_count : 0U;
}

const xx_dwarf_unit *xx_dwarf_get_unit(const xx_dwarf *dwarf, uint64_t index)
{
    return dwarf && index < dwarf->unit_count ? &dwarf->units[index] : NULL;
}

uint64_t xx_dwarf_get_number_of_abbreviations(const xx_dwarf *dwarf)
{
    return dwarf ? dwarf->abbreviation_count : 0U;
}

const xx_dwarf_abbreviation *xx_dwarf_get_abbreviation(const xx_dwarf *dwarf, uint64_t index)
{
    return dwarf && index < dwarf->abbreviation_count ? &dwarf->abbreviations[index] : NULL;
}

const xx_dwarf_attribute_spec *xx_dwarf_get_abbreviation_attribute(const xx_dwarf *dwarf, const xx_dwarf_abbreviation *abbreviation, uint64_t index)
{
    if (!dwarf || !abbreviation || index >= abbreviation->attribute_spec_count || abbreviation->attribute_spec_index > dwarf->specification_count ||
        index >= dwarf->specification_count - abbreviation->attribute_spec_index)
        return NULL;
    return &dwarf->specifications[abbreviation->attribute_spec_index + (uint32_t)index];
}

uint64_t xx_dwarf_get_number_of_dies(const xx_dwarf *dwarf)
{
    return dwarf ? dwarf->die_count : 0U;
}

const xx_dwarf_die *xx_dwarf_get_die(const xx_dwarf *dwarf, uint64_t index)
{
    return dwarf && index < dwarf->die_count ? &dwarf->dies[index] : NULL;
}

const xx_dwarf_attribute *xx_dwarf_get_die_attribute(const xx_dwarf *dwarf, const xx_dwarf_die *die, uint64_t index)
{
    if (!dwarf || !die || index >= die->attribute_count || die->attribute_index > dwarf->attribute_count || index >= dwarf->attribute_count - die->attribute_index)
        return NULL;
    return &dwarf->attributes[die->attribute_index + (uint32_t)index];
}

const xx_dwarf_attribute *xx_dwarf_find_die_attribute(const xx_dwarf *dwarf, const xx_dwarf_die *die, uint64_t name)
{
    uint32_t index;
    if (!dwarf || !die) return NULL;
    for (index = 0U; index < die->attribute_count; ++index) {
        const xx_dwarf_attribute *attribute = xx_dwarf_get_die_attribute(dwarf, die, index);
        if (attribute && attribute->name == name) return attribute;
    }
    return NULL;
}

const uint8_t *xx_dwarf_get_attribute_block(const xx_dwarf *dwarf, const xx_dwarf_attribute *attribute)
{
    const dwarf_section *section;
    if (!dwarf || !attribute || attribute->kind != XX_DWARF_VALUE_BLOCK) return NULL;
    section = &dwarf->sections[attribute->section == XX_DWARF_SECTION_TYPES ? DWARF_SLOT_TYPES : DWARF_SLOT_INFO];
    if (attribute->data_offset > section->size || attribute->data_size > section->size - attribute->data_offset) return NULL;
    return section->data + attribute->data_offset;
}

const xx_dwarf_die *xx_dwarf_find_die(const xx_dwarf *dwarf, uint64_t tag, const char *name, uint64_t start_index)
{
    uint64_t index;
    if (!dwarf) return NULL;
    for (index = start_index; index < dwarf->die_count; ++index) {
        const xx_dwarf_die *die = &dwarf->dies[index];
        const xx_dwarf_attribute *attribute;
        if (tag != 0U && die->tag != tag) continue;
        if (!name) return die;
        attribute = xx_dwarf_find_die_attribute(dwarf, die, XX_DW_AT_NAME);
        if (attribute && attribute->string_value && strcmp(attribute->string_value, name) == 0) return die;
    }
    return NULL;
}

/** Binary search the DIE that starts at offset inside one unit. */
static const xx_dwarf_die *dwarf_find_die_in_unit(const xx_dwarf *dwarf, const xx_dwarf_unit *unit, uint64_t offset)
{
    uint32_t low;
    uint32_t high;
    if (!dwarf || !unit || unit->die_index > dwarf->die_count || unit->die_count > dwarf->die_count - unit->die_index) return NULL;
    low = unit->die_index;
    high = unit->die_index + unit->die_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2U;
        if (dwarf->dies[middle].offset < offset) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    if (low < unit->die_index + unit->die_count && dwarf->dies[low].offset == offset) return &dwarf->dies[low];
    return NULL;
}

const xx_dwarf_die *xx_dwarf_find_die_at_offset(const xx_dwarf *dwarf, uint32_t section, uint64_t offset)
{
    uint32_t low;
    uint32_t high;
    const xx_dwarf_unit *unit;
    uint64_t unit_end;
    if (!dwarf || section > XX_DWARF_SECTION_TYPES) return NULL;
    /* units are stored ordered by (section, offset) */
    low = 0U;
    high = dwarf->unit_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2U;
        const xx_dwarf_unit *candidate = &dwarf->units[middle];
        if (candidate->section < section || (candidate->section == section && candidate->offset <= offset)) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    if (low == 0U) return NULL;
    unit = &dwarf->units[low - 1U];
    if (unit->section != section || unit->offset > offset) return NULL;
    if (!dwarf_add_u64(unit->offset, unit->offset_size == 8U ? 12U : 4U, &unit_end) || !dwarf_add_u64(unit_end, unit->length, &unit_end) || offset >= unit_end)
        return NULL;
    return dwarf_find_die_in_unit(dwarf, unit, offset);
}

static uint32_t dwarf_die_index_of(const xx_dwarf *dwarf, const xx_dwarf_die *die)
{
    if (!dwarf || !die || !dwarf->dies || die < dwarf->dies || die >= dwarf->dies + dwarf->die_count) return XX_DWARF_INDEX_NONE;
    return (uint32_t)(die - dwarf->dies);
}

const xx_dwarf_die *xx_dwarf_get_die_parent(const xx_dwarf *dwarf, const xx_dwarf_die *die)
{
    uint32_t index = dwarf_die_index_of(dwarf, die);
    uint32_t parent;
    if (index == XX_DWARF_INDEX_NONE) return NULL;
    parent = dwarf->dies[index].parent_index;
    return parent == XX_DWARF_INDEX_NONE || parent >= dwarf->die_count ? NULL : &dwarf->dies[parent];
}

const xx_dwarf_die *xx_dwarf_get_die_first_child(const xx_dwarf *dwarf, const xx_dwarf_die *die)
{
    uint32_t index = dwarf_die_index_of(dwarf, die);
    uint32_t child;
    if (index == XX_DWARF_INDEX_NONE) return NULL;
    child = dwarf->dies[index].first_child_index;
    return child == XX_DWARF_INDEX_NONE || child >= dwarf->die_count ? NULL : &dwarf->dies[child];
}

const xx_dwarf_die *xx_dwarf_get_die_next_sibling(const xx_dwarf *dwarf, const xx_dwarf_die *die)
{
    uint32_t index = dwarf_die_index_of(dwarf, die);
    uint32_t sibling;
    if (index == XX_DWARF_INDEX_NONE) return NULL;
    sibling = dwarf->dies[index].next_sibling_index;
    return sibling == XX_DWARF_INDEX_NONE || sibling >= dwarf->die_count ? NULL : &dwarf->dies[sibling];
}

const xx_dwarf_unit *xx_dwarf_find_unit_by_signature(const xx_dwarf *dwarf, uint64_t signature)
{
    uint32_t mask;
    uint32_t slot;
    if (!dwarf || !dwarf->signature_slots) return NULL;
    mask = dwarf->signature_capacity - 1U;
    slot = (uint32_t)dwarf_hash_u64(signature) & mask;
    while (dwarf->signature_slots[slot] != 0U) {
        const xx_dwarf_unit *unit = &dwarf->units[dwarf->signature_slots[slot] - 1U];
        if (unit->type_signature == signature) return unit;
        slot = (slot + 1U) & mask;
    }
    return NULL;
}

const xx_dwarf_die *xx_dwarf_resolve_type_signature(const xx_dwarf *dwarf, uint64_t signature)
{
    const xx_dwarf_unit *unit = xx_dwarf_find_unit_by_signature(dwarf, signature);
    uint64_t target;
    if (!unit || !dwarf_add_u64(unit->offset, unit->type_offset, &target)) return NULL;
    return dwarf_find_die_in_unit(dwarf, unit, target);
}

uint64_t xx_dwarf_get_number_of_line_files(const xx_dwarf *dwarf)
{
    return dwarf ? dwarf->line_file_count : 0U;
}

const xx_dwarf_line_file *xx_dwarf_get_line_file(const xx_dwarf *dwarf, uint64_t index)
{
    return dwarf && index < dwarf->line_file_count ? &dwarf->line_files[index] : NULL;
}

uint64_t xx_dwarf_get_number_of_line_rows(const xx_dwarf *dwarf)
{
    return dwarf ? dwarf->line_row_count : 0U;
}

const xx_dwarf_line_row *xx_dwarf_get_line_row(const xx_dwarf *dwarf, uint64_t index)
{
    return dwarf && index < dwarf->line_row_count ? &dwarf->line_rows[index] : NULL;
}

uint64_t xx_dwarf_get_number_of_address_line_rows(const xx_dwarf *dwarf)
{
    return dwarf ? dwarf->address_line_row_count : 0U;
}

const xx_dwarf_line_row *xx_dwarf_get_address_line_row(const xx_dwarf *dwarf, uint64_t index)
{
    if (!dwarf || index >= dwarf->address_line_row_count) return NULL;
    return &dwarf->line_rows[dwarf->address_line_row_indices[index]];
}

uint64_t xx_dwarf_get_number_of_source_files(const xx_dwarf *dwarf)
{
    return dwarf ? dwarf->source_file_count : 0U;
}

const char *xx_dwarf_get_source_file(const xx_dwarf *dwarf, uint64_t index)
{
    return dwarf && index < dwarf->source_file_count ? dwarf->source_files[index] : NULL;
}

const xx_dwarf_line_row *xx_dwarf_find_line_row(const xx_dwarf *dwarf, uint64_t address, uint64_t address_bias)
{
    const xx_dwarf_line_row *best = NULL;
    uint64_t best_address = 0U;
    uint32_t index;
    if (!dwarf) return NULL;
    for (index = 0U; index < dwarf->line_row_count; ++index) {
        const xx_dwarf_line_row *row = &dwarf->line_rows[index];
        uint64_t relocated;
        if (row->address > UINT64_MAX - address_bias) continue;
        relocated = row->address + address_bias;
        if (!row->end_sequence && relocated <= address && (!best || relocated >= best_address)) {
            best = row;
            best_address = relocated;
        }
    }
    return best;
}

#include "xx_dwarf_import_private.inc"
