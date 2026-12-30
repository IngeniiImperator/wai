---
title: "Add NC-Deck v2.5 functional Cactus trio, MEM1/MEM2 co-residency, and Dory WMSH bridge"
slug: "2026-12-30-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge"
date: "2026-12-30"
version: "v0.1.1"
session_scope: "Implement and remediate NC-Deck v2.5 across wiillama/, cactus/bridge/, cactus/wii-needle/, and wii-mesh-worker/: co-resident MEM1 Needle v1 + MEM2 Minueza-32M-Chat budget fix, PowerPC DMA cache coherency in audio_mic.c, deterministic tools/notes/codecs, non-blocking WMSH bridge client, fail-closed cactus_bridge.py + Dockerfile.dory, and Norma/Gaia documentation."
pr: [2]
changed:
  - "cactus/bridge/{cactus_bridge.py,Dockerfile.dory,requirements.dory.txt,probe_whistle_cact.py,README.md} and cactus/LICENSE-APACHE-2.0 (NEW): WMSH TCP bridge serving Whistle ASR, Mirage VLM/OCR/Sketch, and Needle 3 (2L..20L LRU pool) with fail-closed --allow binding, zero-telemetry env pinning, IHDR pre-zlib dimension guard, and Jetson Nano ARM64 / amd64 container."
  - "wiillama/wii/source/{deck_app,deck_tools,deck_media,bridge_client,json_lite,needle_rt,audio_mic,hw_status}.{c,h} and deck_hw.h (NEW): NC-Deck v2.5 tools, atomic SD notes, PNG/BMP/WAV codecs, non-blocking WMSH client, MEM1 Needle v1 wrapper (MALLOC_MEM2 = 0), and DCFlushRange/DCInvalidateRange-coherent IOS58 UAC1 mic capture."
  - "cactus/wii-needle/source/needle.c: alias encoder-only enc_q/enc_k/enc_v scratch inside dec_cross_k, reclaiming 1.00 MiB of MEM2 so Minueza-32M-Chat (42.01 MiB) fits co-resident with Needle v1 inside 51.87 MiB Arena2 with 402 KiB spare."
  - "wiillama/wii/source/{main.c,ui.c,ui.h,llm.c} and wii-mesh-worker/source/{mesh_net.c,mesh_worker.c}: add SCR_TOOLS, SCR_SKETCH, SCR_VISION, DECK_SELFTEST=1, draw_clock() negative-RTC bounds clamping, llm.c malloc NULL guards, partial-load Arena2 unwind, atomic non-blocking mesh_send_all_ex stop_flag polling, and memcpy float endian swap."
  - "wiillama/tools/{audio_mic_test,bridge_client_test,deck_app_test,deck_media_test,deck_tools_test,ui_deck_test}.c and host_stub/ (NEW): Linux ASan/UBSan/TSan and live cactus_bridge.py verification harnesses."
  - "benchmarks/content/notes/site-version-control/svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge.md (NEW), rb-003 (v0.2.0), PROVENANCE.md, scratchpad.md, CONTINUATION_PROMPT.md, and README files: document NC-Deck v2.5 architecture, digests, and Norma/Gaia hygiene fixes."
stable:
  - "Needle v1 WNL1 greedy parity, 4-stage WMSH POSIX loopback parity (stories260K and stories15M), and existing SD v2.4 deployment digests remain intact until live Wii 4.3U v2.5 deployment."
opened:
  - "nc-deck-v2-5-live-wii-and-uac1-mic-validation"
resolved: []
filing: []
tags: [wii, wiillama, nc-deck, cactus-bridge, dory, needle, whistle, mirage, security]
draft: false
---

# Add NC-Deck v2.5 functional Cactus trio, MEM1/MEM2 co-residency, and Dory WMSH bridge

**Author:** Syntaxis

