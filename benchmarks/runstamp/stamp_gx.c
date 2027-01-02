#include "stamp.h"
#include <gccore.h>

static u16 tex[STAMP_W * STAMP_H] ATTRIBUTE_ALIGN(32);
static GXTexObj obj;
static int ready;

/* RGB5A3: opaque black, white, yellow. Caption rows are clear when empty. */
static void upload(int rows) {
    static const u16 col[3] = {0x8000, 0xffff, 0xffe0};
    static int had_cap = -1;
    int cap = 0;
    for (int y = 48; y < 64 && !cap; y++)
        for (int x = 16; x < 16 + 8 * 20; x++) if (stamp_px[y][x]) { cap = 1; break; }
    if (cap != had_cap) { rows |= 24; had_cap = cap; }
    for (int r = 0; r < STAMP_ROWS; r++) {
        if (!(rows & (1 << r))) continue;
        u16 *o = tex + r * 16 * STAMP_W, *start = o;
        for (int ty = r * 16; ty < r * 16 + 16; ty += 4)
            for (int tx = 0; tx < STAMP_W; tx += 4)
                for (int y = ty; y < ty + 4; y++)
                    for (int x = tx; x < tx + 4; x++)
                        *o++ = (r >= 3 && !cap) ? 0 : col[stamp_px[y][x]];
        DCFlushRange(start, 16 * STAMP_W * 2);
    }
}

void stamp_draw_gx(int w, int h) {
    int changed = stamp_frame();
    if (!ready) {
        upload(31);
        GX_InitTexObj(&obj, tex, STAMP_W, STAMP_H, GX_TF_RGB5A3, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GX_InitTexObjFilterMode(&obj, GX_NEAR, GX_NEAR);
        ready = 1;
    } else if (changed) upload(changed);
    Mtx44 o; Mtx id;
    guOrtho(o, 0, h, 0, w, 0, 10);
    guMtxIdentity(id);
    GX_LoadProjectionMtx(o, GX_ORTHOGRAPHIC);
    GX_LoadPosMtxImm(id, GX_PNMTX0);
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GX_SetNumChans(0);
    GX_SetNumTexGens(1);
    GX_SetNumTevStages(1);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP1, GX_COLORNULL);
    GX_SetTevOp(GX_TEVSTAGE0, GX_REPLACE);
    if (changed) GX_InvalidateTexAll();
    GX_LoadTexObj(&obj, GX_TEXMAP1);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    f32 y = h - STAMP_H - 16;
    GX_Begin(GX_QUADS, GX_VTXFMT1, 4);
    GX_Position3f32(0, y, -1); GX_TexCoord2f32(0, 0);
    GX_Position3f32(STAMP_W, y, -1); GX_TexCoord2f32(1, 0);
    GX_Position3f32(STAMP_W, y + STAMP_H, -1); GX_TexCoord2f32(1, 1);
    GX_Position3f32(0, y + STAMP_H, -1); GX_TexCoord2f32(0, 1);
    GX_End();
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
}
