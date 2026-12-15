/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>

typedef struct {
    void    *codec_spec_info;   /* the `alac` atom, or the 24-byte config in it */
    uint32_t spec_info_len;
} esp_alac_dec_cfg_t;
