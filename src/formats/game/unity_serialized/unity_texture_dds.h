/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Export a directly representable Unity Texture2D as a DDS surface. Object
 * framing follows AssetStudio's named Texture2D fields; DDS header fields
 * and flags follow the Microsoft DDS programming guide.
 */
#ifndef XX_UNITY_TEXTURE_DDS_H
#define XX_UNITY_TEXTURE_DDS_H

#include "../../../io/xx_io_policy.h"

typedef struct unity_dds_format {
    uint32_t id, bytes_per_unit, flags, fourcc, dxgi;
    uint32_t masks[4];
} unity_dds_format;

/* A byte unit is one pixel for RGB/Alpha/Luminance, or one 4x4 compressed
 * block for FourCC formats. No decompression or color conversion is needed. */
static const unity_dds_format unity_dds_formats[] = {
    {1, 1, 2, 0, 0, {0, 0, 0, 0xff}},                                      /* Alpha8 */
    {2, 2, 0x41, 0, 0, {0x0f00, 0x00f0, 0x000f, 0xf000}},                   /* ARGB4444 */
    {3, 3, 0x40, 0, 0, {0xff, 0xff00, 0xff0000, 0}},                         /* RGB24 */
    {4, 4, 0x41, 0, 0, {0xff, 0xff00, 0xff0000, 0xff000000}},                 /* RGBA32 */
    {5, 4, 0x41, 0, 0, {0xff00, 0xff0000, 0xff000000, 0xff}},                 /* ARGB32 */
    {7, 2, 0x40, 0, 0, {0xf800, 0x07e0, 0x001f, 0}},                         /* RGB565 */
    {10, 8, 4, 0x31545844U, 0, {0}},                                        /* BC1 / DXT1 */
    {12, 16, 4, 0x35545844U, 0, {0}},                                       /* BC3 / DXT5 */
    {13, 2, 0x41, 0, 0, {0xf000, 0x0f00, 0x00f0, 0x000f}},                  /* RGBA4444 */
    {14, 4, 0x41, 0, 0, {0xff0000, 0xff00, 0xff, 0xff000000}},                /* BGRA32 */
    {25, 16, 4, 0x30315844U, 98, {0}},                                      /* BC7 */
    {26, 8, 4, 0x30315844U, 80, {0}},                                       /* BC4 */
    {27, 16, 4, 0x30315844U, 83, {0}},                                      /* BC5 */
    {63, 1, 0x20000, 0, 0, {0xff, 0, 0, 0}},                                /* R8 */
};

typedef struct unity_dds_reader {
    Abstractformat *format;
    uint64_t base, size, pos;
    xx_pd_struct *pd;
} unity_dds_reader;

typedef struct unity_dds_member {
    uint64_t pixels;
    uint32_t pixel_bytes, header_bytes;
    bool streamed;
    uint8_t header[148];
} unity_dds_member;

static bool unity_dds_skip(unity_dds_reader *r, uint64_t n)
{
    if (n > r->size - r->pos) return false;
    r->pos += n;
    return true;
}

static bool unity_dds_get(unity_dds_reader *r, uint32_t *value)
{
    uint8_t raw[4];
    if ((r->pd && xx_pd_is_stopped(r->pd)) || !unity_dds_skip(r, sizeof(raw)) ||
        !pm_read(r->format, (int64_t)(r->base + r->pos - sizeof(raw)), raw, sizeof(raw))) return false;
    *value = xx_data_get_u32(raw, sizeof(raw), 0, false);
    return true;
}

static bool unity_dds_align(unity_dds_reader *r)
{
    return unity_dds_skip(r, (4U - (r->pos & 3U)) & 3U);
}

static bool unity_dds_skip_array(unity_dds_reader *r, uint32_t max)
{
    uint32_t length;
    return unity_dds_get(r, &length) && length <= max && unity_dds_skip(r, length) && unity_dds_align(r);
}

