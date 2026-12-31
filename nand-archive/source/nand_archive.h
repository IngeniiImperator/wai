// Copy-only BootMii NAND archive vault. FAT file copies only.
// Zero NAND, OTP, SEEPROM, DVD, or USB NAND libraries.
//
// Copyright (c) 2026 Syntaxis. SPDX-License-Identifier: MIT
#ifndef NAND_ARCHIVE_H
#define NAND_ARCHIVE_H

#include <stddef.h>
#include <stdint.h>

#define NA_NAND_SIZE 0x21000000u
#define NA_NAND_SIZE_WITH_KEYS (NA_NAND_SIZE + 0x400u)
#define NA_KEYS_SIZE 1024u
#define NA_MIN_FREE_BYTES (530u * 1024u * 1024u)
#define NA_PATH_MAX 256
#define NA_HASH_HEX 65
#define NA_DEST_SD 1u
#define NA_DEST_USB 2u

typedef struct {
    int fixture;
    uint64_t min_free;
    char today[16];
} NaConfig;

typedef struct {
    char dest[NA_PATH_MAX];
    char nand_sha256[NA_HASH_HEX];
    char keys_sha256[NA_HASH_HEX];
    char archived_current[NA_PATH_MAX];
    char error[160];
} NaResult;

void na_config_default(NaConfig *cfg);
int na_pair_present(const char *root);
int na_volume_mounted(const char *root);
int na_find_source(const char *sd_root, const char *usb_root, char *out, size_t cap);
int na_archive(const char *sd_root, const char *label, const NaConfig *cfg, NaResult *out);
int na_archive_to(const char *src_root, const char *dest_root, const char *label, const NaConfig *cfg, NaResult *out);
int na_archive_dests(const char *src_root, const char *sd_root, const char *usb_root, unsigned dests,
                     const char *label, const NaConfig *cfg, NaResult *out);
int na_restore(const char *sd_root, const char *folder, const NaConfig *cfg, NaResult *out);
int na_usb_copy(const char *sd_root, const char *usb_root, const NaConfig *cfg, NaResult *out);
int na_golden_ready(const char *sd_root);
int na_sha256_file(const char *path, char out_hex[NA_HASH_HEX]);

#endif
