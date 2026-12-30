---
title: "SVC-023 - WiiLlama NC-Deck v2.4 Cyberdeck/Matrix UI, Hot-Swapper, and WKV1 KV Cache"
description: "Documents the 640x480 dirty-rectangle YUYV Cyberdeck HUD and falling Matrix digital-rain terminal, JetBrainsMono Nerd Font baking, zero-leak MEM2 model hot-swapper, and atomic WKV1 KV-prefix cache in WiiLlama NC-Deck v2.4."
section: site-version-control
sectionLabel: "Site / Version Control"
order: "023"
slug: "svc-023-wii-cyberdeck-matrix-ui-and-hot-swapper"
tags: [wii, wiillama, ui, cyberdeck, matrix, mem2, kv-cache, powerpc]
status: published
draft: false
created: "2026-12-30"
updated: "2026-12-30"
version: "v0.1.0"
maturity: budding
epistemic_status: established
relatedNotes: ["svc-022-wii-llm-benchmark-harness", "svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge", "adr-018-wii-native-llm-runtime-and-transfer", "les-006-wiillama-embedded-tokenizer-and-mem2", "rb-002-wii-native-llm-target"]
---

# SVC-023 - WiiLlama NC-Deck v2.4 Cyberdeck/Matrix UI, Hot-Swapper, and WKV1 KV Cache

This note documents the interactive frontend and offline runtime upgrades in `wiillama/` (`WiiLlama // NC-Deck v2.4`), derived from `ved1j/WiiLlama` (`1f4ce7dd188cb14c5bdc9508553bec84e74f9782`, MIT). All UI rendering, model discovery, `MEM2` arena rewind, `Sampler` resizing, and `WKV1` KV-prefix caching run completely offline on a retail Nintendo Wii (`4.3U`).

## Objective: Responsive Offline Console UX Without Heap Drift

Stock `WiiLlama` rendered a static light-themed interface, highlighted the `MODEL` badge (`H_MODEL`) without handling clicks, and lacked dynamic `Sampler` resizing or `MEM2` arena reclamation across model switches. `NC-Deck v2.4` solves three operational goals:

1. **Zero-tearing, low-overhead `640x480` UI:** Blit only modified `YUYV` regions to the external framebuffer (`XFB`) while running live Matrix digital rain during token generation.
2. **Offline multi-model cycling with `0 B` leak:** Auto-discover `WLM1`/`WLM2` `.bin` models across `sd:/` and `usb:/` plus embedded `stories260K`, reclaim `MEM2` deterministically on swap, and prevent `MEM1` `Sampler` buffer overflows when switching from small (`vocab=512`) to large (`vocab=32002`) vocabularies.
3. **Sub-second cold chat warm-up:** Persist the primed system-prompt KV state (`WKV1`) to SD so `Minueza-32M-Chat` reloads in `~0.30s` instead of repeating `15.45s` of cold prefill on every boot.

## Function and Process: UI Pipeline & Font Baking

### 1. Dirty-Rectangle `640x480` `YUYV` Framebuffer Blitting

The renderer maintains an offscreen `640x480` 32-bit RGB canvas (`GW=640`, `GH=480` in `wiillama/wii/source/gfx.h:6-7`) and tracks up to `MAX_DIRTY = 24` dirty rectangles (`wiillama/wii/source/gfx.h:16-17`, `gfx.c:6-7`):

- `gfx_mark()` (`wiillama/wii/source/gfx.c:13-34`) aligns horizontal bounds to even `YUYV` macropixel columns (`r.x0 &= ~1; r.x1 = (r.x1 + 1) & ~1;` at `gfx.c:20-21`) and merges overlapping rectangles before `gfx_mark_all()` (`gfx.c:37-38`) falls back on full-frame invalidation.
- `yuyv()` (`wiillama/wii/source/main.c:48`) and `convert()` (`main.c:59`) convert only the dirty rectangles (`for (int i = 0; i < gfx_ndirty; i++) convert(...)`, `main.c:88-89`) into the hardware `YUYV` XFB after an initial `0x07080F` clear (`main.c:99`).

### 2. Rasterized `JetBrainsMono Nerd Font` (`SIL OFL 1.1`)

`wiillama/tools/gen_fonts.py` pre-rasterizes ASCII glyphs `32..126` (95 glyphs) from `JetBrainsMono Nerd Font` TTFs (`Medium` 15px/12px, `Bold` 13px/14px/19px, `ExtraBold` 19px) into six 8-bit anti-aliased atlases (`font_body`, `font_small`, `font_tile`, `font_title`, `font_btn`, `font_big`) emitted to `wiillama/wii/source/font_data.c` (`187,388` bytes) alongside the `128x48` Homebrew Channel `icon.png`. Font attribution and `SIL Open Font License 1.1` terms are preserved in `wiillama/fonts/OFL.txt`.

### 3. Cyberdeck HUD vs Live Matrix Digital-Rain Screens

`wiillama/wii/source/ui.c:55` defines five screens split by `is_matrix_scr()` (`ui.c:58`):

