// Bounded media codecs for Whistle and Mirage: PNG encode, PNG/BMP preview decode, WAV load.
// Host-portable C99, no heap: callers pass every buffer. All input files are untrusted.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef WIILLAMA_DECK_MEDIA_H
#define WIILLAMA_DECK_MEDIA_H
#include <stddef.h>
#include <stdint.h>

// Sketch canvas: one palette index (0..15) per pixel. Output is a 4-bit indexed PNG.
#define PNG_WORK_BYTES (64u * 1024u)
// Returns bytes written, or 0 when the result does not fit in cap. rgb holds ncolors * 3 bytes.
size_t png_encode_indexed(const uint8_t *px, int w, int h, const uint8_t *rgb, int ncolors,
                          uint8_t *out, size_t cap, void *work, size_t work_bytes);

typedef struct { int width, height, is_png, bridge_ok; } ImageInfo;  // bridge_ok: PNG the bridge accepts as is
#define IMG_MAX_DIM 2048
#define IMG_WORK_BYTES (128u * 1024u)
int image_probe(const uint8_t *data, size_t len, ImageInfo *info);  // 0 / -1
// Decode PNG (8-bit gray, GA, RGB, RGBA; 1/2/4/8-bit gray or palette; not interlaced) or BMP (24/32-bit, 8-bit
// palette, uncompressed) and box-scale it to fit dw x dh, letterboxed in black. dst is 0x00RRGGBB, dw * dh.
// Works row by row, so memory does not depend on the source size. Returns 0, or -1 with *err set.
int image_decode_fit(const uint8_t *data, size_t len, uint32_t *dst, int dw, int dh,
                     void *work, size_t work_bytes, const char **err);
// Quantize a decoded preview to 16 grays for png_encode_indexed (used to send BMP and unsupported PNG sizes).
void image_to_gray16(const uint32_t *src, int n, uint8_t *px, uint8_t rgb[48]);

typedef struct { int rate, channels; const uint8_t *pcm; size_t bytes; } WavInfo;  // pcm: little-endian s16
#define ASR_MAX_SECONDS 5
// Parse RIFF/WAVE PCM16, 8..48 kHz, 1-2 channels. Clips to ASR_MAX_SECONDS and to 320000 bytes. 0, or -1 with *err.
int wav_parse(const uint8_t *data, size_t len, WavInfo *out, const char **err);

#endif
