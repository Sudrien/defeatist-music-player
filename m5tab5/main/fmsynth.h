/*
 * fmsynth.h -- 10018: General MIDI on two-operator FM, after Yamaha's OPL3.
 *
 * Its waveforms, envelopes and instruments are the chip's; its output is not,
 * bit for bit. It has more voices, any place between left and right, and no
 * registers. Always 44100 Hz stereo, in blocks of FMSYNTH_BLOCK frames, and an
 * event is heard from the start of a block.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "midifile.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FMSYNTH_RATE    44100
#define FMSYNTH_BLOCK   32          /* 0.73 ms */
/* Of two operators, and many instruments use two of them. With 32 a Tab5 made
 * canyon.mid at 6 times realtime, and 48 are at most a third more work. */
#ifndef FMSYNTH_VOICES
#define FMSYNTH_VOICES  48
#endif

typedef struct fmsynth fmsynth_t;

fmsynth_t *fmsynth_open(int voices);            /* NULL: no memory */
void fmsynth_close(fmsynth_t *s);
/* As it was opened: nothing sounds, every channel as General MIDI starts. */
void fmsynth_reset(fmsynth_t *s);

void fmsynth_event(fmsynth_t *s, const midi_event_t *ev);
/* Every key up, and every pedal. */
void fmsynth_release(fmsynth_t *s);

/* `blocks` of them, interleaved. */
void fmsynth_render(fmsynth_t *s, int16_t *out, int blocks);
/* The same time without the sound of it, for a seek: the notes that are held
 * are then as far along as they would be. */
void fmsynth_skip(fmsynth_t *s, uint32_t blocks);

/* How many voices sound, and how many were cut for another so far that would
 * have been missed: within 24 dB of the loudest, and not the tail of a note
 * whose key was played again. */
int fmsynth_active(const fmsynth_t *s);
uint32_t fmsynth_stolen(const fmsynth_t *s);

#ifdef __cplusplus
}
#endif
