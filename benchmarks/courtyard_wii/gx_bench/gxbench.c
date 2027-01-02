// Local GX load test: ramp geometry and fill until frames get expensive.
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
#include <network.h>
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
static Mtx44 persp, ortho;
static GXTexObj tex;
static u16 texdata[64 * 64] ATTRIBUTE_ALIGN(32);

typedef struct { void *p; u32 n; } DL;
static DL cube, sphere, chunk[NCHUNK];

static char out[16000];
static int olen;
#define OUT(...) (olen += snprintf(out + olen, sizeof out - olen, __VA_ARGS__))

static u64 now(void) { return ticks_to_microsecs(gettime()); }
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

static void courtyard(float t) {
    color(110, 150, 90, 255); place(&cube, 0, -0.25f, 0, 10, 0.25f, 10, 1, 0);
    color(170, 160, 150, 255);
    place(&cube, 0, 1, -10, 10, 1, 0.3f, 1, 0);
    place(&cube, 0, 1, 10, 10, 1, 0.3f, 1, 0);
    place(&cube, -10, 1, 0, 0.3f, 1, 10, 1, 0);
    place(&cube, 10, 1, 0, 0.3f, 1, 10, 1, 0);
    color(240, 210, 40, 255); place(&cube, 6, 0.03f, 0, 1.5f, 0.03f, 1.5f, 1, 0);
    float x = -5 + fmodf(t, 10);
    color(170, 110, 50, 255); place(&cube, x, 0.6f, 0, 0.6f, 0.6f, 0.6f, 1, 0);
    color(220, 60, 60, 255); place(&cube, x - 1.1f, 0.9f, 0, 0.35f, 0.9f, 0.35f, 1, 0);
    color(60, 110, 230, 255); place(&cube, 5 * cosf(t), 0.9f, 5 * sinf(t) * 0.5f + 5, 0.35f, 0.9f, 0.35f, cosf(t), sinf(t));
}

enum { S_COURT, S_OBJ, S_STATIC, S_MESH, S_FILL, S_N };
static const char *sname[S_N] = {"courtyard", "moving_boxes", "static_boxes", "moving_spheres", "fullscreen_layers"};
static const int tris[S_N] = {12, 12, 12, SEG * RING * 2, 2};

static void scene(int s, int n, float t) {
    if (s == S_COURT) { camera(t, 17, 11); courtyard(t); return; }
    if (s == S_FILL) {
        camera(t, 17, 11);
        courtyard(t);
        Mtx id; guMtxIdentity(id);
        GX_LoadProjectionMtx(ortho, GX_ORTHOGRAPHIC);
        GX_LoadPosMtxImm(id, GX_PNMTX0);
        GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_REG, 0, GX_DF_NONE, GX_AF_NONE);
        GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
        GX_SetCullMode(GX_CULL_NONE);
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
        for (int i = 0; i < n; i++) {
            float o = t * 0.2f + i * 0.37f;
            color(120 + (i * 50) % 130, 150, 255 - (i * 30) % 120, 40);
            GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
            vtx(-1, -1, -1, 0, 0, 1, o, o);
            vtx(1, -1, -1, 0, 0, 1, o + 4, o);
            vtx(1, 1, -1, 0, 0, 1, o + 4, o + 3);
            vtx(-1, 1, -1, 0, 0, 1, o, o + 3);
            GX_End();
        }
        return;
    }
    const float E = 20;
    camera(t, 34, 26);
    color(70, 80, 90, 255); place(&cube, 0, -0.25f, 0, E, 0.25f, E, 1, 0);
    if (s == S_STATIC) {
        int k = n / CHUNK, g = (int)ceilf(sqrtf(k));
        float sc = 2 * E / (g * 16);
        for (int i = 0; i < k; i++) {
            color(150 + (i * 37) % 100, 140 + (i * 61) % 100, 130 + (i * 23) % 100, 255);
            place(&chunk[i % NCHUNK], -E + (i % g + 0.5f) * 16 * sc, 0, -E + (i / g + 0.5f) * 16 * sc, sc, sc * 2, sc, 1, 0);
        }
        return;
    }
    int g = (int)ceilf(sqrtf(n));
    float cell = 2 * E / g, r = cell * 0.32f;
    if (r > 1.5f) r = 1.5f;
    float cs[16], sn[16];
    for (int i = 0; i < 16; i++) { cs[i] = cosf(t * 1.5f + i); sn[i] = sinf(t * 1.5f + i); }
    for (int i = 0; i < n; i++) {
        if (i % 32 == 0) color(120 + (i * 7) % 130, 100 + (i * 13) % 150, 110 + (i * 3) % 140, 255);
        place(s == S_MESH ? &sphere : &cube, -E + (i % g + 0.5f) * cell, r + 0.2f * r * (1 + sn[i & 15]),
              -E + (i / g + 0.5f) * cell, r, r, r, cs[i & 15], sn[i & 15]);
    }
}

static int cmp(const void *a, const void *b) { u32 x = *(u32 *)a, y = *(u32 *)b; return (x > y) - (x < y); }
static u32 sub[MAXF], tot[MAXF], frm[MAXF];
static char screen[S_N][100];

