---
title: "SVC-024 - NC-Deck v2.5 Functional Cactus Trio, MEM1/MEM2 Co-Residency, and Dory Bridge"
description: "Documents the NC-Deck v2.5 interactive Cyberdeck architecture in wiillama/ and cactus/bridge/: MEM1 Needle v1 + MEM2 Minueza-32M-Chat co-residency, deterministic local tools, PNG/BMP/WAV codecs, IOS58 UAC1 mic capture, and WMSH offload to Whistle, Mirage, and Needle 3 on Linux or Dory."
section: site-version-control
sectionLabel: "Site / Version Control"
order: "024"
slug: "svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge"
tags: [wii, wiillama, nc-deck, cactus-compute, needle, whistle, mirage, dory, wmsh, mem1, mem2]
status: published
draft: false
created: "2026-12-30"
updated: "2026-12-30"
version: "v0.1.0"
maturity: budding
epistemic_status: working
relatedNotes: ["svc-023-wii-cyberdeck-matrix-ui-and-hot-swapper", "svc-022-wii-llm-benchmark-harness", "rb-003-cactus-suite-and-multi-wii-mesh", "adr-019-wii-hardware-ram-and-mesh-architecture", "er-040-wii-cactus-needle-2bit-port", "les-006-wiillama-embedded-tokenizer-and-mem2"]
---

# SVC-024 - NC-Deck v2.5 Functional Cactus Trio, MEM1/MEM2 Co-Residency, and Dory Bridge

<!-- echelon: Objective -->
## Objective: End-to-End Wii Cyberdeck Integrating Needle, Whistle, and Mirage

`NC-Deck v2.5` extends `WiiLlama // NC-Deck v2.4` ([[svc-023-wii-cyberdeck-matrix-ui-and-hot-swapper]]) from an offline text/story chat UI into a functional Cyberdeck integrating all three Cactus Compute small-model capabilities (`Needle` tool-calling, `Whistle` ASR, and `Mirage` OCR/VLM) within the physical memory ceilings of retail Nintendo Wii (`4.3U`) hardware ([[adr-019-wii-hardware-ram-and-mesh-architecture]]):

1. **Single-console `MEM1` + `MEM2` co-residency:** Keep `Cactus-Compute/needle` `v1` (`WNL1` `int4`, `16.58 MB`) resident inside `MEM1` (`24 MiB` 1T-SRAM) while `Minueza-32M-Chat` (`42.01 MiB` weights + KV/run state) or `stories15M` (`19.82 MiB`) runs in `MEM2` (`51.87 MiB` `Arena2` below `0x933e0000`), with zero heap spillover (`MALLOC_MEM2 = 0`).
2. **Defense-in-depth tool execution:** Route unambiguous requests via zero-latency C rules first; when local `Needle v1` (~25s for the 6-tool schema) or bridged `Needle 3` (`10L`/`20L`, `100-360 ms`) selects a tool, extract ONLY the allowlisted tool name from model output and re-derive every argument from the user's own text in C.
3. **Optional LAN offload (`cactus-bridge` & `Dory`):** Offload `Whistle` (`96 MiB` VmHWM) and `Mirage` (`201 MiB` VmHWM, exceeding `64 MiB` `MEM2`), plus sub-second `Needle 3` (`10L`/`20L`), over big-endian `WMSH` (`4310/tcp`) to `cactus/bridge/cactus_bridge.py` on Linux or the `Dockerfile.dory` (`ARM64` Jetson Nano / `amd64`) container, while degrading cleanly when offline.

<!-- echelon: Function -->
## Function: Module & Protocol Responsibilities