static xx_io_device *unity_dds_open_stream(Abstractformat *f, uint64_t offset, uint32_t bytes)
{
    const char *path = f->base_address == 0 ? xx_io_source_path(f->device) : NULL;
    char *sibling;
    xx_io_device *input;
    int64_t size;
    if (!path || offset > INT64_MAX) return NULL;
    sibling = xx_str_concat3(path, ".resS", "");
    if (!sibling) return NULL;
    input = xx_io_file_open_regular_ro(sibling);
    xx_str_free(sibling);
    if (!input) return NULL;
    size = xx_io_size(input);
    if (size >= 0 && offset <= (uint64_t)size && bytes <= (uint64_t)size - offset &&
        xx_io_seek64(input, (int64_t)offset, SEEK_SET) == 0) return input;
    xx_io_close(input);
    return NULL;
}

/* A StreamingInfo reference can name the selected file's predictable sidecar.
 * Its characters are only compared, so an archive-supplied path never reaches
 * the filesystem. Permit the plain leaf or the Unity archive URI spelling. */
static bool unity_dds_stream(unity_dds_reader *r, unsigned major, uint32_t bytes, uint64_t *offset)
{
    static const char prefix[] = "archive:/";
    const char *file = r->format->base_address == 0 ? xx_io_source_path(r->format->device) : NULL;
    const char *leaf = file, *p, *name;
    uint32_t lower, upper = 0, size, length;
    char reference[1024];
    size_t leaf_size, name_size;
    if (!file || !unity_dds_get(r, &lower) || (major >= 2020U && !unity_dds_get(r, &upper)) ||
        !unity_dds_get(r, &size) || size != bytes || !unity_dds_get(r, &length) || !length || length > sizeof(reference) ||
        !unity_dds_skip(r, length) || !pm_read(r->format, (int64_t)(r->base + r->pos - length), reference, length) ||
        !unity_dds_align(r) || r->pos != r->size) return false;
    for (p = file; *p; ++p) {
        if (*p == '/' || *p == '\\') leaf = p + 1U;
    }
    leaf_size = (size_t)(p - leaf);
    if (!leaf_size || leaf_size > sizeof(reference) - 5U) return false;
    for (p = leaf; *p; ++p) {
        if ((unsigned char)*p < 32U || *p == ':') return false;
    }
    name = reference;
    name_size = length;
    if (length >= sizeof(prefix) - 1U && !xx_rt_memcmp(reference, prefix, sizeof(prefix) - 1U)) {
        name += sizeof(prefix) - 1U;
        name_size -= sizeof(prefix) - 1U;
        if (name_size == leaf_size * 2U + 6U && name[leaf_size] == '/' && !xx_rt_memcmp(name, leaf, leaf_size)) {
            name += leaf_size + 1U;
            name_size -= leaf_size + 1U;
        }
    }
    if (name_size != leaf_size + 5U || xx_rt_memcmp(name, leaf, leaf_size) || xx_rt_memcmp(name + leaf_size, ".resS", 5U))
        return false;
    *offset = ((uint64_t)upper << 32U) | lower;
    return true;
}

static uint64_t unity_dds_mip(const unity_dds_format *format, uint32_t width, uint32_t height)
{
    if (format->fourcc) {
        width = (width + 3U) / 4U;
        height = (height + 3U) / 4U;
    }
    return (uint64_t)width * height * format->bytes_per_unit;
}

