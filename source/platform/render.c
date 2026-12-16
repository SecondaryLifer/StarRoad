#include "render.h"
#include "dbg.h"
#include "video.h"

#include <3ds.h>
#include <stdlib.h>
#include <string.h>

#define BUF_W VIDEO_TEX_W     /* stride of the converted pictures */
#define BUF_H VIDEO_TEX_H

/* Upper bound on frames one log may span, whatever the caller asks for:
 * keeps the log (and the replay of its register traffic) small. */
#define MAX_PENDING 6

static uint16_t *s_buf[2];       /* converted pictures, linear memory */
static int       s_buf_lines[2];
static int       s_buf_width[2];
static volatile int s_latest = -1;  /* index of the newest finished buffer */
static uint32_t  s_seq;

static render_mode_t s_mode = RENDER_INLINE;
static int       s_core1_pct;
/* Up to two workers. With two (New 3DS: core 2 + core 1) each draws its
 * own range of lines of the same frame on its own render PPU; worker 0
 * takes lines 1..s_split. */
#define MAX_WORKERS 2
static int       s_workers;
static int       s_split = 239;
static Thread    s_thread[MAX_WORKERS];
static LightEvent s_start[MAX_WORKERS], s_done[MAX_WORKERS];
static bool      s_wbusy[MAX_WORKERS];
static volatile bool s_quit;
static snes_render_job_t s_jobs[MAX_WORKERS];
#define s_job s_jobs[0]
static int       s_job_buf, s_job_lines;
static const snes_t *s_snes;
static bool      s_busy;             /* a job was handed out and not yet collected */
static bool      s_need_fast_resync; /* logs were dropped while busy or on GPU frames */
static int       s_pending;          /* emulated frames in the current log */
static volatile u64 s_work_ticks;
static volatile u32 s_work_frames;
static u32       s_stat_emulated, s_stat_drawn;
/* Ordering between software pictures and GPU frames: every emulated frame
 * gets a stamp; a software picture carries the stamp of the frame it shows,
 * and one older than the last frame the GPU drew is never handed out (it
 * would show the game going back in time for a frame). */
static u32       s_emu_stamp;        /* stamp of the newest emulated frame */
static u32       s_gpu_stamp;        /* stamp of the newest GPU-drawn frame */
static u32       s_job_stamp;        /* stamp of the frame the current job draws */
static u32       s_buf_stamp[2];

/* Branchless SWAR conversion of two packed BGR555 pixels (0bbbbbgggggrrrrr)
 * to two packed RGB565 pixels (rrrrrggggggbbbbb) in registers with 0 bytes
 * of lookup table memory. */
static inline uint32_t bgr555x2_to_rgb565x2(uint32_t w) {
    return ((w & 0x001F001Fu) << 11) |
           ((w & 0x03E003E0u) << 1)  |
           ((w & 0x02000200u) >> 4)  |
           ((w & 0x7C007C00u) >> 10);
}

/* width is a multiple of 4; src rows are `stride` pixels apart.
 * dst lives in FCRAM (linearAlloc, 512-pixel stride = 1024 B/row), where
 * 32-bit aligned word stores are much faster than 16-bit halfword stores. */
static void convert(const uint16_t *src, int stride, int width, uint16_t *dst, int lines) {
    if ((((uintptr_t)src | ((uintptr_t)(unsigned)stride << 1)) & 3u) == 0) {
        int words = width >> 1;
        for (int y = 0; y < lines; y++, src += stride, dst += BUF_W) {
            const uint32_t *src32 = (const uint32_t *)src;
            uint32_t *dst32 = (uint32_t *)dst;
            int i = 0;
            for (; i + 1 < words; i += 2) {
                uint32_t a = src32[i + 0], b = src32[i + 1];
                dst32[i + 0] = bgr555x2_to_rgb565x2(a);
                dst32[i + 1] = bgr555x2_to_rgb565x2(b);
            }
            if (i < words) dst32[i] = bgr555x2_to_rgb565x2(src32[i]);
        }
        return;
    }
    for (int y = 0; y < lines; y++, src += stride, dst += BUF_W) {
        uint32_t *dst32 = (uint32_t *)dst;
        int i = 0, w = 0;
        for (; i + 3 < width; i += 4, w += 2) {
            uint32_t a = (uint32_t)src[i + 0] | ((uint32_t)src[i + 1] << 16);
            uint32_t b = (uint32_t)src[i + 2] | ((uint32_t)src[i + 3] << 16);
            dst32[w + 0] = bgr555x2_to_rgb565x2(a);
            dst32[w + 1] = bgr555x2_to_rgb565x2(b);
        }
        if (i + 1 < width) {
            uint32_t a = (uint32_t)src[i + 0] | ((uint32_t)src[i + 1] << 16);
            dst32[w] = bgr555x2_to_rgb565x2(a);
        }
    }
}

