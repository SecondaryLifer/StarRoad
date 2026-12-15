/* Save states <-> sdmc:/3ds/SuperMarioRPG/state<N>.sav (N = 1..STATE_SLOTS).
 *
 * The in-game save slots (BW-RAM $0000-$1FFF) are not rolled back by a
 * load: they keep their current contents, so loading an old state never
 * undoes a save made in the game since. */
#ifndef SMRPG_PLATFORM_SAVESTATE_H
#define SMRPG_PLATFORM_SAVESTATE_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "core/snes.h"

#define STATE_SLOTS 3

typedef struct {
    bool   exists;
    time_t when;      /* file modification time (0 if unknown) */
} state_info_t;

/* Refresh the per-slot info from the SD card (cheap; call on demand). */
void savestate_scan(void);
const state_info_t *savestate_info(int slot);   /* slot 0-based */

/* No render job may be running (call render_resync() afterwards on load).
 * Return true on success. */
bool savestate_save(snes_t *s, int slot);
bool savestate_load(snes_t *s, int slot);

#endif
