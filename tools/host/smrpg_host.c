/* Host test frontend for the SMRPG runtime core.
 *
 *   smrpg_host <rom.sfc> [-n frames] [-o outdir] [-e every] [-i script]
 *              [-m] [-a audio.raw] [-q]
 *
 * Same options as tools/oracle so runs can be diffed against bsnes:
 * -e N dumps frame_NNNNNN.ppm every N frames (and the last one), -m adds
 * wram/vram/sram dumps, -C adds cgram/oam/SA-1 iram dumps, -i reads "<frame> <hexmask>" pad lines (SNES_PAD_*
 * layout, i.e. libretro-independent; see tools/oracle for the conversion).
 */
#include "snes.h"
#include "snes_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_split;   /* -Y LINE: two render PPUs, second draws from LINE+1 */

static void dump_ppm(const char *path, const snes_t *s) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    int h = snes_visible_lines(s);
    int pad = 0, stride = 256;
    const uint16_t *fb = snes_render_wide(s, &pad, &stride), *fb2 = NULL;
    if (!fb) { fb = snes_render_framebuffer(s); pad = 0; stride = 256; }
    if (g_split) fb2 = pad ? snes_render_wide_n(s, 1, NULL, NULL) : snes_render_framebuffer_n(s, 1);
    int w = 256 + 2 * pad;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        /* row r shows line r + 1 */
        const uint16_t *src = (g_split && i / w + 1 > g_split) ? fb2 : fb;
        uint16_t c = src[(i / w) * stride + i % w];
        uint8_t px[3] = {
            (uint8_t)(((c >> 0) & 31) << 3),
            (uint8_t)(((c >> 5) & 31) << 3),
            (uint8_t)(((c >> 10) & 31) << 3),
        };
        fwrite(px, 1, 3, f);
    }
    fclose(f);
}

static void dump_bin(const char *path, const void *p, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(p, 1, n, f);
    fclose(f);
}

static long g_trace_frame = -1, g_cur_frame;
static long g_watch_vram = -1;
static int g_in_dma = 0;
static void ppu_hook(snes_t *s, int line, int dot, uint8_t reg, uint8_t v) {
    (void)s;
    if (g_watch_vram >= 0 && (reg == 0x18 || reg == 0x19) && s->ppu.vmadd == g_watch_vram) {
        fprintf(stderr, "VRAM[%04X] %s=%02X frame %ld L%d d%d cpu pc=%02X:%04X dma=%d\n", (unsigned)g_watch_vram,
                reg == 0x18 ? "lo" : "hi", v, g_cur_frame, line, dot, s->cpu.pb, s->cpu.pc, g_in_dma);
    }
    if (g_cur_frame != g_trace_frame) return;
    if (reg >= 0x18 && reg <= 0x19) return;   /* VRAM data: too noisy */
    if (reg == 0x04 || reg == 0x22) return;   /* OAM/CGRAM data */
    fprintf(stderr, "  L%3d d%3d $21%02X=%02X\n", line, dot, reg, v);
}

static void watch_hook(snes_t *s, uint32_t off, uint8_t v) {
    fprintf(stderr, "WRAM[%05X]=%02X frame %ld L%d cpu pc=%02X:%04X a=%04X x=%04X y=%04X\n", off, v,
            g_cur_frame, s->vcounter, s->cpu.pb, s->cpu.pc, s->cpu.a, s->cpu.x, s->cpu.y);
}