/* Draws job n and converts the rows it drew (frame row r = line r + 1). */
static void run_job(int n) {
    const snes_render_job_t *job = &s_jobs[n];
    u64 t0 = svcGetSystemTick();
    snes_render_job_run(job);
    if (job->render_from < job->len) {
        int pad = 0, stride = 0, width = 256;
        int r0 = job->line_lo - 1, r1 = job->line_hi < s_job_lines ? job->line_hi : s_job_lines;
        const uint16_t *wide = snes_render_wide_n(s_snes, n, &pad, &stride);
        if (r1 > r0) {
            if (wide) {
                width = 256 + 2 * pad;
                convert(wide + r0 * stride, stride, width, s_buf[s_job_buf] + r0 * BUF_W, r1 - r0);
            } else {
                convert(snes_render_framebuffer_n(s_snes, n) + r0 * 256, 256, 256,
                        s_buf[s_job_buf] + r0 * BUF_W, r1 - r0);
            }
        }
        if (n == 0) {
            s_buf_lines[s_job_buf] = s_job_lines;
            s_buf_width[s_job_buf] = width;
            s_work_frames++;
        }
    }
    if (n == 0) s_work_ticks += svcGetSystemTick() - t0;
}

static void worker(void *arg) {
    int n = (int)(intptr_t)arg;
    for (;;) {
        LightEvent_Wait(&s_start[n]);
        __dmb();
        if (s_quit) break;
        run_job(n);
        __dmb();
        LightEvent_Signal(&s_done[n]);
    }
}

static bool start_worker(int n, int core) {
    LightEvent_Init(&s_start[n], RESET_ONESHOT);
    LightEvent_Init(&s_done[n], RESET_ONESHOT);
    s_quit = false;
    /* Above the main thread (0x30) so a finished emulated frame never
     * waits behind a picture nobody will see. */
    s_thread[n] = threadCreate(worker, (void *)(intptr_t)n, 32 * 1024, 0x28, core, false);
    if (s_thread[n]) s_workers = n + 1;
    return s_thread[n] != NULL;
}

/* Asks APT for a share of the system core (core 1). */
static int core1_share(void) {
    static const int k_pct[] = { 80, 70, 60, 55, 50, 45, 40, 35, 30 };
    for (unsigned i = 0; i < sizeof k_pct / sizeof k_pct[0]; i++)
        if (R_SUCCEEDED(APT_SetAppCpuTimeLimit((u32)k_pct[i]))) return k_pct[i];
    return 0;
}

