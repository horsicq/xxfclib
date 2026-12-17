/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_OODLE_NATIVE_H
#define XX_OODLE_NATIVE_H

#include <stddef.h>
#include <stdint.h>

/* Private hosted decoder. Uses separate caller-owned buffers, consumes the
 * entire encoded block and returns 1 only when it fills the output exactly. */
int xx_oodle_decode_exact(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size);

#endif
