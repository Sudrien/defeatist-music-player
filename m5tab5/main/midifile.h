/*
 * midifile.h -- 10017: a Standard MIDI File, as events in order of time.
 *
 * The file is held in memory and its tracks are merged as it is read. Times
 * are in microseconds from the start, with the tempo changes in them. It makes
 * no sound: fmsynth.h does.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_err.h"
#include "storage_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The largest file read. The big ones are a few hundred KB. */
#define MIDI_FILE_MAX   (4 * 1024 * 1024)
/* No more tracks than this are played. */
#define MIDI_TRACKS_MAX 128
/* What there is after this long is not played: it is a damaged time. */
#define MIDI_SEC_MAX    (12 * 3600)

typedef struct {
    uint64_t us;            /* from the start */
    uint8_t  status;        /* 0x80 to 0xEF with the channel in it, or 0xF0 */
    uint8_t  a, b;          /* its data bytes; b is 0 where it has one */
    const uint8_t *sysex;   /* of 0xF0: what comes after it, to its 0xF7 */
    uint32_t sysex_len;
} midi_event_t;

typedef struct midifile midifile_t;

/* NULL if it is not one this plays, with why in `err`. The file can be closed
 * after. */
midifile_t *midifile_load(FILE *f, storage_io_class_t cls, esp_err_t *err);
void midifile_free(midifile_t *m);

/* The next event, false after the last. Tempo and text are not given out, nor
 * the second arrangement of a file that has two (10021). */
bool midifile_next(midifile_t *m, midi_event_t *ev);
void midifile_rewind(midifile_t *m);

/* When the last note starts or ends, found as it was loaded; never 0. */
uint64_t midifile_end_us(const midifile_t *m);
int midifile_tracks(const midifile_t *m);
/* It has two arrangements, and channels 13 to 16 are left out. */
bool midifile_twice(const midifile_t *m);

/* What it says it is called, in UTF-8, or "". A karaoke file's @T lines, else
 * the first track's name, unless it is a sequencer's own word for that track
 * or in an encoding that cannot be told. */
void midifile_names(const midifile_t *m, char *title, size_t title_len,
                    char *artist, size_t artist_len);

#ifdef __cplusplus
}
#endif