render_mode_t render_init(snes_t *s) {
    s_snes = s;
    s_need_fast_resync = false;
    for (int i = 0; i < 2; i++) {
        s_buf[i] = (uint16_t *)linearAlloc(BUF_W * BUF_H * sizeof(uint16_t));
        if (s_buf[i]) memset(s_buf[i], 0, BUF_W * BUF_H * sizeof(uint16_t));
        s_buf_width[i] = 256;
    }
    if (!s_buf[0] || !s_buf[1]) {
        dbg_log("[render] alloc failed");
        return s_mode = RENDER_INLINE;
    }
    if (snes_set_deferred_render(s, 1) != 0) {
        dbg_log("[render] deferred mode unavailable (out of memory)");
        return s_mode = RENDER_INLINE;
    }

    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
#ifdef SMRPG_NO_RENDER_THREAD
    return s_mode = RENDER_INLINE;   /* profiling: force inline rendering */
#endif
    if (n3ds && start_worker(0, 2)) {
        /* New 3DS: the system core helps too. Real hardware needs ~17-20 ms
         * per wide frame on one core; split, each side has about half. Core
         * 1 only gets a share, so it takes fewer lines. */
        s_core1_pct = core1_share();
        if (s_core1_pct >= 50 && snes_set_render_split(s, 1) == 0 && start_worker(1, 1)) {
            int split = 239 * 100 / (100 + s_core1_pct);
            if (split < 130) split = 130;
            if (split > 168) split = 168;
            s_split = split;
            dbg_log("[render] PPU workers on core 2 (lines 1-%d) and core 1 (%d%% share)", s_split, s_core1_pct);
            return s_mode = RENDER_CORE2_1;
        }
        snes_set_render_split(s, 0);
        dbg_log("[render] PPU worker on core 2");
        return s_mode = RENDER_CORE2;
    }
    /* Old 3DS (or core 2 refused): core 1 belongs to the system, which
     * lends applications a share of it on request. Ask for as much as it
     * will give. */
    s_core1_pct = core1_share();
    if (s_core1_pct && start_worker(0, 1)) {
        dbg_log("[render] PPU worker on core 1 (%d%% share)", s_core1_pct);
        return s_mode = RENDER_CORE1;
    }
    dbg_log("[render] no second core (time limit %d%%); rendering inline", s_core1_pct);
    return s_mode = RENDER_INLINE;
}

render_mode_t render_mode(void) { return s_mode; }
int render_core1_percent(void) { return s_core1_pct; }

/* All workers signalled s_done (already consumed): publish the picture. */
static void finish(void) {
    __dmb();
    if (s_job.render_from < s_job.len) {
        s_buf_stamp[s_job_buf] = s_job_stamp;
        s_latest = s_job_buf;
        s_seq++;
    }
    s_busy = false;
}

static void collect(void) {
    if (!s_busy) return;
    for (int n = 0; n < s_workers; n++)
        if (s_wbusy[n]) { LightEvent_Wait(&s_done[n]); s_wbusy[n] = false; }
    finish();
}

/* Non-blocking collect. True when no job is outstanding afterwards. */
static bool poll(void) {
    if (!s_busy) return true;
    for (int n = 0; n < s_workers; n++)
        if (s_wbusy[n] && LightEvent_TryWait(&s_done[n])) s_wbusy[n] = false;
    for (int n = 0; n < s_workers; n++)
        if (s_wbusy[n]) return false;
    finish();
    return true;
}

void render_fini(void) {
    if (s_mode != RENDER_INLINE) {
        collect();
        s_quit = true;
        for (int n = 0; n < s_workers; n++) {
            LightEvent_Signal(&s_start[n]);
            threadJoin(s_thread[n], U64_MAX);
            threadFree(s_thread[n]);
        }
        s_workers = 0;
        s_mode = RENDER_INLINE;
    }
    for (int i = 0; i < 2; i++) {
        if (s_buf[i]) linearFree(s_buf[i]);
        s_buf[i] = NULL;
    }
    s_need_fast_resync = false;
}

void render_notify_gpu_frame(snes_t *s, bool drawn) {
    bool idle = poll();
    s_emu_stamp++;
    s_stat_emulated++;
    if (drawn) {
        s_stat_drawn++;
        s_gpu_stamp = s_emu_stamp;
    }
    if (idle) {
        /* Bring the render PPU to the end of this frame now, while no job
         * uses it. If the next frame falls back to software, its log is
         * then complete and it gets drawn; resyncing only at that point
         * would throw its log away and show nothing new for that frame. */
        snes_render_resync_fast(s);
        s_need_fast_resync = false;
        s_pending = 0;
    } else if (++s_pending >= MAX_PENDING) {
        /* A software job is still running: keep the log (replayed later
         * like any skipped frame) unless it grows too long. */
        snes_drop_render_log(s);
        s_need_fast_resync = true;
        s_pending = 0;
    }
}

