#include "render.h"
#include "dbg.h"

#include <3ds.h>
#include <stdlib.h>
#include <string.h>

#define FB_W 256
#define FB_H 256

static uint16_t *s_lut;          /* BGR555 -> RGB565 */
static uint16_t *s_buf[2];       /* converted pictures, linear memory */
static int       s_buf_lines[2];
static int       s_latest = -1;  /* index of the newest finished buffer */

static bool      s_threaded;
static Thread    s_thread;
static LightEvent s_start, s_done;
static volatile bool s_quit;
static snes_render_job_t s_job;
static int       s_job_buf, s_job_lines;
static const snes_t *s_snes;
static bool      s_busy;         /* a job was handed out and not yet waited for */
static volatile u64 s_work_ticks;
static volatile u32 s_work_frames;

static void convert(const uint16_t *fb, uint16_t *dst, int lines) {
    const uint16_t *lut = s_lut;
    const int n = FB_W * lines;
    for (int i = 0; i < n; i += 4) {
        dst[i + 0] = lut[fb[i + 0] & 0x7FFF];
        dst[i + 1] = lut[fb[i + 1] & 0x7FFF];
        dst[i + 2] = lut[fb[i + 2] & 0x7FFF];
        dst[i + 3] = lut[fb[i + 3] & 0x7FFF];
    }
}

static void run_job(void) {
    u64 t0 = svcGetSystemTick();
    snes_render_job_run(&s_job);
    convert(snes_render_framebuffer(s_snes), s_buf[s_job_buf], s_job_lines);
    s_buf_lines[s_job_buf] = s_job_lines;
    s_work_ticks += svcGetSystemTick() - t0;
    s_work_frames++;
}

static void worker(void *arg) {
    (void)arg;
    for (;;) {
        LightEvent_Wait(&s_start);
        __dmb();
        if (s_quit) break;
        run_job();
        __dmb();
        LightEvent_Signal(&s_done);
    }
}

bool render_init(snes_t *s) {
    s_snes = s;
    s_lut = (uint16_t *)malloc(32768 * sizeof *s_lut);
    for (int i = 0; i < 2; i++) {
        s_buf[i] = (uint16_t *)linearAlloc(FB_W * FB_H * sizeof(uint16_t));
        if (s_buf[i]) memset(s_buf[i], 0, FB_W * FB_H * sizeof(uint16_t));
    }
    if (!s_lut || !s_buf[0] || !s_buf[1]) {
        dbg_log("[render] alloc failed");
        return false;
    }
    for (unsigned c = 0; c < 32768; c++) {
        unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        unsigned g6 = (g << 1) | (g >> 4);
        s_lut[c] = (uint16_t)((r << 11) | (g6 << 5) | b);
    }

    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
#ifdef SMRPG_NO_RENDER_THREAD
    n3ds = false;   /* profiling: force inline rendering */
#endif
    if (n3ds && snes_set_deferred_render(s, 1) == 0) {
        LightEvent_Init(&s_start, RESET_ONESHOT);
        LightEvent_Init(&s_done, RESET_ONESHOT);
        s_quit = false;
        s_thread = threadCreate(worker, NULL, 32 * 1024, 0x28, 2, false);
        if (s_thread) {
            s_threaded = true;
            dbg_log("[render] PPU worker on core 2");
        } else {
            snes_set_deferred_render(s, 0);
            dbg_log("[render] core 2 thread failed; rendering inline");
        }
    } else {
        dbg_log("[render] no core 2 (old 3DS?); rendering inline");
    }
    return s_threaded;
}

void render_fini(void) {
    if (s_threaded) {
        if (s_busy) LightEvent_Wait(&s_done);
        s_quit = true;
        LightEvent_Signal(&s_start);
        threadJoin(s_thread, U64_MAX);
        threadFree(s_thread);
        s_threaded = false;
    }
    for (int i = 0; i < 2; i++) {
        if (s_buf[i]) linearFree(s_buf[i]);
        s_buf[i] = NULL;
    }
    free(s_lut);
    s_lut = NULL;
}

void render_frame_done(snes_t *s) {
    int lines = snes_visible_lines(s);
    if (!s_threaded) {
        int b = (s_latest + 1) & 1;
        convert(snes_framebuffer(s), s_buf[b], lines);
        s_buf_lines[b] = lines;
        s_latest = b;
        return;
    }
    /* Finish the previous frame's job; its buffer becomes the newest. */
    if (s_busy) {
        LightEvent_Wait(&s_done);
        __dmb();
        s_latest = s_job_buf;
        s_busy = false;
    }
    snes_take_render_job(s, &s_job);
    s_job_buf = (s_latest + 1) & 1;
    s_job_lines = lines;
    s_busy = true;
    __dmb();
    LightEvent_Signal(&s_start);
}

const uint16_t *render_latest(int *lines) {
    if (s_latest < 0) return NULL;
    if (lines) *lines = s_buf_lines[s_latest];
    return s_buf[s_latest];
}

float render_worker_ms(void) {
    u32 n = s_work_frames;
    u64 t = s_work_ticks;
    s_work_frames = 0;
    s_work_ticks = 0;
    return n ? (float)((double)t / ((double)SYSCLOCK_ARM11 / 1000.0) / n) : 0.0f;
}
