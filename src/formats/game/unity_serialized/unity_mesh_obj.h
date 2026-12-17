/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Unity runtime Mesh / VertexData layouts as documented by AssetStudio.
 * Export directly stored and quantized triangle meshes as Wavefront OBJ.
 */
#ifndef XX_UNITY_MESH_OBJ_H
#define XX_UNITY_MESH_OBJ_H

#include "unity_stream.h"

#define UNITY_OBJ_LIMIT ((size_t)32U * 1024U * 1024U)
#define UNITY_OBJ_MAX_VERTICES 262144U
#define UNITY_OBJ_MAX_CHANNELS 32U
#define UNITY_OBJ_MAX_STREAMS 32U

typedef struct unity_obj_reader {
    const uint8_t *bytes;
    size_t size, pos;
    bool be;
} unity_obj_reader;

typedef struct unity_obj_channel {
    unsigned stream, offset, format, dimensions, width;
} unity_obj_channel;

typedef struct unity_obj_packed {
    const uint8_t *bytes;
    uint32_t count;
    unsigned bits;
    double start, step;
} unity_obj_packed;

typedef struct unity_obj_mesh {
    const uint8_t *subs, *indices, *vertices;
    uint32_t sub_count, index_bytes, vertex_count, vertex_bytes;
    unsigned index_width, channel_count;
    unsigned uv_dimensions;
    bool be, compressed;
    uint64_t stream_offset;
    unity_obj_packed points, uvs, normals, signs, triangles;
    unity_obj_channel channels[UNITY_OBJ_MAX_CHANNELS];
    uint64_t stride[UNITY_OBJ_MAX_STREAMS], start[UNITY_OBJ_MAX_STREAMS];
} unity_obj_mesh;

typedef struct unity_obj_text {
    char *bytes;
    size_t used, capacity, budget;
} unity_obj_text;

static const uint8_t *unity_obj_take(unity_obj_reader *r, uint64_t amount)
{
    const uint8_t *slice = r->bytes + r->pos;
    if (amount > r->size - r->pos) return NULL;
    r->pos += (size_t)amount;
    return slice;
}

static bool unity_obj_word(unity_obj_reader *r, uint32_t *value)
{
    const uint8_t *p = unity_obj_take(r, 4U);
    if (!p) return false;
    *value = xx_data_get_u32(p, 4U, 0, r->be);
    return true;
}

static bool unity_obj_array(unity_obj_reader *r, unsigned item_size)
{
    uint32_t count;
    return unity_obj_word(r, &count) && unity_obj_take(r, (uint64_t)count * item_size);
}

static bool unity_obj_align(unity_obj_reader *r)
{
    return unity_obj_take(r, (4U - (r->pos & 3U)) & 3U) != NULL;
}

static bool unity_obj_name(unity_obj_reader *r)
{
    uint32_t length;
    return unity_obj_word(r, &length) && length <= 4096U && unity_obj_take(r, length) && unity_obj_align(r);
}

static bool unity_obj_float(uint32_t bits, double *value)
{
    float number;
    if ((bits & 0x7f800000U) == 0x7f800000U) return false;
    xx_rt_memcpy(&number, &bits, sizeof(number));
    *value = number;
    return true;
}

static bool unity_obj_packed_vector(unity_obj_reader *r, bool floating, unity_obj_packed *v)
{
    const uint8_t *bits;
    uint32_t count, size, range_bits = 0, start_bits = 0;
    double range = 0, start = 0;
    const uint8_t *data;
    if (!unity_obj_word(r, &count) || (floating && (!unity_obj_word(r, &range_bits) || !unity_obj_word(r, &start_bits))) ||
        !unity_obj_word(r, &size)) return false;
    data = unity_obj_take(r, size);
    if (!data || !unity_obj_align(r) || !(bits = unity_obj_take(r, 1U)) || *bits > 32U ||
        (uint64_t)count * *bits > (uint64_t)size * 8U || !unity_obj_align(r)) return false;
    if (!v) return true;
    if (floating && count && (!unity_obj_float(range_bits, &range) || range < 0 || !unity_obj_float(start_bits, &start))) return false;
    v->bytes = data;
    v->count = count;
    v->bits = *bits;
    v->start = start;
    v->step = *bits ? range / (double)((UINT64_C(1) << *bits) - 1U) : 0;
    return true;
}