void render_frame_done(snes_t *s, bool want_picture, int max_skip) {
    s_pending++;
    s_stat_emulated++;
    s_emu_stamp++;
    if (max_skip > MAX_PENDING - 1) max_skip = MAX_PENDING - 1;
    if (max_skip < 0) max_skip = 0;
    bool must = s_pending > max_skip;

    if (s_mode == RENDER_INLINE) {
        if (s_need_fast_resync) {
            snes_render_resync_fast(s);
            s_need_fast_resync = false;
        }
        /* Fixed skip: draw every (max_skip + 1)th frame. Undrawn frames
         * still have to be replayed, but only their register writes. */
        if (!must) return;
        snes_take_render_job(s, &s_job);
        if (s_job.len == 0) {
            s_pending = 0;
            return;
        }
        if (!want_picture) s_job.render_from = s_job.len;
        s_job_buf = (s_latest + 1) & 1;
        s_job_lines = snes_visible_lines(s);
        run_job(0);
        if (want_picture && s_job.render_from < s_job.len) {
            s_buf_stamp[s_job_buf] = s_emu_stamp;
            s_latest = s_job_buf;
            s_seq++;
            s_stat_drawn++;
        }
        s_pending = 0;
        return;
    }

    if (!poll()) {
        /* Worker is still busy (e.g. Old 3DS 30% Core 1 share): never stall
         * Core 0 waiting for it. Cap log growth by dropping the accumulated
         * log and flagging a fast resync once the worker finishes. */
        if (s_pending >= 2) {
            snes_drop_render_log(s);
            s_need_fast_resync = true;
            s_pending = 0;
        }
        return;
    }
    if (s_need_fast_resync) {
        snes_render_resync_fast(s);
        s_need_fast_resync = false;
    }
    if (!want_picture && !must) return;
    snes_take_render_job(s, &s_job);
    if (s_job.len == 0) {
        s_pending = 0;
        return;
    }
    if (!want_picture) s_job.render_from = s_job.len;
    else if (s_job.render_from < s_job.len) s_stat_drawn++;
    if (s_workers > 1) snes_render_job_split(s, &s_jobs[0], &s_jobs[1], s_split);
    s_job_buf = (s_latest + 1) & 1;
    s_job_lines = snes_visible_lines(s);
    s_job_stamp = s_emu_stamp;
    s_busy = true;
    s_pending = 0;
    __dmb();
    for (int n = 0; n < s_workers; n++) {
        s_wbusy[n] = true;
        LightEvent_Signal(&s_start[n]);
    }
}

const uint16_t *render_latest(int *width, int *lines, uint32_t *seq) {
    if (s_mode != RENDER_INLINE) poll();
    if (seq) *seq = s_seq;
    if (s_latest < 0) return NULL;
    if ((int32_t)(s_buf_stamp[s_latest] - s_gpu_stamp) < 0) return NULL;   /* older than the GPU's */
    if (width) *width = s_buf_width[s_latest];
    if (lines) *lines = s_buf_lines[s_latest];
    return s_buf[s_latest];
}

void render_set_widescreen(snes_t *s, int pad) {
    collect();
    snes_set_widescreen(s, pad);
}

void render_resync(snes_t *s) {
    collect();
    snes_render_resync(s);
    s_need_fast_resync = false;
    s_pending = 0;
}

float render_worker_ms(void) {
    u32 n = s_work_frames;
    u64 t = s_work_ticks;
    s_work_frames = 0;
    s_work_ticks = 0;
    return n ? (float)((double)t / ((double)SYSCLOCK_ARM11 / 1000.0) / n) : 0.0f;
}

float render_drawn_ratio(void) {
    float r = s_stat_emulated ? (float)s_stat_drawn / (float)s_stat_emulated : 1.0f;
    s_stat_emulated = s_stat_drawn = 0;
    return r;
}
