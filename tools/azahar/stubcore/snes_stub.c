/* Stub implementation of source/core/snes.h for frontend testing.
 *
 * Built instead of source/core/ when `make STUB_CORE=1`. Produces a moving
 * test pattern and a 440 Hz tone so the 3DS frontend (video upload,
 * orientation, audio ring, input, SRAM save) can be verified in Azahar
 * before the real SNES core compiles.
 *
 * Picture (256 x visible_lines, BGR555):
 *   - rows   0..111 : 8 vertical colour bars (white yellow cyan green
 *                     magenta red blue black), left to right
 *   - rows 112..end : horizontal grey ramp (dark at left, bright at right)
 *   - 16x16 black block in the TOP-LEFT corner (on the white bar) and a
 *     16x16 red block in the TOP-RIGHT corner (on the black bar):
 *     orientation markers
 *   - a 24x24 square bouncing around; yellow when no button is held,
 *     green while any SNES button is held
 *   - a 1-pixel white border around the visible area
 *
 * Pad: D-pad nudges the square; START increments SRAM byte 0 (exercises
 * the save path); SELECT toggles 224 / 239 visible lines.
 */
#include "core/snes.h"

#include <stdlib.h>
#include <string.h>

#define STUB_SRAM_SIZE   (8 * 1024)
#define STUB_AUDIO_CAP   4096        /* stereo frames buffered */
#define STUB_RATE        32000
#define STUB_TONE_HZ     440

struct snes {
    uint16_t fb[SNES_FB_WIDTH * SNES_FB_HEIGHT];
    uint8_t  sram[STUB_SRAM_SIZE];
    uint8_t  wram[128 * 1024];
    uint8_t  vram[64 * 1024];
    uint8_t *rom;
    size_t   rom_size;
    uint64_t frame;
    uint16_t pad[2];
    uint16_t prev_pad;
    int      lines;
    int      sq_x, sq_y, sq_dx, sq_dy;
    /* audio ring */
    int16_t  audio[STUB_AUDIO_CAP * 2];
    int      a_head, a_count;
    uint32_t phase;               /* 16.16 fixed point position in period */
    uint32_t sample_acc;          /* fractional samples per frame */
};

static uint16_t rgb(int r, int g, int b) {
    return (uint16_t)((r & 31) | ((g & 31) << 5) | ((b & 31) << 10));
}

snes_t *snes_create(void) {
    snes_t *s = (snes_t *)calloc(1, sizeof *s);
    if (!s) return NULL;
    s->lines = 224;
    return s;
}

void snes_destroy(snes_t *s) {
    if (!s) return;
    free(s->rom);
    free(s);
}

int snes_load_rom(snes_t *s, const uint8_t *rom, size_t size) {
    free(s->rom);
    s->rom = (uint8_t *)malloc(size ? size : 1);
    if (!s->rom) return -1;
    if (size) memcpy(s->rom, rom, size);
    s->rom_size = size;
    return 0;
}

void snes_reset(snes_t *s) {
    s->frame = 0;
    s->sq_x = 40; s->sq_y = 60;
    s->sq_dx = 2; s->sq_dy = 1;
    s->a_head = s->a_count = 0;
    s->phase = 0;
    s->sample_acc = 0;
}

void snes_set_pad(snes_t *s, int port, uint16_t buttons) {
    if (port >= 0 && port < 2) s->pad[port] = buttons;
}

static void fill_rect(snes_t *s, int x0, int y0, int w, int h, uint16_t c) {
    for (int y = y0; y < y0 + h; y++) {
        if (y < 0 || y >= s->lines) continue;
        for (int x = x0; x < x0 + w; x++) {
            if (x < 0 || x >= SNES_FB_WIDTH) continue;
            s->fb[y * SNES_FB_WIDTH + x] = c;
        }
    }
}

static void render(snes_t *s) {
    static const uint16_t bars[8] = {
        0x7FFF,                 /* white   */
        0x03FF,                 /* yellow  (R+G) */
        0x7FE0,                 /* cyan    (G+B) */
        0x03E0,                 /* green   */
        0x7C1F,                 /* magenta (R+B) */
        0x001F,                 /* red     */
        0x7C00,                 /* blue    */
        0x0000,                 /* black   */
    };
    const int lines = s->lines;
    for (int y = 0; y < lines; y++) {
        uint16_t *row = &s->fb[y * SNES_FB_WIDTH];
        if (y < 112) {
            for (int x = 0; x < SNES_FB_WIDTH; x++) row[x] = bars[x >> 5];
        } else {
            for (int x = 0; x < SNES_FB_WIDTH; x++) {
                int v = x >> 3;
                row[x] = rgb(v, v, v);
            }
        }
    }
    /* clear unused rows */
    for (int y = lines; y < SNES_FB_HEIGHT; y++)
        memset(&s->fb[y * SNES_FB_WIDTH], 0, SNES_FB_WIDTH * 2);

    /* 1px white border */
    fill_rect(s, 0, 0, SNES_FB_WIDTH, 1, 0x7FFF);
    fill_rect(s, 0, lines - 1, SNES_FB_WIDTH, 1, 0x7FFF);
    fill_rect(s, 0, 0, 1, lines, 0x7FFF);
    fill_rect(s, SNES_FB_WIDTH - 1, 0, 1, lines, 0x7FFF);

    /* orientation markers */
    fill_rect(s, 4, 4, 16, 16, 0x0000);                      /* TL black */
    fill_rect(s, SNES_FB_WIDTH - 20, 4, 16, 16, 0x001F);     /* TR red   */

    /* moving square */
    uint16_t sq = s->pad[0] ? rgb(0, 31, 0) : rgb(31, 31, 0);
    fill_rect(s, s->sq_x, s->sq_y, 24, 24, 0x0000);
    fill_rect(s, s->sq_x + 2, s->sq_y + 2, 20, 20, sq);
}