| Component | Source Files | Responsibility |
|-----------|--------------|----------------|
| Co-resident `Needle v1` wrapper | `wiillama/wii/source/needle_rt.c`, `cactus/wii-needle/source/needle.c` | Carves `Needle v1` `int4` weights/tables from `SYS_GetArena1Hi()` while reserving `2 MiB` `MEM1` for `malloc`, aliases temporary `enc_q`/`enc_k`/`enc_v` inside `dec_cross_k` (`-1.00 MiB` `MEM2`), and defuses `<tag` prompt injection in user input. |
| Deterministic tools & notes | `wiillama/wii/source/deck_tools.{c,h}` | Exact floating-point/int53 calculator (`-ffast-math`-safe `volatile` ops), countdown timer, hardware status, and atomic `.tmp -> .bak -> .md` crash-recoverable notes under `SD:/wai/notes/`. |
| Media codecs (`PNG` / `BMP` / `WAV`) | `wiillama/wii/source/deck_media.{c,h}` | Bounded `PNG` (1/2/4/8-bit gray/indexed, RGB, RGBA; custom zlib/deflate) and `BMP` decode/box-scale + 4-bit indexed `PNG` encoder (`SKETCH_H = 430` canvas and `640x480` 16-gray vision conversion) + PCM `WAV` parser (`0` `malloc`). |
| IOS58 UAC1 USB mic capture | `wiillama/wii/source/audio_mic.c` | UAC1 descriptor parser, 64-tap windowed-sinc `8..48 kHz -> 16 kHz` resampler, and `DCFlushRange`/`DCInvalidateRange`-coherent `/dev/usb/ven` isochronous capture (`--wrap=IOS_Open`, `--wrap=IOS_Close`). |
| Non-blocking `WMSH` bridge client | `wiillama/wii/source/bridge_client.{c,h}`, `json_lite.{c,h}`, `wii-mesh-worker/include/mesh_proto.h` | Dedicated worker thread (`LWP` on Wii, `pthread` on Linux) speaking `WMSH_OP_PING` (`6`), `WMSH_OP_ASR_WHISTLE` (`8`), `WMSH_OP_VLM_MIRAGE` (`9`), and `WMSH_OP_TOOL_NEEDLE3` (`10`) with `32 KiB` `CHUNK_CONT`/`CHUNK_END` streaming and millisecond `bridge_cancel()`. |
| UI screens & application glue | `wiillama/wii/source/ui.{c,h}`, `deck_app.{c,h}`, `hw_status.c`, `main.c` | Adds `SCR_TOOLS`, `SCR_SKETCH` (Wiimote IR whiteboard), `SCR_VISION` (`SD:/wai/images/` inspector), Matrix tool cards, HUD timer/bridge indicators, push-to-talk **B** trigger, and `DECK_SELFTEST=1` target. |
| `cactus-bridge` & `Dory` + `.cact` probe | `cactus/bridge/{cactus_bridge.py,Dockerfile.dory,probe_whistle_cact.py}` | Single-file `WMSH` server wrapping `cactus-compute==4.0.0` (`Whistle`, `Mirage`, `Needle 3` `LRU` slice pool) with fail-closed `--allow` binding, dark-sketch inversion + handwriting rescaling, and read-only `whistle.cact` (`CACT v3`) memory probe. |

<!-- echelon: Process -->
## Process: Memory Co-Residency & Request Flows

### 1. `MEM1` / `MEM2` Co-Residency Budget (`wiillama.elf.map` Verified)

In `wiillama/wii/build/wiillama.elf.map`, `Arena1` spans `0x803ca100..0x81800000` (`21,192,448 B` = `20.21 MiB` free before `main()`) and `Arena2` spans `0x90002000..0x933e0000` (`54,386,688 B` = `51.87 MiB` below `__ipcbufferLo`):

- **`MEM1` (`MALLOC_MEM2 = 0` in `needle_rt.c:20`):** `Needle v1` `int4` (`needle_v1_q4.wnl` + WNLT hash + hot scratch) carves `~16.13 MiB` from `Arena1Hi`, preserving `>= 2.00 MiB` (`MEM1_RESERVE`) for `Tokenizer`, `Sampler`, `Chat`, and `stdio` heap allocations (`~1.46 MiB` measured peak) with `malloc` NULL guards across `llm.c` so `MEM1` pressure never corrupts `MEM2`.
- **`MEM2` (`mem2_model_base` checkpoint in `main.c:1102`):** Aliasing `Needle` encoder temporary `enc_q`/`enc_k`/`enc_v` (`1.00 MiB`) inside `dec_cross_k` (`cactus/wii-needle/source/needle.c:491-505`) and sizing `MEDIA_BYTES` to `GW * GH + WMSH_VLM_MAX_BYTES` (`831,488 B` in `deck_app.c:22`) reduces permanent `MEM2` allocations before `mem2_model_base` from `11,193,600 B` (`10.68 MiB`, which would have left `41.19 MiB` and overflowed `Minueza-32M-Chat` by `853.6 KB`) down to **`9,927,936 B` (`9.47 MiB`)**. That leaves **`44,458,752 B` (`42.40 MiB`)** above `mem2_model_base`, fitting full `Minueza-32M-Chat` (`44,046,688 B` = `42.01 MiB`) with **`412,064 B` (`402.4 KiB`)** of spare `MEM2` headroom.

### 2. Tool Routing, Voice, Sketch, and Vision Flows

1. **Tool routing (`deck_app.c:389-410`, `deck_tools.c:890-960`):** `deck_route_rules()` handles clear arithmetic, timers, notes, status, vision, and voice phrases instantaneously in C. Ambiguous requests query `Needle 3` (`WMSH_OP_TOOL_NEEDLE3`, `tau=0.75`) when `cactus-bridge` is online, or local `Needle v1` (`nrt_select()`, ~25s on `SCR_TOOLS` or when `[needle] local=always`). `deck_call_from_name()` discards model-generated JSON arguments and extracts parameters strictly from the user's message.
2. **Voice (`deck_app.c:480-635`):** Holding **B** in `SCR_CHAT` records `16 kHz` `s16be` PCM via `audio_mic.c` (or opens the `SD:/wai/audio/*.wav` picker when no USB mic is present) and streams `32 KiB` `WMSH_OP_ASR_WHISTLE` chunks to `cactus-bridge`.
3. **Sketch & Vision (`deck_app.c:676-845`, `cactus_bridge.py:238-304`):** `SCR_SKETCH` encodes the `640x430` 4-bit indexed canvas (`<= 25 KB` PNG) and sends `WMSH_OP_VLM_MIRAGE` (`VLM_SKETCH`); `cactus-bridge` inverts dark backgrounds (`mean < 80`) and rescales canvas-tall handwriting to `32 px` stroke height for `Mirage` OCR. `SCR_VISION` previews `PNG`/`BMP` files from `SD:/wai/images/` and sends native `PNG` or converted `640x480` 16-gray `PNG` for OCR (`1`) or scene description (`2`).