static bool unity_obj_packed_mesh(unity_obj_reader *r, unity_obj_mesh *m, uint32_t *uv_info)
{
    return unity_obj_packed_vector(r, true, &m->points) && unity_obj_packed_vector(r, true, &m->uvs) &&
           unity_obj_packed_vector(r, true, &m->normals) && unity_obj_packed_vector(r, true, NULL) && /* tangents */
           unity_obj_packed_vector(r, false, NULL) && /* bone weights */
           unity_obj_packed_vector(r, false, &m->signs) && unity_obj_packed_vector(r, false, NULL) && /* tangent signs */
           unity_obj_packed_vector(r, true, NULL) && unity_obj_packed_vector(r, false, NULL) && /* colors, bone indices */
           unity_obj_packed_vector(r, false, &m->triangles) && unity_obj_word(r, uv_info);
}

static bool unity_obj_compressed(unity_obj_reader *r, unity_obj_mesh *m)
{
    uint32_t uv_info, channel;
    uint64_t uv_values = 0;
    if (!unity_obj_packed_mesh(r, m, &uv_info)) return false;
    if (m->points.count % 3U || !m->points.count || m->points.count / 3U > UNITY_OBJ_MAX_VERTICES || !m->triangles.count ||
        m->triangles.count > UNITY_OBJ_LIMIT / m->index_width) return false;
    m->vertex_count = m->points.count / 3U;
    if (m->normals.count && (m->normals.count != m->vertex_count * 2U || m->signs.count != m->vertex_count)) return false;
    if (m->uvs.count) {
        if (uv_info) {
            for (channel = 0; channel < 8U; ++channel) {
                unsigned desc = (uv_info >> (channel * 4U)) & 15U;
                unsigned dims = desc & 4U ? (desc & 3U) + 1U : 0;
                uv_values += (uint64_t)dims * m->vertex_count;
                if (!channel) m->uv_dimensions = dims;
            }
            if (uv_values != m->uvs.count) return false;
        } else {
            if (m->uvs.count != m->vertex_count * 2U && m->uvs.count != m->vertex_count * 4U) return false;
            m->uv_dimensions = 2U;
        }
    }
    m->channel_count = 5U;
    m->channels[0].dimensions = 3U;
    m->channels[1].dimensions = m->normals.count ? 3U : 0U;
    m->channels[4].dimensions = m->uv_dimensions >= 2U ? 2U : 0U;
    m->index_bytes = m->triangles.count * m->index_width;
    return true;
}

static bool unity_obj_stream(Abstractformat *f, unity_obj_reader *r, unity_obj_mesh *m, unsigned major, unsigned minor)
{
    uint32_t uv_info, length;
    size_t offset_bytes = major >= 2020U ? 8U : 4U;
    bool cooking_options = major > 2022U || (major == 2022U && minor >= 1U);
    const uint8_t *offset, *name;
    if (!unity_obj_align(r) || !unity_obj_packed_mesh(r, m, &uv_info) ||
        m->points.count || m->uvs.count || m->normals.count || m->triangles.count ||
        !unity_obj_take(r, cooking_options ? 32U : 28U) || /* AABB, usage flags and cooking options */
        !unity_obj_array(r, 1U) || !unity_obj_align(r) || /* convex collision data */
        !unity_obj_array(r, 1U) || !unity_obj_align(r) || /* triangle collision data */
        !unity_obj_take(r, 8U) || !(offset = unity_obj_take(r, offset_bytes)) || /* mesh metrics and stream offset */
        !unity_obj_word(r, &m->vertex_bytes) || !m->vertex_bytes || m->vertex_bytes > UNITY_OBJ_LIMIT - r->size ||
        !unity_obj_word(r, &length) || length > UNITY_STREAM_MAX_NAME || !(name = unity_obj_take(r, length)) ||
        !unity_obj_align(r) || r->pos != r->size || !unity_stream_matches(f, name, length)) return false;
    m->stream_offset = offset_bytes == 8U ? xx_data_get_u64(offset, offset_bytes, 0, r->be) :
                                           xx_data_get_u32(offset, offset_bytes, 0, r->be);
    return true;
}

