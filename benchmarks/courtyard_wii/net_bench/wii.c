#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <math.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include "core.h"
#ifdef RUNSTAMP
#include "stamp.h"
static void restore_gx(void) {
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetNumChans(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
}
#endif

#define FIFO (512 * 1024)
#define STEP_US 3000000ULL
#define STOP_US 40000
#define MAXF 1024
#define CHUNK 256
#define NCHUNK 8
#define SEG 16
#define RING 12

static GXRModeObj *mode;
static void *fb[2];
static int cur;
static Mtx view;
static Mtx44 persp;
static GXTexObj tex;
static u16 texdata[64 * 64] ATTRIBUTE_ALIGN(32);

typedef struct { void *p; u32 n; } DL;
static DL cube, sphere, chunk[NCHUNK];

static int home(void) { WPAD_ScanPads(); return (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) != 0; }
static u32 rng = 12345;
static float frand(void) { rng = rng * 1664525u + 1013904223u; return (rng >> 8) / 16777216.0f; }

static void vtx(float x, float y, float z, float nx, float ny, float nz, float s, float t) {
    GX_Position3f32(x, y, z);
    GX_Normal3f32(nx, ny, nz);
    GX_TexCoord2f32(s, t);
}

// Faces as normal, u axis, v axis with u x v = n (counter-clockwise from outside).
static const float F[6][9] = {
    {1,0,0,  0,0,-1, 0,1,0}, {-1,0,0, 0,0,1, 0,1,0},
    {0,1,0,  1,0,0, 0,0,-1}, {0,-1,0, 1,0,0, 0,0,1},
    {0,0,1,  1,0,0, 0,1,0},  {0,0,-1, -1,0,0, 0,1,0}};
static const float C[4][2] = {{-1,-1},{1,-1},{1,1},{-1,1}};

static void emit_box(float cx, float cy, float cz, float hx, float hy, float hz) {
    for (int f = 0; f < 6; f++) {
        const float *n = F[f], *u = n + 3, *v = n + 6;
        for (int i = 0; i < 4; i++) {
            float p[3];
            for (int a = 0; a < 3; a++) p[a] = n[a] + u[a] * C[i][0] + v[a] * C[i][1];
            vtx(cx + p[0] * hx, cy + p[1] * hy, cz + p[2] * hz, n[0], n[1], n[2],
                (C[i][0] + 1) / 2, (C[i][1] + 1) / 2);
        }
    }
}
static void sv(int r, int s) {
    float th = M_PI * r / RING, ph = 2 * M_PI * s / SEG;
    float x = sinf(th) * cosf(ph), y = cosf(th), z = -sinf(th) * sinf(ph);
    vtx(x, y, z, x, y, z, (float)s / SEG, (float)r / RING);
}
static void dl_begin(DL *d, u32 cap) {
    d->p = memalign(32, cap);
    memset(d->p, 0, cap);
    DCInvalidateRange(d->p, cap);
    GX_BeginDispList(d->p, cap);
}

static void build(void) {
    int i = 0;
    for (int ty = 0; ty < 64; ty += 4)
        for (int tx = 0; tx < 64; tx += 4)
            for (int y = ty; y < ty + 4; y++)
                for (int x = tx; x < tx + 4; x++) {
                    int edge = x < 3 || y < 3 || x > 60 || y > 60;
                    int g = edge ? 120 : 200 + (int)(frand() * 55) - (((x / 16) ^ (y / 16)) & 1) * 30;
                    texdata[i++] = ((g >> 3) << 11) | ((g >> 2) << 5) | (g >> 3);
                }
    DCFlushRange(texdata, sizeof texdata);
    GX_InitTexObj(&tex, texdata, 64, 64, GX_TF_RGB565, GX_REPEAT, GX_REPEAT, GX_FALSE);

    dl_begin(&cube, 2048);
    GX_Begin(GX_QUADS, GX_VTXFMT0, 24);
    emit_box(0, 0, 0, 1, 1, 1);
    GX_End();
    cube.n = GX_EndDispList();

    dl_begin(&sphere, 32768);
    GX_Begin(GX_QUADS, GX_VTXFMT0, SEG * RING * 4);
    for (int r = 0; r < RING; r++)
        for (int s = 0; s < SEG; s++) { sv(r + 1, s); sv(r + 1, s + 1); sv(r, s + 1); sv(r, s); }
    GX_End();
    sphere.n = GX_EndDispList();

    for (int c = 0; c < NCHUNK; c++) {
        dl_begin(&chunk[c], CHUNK * 24 * 32 + 1024);
        GX_Begin(GX_QUADS, GX_VTXFMT0, CHUNK * 24);
        for (int k = 0; k < CHUNK; k++) {
            float h = 0.1f + frand() * 0.5f;
            emit_box((k % 16) - 7.5f, h, (k / 16) - 7.5f, 0.35f, h, 0.35f);
        }
        GX_End();
        chunk[c].n = GX_EndDispList();
    }
}

static void color(int r, int g, int b, int a) { GX_SetChanMatColor(GX_COLOR0A0, (GXColor){r, g, b, a}); }

static void place(DL *d, float x, float y, float z, float sx, float sy, float sz, float cs, float sn) {
    Mtx m = {{cs * sx, 0, sn * sz, x}, {0, sy, 0, y}, {-sn * sx, 0, cs * sz, z}}, mv;
    guMtxConcat(view, m, mv);
    GX_LoadPosMtxImm(mv, GX_PNMTX0);
    GX_LoadNrmMtxImm(mv, GX_PNMTX0);
    GX_CallDispList(d->p, d->n);
}

static void camera(float t, float dist, float elev) {
    float a = t * 0.4f;
    guVector eye = {sinf(a) * dist, elev, cosf(a) * dist}, up = {0, 1, 0}, at = {0, 0, 0};
    guLookAt(view, &eye, &up, &at);
    guVector l = {400, 1000, 600};
    guVecMultiply(view, &l, &l);
    GXLightObj lo;
    GX_InitLightPos(&lo, l.x, l.y, l.z);
    GX_InitLightColor(&lo, (GXColor){255, 250, 235, 255});
    GX_LoadLightObj(&lo, GX_LIGHT0);
    GX_LoadProjectionMtx(persp, GX_PERSPECTIVE);
    GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
    GX_SetChanAmbColor(GX_COLOR0A0, (GXColor){90, 90, 110, 255});
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetCullMode(GX_CULL_FRONT); // geometry is counter-clockwise
}


static void scene(const View *v, int first) {
    float *p = (float *)v->pos[1];
    guVector at = {0, 0, 0}, up = {0, 1, 0}, eye = {p[0] * 0.5f, 12, 16 + p[2] * 0.3f};
    if (first) { eye = (guVector){p[0], 1.7f, p[2]}; at = (guVector){v->pos[0][0], 1.0f, v->pos[0][2]};
        if (fabsf(at.x - eye.x) + fabsf(at.z - eye.z) < 0.1f) at.z -= 1; }
    else { at.x = p[0] * 0.3f; at.z = p[2] * 0.3f; }
    guLookAt(view, &eye, &up, &at);
    guVector l = {400, 1000, 600};
    guVecMultiply(view, &l, &l);
    GXLightObj lo;
    GX_InitLightPos(&lo, l.x, l.y, l.z);
    GX_InitLightColor(&lo, (GXColor){255, 250, 235, 255});
    GX_LoadLightObj(&lo, GX_LIGHT0);
    GX_LoadProjectionMtx(persp, GX_PERSPECTIVE);
    GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
    GX_SetChanAmbColor(GX_COLOR0A0, (GXColor){90, 90, 110, 255});
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetCullMode(GX_CULL_FRONT);

    color(110, 150, 90, 255); place(&cube, 0, -0.25f, 0, 10, 0.25f, 10, 1, 0);
    if (v->connected) color(170, 160, 150, 255); else color(200, 40, 40, 255);
    place(&cube, 0, 0.6f, -10, 10, 0.6f, 0.3f, 1, 0);
    place(&cube, 0, 0.6f, 10, 10, 0.6f, 0.3f, 1, 0);
    place(&cube, -10, 0.6f, 0, 0.3f, 0.6f, 10, 1, 0);
    place(&cube, 10, 0.6f, 0, 0.3f, 0.6f, 10, 1, 0);
    color(240, 210, 40, 255); place(&cube, 6, 0.03f, 0, 1.5f, 0.03f, 1.5f, 1, 0);
    const float (*e)[3] = v->pos;
    color(170, 110, 50, 255); place(&cube, e[0][0], e[0][1] + 0.6f, e[0][2], 0.6f, 0.6f, 0.6f, 1, 0);
    if (!first) { color(60, 110, 230, 255); place(&cube, e[1][0], e[1][1] + 0.9f, e[1][2], 0.35f, 0.9f, 0.35f, 1, 0); }
    color(220, 60, 60, 255); place(&cube, e[2][0], e[2][1] + 0.9f, e[2][2], 0.35f, 0.9f, 0.35f, 1, 0);

    int n = v->cur.load > 20000 ? 20000 : v->cur.load;
    if (n) {
        float t = (core_now() % 100000000ULL) / 1e6f, cs[16], sn[16];
        for (int i = 0; i < 16; i++) { cs[i] = cosf(t + i); sn[i] = sinf(t + i); }
        int g = (int)ceilf(sqrtf(n));
        float cell = 60.0f / g, r = cell * 0.3f;
        for (int i = 0; i < n; i++) {
            if (i % 32 == 0) color(120 + (i * 7) % 130, 100 + (i * 13) % 150, 110 + (i * 3) % 140, 255);
            float x = -30 + (i % g + 0.5f) * cell, z = -45 + (i / g + 0.5f) * cell;
            place(&cube, x, -1.5f + r * sn[i & 15] * 0.3f, z, r, r, r, cs[i & 15], sn[i & 15]);
        }
    }
}

#ifdef RUNSTAMP
int main(int argc, char **argv) {
    stamp_init(argc, argv, "net-bench");
#else
int main(void) {
#endif
    VIDEO_Init(); WPAD_Init();
    mode = VIDEO_GetPreferredMode(NULL);
    fb[0] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
    fb[1] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
    VIDEO_ClearFrameBuffer(mode, fb[0], COLOR_BLACK);
    VIDEO_Configure(mode);
    VIDEO_SetNextFramebuffer(fb[0]);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();

    void *fifo = memalign(32, FIFO);
    memset(fifo, 0, FIFO);
    GX_Init(fifo, FIFO);
    GX_SetCopyClear((GXColor){120, 170, 220, 255}, 0x00ffffff);
    GX_SetViewport(0, 0, mode->fbWidth, mode->efbHeight, 0, 1);
    u32 xh = GX_SetDispCopyYScale(GX_GetYScaleFactor(mode->efbHeight, mode->xfbHeight));
    GX_SetScissor(0, 0, mode->fbWidth, mode->efbHeight);
    GX_SetDispCopySrc(0, 0, mode->fbWidth, mode->efbHeight);
    GX_SetDispCopyDst(mode->fbWidth, xh);
    GX_SetCopyFilter(mode->aa, mode->sample_pattern, GX_TRUE, mode->vfilter);
    GX_SetFieldMode(mode->field_rendering, mode->viHeight == 2 * mode->xfbHeight ? GX_ENABLE : GX_DISABLE);
    GX_SetPixelFmt(mode->aa ? GX_PF_RGB565_Z16 : GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    GX_SetDispCopyGamma(GX_GM_1_0);
    GX_SetCullMode(GX_CULL_NONE);
    GX_CopyDisp(fb[1], GX_TRUE);

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GX_InvVtxCache();
    GX_InvalidateTexAll();
    build();
    GX_SetNumChans(1);
    GX_SetNumTexGens(1);
    GX_SetNumTevStages(1);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
    GX_LoadTexObj(&tex, GX_TEXMAP0);

    int wide = CONF_GetAspectRatio() == CONF_ASPECT_16_9;
    guPerspective(persp, 55, wide ? 16.0f / 9 : 4.0f / 3, 0.5f, 200);
    char info[120];
    snprintf(info, sizeof info, "tv=%u fb=%ux%u mem1_free=%u mem2_free=%u", (unsigned)mode->viTVMode,
             mode->fbWidth, mode->xfbHeight, (unsigned)SYS_GetArena1Size(), (unsigned)SYS_GetArena2Size());
#ifdef RUNSTAMP
    snprintf(info + strlen(info), sizeof info - strlen(info), " run=%s", stamp_run_id());
#endif
    core_set_info(info);
    if (core_start(4311) < 0) return 1;
    int first = 0;
    uint64_t prev = core_now(), next_in = 0;
    while (!core_done()) {
        WPAD_ScanPads();
        u32 dn = WPAD_ButtonsDown(0), hd = WPAD_ButtonsHeld(0);
        if (dn & WPAD_BUTTON_HOME) break;
        if (dn & WPAD_BUTTON_1) first ^= 1;
        uint64_t a = core_now();
        int dx = !!(hd & WPAD_BUTTON_RIGHT) - !!(hd & WPAD_BUTTON_LEFT);
        int dz = !!(hd & WPAD_BUTTON_DOWN) - !!(hd & WPAD_BUTTON_UP);
        if ((dx || dz) && a >= next_in) { core_input(dx, dz); next_in = a + 100000; }
        View v;
        core_view(&v);
        scene(&v, first);
#ifdef RUNSTAMP
        /* Time the stamp on its own and keep it out of measured work. */
        GX_DrawDone();
        uint64_t s0 = core_now();
        stamp_draw_gx(mode->fbWidth, mode->efbHeight);
        restore_gx();
        GX_DrawDone();
        uint32_t sc = core_now() - s0;
        stamp_cost(sc);
        a += sc;
#endif
        cur ^= 1;
        GX_CopyDisp(fb[cur], GX_TRUE);
        GX_DrawDone();
        uint64_t c = core_now();
        VIDEO_SetNextFramebuffer(fb[cur]);
        VIDEO_Flush();
        VIDEO_WaitVSync();
        uint64_t t = core_now();
#ifdef RUNSTAMP
        core_set_frame(fb[cur], mode->fbWidth, mode->xfbHeight);
#endif
        core_frame(&v, c - a, t - prev);
        prev = t;
    }
    core_stop();
    return 0;
}
