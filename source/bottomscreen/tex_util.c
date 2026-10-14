#include "tex_util.h"

#include <3ds.h>
#include <citro3d.h>

/* 8x8 tiles left to right, Morton order inside a tile, image row 0 stored
 * first. Checked in Azahar: the RGBA8 display-transfer path garbled rows of
 * a 12 px glyph atlas, and storing rows bottom-up came out scrambled. */
void tex_upload_rgba8(C3D_Tex *tex, const u32 *pix, int w, int h) {
    u32 *dst = (u32 *)tex->data;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            unsigned tile = (unsigned)((y >> 3) * (w >> 3) + (x >> 3));
            unsigned m = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) |
                         ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
            dst[tile * 64 + m] = pix[y * w + x];
        }
    }
    GSPGPU_FlushDataCache(tex->data, tex->size);
}

void tex_sub(Tex3DS_SubTexture *sub, int x, int y, int w, int h, int tw, int th) {
    sub->width = (u16)w;
    sub->height = (u16)h;
    sub->left = (float)x / tw;
    sub->right = (float)(x + w) / tw;
    sub->top = 1.0f - (float)y / th;
    sub->bottom = 1.0f - (float)(y + h) / th;
}
