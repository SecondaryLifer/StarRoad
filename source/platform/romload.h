/* Finding and checking the player's own Super Mario RPG ROM.
 *
 * Public builds don't contain the game: the player puts their own dump of
 * Super Mario RPG: Legend of the Seven Stars (USA) on the SD card, in
 * sdmc:/3ds/SuperMarioRPG/ under any name ending in .sfc or .smc (copier
 * headers are fine). Personal builds can still carry it as romfs:/smrpg.sfc.
 */
#ifndef SMRPG_PLATFORM_ROMLOAD_H
#define SMRPG_PLATFORM_ROMLOAD_H

#include <stddef.h>
#include <stdint.h>

#define ROM_DIR "sdmc:/3ds/SuperMarioRPG"

/* Loads and checks the ROM. On success returns a malloc'd headerless image
 * (caller frees) and its size. On failure returns NULL and writes a short
 * explanation for the player into msg (lines separated by '\n'). */
uint8_t *rom_load(size_t *size, char *msg, size_t msg_len);

/* Where the ROM was found (valid after a successful rom_load). */
const char *rom_source(void);

#endif
