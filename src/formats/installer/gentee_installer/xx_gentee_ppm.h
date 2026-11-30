/* SPDX-License-Identifier: MIT */
#ifndef XX_GENTEE_PPM_H
#define XX_GENTEE_PPM_H
#include <stdint.h>
#include <stddef.h>
typedef struct xx_gentee_ppm_s xx_gentee_ppm;
xx_gentee_ppm *xx_gentee_ppm_create(void);
void xx_gentee_ppm_stop(xx_gentee_ppm *model);
void xx_gentee_ppm_free(xx_gentee_ppm *model);
int xx_gentee_ppm_start(xx_gentee_ppm *model, unsigned mem_mb);
int xx_gentee_ppm_error(const xx_gentee_ppm *model);
/* Decode to private storage. Only a successful return publishes decoded/used.
 * An error poisons the model; free it before processing another stream. */
int xx_gentee_ppm_decode(xx_gentee_ppm *model, const uint8_t *src, size_t packed, unsigned order, uint8_t *out, size_t capacity, size_t *decoded, size_t *used);
#endif
