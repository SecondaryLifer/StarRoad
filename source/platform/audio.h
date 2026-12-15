/* 32 kHz stereo PCM16 output through NDSP, fed from snes_read_audio().
 *
 * A ring of AUDIO_NBUF wave buffers (AUDIO_BUF_FRAMES stereo frames each).
 * Every video frame audio_pump() drains the core completely; the samples go
 * into the next free wave buffer(s). If none is free the excess is dropped;
 * if the queue runs dry NDSP simply plays silence (counted as an underrun).
 * If ndspInit fails (Azahar without dspfirm.cdc) the core is still drained
 * and the app runs silently.
 */
#ifndef SMRPG_PLATFORM_AUDIO_H
#define SMRPG_PLATFORM_AUDIO_H

#include <stdbool.h>
#include <stdint.h>
#include "core/snes.h"

typedef struct {
    bool     enabled;      /* ndspInit succeeded */
    uint32_t underruns;    /* pumps that found the whole queue drained */
    uint32_t dropped;      /* stereo frames dropped (no free buffer) */
    uint32_t submitted;    /* stereo frames queued in total */
} audio_stats_t;

bool audio_init(void);
void audio_fini(void);
/* speed = 1 normal; N > 1 (fast-forward) keeps every Nth sample, so the
 * sound plays sped up instead of piling up; 0 drains and discards. */
void audio_pump(snes_t *s, int speed);
const audio_stats_t *audio_stats(void);

#endif
