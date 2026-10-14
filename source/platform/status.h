/* Bottom-screen status panel (citro2d text). */
#ifndef SMRPG_PLATFORM_STATUS_H
#define SMRPG_PLATFORM_STATUS_H

#include <stdint.h>
#include <citro2d.h>

typedef struct {
    float    fps;
    float    emu_ms;          /* average ms per snes_run_frame, last second */
    uint64_t frame;
    int      lines;
    uint16_t pad;
    int      audio_on;
    unsigned underruns;
    unsigned saves;
    const char *scale;        /* top-screen scaling mode name */
    const char *error;        /* non-NULL: shown in red (e.g. ROM missing) */
} status_info_t;

void status_init(void);
void status_fini(void);
void status_draw(C3D_RenderTarget *bottom, const status_info_t *info);

#endif