/* -b ADDR: log CPU state (both CPUs) whenever PC hits the 24-bit ADDR. */
static long g_break = -1;
static snes_t *g_s;
static uint32_t *g_pc_hist[2];
static uint8_t *g_mx_seen[2];   /* bit (p >> 4 & 3): M/X state seen at this PC; 0x10: emulation */
static void exec_hook(cpu65816_t *c) {
    if (g_pc_hist[0]) {
        int k = c == &g_s->cpu ? 0 : 1;
        uint32_t pc = ((uint32_t)c->pb << 16) | c->pc;
        g_pc_hist[k][pc]++;
        if (g_mx_seen[k]) g_mx_seen[k][pc] |= (uint8_t)((1u << ((c->p >> 4) & 3)) | (c->e ? 0x10 : 0));
        if (g_break < 0) return;
    }
    if ((((long)c->pb << 16) | c->pc) != g_break) return;
    snes_t *s = g_s;
    const uint8_t *bw = s->bwram + 0x2240;
    fprintf(stderr, "%s @%06lX frame %ld L%d a=%04X x=%04X y=%04X d=%04X db=%02X p=%02X | bw2240: %02X%02X %02X%02X %02X%02X\n",
            c == &s->cpu ? "CPU" : "SA1", g_break, g_cur_frame, s->vcounter, c->a, c->x, c->y, c->d, c->db, c->p,
            bw[1], bw[0], bw[3], bw[2], bw[5], bw[4]);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s rom.sfc [-n frames] [-o dir] [-e every] [-i script] [-m] [-a audio.raw] [-q] [-D] [-K n] [-H hist.txt] [-N]\n", argv[0]);
        return 2;
    }
    long frames = 600, every = 0, start = 0;
    const char *outdir = ".", *script = NULL, *audio_path = NULL;
    int dump_mem = 0, quiet = 0, dump_regs = 0, dump_cg = 0;
    long wlo = -1, whi = -1;
    int deferred = 0;
    long skip_every = 0;
    long state_at = -1;
    const char *hist_path = NULL;
    int ws_pad = 0;
    int no_native = 0;
    long trace_every = 0; /* -T N: state checksums every N frames (cf. 3DS replay) */    /* -N: interpreter only (ignore translated code) */       /* -S N: widescreen render, dumps wide frames */   /* -X N: save-state round trip check from frame N */
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) frames = atol(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) outdir = argv[++i];
        else if (!strcmp(argv[i], "-e") && i + 1 < argc) every = atol(argv[++i]);
        else if (!strcmp(argv[i], "-i") && i + 1 < argc) script = argv[++i];
        else if (!strcmp(argv[i], "-a") && i + 1 < argc) audio_path = argv[++i];
        else if (!strcmp(argv[i], "-m")) dump_mem = 1;
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) start = atol(argv[++i]);
        else if (!strcmp(argv[i], "-q")) quiet = 1;
        else if (!strcmp(argv[i], "-r")) dump_regs = 1;
        else if (!strcmp(argv[i], "-C")) dump_cg = 1;
        else if (!strcmp(argv[i], "-D")) deferred = 1;
        else if (!strcmp(argv[i], "-X") && i + 1 < argc) state_at = atol(argv[++i]);
        else if (!strcmp(argv[i], "-N")) no_native = 1;
        else if (!strcmp(argv[i], "-Y") && i + 1 < argc) { deferred = 1; g_split = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "-T") && i + 1 < argc) trace_every = atol(argv[++i]);
        else if (!strcmp(argv[i], "-S") && i + 1 < argc) { deferred = 1; ws_pad = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "-K") && i + 1 < argc) { deferred = 1; skip_every = atol(argv[++i]); }
        else if (!strcmp(argv[i], "-t") && i + 1 < argc) g_trace_frame = atol(argv[++i]);
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) g_break = strtol(argv[++i], NULL, 16);
        else if (!strcmp(argv[i], "-P")) { g_pc_hist[0] = calloc(1 << 24, 4); g_pc_hist[1] = calloc(1 << 24, 4); }
        else if (!strcmp(argv[i], "-H") && i + 1 < argc) {   /* full PC histogram to a file */
            hist_path = argv[++i];
            g_pc_hist[0] = calloc(1 << 24, 4); g_pc_hist[1] = calloc(1 << 24, 4);
            g_mx_seen[0] = calloc(1 << 24, 1); g_mx_seen[1] = calloc(1 << 24, 1);
        }
        else if (!strcmp(argv[i], "-w") && i + 1 < argc) g_watch_vram = strtol(argv[++i], NULL, 16);
        else if (!strcmp(argv[i], "-W") && i + 2 < argc) { wlo = strtol(argv[++i], NULL, 16); whi = strtol(argv[++i], NULL, 16); }
    }

    static long sf[4096]; static unsigned sm[4096]; int sn = 0;
    if (script) {
        FILE *f = fopen(script, "r");
        if (!f) { perror(script); return 1; }
        char line[256];
        while (sn < 4096 && fgets(line, sizeof line, f)) {
            if (line[0] == '#' || line[0] == '\n') continue;
            if (sscanf(line, "%ld %x", &sf[sn], &sm[sn]) == 2) sn++;
        }
        fclose(f);
    }

    FILE *rf = fopen(argv[1], "rb");
    if (!rf) { perror(argv[1]); return 1; }
    fseek(rf, 0, SEEK_END);
    long rsz = ftell(rf);
    fseek(rf, 0, SEEK_SET);
    uint8_t *rom = malloc(rsz);
    if (fread(rom, 1, rsz, rf) != (size_t)rsz) { fprintf(stderr, "short read\n"); return 1; }
    fclose(rf);

    snes_t *s = snes_create();
    if (!s || snes_load_rom(s, rom, rsz)) { fprintf(stderr, "load failed\n"); return 1; }
    snes_reset(s);
    if (no_native) snes_set_native(s, 0);
    if (!quiet || getenv("NATIVE_INFO")) fprintf(stderr, "native SA-1 code: %s\n", s->sa1.native_on ? "on" : "off");
    s->ppu_write_hook = ppu_hook;
    g_s = s;
    if (g_break >= 0 || g_pc_hist[0]) { s->cpu.exec_hook = exec_hook; s->sa1.exec_hook = exec_hook; }
    if (wlo >= 0) { s->watch_hook = watch_hook; snes_debug_watch_wram(s, (int32_t)wlo, (int32_t)whi); }
    if (deferred) snes_set_deferred_render(s, 1);
    if (g_split) snes_set_render_split(s, 1);
    if (ws_pad) snes_set_widescreen(s, ws_pad);
    FILE *af = audio_path ? fopen(audio_path, "wb") : NULL;

    snes_t *twin = NULL;
    long twin_frames = 0;
    clock_t t0 = clock();
    int si = 0;
    char path[1024];
    static int16_t abuf[8192 * 2];
    for (long fr = 1; fr <= frames; fr++) {
        while (si < sn && sf[si] <= fr) snes_set_pad(s, 0, (uint16_t)sm[si++]);
        g_cur_frame = fr;
        uint64_t i0 = s->cpu.insns, j0 = s->sa1.insns;
        snes_run_frame(s);
        if (getenv("SMRPG_HEAVY") && s->sa1.insns - j0 + s->cpu.insns - i0 > (uint64_t)atol(getenv("SMRPG_HEAVY")))
            fprintf(stderr, "heavy frame %ld: cpu %llu sa1 %llu\n", fr,
                    (unsigned long long)(s->cpu.insns - i0), (unsigned long long)(s->sa1.insns - j0));
        int dump_now = fr >= start && ((every && fr % every == 0) || fr == frames);
        /* -K N: frame skipping. Take a job only every N frames (and on
         * dump frames), so logs span several frames. */
        if (deferred && (skip_every <= 1 || fr % skip_every == 0 || dump_now)) {
            snes_render_job_t job, job2;
            snes_take_render_job(s, &job);
            if (g_split) {
                snes_render_job_split(s, &job, &job2, g_split);
                snes_render_job_run(&job2);
            }
            snes_render_job_run(&job);
        }
        if (trace_every && fr % trace_every == 0) {
            uint32_t w, v, b;
            snes_state_checksums(s, &w, &v, &b);
            fprintf(stderr, "[trace] %ld %08X %08X %08X\n", fr, w, v, b);
        }
        int n = snes_read_audio(s, abuf, 8192);
        if (af && n > 0) fwrite(abuf, 4, (size_t)n, af);
        if (twin) {
            /* -X: the twin was loaded from a state; it must stay identical. */
            snes_set_pad(twin, 0, s->pad[0]);
            snes_run_frame(twin);
            if (deferred) {
                snes_render_job_t job;
                snes_take_render_job(twin, &job);
                snes_render_job_run(&job);
            }
            static int16_t tbuf[8192 * 2];
            int tn = snes_read_audio(twin, tbuf, 8192);
            const char *what = NULL;
            if (memcmp(s->wram, twin->wram, sizeof s->wram)) what = "wram";
            else if (memcmp(s->bwram, twin->bwram, sizeof s->bwram)) what = "bwram";
            else if (memcmp(s->iram, twin->iram, sizeof s->iram)) what = "iram";
            else if (memcmp(s->ppu.vram, twin->ppu.vram, sizeof s->ppu.vram)) what = "vram";
            else if (memcmp(s->apu.aram, twin->apu.aram, sizeof s->apu.aram)) what = "aram";
            else if (tn != n || memcmp(abuf, tbuf, (size_t)n * 4)) what = "audio";
            else if (memcmp(snes_render_framebuffer(s), snes_render_framebuffer(twin),
                            256 * 224 * 2)) what = "picture";
            if (what) {
                fprintf(stderr, "state check: %s differs at frame %ld (state from %ld)\n", what, fr, state_at);
                return 1;
            }
            twin_frames++;
        }
        if (fr == state_at) {
            size_t sz = snes_state_size();
            uint8_t *st = malloc(sz);
            size_t wrote = snes_state_save(s, st, sz);
            twin = snes_create();
            if (!twin || snes_load_rom(twin, rom, rsz)) { fprintf(stderr, "twin failed\n"); return 1; }
            snes_reset(twin);
            if (deferred) snes_set_deferred_render(twin, 1);
            /* Let the twin drift first so the load really replaces state. */
            for (int k = 0; k < 30; k++) snes_run_frame(twin);
            /* Damaged states must be rejected and leave the machine alone. */
            {
                static uint8_t before[0x20000];
                memcpy(before, twin->wram, sizeof before);
                uint8_t *bad = malloc(wrote);
                memcpy(bad, st, wrote);
                bad[wrote / 2] ^= 0x40;
                int brc = snes_state_load(twin, bad, wrote);
                int brc2 = snes_state_load(twin, bad, wrote / 2);
                free(bad);
                if (brc == 0 || brc2 == 0 || memcmp(before, twin->wram, sizeof before)) {
                    fprintf(stderr, "state check: damaged state accepted (rc %d/%d)\n", brc, brc2);
                    return 1;
                }
                fprintf(stderr, "state: damaged copies rejected (rc %d, %d)\n", brc, brc2);
            }
            int rc = snes_state_load(twin, st, wrote);
            fprintf(stderr, "state: %zu bytes at frame %ld, load rc=%d (machine %p -> %p)\n",
                    wrote, fr, rc, (void *)s, (void *)twin);
            free(st);
            if (rc) return 1;
            snes_read_audio(twin, abuf, 8192);
        }
        if (dump_now) {
            snprintf(path, sizeof path, "%s/frame_%06ld.ppm", outdir, fr);
            dump_ppm(path, s);
            if (dump_mem) {
                snprintf(path, sizeof path, "%s/wram_%06ld.bin", outdir, fr);
                dump_bin(path, snes_wram(s), 0x20000);
                snprintf(path, sizeof path, "%s/vram_%06ld.bin", outdir, fr);
                dump_bin(path, snes_vram(s), 0x10000);
                snprintf(path, sizeof path, "%s/sram_%06ld.bin", outdir, fr);
                dump_bin(path, snes_sram(s), snes_sram_size(s));
            }
            if (dump_cg) {   /* CGRAM (256 x BGR555, little-endian) + OAM (544 bytes) */
                snprintf(path, sizeof path, "%s/cgram_%06ld.bin", outdir, fr);
                dump_bin(path, s->ppu.cgram, sizeof s->ppu.cgram);
                snprintf(path, sizeof path, "%s/oam_%06ld.bin", outdir, fr);
                dump_bin(path, s->ppu.oam, sizeof s->ppu.oam);
                snprintf(path, sizeof path, "%s/iram_%06ld.bin", outdir, fr);
                dump_bin(path, s->iram, 0x800);
            }
            if (dump_regs) {
                const ppu_t *p = &s->ppu;
                fprintf(stderr, "frame %ld PPU: inidisp=%02X bgmode=%02X tm=%02X ts=%02X tmw=%02X tsw=%02X "
                        "w12=%02X w34=%02X wobj=%02X wh=%02X,%02X,%02X,%02X wbglog=%02X wobjlog=%02X "
                        "cgwsel=%02X cgadsub=%02X fixed=%04X setini=%02X obsel=%02X mosaic=%02X\n"
                        "  bgsc=%02X %02X %02X %02X nba=%02X %02X hofs=%d,%d,%d,%d vofs=%d,%d,%d,%d\n",
                        fr, p->inidisp, p->bgmode, p->tm, p->ts, p->tmw, p->tsw, p->w12sel, p->w34sel,
                        p->wobjsel, p->wh[0], p->wh[1], p->wh[2], p->wh[3], p->wbglog, p->wobjlog,
                        p->cgwsel, p->cgadsub, p->fixed_color, p->setini, p->obsel, p->mosaic,
                        p->bgsc[0], p->bgsc[1], p->bgsc[2], p->bgsc[3], p->bgnba[0], p->bgnba[1],
                        p->hofs[0] & 0x3FF, p->hofs[1] & 0x3FF, p->hofs[2] & 0x3FF, p->hofs[3] & 0x3FF,
                        p->vofs[0] & 0x3FF, p->vofs[1] & 0x3FF, p->vofs[2] & 0x3FF, p->vofs[3] & 0x3FF);
                for (int i = 0; i < 128; i++) {
                    const uint8_t *o = &p->oam[i * 4];
                    uint8_t hi = (uint8_t)((p->oam[512 + i / 4] >> ((i & 3) * 2)) & 3);
                    int x = o[0] | ((hi & 1) << 8);
                    if (o[1] >= 224 && o[1] < 240) continue;
                    fprintf(stderr, "  obj%3d x=%3d y=%3d tile=%02X attr=%02X big=%d\n", i, x, o[1], o[2], o[3], hi >> 1);
                }
            }
            if (!quiet) {
                fprintf(stderr, "frame %ld: cpu pc=%02X:%04X insns=%llu  sa1 pc=%02X:%04X insns=%llu resb=%d\n",
                        fr, s->cpu.pb, s->cpu.pc, (unsigned long long)s->cpu.insns,
                        s->sa1.pb, s->sa1.pc, (unsigned long long)s->sa1.insns, s->r.sa1_resb);
            }
        }
    }
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    fprintf(stderr, "%ld frames in %.2fs (%.1f fps)  cpu insns %llu  sa1 insns %llu\n",
            frames, secs, frames / (secs > 0 ? secs : 1), (unsigned long long)s->cpu.insns,
            (unsigned long long)s->sa1.insns);
    if (hist_path) {
        /* "cpu|sa1 BBPPPP count mxmask" per executed instruction address
         * (mxmask bit n: entered with (P >> 4) & 3 == n; 0x10 emulation). */
        FILE *hf = fopen(hist_path, "w");
        for (int k = 0; hf && k < 2; k++)
            for (uint32_t i = 0; i < (1u << 24); i++)
                if (g_pc_hist[k][i]) fprintf(hf, "%s %06X %u %02X\n", k ? "sa1" : "cpu", i, g_pc_hist[k][i], g_mx_seen[k][i]);
        if (hf) fclose(hf);
    } else if (g_pc_hist[0]) {
        for (int k = 0; k < 2; k++) {
            fprintf(stderr, "%s hottest PCs:\n", k ? "SA-1" : "S-CPU");
            for (int r = 0; r < 12; r++) {
                uint32_t best = 0, bi = 0;
                for (uint32_t i = 0; i < (1u << 24); i++)
                    if (g_pc_hist[k][i] > best) { best = g_pc_hist[k][i]; bi = i; }
                if (!best) break;
                fprintf(stderr, "  %06X %u\n", bi, best);
                g_pc_hist[k][bi] = 0;
            }
        }
    }
    if (twin) {
        fprintf(stderr, "state check: %ld frames identical after load\n", twin_frames);
        snes_destroy(twin);
    }
    if (af) fclose(af);
    snes_destroy(s);
    free(rom);
    return 0;
}