// Returns p95 total work in microseconds.
static u32 run(int s, int n, u64 dur, float *fps_out) {
#ifdef RUNSTAMP
    char ph[32];
    snprintf(ph, sizeof ph, "%s %d", sname[s], n);
    stamp_phase(ph);
#endif
    int f = 0, late = 0, late2 = 0;
    u64 ss = 0, st = 0;
    VIDEO_WaitVSync();
    u64 start = now(), prev = start, t;
    do {
        u64 a = now();
        scene(s, n, (a % 100000000ULL) / 1e6f);
#ifdef RUNSTAMP
        /* Time the stamp on its own and keep it out of measured work. */
        GX_DrawDone();
        uint64_t s0 = now();
        stamp_draw_gx(mode->fbWidth, mode->efbHeight);
        restore_gx();
        GX_DrawDone();
        uint32_t sc = now() - s0;
        stamp_cost(sc);
        a += sc;
#endif
        GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
        GX_SetColorUpdate(GX_TRUE);
        cur ^= 1;
        GX_CopyDisp(fb[cur], GX_TRUE);
        u64 b = now();
        GX_DrawDone();
        u64 c = now();
        VIDEO_SetNextFramebuffer(fb[cur]);
        VIDEO_Flush();
        VIDEO_WaitVSync();
        if (home()) exit(0);
        t = now();
        u32 dt = t - prev; prev = t;
        sub[f] = b - a; tot[f] = c - a; frm[f] = dt;
        ss += b - a; st += c - a;
        if (dt > 25000) late++;
        if (dt > 41700) late2++;
        f++;
    } while (t - start < dur && f < MAXF);
    qsort(tot, f, 4, cmp); qsort(sub, f, 4, cmp); qsort(frm, f, 4, cmp);
    int i95 = (f * 95 + 99) / 100 - 1;
    float fps = f * 1e6f / (t - start);
    *fps_out = fps;
    OUT("%s,%d,%d,%d,%.2f,%u,%u,%u,%u,%u,%d,%d\n", sname[s], n, n * tris[s], f, fps,
        (unsigned)(ss / f), (unsigned)(st / f), (unsigned)tot[f / 2], (unsigned)tot[i95], (unsigned)tot[f - 1], late, late2);
    return tot[i95];
}

static void serve(void) {
    s32 r; int tries = 0;
    while ((r = net_init()) == -EAGAIN && tries++ < 200) usleep(100000);
    for (int t = 0; r >= 0 && t < 300 && !net_gethostip(); t++) usleep(100000);
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(4311); sa.sin_addr.s_addr = INADDR_ANY;
    s32 ls = -1;
    if (r >= 0 && net_gethostip()) {
        ls = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
        if (ls >= 0 && (net_bind(ls, (struct sockaddr *)&sa, sizeof sa) < 0 || net_listen(ls, 2) < 0)) { net_close(ls); ls = -1; }
    }
    if (ls >= 0) { net_fcntl(ls, F_SETFL, 4); printf("results ready on port 4311\n"); }
    else printf("network unavailable\n");
    u64 t0 = now();
    while (now() - t0 < 600000000ULL) {
        VIDEO_WaitVSync();
        if (home()) break;
        if (ls < 0) continue;
        struct sockaddr_in peer; socklen_t pl = sizeof peer;
        s32 c = net_accept(ls, (struct sockaddr *)&peer, &pl);
        if (c < 0) continue;
        net_fcntl(c, F_SETFL, 4);
        int off = 0, quit = 0; u64 t1 = now();
        while (now() - t1 < 15000000ULL) {
            if (off < olen) {
                s32 w = net_write(c, out + off, olen - off > 1024 ? 1024 : olen - off);
                if (w > 0) off += w;
            } else {
                char b; s32 g = net_read(c, &b, 1);
                if (g == 1) { quit = b == 'Q'; break; }
                if (g == 0) break;
            }
            usleep(5000);
        }
        net_close(c);
        if (quit) break;
    }
    if (ls >= 0) net_close(ls);
}

#ifdef RUNSTAMP
int main(int argc, char **argv) {
    stamp_init(argc, argv, "gx-bench");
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
    guOrtho(ortho, 1, -1, -1, 1, 0, 10);

#ifdef RUNSTAMP
    OUT("# run=%s build=%s\n", stamp_run_id(), stamp_build());
#endif
    OUT("# gx_bench tv=%u fb=%ux%u wide=%d dl=%u,%u,%u mem1_free=%u mem2_free=%u\n", (unsigned)mode->viTVMode,
        mode->fbWidth, mode->xfbHeight, wide, (unsigned)cube.n, (unsigned)sphere.n, (unsigned)chunk[0].n,
        (unsigned)SYS_GetArena1Size(), (unsigned)SYS_GetArena2Size());
    OUT("series,count,tris,frames,fps,submit_us,total_us,p50_us,p95_us,max_us,over1,over2\n");

    static const int steps[] = {1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384, 512};
    static const int base[S_N] = {9, 50, CHUNK, 10, 1};
    for (int s = 0; s < S_N; s++) {
        int best60 = 0, best30 = 0;
        for (unsigned i = 0; i < (s ? sizeof steps / sizeof *steps : 1); i++) {
            int n = base[s] * steps[i];
            float fps;
            u32 p = run(s, n, s ? STEP_US : 10000000ULL, &fps);
            if (fps > 59) best60 = n;
            if (fps > 29.5f) best30 = n;
            if (p > STOP_US) break;
        }
        snprintf(screen[s], sizeof screen[s], "%-18s 60fps<=%d 30fps<=%d\n", sname[s], best60, best30);
    }
#ifdef RUNSTAMP
    OUT("# stamp_us mean=%u max=%u\n", (unsigned)stamp_cost_mean(), (unsigned)stamp_cost_max());
#endif
    OUT("END\n");
    console_init(fb[cur], 40, 40, mode->fbWidth - 40, mode->xfbHeight - 40, mode->fbWidth * 2);
    printf("WAI GX load test\n\n");
    for (int s = 0; s < S_N; s++) printf("%s\n", screen[s]);
    serve();
    return 0;
}
