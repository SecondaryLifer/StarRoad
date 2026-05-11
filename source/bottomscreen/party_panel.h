/* M0 static party panel rendered on the 3DS bottom screen.
 *
 * No real game state behind it yet -- contents are hardcoded so we can
 * verify the layout and citro2d wiring before plugging into game data.
 */
#ifndef SMRPG_BOTTOMSCREEN_PARTY_PANEL_H
#define SMRPG_BOTTOMSCREEN_PARTY_PANEL_H

#include <citro2d.h>

/* Allocate text resources used by the panel. Call once after C2D init. */
void party_panel_init(void);

/* Free text resources. Call once before C2D exit. */
void party_panel_fini(void);

/* Render the panel onto *target* (expected to be the bottom-screen render
 * target). Call between C2D_TargetClear and C3D_FrameEnd.
 */
void party_panel_draw(C3D_RenderTarget *target);

#endif /* SMRPG_BOTTOMSCREEN_PARTY_PANEL_H */