`NC-Deck v2.5` wires local `MEM1`-resident `Needle v1`, deterministic local Cyberdeck tools (`system_status`, `sd_notes`, `math_eval`, `timer_alarm`), `SCR_SKETCH` and `SCR_VISION` media pipelines, `IOS58` UAC1 microphone capture, and `WMSH` (`4310/tcp`) offload to `cactus-bridge` (`Whistle`, `Mirage`, `Needle 3`) on Linux or `Dory` (`NVIDIA Jetson Nano ARM64`).

## Why

`Whistle` (`96 MiB` VmHWM) and `Mirage` (`201 MiB` VmHWM) exceed the Wii's physical `64 MiB` `MEM2` bank, whereas `Needle v1` (`int4`, `16.13 MiB`) fits inside `24 MiB` `MEM1` alongside `Minueza-32M-Chat` (`42.01 MiB`) in `MEM2` once `1.21 MiB` of redundant `MEM2` cache/media scratch is reclaimed. Combining local `MEM1`/`MEM2` co-residency with optional `WMSH` offload delivers sub-second speech, OCR/vision, and `Needle 3` routing when on LAN while keeping chat, model hot-swap, notes, math, timer, and `Needle v1` 100% functional offline.

## Key design decisions

- **`MEM1`/`MEM2` co-residency reclamation ([[svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge]], [[adr-019-wii-hardware-ram-and-mesh-architecture]]):** Aliasing `enc_q`/`enc_k`/`enc_v` inside `dec_cross_k` (`needle.c`) and right-sizing `MEDIA_BYTES` (`deck_app.c`) leaves `42.40 MiB` free above `mem2_model_base` inside `51.87 MiB` `Arena2`, fitting `Minueza-32M-Chat` (`42.01 MiB`) with `402.4 KiB` spare and `MALLOC_MEM2 = 0`.
- **PowerPC cache coherency & non-blocking `WMSH` cancel (`audio_mic.c`, `mesh_net.c`, `bridge_client.c`):** Added explicit `DCFlushRange`/`DCInvalidateRange` cache-line management around IOS58 USB DMA buffers and preserved `O_NONBLOCK` during `mesh_send_all_ex` with atomic `stop_flag` loads so **B**/Home cancels in `< 10 ms`.
- **Fail-closed `cactus-bridge` & zero telemetry (`cactus/bridge/`):** Defaulted `--host` to `127.0.0.1`, required `--allow <WII_LAN_IP>` (`WAI_BRIDGE_ALLOW`) on non-loopback binds, checked PNG `IHDR` dimensions before zlib decompression, and pinned all Cactus/HF telemetry flags off prior to module imports.

## Verification

- **PowerPC `devkitPPC r51-1` builds:** `wiillama.dol` (`1dbeb417...`), `wiillama-selftest.dol` (`f8154970...`), `wii-mesh-worker.dol` (`34dbfc99...`), and `wii-needle.dol` (`2b937c78...`) compiled cleanly with zero warnings.
- **Host `ASan` + `UBSan` + `TSan` & live `cactus-compute==4.0.0` suites:** Passed `audio_mic_test` (`131,441` checks), `deck_tools_test` (`2,395,392` checks), `deck_media_test` (`544,495` checks), `ui_deck_test` (`43,937` checks), `bridge_client_test` (`364/364` ASan+live, `277/277` TSan), `deck_app_test` (`48/48` live end-to-end), `cactus_bridge.py --selftest` & `--selftest-live`, `probe_whistle_cact.py --selftest`, `needle_host_asan --selftest`, and `wii-mesh-worker-host --selftest`.
- **Pending hardware gate:** Live retail Wii `4.3U` (`<WII_LAN_IP>`) console execution of `v2.5` `wiillama.dol` / `wiillama-selftest.dol` and physical USB UAC1 microphone testing remain open.

## Related

- [[svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge]]
- [[svc-023-wii-cyberdeck-matrix-ui-and-hot-swapper]]
- [[rb-003-cactus-suite-and-multi-wii-mesh]]
- [[adr-019-wii-hardware-ram-and-mesh-architecture]]
