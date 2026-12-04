/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_ELF_STATUS_PRIVATE_H
#define XX_ELF_STATUS_PRIVATE_H
/* Private to xxfclib (not exported): xx_elf_handle_base_info with an optional
 * out_of_memory flag, used by xx_dwarf to tell allocation failure from bad input. */
#include "xxfclib/formats/executable/elf/xx_elf.h"
#include <stdbool.h>
bool xx_elf_handle_base_info_status(Abstractformat *format, xx_pd_struct *pd, bool *out_of_memory);
#endif
