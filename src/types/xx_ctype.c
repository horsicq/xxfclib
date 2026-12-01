/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * xx_ctype: a format-neutral database of C/C++ type records (see the header).
 */
#include "xxfclib/types/xx_ctype.h"

#include <string.h>
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/memory/xx_mem_array.h"
void xx_ctype_db_init(xx_ctype_db *db)
{
    if (!db) {
        return;
    }

    memset(db, 0, sizeof(*db));
    xx_arena_init(&db->arena);
}

void xx_ctype_db_free(xx_ctype_db *db)
{
    if (!db) {
        return;
    }

    xx_mem_free(db->items);
    xx_arena_free(&db->arena);
    memset(db, 0, sizeof(*db));
}

bool xx_ctype_db_reserve(xx_ctype_db *db, size_t capacity)
{
    xx_ctype_type *grown;
    if (!db || db->arena.failed) {
        return false;
    }
    if (capacity <= db->capacity) {
        return true;
    }
    grown = (xx_ctype_type *)xx_mem_realloc_array(db->items, capacity, sizeof(*grown));
    if (!grown) {
        db->arena.failed = true;
        return false;
    }
    db->items = grown;
    db->capacity = capacity;
    return true;
}

xx_ctype_type *xx_ctype_add_type(xx_ctype_db *db, uint32_t id)
{
    xx_ctype_type *items;

    if (!db || db->arena.failed) {
        return NULL;
    }

    if ((db->count) && (db->items[db->count - 1].id >= id)) {
        return NULL; /* ids are added in ascending order, a repeat or a step back */
    }

    if (db->count == db->capacity) {
        size_t capacity;

        if (db->capacity > SIZE_MAX / 2) {
            db->arena.failed = true;
            return NULL;
        }

        capacity = db->capacity ? db->capacity * 2 : 4096;
        if (!xx_ctype_db_reserve(db, capacity)) {
            return NULL;
        }
    }

    items = db->items;
    memset(&items[db->count], 0, sizeof(items[db->count]));
    items[db->count].is_valid = true;
    items[db->count].id = id;

    if (db->count == 0) {
        db->min_id = id;
    }

    db->max_id = id;
    db->count++;
    db->dense = ((uint64_t)db->max_id - db->min_id + 1) == (uint64_t)db->count;

    return &items[db->count - 1];
}

xx_ctype_type xx_ctype_get(const xx_ctype_db *db, uint32_t id)
{
    xx_ctype_type result;
    const xx_ctype_type *found = xx_ctype_find(db, id);

    memset(&result, 0, sizeof(result));

    return found ? *found : result;
}

const xx_ctype_type *xx_ctype_find(const xx_ctype_db *db, uint32_t id)
{
    if (!db) {
        return NULL;
    }

    if (db->dense) {
        if ((id >= db->min_id) && (id <= db->max_id)) {
            return &db->items[id - db->min_id];
        }

        return NULL;
    }

    {
        size_t low = 0;
        size_t high = db->count;

        while (low < high) {
            size_t middle = low + (high - low) / 2;

            if (db->items[middle].id < id) {
                low = middle + 1;
            } else {
                high = middle;
            }
        }

        if ((low < db->count) && (db->items[low].id == id)) {
            return &db->items[low];
        }
    }

    return NULL;
}

size_t xx_ctype_db_count(const xx_ctype_db *db)
{
    return db ? db->count : 0;
}

const xx_ctype_type *xx_ctype_db_at(const xx_ctype_db *db, size_t index)
{
    if ((!db) || (index >= db->count)) {
        return NULL;
    }

    return &db->items[index];
}

char *xx_ctype_strdup(xx_ctype_db *db, const char *text)
{
    if ((!db) || (!text)) {
        return NULL;
    }

    return xx_arena_strdup(&db->arena, text);
}

uint32_t *xx_ctype_copy_args(xx_ctype_db *db, const uint32_t *args, size_t count)
{
    uint32_t *copy;

    if ((!db) || (!count) || (!args)) {
        return NULL;
    }

    copy = (uint32_t *)xx_arena_alloc_array(&db->arena, count, sizeof(uint32_t));

    if (!copy) {
        return NULL;
    }

    memcpy(copy, args, count * sizeof(uint32_t));

    return copy;
}

xx_ctype_field *xx_ctype_copy_fields(xx_ctype_db *db, const xx_ctype_field *fields, size_t count)
{
    xx_ctype_field *copy;

    if ((!db) || (!count) || (!fields)) {
        return NULL;
    }

    copy = (xx_ctype_field *)xx_arena_alloc_array(&db->arena, count, sizeof(xx_ctype_field));

    if (!copy) {
        return NULL;
    }

    memcpy(copy, fields, count * sizeof(xx_ctype_field));

    return copy;
}

xx_ctype_method *xx_ctype_copy_methods(xx_ctype_db *db, const xx_ctype_method *methods, size_t count)
{
    xx_ctype_method *copy;

    if ((!db) || (!count) || (!methods)) {
        return NULL;
    }

    copy = (xx_ctype_method *)xx_arena_alloc_array(&db->arena, count, sizeof(xx_ctype_method));

    if (!copy) {
        return NULL;
    }

    memcpy(copy, methods, count * sizeof(xx_ctype_method));

    return copy;
}

bool xx_ctype_is_primitive(const xx_ctype_db *db, uint32_t id)
{
    xx_ctype_type type = xx_ctype_get(db, id);

    return type.is_valid && (type.kind == XX_CTYPE_PRIMITIVE);
}

xx_ctype_field_list xx_ctype_get_fields(const xx_ctype_type *type)
{
    xx_ctype_field_list result = {NULL, 0};

    if (type) {
        result = type->fields;
    }

    return result;
}

xx_ctype_u32_list xx_ctype_get_args(const xx_ctype_type *type)
{
    xx_ctype_u32_list result = {NULL, 0};

    if (type) {
        result.items = type->args;
        result.count = type->arg_count;
    }

    return result;
}