static bool unity_dds_layout(unity_dds_reader *r, unsigned major, unsigned minor, unity_dds_member *m)
{
    const unity_dds_format *format = NULL;
    uint32_t width, height, image_bytes, stripped = 0, id, mips, count, dimension, bytes, color_space, reserved;
    uint32_t w, h, flags = 0x1007U, caps = 0x1000U;
    uint64_t size = 0;
    size_t i;
    bool platform_blob = major > 2020U || (major == 2020U && minor >= 2U);
    bool mip_limit = major > 2022U || (major == 2022U && minor >= 2U);
    if (major < 2018U || (major == 2018U && minor < 2U) || major > 2023U) return false;

    /* Aligned name and Texture base: fallback format and its flags. */
    if (!unity_dds_skip_array(r, 4096U) || !unity_dds_skip(r, 8U) ||
        !unity_dds_get(r, &width) || !unity_dds_get(r, &height) || !unity_dds_get(r, &image_bytes) ||
        (major >= 2020U && !unity_dds_get(r, &stripped)) || !unity_dds_get(r, &id) || !unity_dds_get(r, &mips)) return false;
    if (!width || !height || width > 16384U || height > 16384U || !mips || mips > 15U || stripped) return false;
    /* IsReadable, optional pre-processing and mip-limit flags. The older
     * runtime layouts pack StreamingMipmaps in the same aligned word. */
    if (!unity_dds_skip(r, 4U) || (mip_limit && (!unity_dds_skip_array(r, 4096U) || !unity_dds_skip(r, 4U))) ||
        !unity_dds_skip(r, 4U) || !unity_dds_get(r, &count) || !unity_dds_get(r, &dimension) ||
        !unity_dds_skip(r, 28U) || !unity_dds_get(r, &color_space)) return false;
    if (count != 1U || dimension != 2U || color_space > 1U) return false;
    /* Nonempty platform blobs may specify platform-dependent swizzling. */
    if (platform_blob && (!unity_dds_get(r, &reserved) || reserved)) return false;
    if (!unity_dds_get(r, &bytes) || !image_bytes || (bytes && bytes != image_bytes)) return false;
    m->streamed = bytes == 0U;
    if (m->streamed) {
        bytes = image_bytes;
        if (!unity_dds_stream(r, major, bytes, &m->pixels)) return false;
    } else {
        m->pixels = r->base + r->pos;
        if (!unity_dds_skip(r, bytes)) return false;
    }
    /* Inline textures may omit StreamingInfo or include an empty one. */
    if (!m->streamed && r->pos != r->size) {
        if (!unity_dds_align(r)) return false;
        if (r->pos != r->size) {
            unsigned words = major >= 2020U ? 4U : 3U;
            if (r->size - r->pos != words * 4U) return false;
            for (i = 0; i < words; ++i)
                if (!unity_dds_get(r, &reserved) || reserved) return false;
        }
    }
    for (i = 0; i < sizeof(unity_dds_formats) / sizeof(*unity_dds_formats); ++i) {
        if (unity_dds_formats[i].id == id) { format = &unity_dds_formats[i]; break; }
    }
    if (!format) return false;
    w = width;
    h = height;
    for (i = 0; i < mips; ++i) {
        size += unity_dds_mip(format, w, h);
        if (i + 1U < mips && w == 1U && h == 1U) return false;
        if (w > 1U) w >>= 1U;
        if (h > 1U) h >>= 1U;
    }
    if (size != bytes) return false;
    m->pixel_bytes = bytes;
    m->header_bytes = format->dxgi ? 148U : 128U;
    xx_mem_zero(m->header, sizeof(m->header));
    xx_rt_memcpy(m->header, "DDS ", 4U);
    flags |= format->fourcc ? 0x80000U : 0x8U;
    if (mips > 1U) {
        flags |= 0x20000U;
        caps |= 0x400008U;
        xx_data_set_le32(m->header + 28U, mips);
    }
    xx_data_set_le32(m->header + 4U, 124U);
    xx_data_set_le32(m->header + 8U, flags);
    xx_data_set_le32(m->header + 12U, height);
    xx_data_set_le32(m->header + 16U, width);
    xx_data_set_le32(m->header + 20U, format->fourcc ? (uint32_t)unity_dds_mip(format, width, height) : width * format->bytes_per_unit);
    xx_data_set_le32(m->header + 76U, 32U);
    xx_data_set_le32(m->header + 80U, format->flags);
    xx_data_set_le32(m->header + 84U, format->fourcc);
    if (!format->fourcc) xx_data_set_le32(m->header + 88U, format->bytes_per_unit * 8U);
    for (i = 0; i < 4U; ++i) xx_data_set_le32(m->header + 92U + i * 4U, format->masks[i]);
    xx_data_set_le32(m->header + 108U, caps);
    if (format->dxgi) {
        /* In Unity ColorSpace, 0 denotes Gamma and 1 denotes Linear. */
        xx_data_set_le32(m->header + 128U, format->dxgi + (id == 25U && color_space == 0U ? 1U : 0U));
        xx_data_set_le32(m->header + 132U, 3U); /* Texture2D */
        xx_data_set_le32(m->header + 140U, 1U); /* array size */
    }
    return true;
}