static void gen_audio(snes_t *s) {
    /* 32000 / 60.0988 ~= 532.47 frames per video frame; use 16.16 accum. */
    const uint32_t per_frame_fx = (uint32_t)((32000.0 / 60.0988) * 65536.0);
    s->sample_acc += per_frame_fx;
    int n = (int)(s->sample_acc >> 16);
    s->sample_acc &= 0xFFFF;

    /* phase step per sample in 16.16 of one period (1.0 = 65536) */
    const uint32_t step = (uint32_t)(((uint64_t)STUB_TONE_HZ << 16) / STUB_RATE);
    for (int i = 0; i < n; i++) {
        /* triangle wave, amplitude ~ 0.2 full scale */
        uint32_t p = s->phase & 0xFFFF;
        int32_t tri = (p < 0x8000) ? (int32_t)p * 2 - 0x8000
                                   : 0x8000 - ((int32_t)p - 0x8000) * 2;
        int16_t v = (int16_t)(tri / 5);
        s->phase += step;
        if (s->a_count >= STUB_AUDIO_CAP) {           /* drop oldest */
            s->a_head = (s->a_head + 1) % STUB_AUDIO_CAP;
            s->a_count--;
        }
        int w = (s->a_head + s->a_count) % STUB_AUDIO_CAP;
        s->audio[w * 2 + 0] = v;
        s->audio[w * 2 + 1] = v;
        s->a_count++;
    }
}

void snes_run_frame(snes_t *s) {
    uint16_t p = s->pad[0];
    uint16_t pressed = (uint16_t)(p & ~s->prev_pad);
    s->prev_pad = p;

    if (pressed & SNES_PAD_START) s->sram[0]++;
    if (pressed & SNES_PAD_SELECT) s->lines = (s->lines == 224) ? 239 : 224;

    if (p & SNES_PAD_LEFT)  s->sq_x -= 3;
    if (p & SNES_PAD_RIGHT) s->sq_x += 3;
    if (p & SNES_PAD_UP)    s->sq_y -= 3;
    if (p & SNES_PAD_DOWN)  s->sq_y += 3;

    s->sq_x += s->sq_dx;
    s->sq_y += s->sq_dy;
    if (s->sq_x < 0)                      { s->sq_x = 0; s->sq_dx = -s->sq_dx; }
    if (s->sq_x > SNES_FB_WIDTH - 24)     { s->sq_x = SNES_FB_WIDTH - 24; s->sq_dx = -s->sq_dx; }
    if (s->sq_y < 0)                      { s->sq_y = 0; s->sq_dy = -s->sq_dy; }
    if (s->sq_y > s->lines - 24)          { s->sq_y = s->lines - 24; s->sq_dy = -s->sq_dy; }

    render(s);
    gen_audio(s);

    /* mirror something into WRAM so debug views have data */
    s->wram[0] = (uint8_t)s->frame;
    s->frame++;
}

const uint16_t *snes_framebuffer(const snes_t *s) { return s->fb; }
int snes_visible_lines(const snes_t *s) { return s->lines; }

int snes_read_audio(snes_t *s, int16_t *out, int max_frames) {
    int n = s->a_count < max_frames ? s->a_count : max_frames;
    for (int i = 0; i < n; i++) {
        int r = (s->a_head + i) % STUB_AUDIO_CAP;
        out[i * 2 + 0] = s->audio[r * 2 + 0];
        out[i * 2 + 1] = s->audio[r * 2 + 1];
    }
    s->a_head = (s->a_head + n) % STUB_AUDIO_CAP;
    s->a_count -= n;
    return n;
}

uint8_t *snes_sram(snes_t *s) { return s->sram; }
size_t   snes_sram_size(const snes_t *s) { (void)s; return STUB_SRAM_SIZE; }

uint8_t       *snes_wram(snes_t *s) { return s->wram; }
const uint8_t *snes_vram(const snes_t *s) { return s->vram; }
uint64_t       snes_frame_count(const snes_t *s) { return s->frame; }
