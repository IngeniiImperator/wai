// On-console copy-only BootMii NAND archive helper.
// Copies SD-root nand.bin and keys.bin. Does not read or write console NAND.
//
// Copyright (c) 2026 Syntaxis. SPDX-License-Identifier: MIT

#include "nand_archive.h"

#include <fat.h>
#include <gccore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <wiiuse/wpad.h>

static void *xfb;
static GXRModeObj *rmode;

static void wait_home(void) {
    printf("\nPress HOME to exit.\n");
    while (1) {
        WPAD_ScanPads();
        if (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) break;
        VIDEO_WaitVSync();
    }
}

static int wait_confirm(const char *prompt) {
    printf("%s\n", prompt);
    printf("A = continue    B = cancel\n");
    while (1) {
        u32 down;
        WPAD_ScanPads();
        down = WPAD_ButtonsDown(0);
        if (down & WPAD_BUTTON_A) return 1;
        if (down & (WPAD_BUTTON_B | WPAD_BUTTON_HOME)) return 0;
        VIDEO_WaitVSync();
    }
}

int main(void) {
    NaConfig cfg;
    NaResult res;
    struct statvfs vfs;
    uint64_t free_b = 0;

    VIDEO_Init();
    WPAD_Init();
    rmode = VIDEO_GetPreferredMode(NULL);
    xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    console_init(xfb, 20, 20, rmode->fbWidth, rmode->xfbHeight, rmode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(rmode);
    VIDEO_SetNextFramebuffer(xfb);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();

    printf("NAND archive vault\n");
    printf("Copies BootMii nand.bin and keys.bin on the SD card.\n");
    printf("Console NAND is not read or written.\n\n");

    if (!fatInitDefault()) {
        printf("ERROR: SD card mount failed.\n");
        wait_home();
        return 1;
    }
    if (statvfs("sd:/", &vfs) == 0) {
        free_b = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
    }
    printf("Archive path: sd:/wai/nand-archive/\n");
    printf("Free space: %llu MiB\n", (unsigned long long)(free_b / (1024ULL * 1024ULL)));
    printf("Required free space: 530 MiB\n");
    printf("golden ready: %s\n\n", na_golden_ready("sd:") ? "yes" : "no");

    na_config_default(&cfg);
    printf("A = archive current SD-root pair\n");
    printf("1 = restore golden/ to SD root\n");
    printf("2 = copy archive folders to USB\n");
    printf("HOME = exit\n");

    while (1) {
        u32 down;
        WPAD_ScanPads();
        down = WPAD_ButtonsDown(0);
        if (down & WPAD_BUTTON_HOME) break;
        if (down & WPAD_BUTTON_A) {
            if (!wait_confirm("Copy current nand.bin and keys.bin into the archive?")) {
                printf("Archive cancelled.\n");
            } else if (na_archive("sd:", "4.3U", &cfg, &res) == 0) {
                printf("Archived to %s\n", res.dest);
                printf("nand SHA-256 %s\n", res.nand_sha256);
            } else {
                printf("ERROR: %s\n", res.error);
            }
        } else if (down & WPAD_BUTTON_1) {
            if (!wait_confirm("Restore golden/ to SD-root nand.bin and keys.bin?")) {
                printf("Restore cancelled.\n");
            } else if (na_restore("sd:", "golden", &cfg, &res) == 0) {
                printf("Restored golden/ to SD root.\n");
                if (res.archived_current[0]) printf("Previous root pair saved at %s\n", res.archived_current);
            } else {
                printf("ERROR: %s\n", res.error);
            }
        } else if (down & WPAD_BUTTON_2) {
            if (!wait_confirm("Copy archive folders to usb:/wai/nand-archive/?")) {
                printf("USB copy cancelled.\n");
            } else if (na_usb_copy("sd:", "usb:", &cfg, &res) == 0) {
                printf("USB copy finished at %s\n", res.dest);
            } else {
                printf("ERROR: %s\n", res.error);
            }
        }
        VIDEO_WaitVSync();
    }
    return 0;
}