static bool unity_dds_write(xx_io_device *output, const uint8_t *bytes, size_t size, xx_pd_struct *pd)
{
    while (output && size) {
        ssize_t n;
        if (pd && xx_pd_is_stopped(pd)) return false;
        n = xx_io_write(output, bytes, size);
        if (n <= 0 || (size_t)n > size) return false;
        bytes += n;
        size -= (size_t)n;
    }
    return true;
}

static bool unity_dds_read_all(Abstractformat *f, pm_member *item, xx_io_device *output, xx_pd_struct *pd)
{
    const unity_dds_member *m = (const unity_dds_member *)item->context;
    uint8_t buffer[8192];
    uint32_t done = 0;
    bool result = false;
    xx_io_device *input = m->streamed ? unity_dds_open_stream(f, m->pixels, m->pixel_bytes) : NULL;
    if ((m->streamed && !input) || !unity_dds_write(output, m->header, m->header_bytes, pd)) goto done;
    while (done < m->pixel_bytes) {
        size_t n = m->pixel_bytes - done;
        if (n > sizeof(buffer)) n = sizeof(buffer);
        if (pd && xx_pd_is_stopped(pd)) goto done;
        if (input) {
            ssize_t got = xx_io_read(input, buffer, n);
            if (got <= 0 || (size_t)got > n) goto done;
            n = (size_t)got;
        } else if (!pm_read(f, (int64_t)(m->pixels + done), buffer, n)) {
            goto done;
        }
        if (!unity_dds_write(output, buffer, n, pd)) goto done;
        done += (uint32_t)n;
    }
    result = true;
done:
    if (input) xx_io_close(input);
    return result;
}

/* A failed conversion is just a raw object; do not mutate it until the full
 * layout has been accepted. The caller supplies its original extent. */
static bool unity_dds_attach(Abstractformat *f, pm_member *m, uint64_t object_offset, uint64_t object_size,
                             bool be, unsigned engine_major, unsigned engine_minor, xx_pd_struct *pd)
{
    unity_dds_reader reader = {f, object_offset, object_size, 0, pd};
    unity_dds_member candidate, *owned;
    char *name;
    size_t length;
    if (be || !unity_dds_layout(&reader, engine_major, engine_minor, &candidate)) return false;
    if (candidate.streamed) {
        xx_io_device *input = unity_dds_open_stream(f, candidate.pixels, candidate.pixel_bytes);
        if (!input) return false;
        xx_io_close(input);
    }
    length = xx_rt_strlen(m->name);
    if (length < 4U || xx_rt_memcmp(m->name + length - 4U, ".bin", 4U)) return false;
    owned = (unity_dds_member *)xx_mem_alloc(sizeof(*owned));
    if (!owned) return false;
    name = xx_str_dup(m->name);
    if (!name) {
        xx_mem_free(owned);
        return false;
    }
    *owned = candidate;
    xx_rt_memcpy(name + length - 4U, ".dds", 4U);
    m->display_name = name;
    m->context = owned;
    m->free_context = xx_mem_free;
    m->read_all = unity_dds_read_all;
    if (!owned->streamed) {
        m->offset = f->base_address + (int64_t)owned->pixels;
        m->packed_size = owned->pixel_bytes;
    }
    m->size = (int64_t)owned->header_bytes + owned->pixel_bytes;
    return true;
}

#endif /* XX_UNITY_TEXTURE_DDS_H */
