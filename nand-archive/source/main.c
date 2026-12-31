// On-console copy-only BootMii NAND archive helper.
// Copies nand.bin and keys.bin. Does not read or write console NAND.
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

static void print_dests(unsigned dests) {
    printf("Destinations: %s%s%s\n",
           (dests & NA_DEST_SD) ? "SD" : "",
           ((dests & NA_DEST_SD) && (dests & NA_DEST_USB)) ? " and " : "",
           (dests & NA_DEST_USB) ? "USB" : (!(dests & NA_DEST_SD) ? "none" : ""));
}

int main(void) {
    NaConfig cfg;
    NaResult res;
    char src[8];
    unsigned dests = 0;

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
    printf("Copies BootMii nand.bin and keys.bin.\n");
    printf("Console NAND is not read or written.\n\n");

    if (!fatInitDefault()) {
        printf("ERROR: storage mount failed.\n");
        wait_home();
        return 1;
    }
    if (na_volume_mounted("sd:")) dests |= NA_DEST_SD;
    if (na_volume_mounted("usb:")) dests |= NA_DEST_USB;
    if (na_find_source("sd:", "usb:", src, sizeof src) == 0) printf("Source pair: %s/nand.bin\n", src);
    else printf("Source pair: missing on SD and USB\n");
    printf("SD mounted: %s\n", na_volume_mounted("sd:") ? "yes" : "no");
    printf("USB mounted: %s\n", na_volume_mounted("usb:") ? "yes" : "no");
    print_dests(dests);
    printf("golden on SD: %s\n", na_golden_ready("sd:") ? "yes" : "no");
    printf("golden on USB: %s\n\n", na_golden_ready("usb:") ? "yes" : "no");

    na_config_default(&cfg);
    printf("Left = toggle SD destination\n");
    printf("Right = toggle USB destination\n");
    printf("A = archive to the selected volumes\n");
    printf("1 = restore golden/ to SD root\n");
    printf("HOME = exit\n");

    while (1) {
        u32 down;
        WPAD_ScanPads();
        down = WPAD_ButtonsDown(0);
        if (down & WPAD_BUTTON_HOME) break;
        if (down & WPAD_BUTTON_LEFT) {
            dests ^= NA_DEST_SD;
            print_dests(dests);
        } else if (down & WPAD_BUTTON_RIGHT) {
            dests ^= NA_DEST_USB;
            print_dests(dests);
        } else if (down & WPAD_BUTTON_A) {
            if (!dests) {
                printf("Select SD, USB, or both.\n");
            } else if (na_find_source("sd:", "usb:", src, sizeof src) != 0) {
                printf("ERROR: missing nand.bin and keys.bin\n");
            } else if (!wait_confirm("Copy current nand.bin and keys.bin to the selected volumes?")) {
                printf("Archive cancelled.\n");
            } else if (na_archive_dests(src, "sd:", "usb:", dests, "4.3U", &cfg, &res) == 0) {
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
        }
        VIDEO_WaitVSync();
    }
    return 0;
}
