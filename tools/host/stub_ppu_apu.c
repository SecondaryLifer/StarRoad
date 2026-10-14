/* Temporary no-op PPU/APU for exercising the CPU/SA-1 core before the real
 * ppu.c/apu.c land. Not part of any shipping build. The APU stub echoes the
 * IPL ready handshake ($AA/$BB) and mirrors writes so simple upload loops
 * see their acknowledgements. */
#include "snes_internal.h"

#include <string.h>

void ppu_init(ppu_t *p) { memset(p, 0, sizeof *p); }
void ppu_reset(ppu_t *p) { (void)p; }
void ppu_write(ppu_t *p, uint8_t reg, uint8_t val) { (void)p; (void)reg; (void)val; }
uint8_t ppu_read(ppu_t *p, uint8_t reg, uint8_t ob) { (void)p; (void)reg; return ob; }
void ppu_latch_counters(ppu_t *p, uint16_t h, uint16_t v) { (void)p; (void)h; (void)v; }
void ppu_frame_start(ppu_t *p) { (void)p; }
void ppu_vblank_start(ppu_t *p) { (void)p; }
void ppu_render_line(ppu_t *p, int y) { (void)p; (void)y; }
int ppu_visible_lines(const ppu_t *p) { (void)p; return 224; }

static uint8_t s_ports[4] = {0xAA, 0xBB, 0, 0};
void apu_init(apu_t *a) { (void)a; }
void apu_reset(apu_t *a) { (void)a; s_ports[0] = 0xAA; s_ports[1] = 0xBB; }
void apu_run(apu_t *a, int32_t n) { (void)a; (void)n; }
uint8_t apu_cpu_read(apu_t *a, int port) { (void)a; return s_ports[port & 3]; }
void apu_cpu_write(apu_t *a, int port, uint8_t v) { (void)a; s_ports[port & 3] = v; }
int apu_read_samples(apu_t *a, int16_t *out, int max) { (void)a; (void)out; (void)max; return 0; }
