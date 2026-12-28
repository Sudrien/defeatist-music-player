/*
 * midiplay.h -- 10018: a MIDI file, played: midifile.h's events into
 * fmsynth.h's sound. 44100 Hz, stereo.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_err.h"
#include "storage_io.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct midiplay midiplay_t;

/* The file can be closed after. */
midiplay_t *midiplay_open(FILE *f, storage_io_class_t cls, int voices, esp_err_t *err);
void midiplay_close(midiplay_t *p);

/* Frames, up to `max`, which is at least FMSYNTH_BLOCK; 0 at the end. */
int midiplay_read(midiplay_t *p, int16_t *out, int max);

/* To a frame, or the start of the block it is in, which is returned. All that
 * comes before is gone through, without its sound. */
uint64_t midiplay_seek(midiplay_t *p, uint64_t frame);

/* In frames. The last note has MIDIPLAY_TAIL_MS after it to die away in. */
#define MIDIPLAY_TAIL_MS 2000
uint64_t midiplay_frames(const midiplay_t *p);
/* The same from the file alone, in ms; 0 if it does not play. */
uint32_t midiplay_probe_ms(FILE *f, storage_io_class_t cls);

int midiplay_tracks(const midiplay_t *p);
bool midiplay_twice(const midiplay_t *p);        /* midifile_twice() */
/* The most voices at once so far, and how many were cut for another. */
void midiplay_voices(const midiplay_t *p, int *most, uint32_t *cut);

#ifdef __cplusplus
}
#endif
