/*
 * esp_audio_simple_dec.h -- the part of esp_audio_codec's interface that
 * ../m5tab5/main/decoder.c (and netdec.c) calls, answered by libavcodec
 * in simple_dec_av.c.
 *
 * esp_audio_codec is a binary for Espressif's chips, licensed for them
 * alone, so nothing of it is here. This is written from how decoder.c
 * uses it: the names it calls, and the fields it fills and reads.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ESP_AUDIO_ERR_OK              = 0,
    ESP_AUDIO_ERR_FAIL            = -1,
    ESP_AUDIO_ERR_MEM_LACK        = -2,
    ESP_AUDIO_ERR_NOT_SUPPORT     = -3,
    ESP_AUDIO_ERR_BUFF_NOT_ENOUGH = -4,
} esp_audio_err_t;

typedef enum {
    ESP_AUDIO_SIMPLE_DEC_TYPE_NONE = 0,
    ESP_AUDIO_SIMPLE_DEC_TYPE_AAC,      /* ADTS */
    ESP_AUDIO_SIMPLE_DEC_TYPE_ALAC,     /* one frame a call, cookie in dec_cfg */
    ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC,
    ESP_AUDIO_SIMPLE_DEC_TYPE_M4A,      /* refused: see simple_dec_av.c */
    ESP_AUDIO_SIMPLE_DEC_TYPE_OGG,      /* Vorbis, Opus or FLAC in it */
    ESP_AUDIO_SIMPLE_DEC_TYPE_TS,       /* ADTS AAC in it */
    ESP_AUDIO_SIMPLE_DEC_TYPE_WAV,      /* integer PCM */
} esp_audio_simple_dec_type_t;

typedef void *esp_audio_simple_dec_handle_t;

typedef struct {
    esp_audio_simple_dec_type_t dec_type;
    void *dec_cfg;                      /* esp_alac_dec_cfg_t, for ALAC */
    int   cfg_size;
    bool  use_frame_dec;                /* the buffer is exactly one frame */
} esp_audio_simple_dec_cfg_t;

typedef struct {
    uint8_t *buffer;
    uint32_t len;
    bool     eos;                       /* nothing follows this buffer */
    uint32_t consumed;                  /* out */
} esp_audio_simple_dec_raw_t;

typedef struct {
    uint8_t *buffer;
    uint32_t len;
    uint32_t needed_size;               /* out, with BUFF_NOT_ENOUGH */
    uint32_t decoded_size;              /* out, bytes */
} esp_audio_simple_dec_out_t;

/* Valid once a process() has returned a decoded_size. */
typedef struct {
    uint32_t sample_rate;
    uint8_t  bits_per_sample;           /* 16, 24 (packed) or 32 */
    uint8_t  channel;
    uint32_t bitrate;
} esp_audio_simple_dec_info_t;

esp_audio_err_t esp_audio_dec_register_default(void);
esp_audio_err_t esp_audio_simple_dec_register_default(void);

esp_audio_err_t esp_audio_simple_dec_open(esp_audio_simple_dec_cfg_t *cfg,
                                          esp_audio_simple_dec_handle_t *dec);
esp_audio_err_t esp_audio_simple_dec_process(esp_audio_simple_dec_handle_t dec,
                                             esp_audio_simple_dec_raw_t *raw,
                                             esp_audio_simple_dec_out_t *frame);
esp_audio_err_t esp_audio_simple_dec_get_info(esp_audio_simple_dec_handle_t dec,
                                              esp_audio_simple_dec_info_t *info);
void esp_audio_simple_dec_close(esp_audio_simple_dec_handle_t dec);

#ifdef __cplusplus
}
#endif
