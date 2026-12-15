#include "audio.h"
#include "dbg.h"

#include <3ds.h>
#include <string.h>

#define AUDIO_CH          0
#define AUDIO_RATE        32000
#define AUDIO_NBUF        4
#define AUDIO_BUF_FRAMES  1024
#define AUDIO_SCRATCH     2048     /* stereo frames drained per pump, max */
#define AUDIO_PRIME       512      /* silent frames queued at start */

static ndspWaveBuf   s_wbuf[AUDIO_NBUF];
static int16_t      *s_pcm;        /* linear: AUDIO_NBUF * BUF_FRAMES * 2 */
static int           s_next;
static int16_t       s_scratch[AUDIO_SCRATCH * 2];
static audio_stats_t s_stats;

static void queue_buf(int idx, int frames) {
    ndspWaveBuf *wb = &s_wbuf[idx];
    wb->nsamples = (u32)frames;
    DSP_FlushDataCache(wb->data_pcm16, (u32)frames * 2 * sizeof(int16_t));
    ndspChnWaveBufAdd(AUDIO_CH, wb);
}

bool audio_init(void) {
    memset(&s_stats, 0, sizeof s_stats);
    Result rc = ndspInit();
    if (R_FAILED(rc)) {
        dbg_log("[audio] ndspInit failed 0x%08lx -- running silent (dspfirm.cdc missing?)",
                (unsigned long)rc);
        return false;
    }
    s_pcm = (int16_t *)linearAlloc(AUDIO_NBUF * AUDIO_BUF_FRAMES * 2 * sizeof(int16_t));
    if (!s_pcm) {
        dbg_log("[audio] linearAlloc failed -- running silent");
        ndspExit();
        return false;
    }
    memset(s_pcm, 0, AUDIO_NBUF * AUDIO_BUF_FRAMES * 2 * sizeof(int16_t));

    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnReset(AUDIO_CH);
    ndspChnSetInterp(AUDIO_CH, NDSP_INTERP_LINEAR);
    ndspChnSetRate(AUDIO_CH, (float)AUDIO_RATE);
    ndspChnSetFormat(AUDIO_CH, NDSP_FORMAT_STEREO_PCM16);
    float mix[12];
    memset(mix, 0, sizeof mix);
    mix[0] = 1.0f;  /* front left  */
    mix[1] = 1.0f;  /* front right */
    ndspChnSetMix(AUDIO_CH, mix);

    memset(s_wbuf, 0, sizeof s_wbuf);
    for (int i = 0; i < AUDIO_NBUF; i++) {
        s_wbuf[i].data_pcm16 = s_pcm + i * AUDIO_BUF_FRAMES * 2;
        s_wbuf[i].status = NDSP_WBUF_DONE;
    }
    /* Small silent cushion so the first real buffers don't underrun. */
    queue_buf(0, AUDIO_PRIME);
    s_next = 1;

    s_stats.enabled = true;
    dbg_log("[audio] ndsp ok: %d Hz stereo, %d x %d frames", AUDIO_RATE,
            AUDIO_NBUF, AUDIO_BUF_FRAMES);
    return true;
}

void audio_fini(void) {
    if (!s_stats.enabled) return;
    ndspChnWaveBufClear(AUDIO_CH);
    ndspExit();
    linearFree(s_pcm);
    s_pcm = NULL;
    s_stats.enabled = false;
}

void audio_pump(snes_t *s, int speed) {
    /* Always drain the core, even when silent, so its buffer never fills. */
    int total = 0;
    while (total < AUDIO_SCRATCH) {
        int n = snes_read_audio(s, s_scratch + total * 2, AUDIO_SCRATCH - total);
        if (n <= 0) break;
        total += n;
    }
    if (total == AUDIO_SCRATCH) {
        int16_t trash[256 * 2];
        int n;
        while ((n = snes_read_audio(s, trash, 256)) > 0) s_stats.dropped += (uint32_t)n;
    }
    if (!s_stats.enabled || total == 0 || speed <= 0) return;
    if (speed > 1) {
        /* Fast-forward: decimate, keeping the phase across calls. */
        static int phase;
        int out = 0;
        for (int i = 0; i < total; i++) {
            if (phase == 0) {
                s_scratch[out * 2 + 0] = s_scratch[i * 2 + 0];
                s_scratch[out * 2 + 1] = s_scratch[i * 2 + 1];
                out++;
            }
            if (++phase >= speed) phase = 0;
        }
        total = out;
        if (total == 0) return;
    }

    bool all_idle = true;
    for (int i = 0; i < AUDIO_NBUF; i++) {
        if (s_wbuf[i].status == NDSP_WBUF_QUEUED || s_wbuf[i].status == NDSP_WBUF_PLAYING) {
            all_idle = false;
            break;
        }
    }
    if (all_idle) s_stats.underruns++;

    int pos = 0;
    while (pos < total) {
        ndspWaveBuf *wb = &s_wbuf[s_next];
        if (wb->status == NDSP_WBUF_QUEUED || wb->status == NDSP_WBUF_PLAYING) {
            s_stats.dropped += (uint32_t)(total - pos);
            break;
        }
        int n = total - pos;
        if (n > AUDIO_BUF_FRAMES) n = AUDIO_BUF_FRAMES;
        memcpy(wb->data_pcm16, s_scratch + pos * 2, (size_t)n * 2 * sizeof(int16_t));
        queue_buf(s_next, n);
        s_stats.submitted += (uint32_t)n;
        s_next = (s_next + 1) % AUDIO_NBUF;
        pos += n;
    }
}

const audio_stats_t *audio_stats(void) { return &s_stats; }