- **Terminator Cyberdeck HUD (`SCR_LOADING`, `SCR_HOME`, `SCR_INPUT`):** Uses high-contrast neon accents over deep void (`CP_VOID = 0x07080F` at `ui.c:20`, `CP_YELLOW = 0xFCEE0A` at `ui.c:27`, `CP_CYAN = 0x00F0FF` at `ui.c:29`, `CP_RED = 0xFF003C` at `ui.c:31`, `CP_GREEN = 0x00FF9F` at `ui.c:32`).
- **Live Matrix Digital-Rain + CRT Phosphor Inference (`SCR_STORY`, `SCR_CHAT`):** Renders falling digital-rain gutters (`matrix_glyphs[32][7]`, `paint_matrix_region`, `matrix_step_gutters`, `paint_matrix_bar_bg` at `ui.c:257-354`) with `#00FF41` (`MX_BRIGHT` at `ui.c:46`) CRT phosphor text and a matching Matrix reticle cursor (`cursor_matrix` at `ui.c:430, 460-462`).

## Task and Structure: Offline Hot-Swapper & `WKV1` Cache

### 1. Model Discovery & Deterministic `MEM2` Rewind

At startup (`wiillama/wii/source/main.c:998-1003`), `main.c` aligns and checkpoints `mem2_model_base = ((uintptr_t)SYS_GetArena2Lo() + 31) & ~(uintptr_t)31;` (`main.c:25, 998`) immediately after permanent UI/XFB allocations, then calls `discover_models(argc, argv, fat_ok)` (`main.c:767`, invoked at `1002`) to scan `sd:/apps/wiillama/`, `usb:/apps/wiillama/`, `sd:/wiillama/`, and `usb:/wiillama/` for `WLM1`/`WLM2` `.bin` files plus built-in `stories260K`.

Operators cycle models via:
- Pointing at `H_MODEL` (`ui.h:14`, `ui.c:675, 690-691, 1335`) and pressing **A** (forward) or **B** (backward), or navigating between `H_TEMP` and `H_MODEL` with the D-Pad (`main.c:1070-1084`).
- Pressing Wiimote **2** or GameCube **Z** (`K_SWAP_NEXT` at `main.c:231`), Wiimote **1** (`K_SWAP_PREV` at `main.c:232`), or USB keyboard **Tab**.

On every swap:
1. `llm_free()` (`wiillama/wii/source/llm.c:170-182`), `tok_free()` (`llm.c:452-460`), `sampler_free()` (`llm.c:543-547`), and `chat_free()` (`main.c:899`) release all `MEM1` heap metadata (`wq..w3`, `Tokenizer`, `Sampler`, `Chat`).
2. `SYS_SetArena2Lo((void *)mem2_model_base)` (`main.c:907`) rewinds the `MEM2` bump allocator (`main.c:32`) in O(1) time with zero fragmentation.
3. `sampler_init()` (`llm.c:524-541`) checks `s->cap < vocab_size` (`llm.c:525`) and reallocates `probindex` and `seen` before updating `s->cap = vocab_size` (`llm.c:530`), preventing the `512 -> 32002` `MEM1` buffer overflow documented in [[les-006-wiillama-embedded-tokenizer-and-mem2]].

### 2. Atomic `WKV1` System-Prompt KV-Prefix Snapshot

`wiillama/wii/source/main.c:796-896` implements `<model_path>.kv` (`model.bin.kv`, `3.12 MiB` for `Minueza-32M-Chat`):
- **Save (`save_prime_kv()`, `main.c:864-896`):** After cold `chat_prime()`, writes a `WKV1` header encoding magic, version, model dimensions, and prompt hash, then atomically replaces `<model_path>.kv` (`fwrite`/`fflush`/`remove`/`rename` at `main.c:880-895`).
- **Load (`main.c:828-835`):** Validates `WKV1` magic, version, and dimensions before restoring `key_cache` and `value_cache` directly into `MEM2`, cutting warm chat startup from `15.45s` (`8.61 tok/s`) to `~0.30s`.

## Physical Verification

- **Host Sanitizer Suite:** Passed 12 full model hot-swap cycles (`260K -> 15M -> 32M`) and 16 UI render passes under GCC AddressSanitizer (`ASan`) and UndefinedBehaviorSanitizer (`UBSan`) with `0` errors.
- **Retail Wii `4.3U` Hardware:** `Minueza-32M-Chat` measured `42.01 / 53.87 MiB` `MEM2` in headless `wiillama-bench.dol` (`43.18 MiB` budgeted in interactive `boot.dol` including the `1,228,800 B` UI canvas), `0` spillovers, `0 B` 10-turn heap drift, and `2e15bbd4b84c5f84` greedy 128-token FNV-1a parity; hardened `v2.4` `boot.dol` SHA-256 `8959bbfee99f49339a4818559eb7ecc0e6c9f295a6d6dd04145d40b148411e39` (`2,153,056` bytes).
