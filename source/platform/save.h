/* Battery save (SNES BW-RAM) <-> sdmc:/3ds/SuperMarioRPG/save.srm. */
#ifndef SMRPG_PLATFORM_SAVE_H
#define SMRPG_PLATFORM_SAVE_H

#include <stdint.h>
#include "core/snes.h"

/* Load the .srm into snes_sram() if present. Call after snes_reset. */
void save_load(snes_t *s);

/* Call once per frame. Every 60 frames: if SRAM differs from what was last
 * written and the same checksum was seen on 2 consecutive checks, write it. */
void save_tick(snes_t *s, uint64_t frame);

/* Write now if SRAM differs from the last write (used at exit). */
void save_flush(snes_t *s);

/* Number of successful writes this session (for the status screen). */
unsigned save_write_count(void);

#endif
