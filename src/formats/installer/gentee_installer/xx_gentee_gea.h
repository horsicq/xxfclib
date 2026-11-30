/* SPDX-License-Identifier: MIT. Early GEA1 container; see spec.md. */
#ifndef XX_GENTEE_GEA_H
#define XX_GENTEE_GEA_H
#include <stdint.h>
#include <stddef.h>
typedef struct xx_gea_member_s
{
    char *name; /* Original single-byte name; caller applies its path policy. */
    uint32_t size, attributes;
    uint64_t filetime;
    size_t group;
} xx_gea_member;
typedef struct xx_gea_group_s
{
    uint32_t offset, packed, set_id;
    size_t first, count;
    int protected_group;
} xx_gea_group;
typedef struct xx_gea_archive_s
{
    const uint8_t *data;
    size_t length, gea, payload, end, data_start, data_size, moved;
    xx_gea_member *members;
    xx_gea_group *groups;
    size_t count, group_count;
    uint8_t *cache;
    size_t cached_group; /* group index + 1; zero means empty */
} xx_gea_archive;
/* Input remains owned by caller and must stay alive until close. */
xx_gea_archive *xx_gea_open(const uint8_t *data, size_t size);
void xx_gea_close(xx_gea_archive *archive);
void xx_gea_release(void *memory);
/* Decode and validate the complete solid group into private storage; return
 * only the requested member. No output is published for a failed group.
 * Caller frees successful output with xx_mem_free (free in standalone mode). */
int xx_gea_extract(xx_gea_archive *archive, size_t member, uint8_t **output, size_t *size);
#endif
