/* Small helpers for building citro2d textures from our own pixels. */
#ifndef SMRPG_BOTTOMSCREEN_TEX_UTIL_H
#define SMRPG_BOTTOMSCREEN_TEX_UTIL_H

#include <stdbool.h>
#include <citro2d.h>

/* Swizzle a w x h RGBA8 image (0xRRGGBBAA, row 0 = top) into an already
 * initialised GPU_RGBA8 texture of the same size and flush it. w and h are
 * multiples of 8. A sub-texture with top = 1 - y0/h samples it upright. */
void tex_upload_rgba8(C3D_Tex *tex, const u32 *pix, int w, int h);

/* Sub-texture for the rectangle (x, y, w, h) of a tw x th texture. */
void tex_sub(Tex3DS_SubTexture *sub, int x, int y, int w, int h, int tw, int th);

#endif
