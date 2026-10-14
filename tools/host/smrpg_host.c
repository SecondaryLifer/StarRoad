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

static void dump_ppm(const char *path, const snes_t *s) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    int h = snes_visible_lines(s);
    fprintf(f, "P6\n256 %d\n255\n", h);
    const uint16_t *fb = snes_render_framebuffer(s);
    for (int i = 0; i < 256 * h; i++) {
        uint16_t c = fb[i];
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
static void exec_hook(cpu65816_t *c) {
    if (g_pc_hist[0]) {
        g_pc_hist[c == &g_s->cpu ? 0 : 1][((uint32_t)c->pb << 16) | c->pc]++;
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
        fprintf(stderr, "usage: %s rom.sfc [-n frames] [-o dir] [-e every] [-i script] [-m] [-a audio.raw] [-q]\n", argv[0]);
        return 2;
    }
    long frames = 600, every = 0, start = 0;
    const char *outdir = ".", *script = NULL, *audio_path = NULL;
    int dump_mem = 0, quiet = 0, dump_regs = 0, dump_cg = 0;
    long wlo = -1, whi = -1;
    int deferred = 0;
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
        else if (!strcmp(argv[i], "-t") && i + 1 < argc) g_trace_frame = atol(argv[++i]);
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) g_break = strtol(argv[++i], NULL, 16);
        else if (!strcmp(argv[i], "-P")) { g_pc_hist[0] = calloc(1 << 24, 4); g_pc_hist[1] = calloc(1 << 24, 4); }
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
    s->ppu_write_hook = ppu_hook;
    g_s = s;
    if (g_break >= 0 || g_pc_hist[0]) { s->cpu.exec_hook = exec_hook; s->sa1.exec_hook = exec_hook; }
    if (wlo >= 0) { s->watch_hook = watch_hook; snes_debug_watch_wram(s, (int32_t)wlo, (int32_t)whi); }
    if (deferred) snes_set_deferred_render(s, 1);
    FILE *af = audio_path ? fopen(audio_path, "wb") : NULL;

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
        if (deferred) {
            snes_render_job_t job;
            snes_take_render_job(s, &job);
            snes_render_job_run(&job);
        }
        int n = snes_read_audio(s, abuf, 8192);
        if (af && n > 0) fwrite(abuf, 4, (size_t)n, af);
        if (fr >= start && ((every && fr % every == 0) || fr == frames)) {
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
    if (g_pc_hist[0]) {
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
    if (af) fclose(af);
    snes_destroy(s);
    free(rom);
    return 0;
}