static bool unity_obj_parse(Abstractformat *f, unity_obj_reader *r, unity_obj_mesh *m, unsigned major, unsigned minor, xx_pd_struct *pd)
{
    static const uint8_t widths[] = {4, 2, 1, 1, 2, 2, 1, 1, 2, 2, 4, 4};
    const uint8_t *p;
    uint32_t shapes, index_format, channels, i;
    uint64_t offset = 0;
    m->be = r->be;
    if (!unity_obj_name(r) || !unity_obj_word(r, &m->sub_count) || !m->sub_count || m->sub_count > 4096U) return false;
    m->subs = unity_obj_take(r, (uint64_t)m->sub_count * 48U);
    if (!m->subs || !unity_obj_array(r, 40U) || !unity_obj_array(r, 12U) || !unity_obj_word(r, &shapes) || shapes > 65536U) return false;
    for (i = 0; i < shapes; ++i)
        if (stop(pd) || !unity_obj_name(r) || !unity_obj_take(r, 12U)) return false;
    /* Blend weights, bind poses and bone metadata are not needed for OBJ. */
    if (!unity_obj_array(r, 4U) || !unity_obj_array(r, 64U) || !unity_obj_array(r, 4U) || !unity_obj_take(r, 4U) ||
        !unity_obj_array(r, 24U) || !unity_obj_array(r, 4U)) return false;
    p = unity_obj_take(r, 4U);
    if (!p || p[0] > 3U || !unity_obj_word(r, &index_format) || index_format > 1U || !unity_obj_word(r, &m->index_bytes)) return false;
    m->compressed = p[0] != 0U;
    m->index_width = index_format ? 4U : 2U;
    m->indices = unity_obj_take(r, m->index_bytes);
    if (!m->indices || m->index_bytes % m->index_width || !unity_obj_align(r) || !unity_obj_word(r, &m->vertex_count) ||
        m->vertex_count > UNITY_OBJ_MAX_VERTICES || !unity_obj_word(r, &channels) || channels > UNITY_OBJ_MAX_CHANNELS) return false;
    if (m->compressed) {
        if (!unity_obj_take(r, (uint64_t)channels * 4U) || !unity_obj_array(r, 1U) || !unity_obj_align(r)) return false;
        return unity_obj_compressed(r, m);
    }
    if (!m->index_bytes || !m->vertex_count || !channels) return false;
    m->channel_count = channels;
    for (i = 0; i < channels; ++i) {
        unity_obj_channel *ch = &m->channels[i];
        p = unity_obj_take(r, 4U);
        if (!p) return false;
        ch->dimensions = p[3] & 15U;
        if (!ch->dimensions) continue;
        if (p[0] >= UNITY_OBJ_MAX_STREAMS || p[2] >= sizeof(widths) || ch->dimensions > 4U) return false;
        ch->stream = p[0];
        ch->offset = p[1];
        ch->format = p[2];
        ch->width = widths[p[2]];
        m->stride[ch->stream] += ch->width * ch->dimensions;
    }
    if (!unity_obj_word(r, &m->vertex_bytes)) return false;
    if (m->vertex_bytes) {
        m->vertices = unity_obj_take(r, m->vertex_bytes);
        if (!m->vertices) return false;
    } else if (!unity_obj_stream(f, r, m, major, minor)) {
        return false;
    }
    for (i = 0; i < UNITY_OBJ_MAX_STREAMS; ++i) {
        uint64_t length = m->stride[i] * m->vertex_count;
        if (length && (offset > m->vertex_bytes || length > m->vertex_bytes - offset)) return false;
        m->start[i] = offset;
        offset += (length + 15U) & ~(uint64_t)15U;
    }
    if (!m->vertices && m->vertex_bytes > offset) return false;
    for (i = 0; i < channels; ++i) {
        const unity_obj_channel *ch = &m->channels[i];
        unsigned j, end;
        if (!ch->dimensions) continue;
        end = ch->offset + ch->width * ch->dimensions;
        if (end > m->stride[ch->stream]) return false;
        for (j = 0; j < i; ++j) {
            const unity_obj_channel *other = &m->channels[j];
            if (other->dimensions && ch->stream == other->stream && other->offset < end &&
                ch->offset < other->offset + other->width * other->dimensions) return false;
        }
    }
    return true;
}

static uint8_t *unity_obj_load_vertices(Abstractformat *f, const unity_obj_mesh *mesh, xx_pd_struct *pd)
{
    xx_io_device *input = unity_stream_open(f, mesh->stream_offset, mesh->vertex_bytes);
    uint8_t *vertices = NULL;
    size_t done = 0;
    if (!input) return NULL;
    vertices = (uint8_t *)xx_mem_alloc(mesh->vertex_bytes);
    if (vertices) {
        while (done < mesh->vertex_bytes && !stop(pd)) {
            size_t n = mesh->vertex_bytes - done;
            ssize_t got;
            if (n > 8192U) n = 8192U;
            got = xx_io_read(input, vertices + done, n);
            if (got <= 0 || (size_t)got > n) break;
            done += (size_t)got;
        }
    }
    xx_io_close(input);
    if (done == mesh->vertex_bytes) return vertices;
    xx_mem_free(vertices);
    return NULL;
}

