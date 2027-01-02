/* Shows the stamp and accepts live captions on TCP 4311. Exits after 120 s or on HOME. */
#include "stamp.h"
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>

int main(int argc, char **argv) {
    VIDEO_Init();
    WPAD_Init();
    stamp_init(argc, argv, "stamp-demo");
    stamp_phase("waiting for captions");
    stamp_caption("wii", "Stamp demo running", 6000);
    stamp_listen(4311);
    GXRModeObj *m = VIDEO_GetPreferredMode(NULL);
    VIDEO_Configure(m);
    u32 *fb[2];
    for (int i = 0; i < 2; i++) {
        fb[i] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(m));
        VIDEO_ClearFrameBuffer(m, fb[i], 0x40804080);
    }
    VIDEO_SetNextFramebuffer(fb[0]);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    u64 t0 = gettime();
    for (int i = 1; ticks_to_secs(diff_ticks(t0, gettime())) < 120; i ^= 1) {
        WPAD_ScanPads();
        if (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) break;
        stamp_frame();
        stamp_blit_xfb(fb[i], m->fbWidth, m->xfbHeight);
        VIDEO_SetNextFramebuffer(fb[i]);
        VIDEO_Flush();
        VIDEO_WaitVSync();
    }
    stamp_shutdown();
    return 0;
}