<!-- echelon: Task -->
## Task: Security & Hardware-Coherency Controls

1. **PowerPC 750CL DMA cache coherency (`audio_mic.c:248-386`, `main.c:143`):** Every IOS58 `/dev/usb/ven` control and isochronous buffer in cached `MEM2` executes explicit `DCFlushRange` before writes/transfers and `DCInvalidateRange` (rounded to 32-byte cache lines) before CPU reads.
2. **Fail-closed network & zero telemetry (`cactus_bridge.py:34-41, 616-662, 1396-1430`, `Dockerfile.dory:24-29`):** `cactus_bridge.py` disables `CACTUS_TELEMETRY`, `NEEDLE_TELEMETRY`, `DO_NOT_TRACK`, `HF_HUB_DISABLE_TELEMETRY`, and `HF_XET_TELEMETRY_ENABLED` before imports, resolves cached `needle3.cact` locally without Hugging Face pings, checks `IHDR` dimensions before zlib decompression, caps high-frequency stipple runs in `_stroke_heights()`, and refuses non-loopback `--host` without `--allow` (`WAI_BRIDGE_ALLOW`) or explicit `--allow-any`.
3. **Feasibility probe (`cactus/bridge/probe_whistle_cact.py`):** Confirms read-only that `whistle.cact` (`16.92 MB` CACT v3 CQ weights + `~15-26 MB` fp32 mel/stem/encoder activations) fits standalone `53.87 MiB` `MEM2` if CACT v3 CQ kernels are ever built under [[er-040-wii-cactus-needle-2bit-port]], but CANNOT co-reside with `Minueza-32M-Chat` (`42.01 MiB` `MEM2`) or `Needle v1` (`16.13 MiB` `MEM1`), validating the `WMSH` bridge offload architecture.

<!-- echelon: Structure -->
## Structure: Key Artifacts & Digests

- `wiillama/wii/wiillama.dol` (`NC-Deck v2.5`): `2,544,864 B`, SHA-256 `1dbeb417d429eeff30c5f6ff45d425a4f7e57587168edaf6c443845c87d88bf4`
- `wiillama/wii/wiillama-selftest.dol` (`DECK_SELFTEST=1`): `2,567,392 B`, SHA-256 `f815497032bab73e1bfd8ab41590b7320b63271e495b9b3dbfbdba44cb2306a0`
- `wii-mesh-worker/build/wii-mesh-worker.dol`: `1,143,264 B`, SHA-256 `34dbfc9906821b9d8503c38e4f517cae5af83b905eaacfa1eb92a571078b1975`
- `cactus/wii-needle/build/wii-needle.dol`: `547,008 B`, SHA-256 `2b937c78419d82ccae2ddaa9692919d6222b0a4baf50b5c7cf961a1cd877eff8`
- `cactus/bridge/Dockerfile.dory`: `ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09`

<!-- echelon: Physical -->
## Physical Verification Status (Host Verified vs Console Pending)

- **Verified on Linux x86_64 (`ASan` + `UBSan` + `TSan` + Live `cactus-compute==4.0.0` Loopback):**
  - `audio_mic_test`: `131,441` checks, `0` failures (UAC1 parser + 8..48 kHz sinc resampler).
  - `deck_tools_test`: `2,395,392` checks (`300,000` fuzz rounds), `0` failures.
  - `deck_media_test`: `544,495` checks (`408` encoded PNGs pixel-exact in `cactus_bridge.py`, `400,000` mutations), `0` failures.
  - `ui_deck_test`: `43,937` checks across all screens + allocation-failure injection + unset-RTC bounds, `0` failures.
  - `bridge_client_test`: `364/364` passed under `ASan+UBSan` (hostile server + live `cactus_bridge.py` `Whistle`/`Mirage`/`Needle 3 20L`, `1.2 ms` cancel latency) and `277/277` passed under `ThreadSanitizer` (`0` data races).
  - `deck_app_test`: `48/48` end-to-end scripted controller + live `cactus_bridge.py` checks passed (`0` failures).
  - `cactus_bridge.py --selftest` & `--selftest-live`, `probe_whistle_cact.py --selftest`, `needle_host_asan --selftest`, and `wii-mesh-worker-host --selftest`: all **PASS**.
- **Pending Physical Hardware Execution:** Flashing `wiillama.dol` (`1dbeb417...`) and `wiillama-selftest.dol` (`f8154970...`) to retail Wii `4.3U` (`<WII_LAN_IP>`), exercising live LAN `cactus-bridge` from console, and testing a physical USB Audio Class 1 microphone over `IOS58` `/dev/usb/ven` remain pending hardware execution.