static bool unity_obj_component(const uint8_t *p, unsigned format, bool be, double *value)
{
    uint16_t bits16;
    uint32_t exponent, fraction;
    switch (format) {
        case 0: return unity_obj_float(xx_data_get_u32(p, 4U, 0, be), value);
        case 1:
            bits16 = xx_data_get_u16(p, 2U, 0, be);
            exponent = (bits16 >> 10U) & 31U;
            fraction = bits16 & 1023U;
            if (exponent != 0U)
                return unity_obj_float(((uint32_t)(bits16 & 0x8000U) << 16U) |
                                       ((exponent + 112U) << 23U) | (fraction << 13U), value);
            *value = (bits16 & 0x8000U ? -(double)fraction : (double)fraction) / 16777216.0;
            return true;
        case 2: *value = p[0] / 255.0; return true;
        case 3: *value = p[0] == 128U ? -1.0 : (p[0] < 128U ? (int)p[0] : (int)p[0] - 256) / 127.0; return true;
        case 4: *value = xx_data_get_u16(p, 2U, 0, be) / 65535.0; return true;
        case 5:
            bits16 = xx_data_get_u16(p, 2U, 0, be);
            *value = bits16 == 32768U ? -1.0 : (bits16 < 32768U ? (int)bits16 : (int)bits16 - 65536) / 32767.0;
            return true;
        default: return false;
    }
}

/* Bits are least-significant-first even in big-endian metadata. Input extent
 * and count were checked together; callers check channel and triangle spans. */
static uint32_t unity_obj_bits(const unity_obj_packed *v, uint32_t i)
{
    uint64_t bit = (uint64_t)i * v->bits, value = 0;
    unsigned shift = (unsigned)(bit & 7U), n = (shift + v->bits + 7U) / 8U, j;
    if (!v->bits) return 0;
    for (j = 0; j < n; ++j) value |= (uint64_t)v->bytes[(size_t)(bit / 8U) + j] << (8U * j);
    return (uint32_t)((value >> shift) & ((UINT64_C(1) << v->bits) - 1U));
}

static double unity_obj_value(const unity_obj_packed *v, uint32_t i)
{
    return v->start + v->step * unity_obj_bits(v, i);
}

static bool unity_obj_packed_vertex(const unity_obj_mesh *m, unsigned channel, uint32_t i, double *v)
{
    unsigned j;
    if (!channel) {
        for (j = 0; j < 3U; ++j) v[j] = unity_obj_value(&m->points, i * 3U + j);
    } else if (channel == 4U) {
        for (j = 0; j < 2U; ++j) v[j] = unity_obj_value(&m->uvs, i * m->uv_dimensions + j);
    } else {
        double x = unity_obj_value(&m->normals, i * 2U), y = unity_obj_value(&m->normals, i * 2U + 1U);
        double radius = x * x + y * y;
        uint32_t sign = unity_obj_bits(&m->signs, i);
        if (sign > 1U) return false;
        if (radius > 1.0) {
            double length = xx_rt_sqrt(radius);
            x /= length;
            y /= length;
            v[2] = 0;
        } else {
            double z = xx_rt_sqrt(1.0 - radius);
            v[2] = z == 0.0 || sign ? z : -z;
        }
        v[0] = x;
        v[1] = y;
    }
    return true;
}

static bool unity_obj_append(unity_obj_text *text, const char *line, int length, size_t line_capacity)
{
    size_t end;
    if (length <= 0 || (size_t)length >= line_capacity || (size_t)length > text->budget - text->used) return false;
    end = text->used + (size_t)length;
    if (end > text->capacity) {
        size_t grow = text->capacity ? text->capacity * 2U : 4096U;
        char *next;
        if (grow < end) grow = end;
        if (grow > text->budget) grow = text->budget;
        next = (char *)xx_mem_realloc(text->bytes, grow);
        if (!next) return false;
        text->bytes = next;
        text->capacity = grow;
    }
    xx_rt_memcpy(text->bytes + text->used, line, (size_t)length);
    text->used = end;
    return true;
}

static bool unity_obj_vertices(const unity_obj_mesh *m, unsigned index, unsigned dim, const char *tag, unity_obj_text *out, xx_pd_struct *pd)
{
    const unity_obj_channel *ch = &m->channels[index];
    uint32_t i;
    if (ch->dimensions < dim) return false;
    for (i = 0; i < m->vertex_count; ++i) {
        double v[3];
        char line[128];
        int n;
        if ((i & 255U) == 0 && stop(pd)) return false;
        if (m->compressed) {
            if (!unity_obj_packed_vertex(m, index, i, v)) return false;
        } else {
            const uint8_t *p = m->vertices + m->start[ch->stream] + (uint64_t)i * m->stride[ch->stream] + ch->offset;
            unsigned j;
            for (j = 0; j < dim; ++j)
                if (!unity_obj_component(p + j * ch->width, ch->format, m->be, &v[j])) return false;
        }
        if (dim == 3U) n = xx_rt_snprintf(line, sizeof(line), "%s %.9g %.9g %.9g\n", tag, v[0] == 0 ? 0.0 : -v[0], v[1], v[2]);
        else n = xx_rt_snprintf(line, sizeof(line), "%s %.9g %.9g\n", tag, v[0], v[1]);
        if (!unity_obj_append(out, line, n, sizeof(line))) return false;
    }
    return true;
}

static bool unity_obj_faces(const unity_obj_mesh *m, unsigned index, bool uv, bool normals, unity_obj_text *out, xx_pd_struct *pd)
{
    const uint8_t *sub = m->subs + (size_t)index * 48U;
    uint32_t first = xx_data_get_u32(sub, 4U, 0, m->be);
    uint32_t count = xx_data_get_u32(sub + 4U, 4U, 0, m->be);
    uint32_t topology = xx_data_get_u32(sub + 8U, 4U, 0, m->be);
    uint32_t base = xx_data_get_u32(sub + 12U, 4U, 0, m->be), t;
    char line[128];
    int n;
    if (!count) return true;
    if (topology || count % 3U || first % m->index_width || first > m->index_bytes ||
        (uint64_t)count * m->index_width > m->index_bytes - first) return false;
    n = xx_rt_snprintf(line, sizeof(line), "g submesh_%u\n", index);
    if (!unity_obj_append(out, line, n, sizeof(line))) return false;
    for (t = 0; t < count; t += 3U) {
        unsigned v[3], j;
        if ((t & 255U) == 0 && stop(pd)) return false;
        /* Reflection in X changes handedness; reverse each face winding. */
        for (j = 0; j < 3U; ++j) {
            uint32_t raw;
            if (m->compressed) {
                raw = unity_obj_bits(&m->triangles, first / m->index_width + t + 2U - j);
                if (m->index_width == 2U && raw > UINT16_MAX) return false;
            } else {
                const uint8_t *p = m->indices + first + (size_t)(t + 2U - j) * m->index_width;
                raw = m->index_width == 4U ? xx_data_get_u32(p, 4U, 0, m->be) : xx_data_get_u16(p, 2U, 0, m->be);
            }
            if ((uint64_t)raw + base >= m->vertex_count) return false;
            v[j] = raw + base + 1U;
        }
        if (uv && normals) n = xx_rt_snprintf(line, sizeof(line), "f %u/%u/%u %u/%u/%u %u/%u/%u\n", v[0], v[0], v[0], v[1], v[1], v[1], v[2], v[2], v[2]);
        else if (uv) n = xx_rt_snprintf(line, sizeof(line), "f %u/%u %u/%u %u/%u\n", v[0], v[0], v[1], v[1], v[2], v[2]);
        else if (normals) n = xx_rt_snprintf(line, sizeof(line), "f %u//%u %u//%u %u//%u\n", v[0], v[0], v[1], v[1], v[2], v[2]);
        else n = xx_rt_snprintf(line, sizeof(line), "f %u %u %u\n", v[0], v[1], v[2]);
        if (!unity_obj_append(out, line, n, sizeof(line))) return false;
    }
    return true;
}

static bool unity_obj_attach(Abstractformat *f, pm_member *member, bool be, unsigned engine_major, unsigned engine_minor,
                             size_t remaining_output_budget, xx_pd_struct *pd)
{
    unity_obj_reader r;
    unity_obj_mesh mesh;
    unity_obj_text out = {0};
    uint8_t *object = NULL, *vertices = NULL;
    char *name = NULL;
    size_t length, before;
    unsigned i;
    bool normals, uv, ok = false;
    if (engine_major < 2019U || engine_major > 2023U || member->size <= 0 || member->size > (int64_t)UNITY_OBJ_LIMIT ||
        !remaining_output_budget || stop(pd)) return false;
    length = xx_rt_strlen(member->name);
    if (length < 4U || xx_rt_memcmp(member->name + length - 4U, ".bin", 4U)) return false;
    r.size = (size_t)member->size;
    object = (uint8_t *)xx_mem_alloc(r.size);
    if (!object || !pm_read(f, member->offset - f->base_address, object, r.size)) goto done;
    r.bytes = object;
    r.pos = 0;
    r.be = be;
    xx_mem_zero(&mesh, sizeof(mesh));
    if (!unity_obj_parse(f, &r, &mesh, engine_major, engine_minor, pd)) goto done;
    if (!mesh.compressed && !mesh.vertices) {
        vertices = unity_obj_load_vertices(f, &mesh, pd);
        if (!vertices) goto done;
        mesh.vertices = vertices;
    }
    normals = mesh.channel_count >= 2U && mesh.channels[1].dimensions;
    uv = mesh.channel_count >= 5U && mesh.channels[4].dimensions;
    out.budget = remaining_output_budget < UNITY_OBJ_LIMIT ? remaining_output_budget : UNITY_OBJ_LIMIT;
    if (!unity_obj_vertices(&mesh, 0, 3U, "v", &out, pd) || (uv && !unity_obj_vertices(&mesh, 4U, 2U, "vt", &out, pd)) ||
        (normals && !unity_obj_vertices(&mesh, 1U, 3U, "vn", &out, pd))) goto done;
    before = out.used;
    for (i = 0; i < mesh.sub_count; ++i)
        if (stop(pd) || !unity_obj_faces(&mesh, i, uv, normals, &out, pd)) goto done;
    if (out.used == before) goto done;
    if (out.used != out.capacity) {
        /* The caller budgets retained bytes, not the builder's spare capacity. */
        char *exact = (char *)xx_mem_realloc(out.bytes, out.used);
        if (!exact) goto done;
        out.bytes = exact;
    }
    name = xx_str_dup(member->name);
    if (!name) goto done;
    xx_rt_memcpy(name + length - 4U, ".obj", 4U);
    member->display_name = name;
    member->memory = (uint8_t *)out.bytes;
    member->size = (int64_t)out.used;
    ok = true;
done:
    if (!ok) xx_mem_free(out.bytes);
    xx_mem_free(vertices);
    xx_mem_free(object);
    return ok;
}

/* A runtime MeshFilter consists of its GameObject and Mesh PPtrs. A local
 * Mesh reference can reuse an OBJ that was generated for the original object. */
static bool unity_obj_filter(Abstractformat *f, pm_stream *stream, const uint64_t *ids, const uint32_t *classes,
                             pm_member *member, bool be, size_t budget)
{
    uint8_t refs[24];
    uint64_t mesh_id;
    size_t i, length;
    const pm_member *mesh;
    uint8_t *copy;
    char *name;
    if (member->size != (int64_t)sizeof(refs) || !pm_read(f, member->offset - f->base_address, refs, sizeof(refs)) ||
        xx_data_get_u32(refs + 12U, 4U, 0, be) || !(mesh_id = xx_data_get_u64(refs + 16U, 8U, 0, be))) return false;
    for (i = 0; i < stream->count; ++i)
        if (ids[i] == mesh_id) break;
    if (i == stream->count || classes[i] != 43U) return false;
    mesh = &stream->items[i];
    if (!mesh->memory || !mesh->display_name || mesh->size <= 0 || (uint64_t)mesh->size > budget) return false;
    name = xx_str_dup(member->name);
    copy = (uint8_t *)xx_mem_alloc((size_t)mesh->size);
    if (!name || !copy) {
        xx_mem_free(name);
        xx_mem_free(copy);
        return false;
    }
    length = xx_rt_strlen(name);
    xx_rt_memcpy(name + length - 4U, ".obj", 4U);
    xx_rt_memcpy(copy, mesh->memory, (size_t)mesh->size);
    member->display_name = name;
    member->memory = copy;
    member->size = mesh->size;
    return true;
}

#endif /* XX_UNITY_MESH_OBJ_H */
