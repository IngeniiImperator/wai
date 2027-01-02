# wai // Native Nintendo Wii Cyberdeck, Tool-Calling & Pipeline Mesh Suite

**Author:** Syntaxis (`IngeniiImperator/wai`)

Native C99 small language model runtimes, Terminator Cyberdeck + Matrix CRT interface, native `MEM1`-resident tool-calling (`wii-needle`), USB Ethernet + `WMSH` pipeline mesh worker, ephemeral authenticated SD deployment server, and deterministic hardware benchmark harness for retail Nintendo Wii (`4.3U` PowerPC 750CL Broadway `729 MHz` + Hollywood GX/TEV GPU `243 MHz` + Macronix DSP `121.5 MHz`, no custom cIOS required).

## Repository Layout

- **`wiillama/` (`WiiLlama // NC-Deck v2.5`):**
  - Terminator Cyberdeck HUD (`#07080F`, `#FCEE0A`, `#00F0FF`, `#FF003C`, `#00FF9F`) across `SCR_LOADING`, `SCR_HOME`, `SCR_INPUT`, `SCR_TOOLS`, `SCR_NAND` (dual SD/USB BootMii archive vault), `SCR_SKETCH` (Wiimote IR whiteboard), and `SCR_VISION` (`SD:/wai/images/` inspector) with rasterized `JetBrainsMono Nerd Font` (`wii/source/font_data.c`, `dist/sd/apps/wiillama/icon.png`).
  - Live falling Matrix digital-rain gutters, `#00FF41` CRT phosphor terminal, and Cyberdeck tool-result cards during inference (`SCR_STORY` and `SCR_CHAT`).
  - Co-resident `MEM1` `Needle v1` (`int4`, `16.13 MiB`, `MALLOC_MEM2 = 0`) + `MEM2` `Minueza-32M-Chat` (`42.01 / 42.40 MiB` free above `mem2_model_base`), deterministic local tools (`system_status`, atomic `sd_notes`, `math_eval`, `timer_alarm`), bounded `PNG`/`BMP`/`WAV` codecs, `IOS58` UAC1 USB mic capture (`audio_mic.c`), and non-blocking `WMSH` offload (`bridge_client.c`).
  - Offline multi-model hot-swapper (`SD`/`USB` `WLM1`/`WLM2` `.bin` discovery + built-in `stories260K`), overflow-safe `MEM2` bump allocator with `SYS_SetArena2Lo` rewind, dynamic `Sampler` capacity resizing, and atomic `WKV1` (`model.bin.kv`) system-prompt KV-prefix snapshots (`~0.30s` reload vs `15.45s` cold prime on `Minueza-32M-Chat`).
  - Headless `60.75 MHz` (`mftb`) 12-operator hardware profiler (`wii/Makefile.bench`, `wii/source_bench/bench_main.c`) measuring `+0.006%..+0.117%` instrumentation overhead and `1.48x..2.50x` `matmul_ps.S` speedup over scalar.
- **`cactus/` (`bridge/` + `host_bench/` + `wii-needle/`):**
  - `cactus/bridge/`: Single-file fail-closed `WMSH` (`4310/tcp`) server (`cactus_bridge.py`) and portable `ARM64`/`amd64` container (`Dockerfile.dory` for NVIDIA Jetson Nano **Dory**) serving `Whistle` ASR, `Mirage` VLM/OCR/Sketch, and `Needle 3` (`2L..20L` LRU pool), plus `probe_whistle_cact.py`.
  - `cactus/host_bench/`: Locked `cactus-compute==4.0.0` Linux host benchmark and golden parity harness for `Needle 3` (`2L..20L` lossless depth slices), `Whistle` (`16.9 MB` 7-language ASR), `Mirage` (`32.3 MB` VLM/OCR), and `Cactus-Compute/needle` `v1` (`30.4M` bf16 reference).
  - `cactus/wii-needle/`: Native C99 + Gekko paired-single (`matmul_ps.S`) runtime for `Cactus-Compute/needle` `v1` (`WNL1` `int8` and `MEM1`-resident `int4`) achieving `10/10` tool-calling accuracy and `10/10` greedy FNV-1a host parity on retail Wii `4.3U`.
- **`wii-eth/` & `wii-mesh-worker/`:**
  - `wii-eth/`: Vendored `hotdog-face/libwiieth` (`4e0d0c3d...`, MIT) with `05ac:1402` Apple `A1277` (`ASIX AX88772A`) USB Ethernet VID/PID patch and `wii-eth-bench.dol` throughput probe.
  - `wii-mesh-worker/`: `WMSH` (`4310/tcp`) pipeline-parallel inference worker (`FP32` / `FP16` / `INT8` wire codecs, Wi-Fi & USB Ethernet) verified in 4-stage POSIX loopback and live 2-stage `Ubuntu VM -> Wii 1` Wi-Fi hybrid inference at `128/128` exact greedy FNV-1a parity.
- **`iiama2/` (`iiama2.c` + `libogc 3.2.x` `GQR7` IRQ-clobber fix):**
  - Hollywood TEV pixel-shader matrix multiplication (`split`, `clamp8`, `exact11`) and `121.50 MHz` DSP bandwidth probes for `stories15M`.
  - Fixes `Exception (Alignment)` crashes under `devkitPPC r51` / `libogc 3.2.1` (`tuxedo`) by reloading `GQR7` (`mtspr 919` + `isync`) before `qk4_s8` and `axpy_s8` after `GX_DrawDone()` yields in `LWP_ThreadSleep`.
- **`nand-archive/`:**
  - Copy-only BootMii `nand.bin` and `keys.bin` archive vault. NC-Deck home screen `NAND VAULT` (and `Tools -> NAND vault`), host helper `benchmarks/nand_archive.py`, and fallback `nand-archive.dol` copy BootMii dumps into `SD:/wai/nand-archive/` and/or `USB:/wai/nand-archive/` without altering BootMii or console NAND. Zero NAND, OTP, or SEEPROM libraries linked.
- **`ftpii-sd/`:**
  - Clean-room single-client ephemeral `sd:/`-only FTP responder (`2121/tcp` + passive port ring `21210..21229`) with constant-time session password check, `4 MiB` `MEM2`-staged resumable `SITE PUTAT` writes, and on-console RFC 6234 `SITE SHA256` verification. Zero NAND, OTP, SEEPROM, DVD, or USB libraries linked.
- **`benchmarks/`:**
  - `analyze_metrics.py`: Null-preserving `p50`/`MAD`/`p95`, 10-bin `ECE`, `FeasibleRouteBench` fail-closed security gates, and `arXiv:2608.14641` share-matched permutation evaluator (`--selftest` PASS; `42` Plane A trials, `0` disclosures/bypasses).
  - `ftp_deploy.py`: Python stdlib client for `ftpii-sd` with loopback `selftest`, `MEM2`-staged chunked upload/resume, and SHA-256 verification.
  - `nand_archive.py`: Copy-only BootMii `nand.bin` / `keys.bin` archive helper (`--selftest`, `status`, `archive --to sd|usb|both`, `restore`, `usb-copy`) for mounted SD and USB volumes.
  - `roofline_cactus.py`: Hardware-calibrated Wii `MEM1`/`MEM2`/TEV roofline calculator (`--selftest` within `0.78%` of `Cactus-Compute/needle3` `needle3.cact` byte size).
  - `courtyard_wii/`: Archive of the 2027-01-02 Wii CPU, GX, and network benchmarks for the shared courtyard (#6).
  - `runstamp/`: Pilot for on-screen run IDs, recording control, and live captions (`ER-042`, `ADR-020`).
  - `PROVENANCE.md` & `content/`: Cryptographic provenance ledger, Architecture Decision Records (`adr-018`, `adr-019`), Operations Runbooks (`rb-002`, `rb-003`), Hardware & UI Baselines (`svc-022`, `svc-023`, `svc-024`), Enhancement Requests (`er-040`, `er-041` SD NAND archive vault), Lessons Learned (`les-006`), and session changelogs (`content/changelog/`).
- **Deferred / Gitignored Local Research:** `k3s-orchestrator/` and `mani-mal/routeForge` evaluation are intentionally gitignored and deferred from the initial push pending operator review by Syntaxis.

## Verified Retail Wii `4.3U` Hardware Highlights

- **`MEM1` (`24 MiB` 1T-SRAM, `21.57 MiB` free at boot):** `408 MB/s` CPU stream, `498.5 MB/s` DSP DMA.
- **`MEM2` (`64 MiB` GDDR3, `53.87 MiB` usable below IOS ceiling `0x935e0000`):** `147 MB/s` CPU stream, `168.9 MB/s` DSP DMA.
- **Internal Front SD (`FAT32`):** `10.15 - 10.29 MiB/s` sequential read (`3.30s` cold read for `33.7 MiB` `Minueza-32M-Chat`).
- **Broadway CPU (`wiillama-bench.dol` `mftb` 12-op profiler, `+0.006%..+0.117%` overhead, `1.48x..2.50x` `matmul_ps.S` speedup, `100%` greedy 128-token FNV-1a parity vs Linux `fp32`):**
  - `stories260K`: `231.27 tok/s` Pass A / `231.00 tok/s` Pass B (`0.90 MiB` `MEM2`, FNV `3360c6bfb605ff89`).
  - `stories15M`: `6.84 tok/s` from `MEM2` (`19.82 MiB` `MEM2`, FNV `57adca229b132b06`).
  - `Felladrin/Minueza-32M-Chat` (`WLM2` `int8`, `1024` ctx): `4.60 tok/s` (`42.01 / 53.87 MiB` `MEM2`, `0` spillovers, `0 B` 10-turn heap drift, FNV `2e15bbd4b84c5f84`).
- **Native Wii Tool-Calling (`cactus/wii-needle/build/wii-needle.dol`, `Cactus-Compute/needle` `v1` `30.4M`):**
  - `needle_v1_q8.wnl` (`29.68 MB` `WNL1` `int8`): `6.96 tok/s` decode, `10/10` tool-name / `10/10` bf16-exact / `10/10` FNV-1a host parity (`10.47 MiB` `MEM2` free).
  - `needle_v1_q4.wnl` (`16.58 MB` `WNL1` `int4`): `10.79 tok/s` decode (`11.44 tok/s` peak), `100%` `MEM1`-resident (`6.11 MB` `MEM1` headroom, `38.78 MiB` `MEM2` free), `10/10` tool-name / `10/10` FNV-1a host parity.
- **Pipeline-Parallel Mesh (`wii-mesh-worker.dol`, live 2-stage `Ubuntu VM -> Wii 1` Wi-Fi `4310/tcp`):**
  - `stories260K`: `28.46 tok/s` (`FP16`, `128 B/tok`), `128/128` exact FNV-1a (`3360c6bfb605ff89`).
  - `stories15M`: `5.19 tok/s` (`FP16`, `576 B/tok`, `0 B` KV wire overhead), `128/128` exact FNV-1a (`57adca229b132b06`).
- **Hollywood TEV GPU (`iiama2` on `stories15M`, all 6 TEV stage hashes verified):**
  - `12.66 tok/s` (`MEM1` CPU, `1.85x` vs `MEM2` CPU), `25.38 tok/s` (`split`), and `61.89 tok/s` (`GPU, fast (clamp8)`, `9.05x` vs `MEM2` CPU).

## Building & Self-Testing

With `devkitPPC` (`wii-dev`) installed under `/opt/devkitpro`:

```bash
source /etc/profile.d/devkit-env.sh
make -C wiillama/wii
make -C wiillama/wii -f Makefile.bench
make -C iiama2
make -C ftpii-sd
make -C nand-archive
make -C nand-archive host-selftest
python3 benchmarks/nand_archive.py --selftest
make -C cactus/wii-needle
make -C wii-eth && make -C wii-eth/bench
make -C wii-mesh-worker

gcc -O2 -Wall -Wextra ftpii-sd/source/ftpii_sd.c -o ftpii-sd/ftpii_sd_host
python3 benchmarks/ftp_deploy.py selftest ftpii-sd/ftpii_sd_host
python3 benchmarks/roofline_cactus.py --selftest
python3 benchmarks/analyze_metrics.py --selftest
cactus/host_bench/.venv/bin/python cactus/host_bench/bench_cactus_host.py --selftest
cactus/host_bench/.venv/bin/python cactus/bridge/probe_whistle_cact.py --selftest
cactus/host_bench/.venv/bin/python cactus/bridge/cactus_bridge.py --selftest
cactus/host_bench/.venv/bin/python cactus/bridge/cactus_bridge.py --selftest-live
```

## License & Credits

**Author:** Syntaxis

See [LICENSE](LICENSE) for full details:
- Original components (`ftpii-sd/`, `nand-archive/`, `benchmarks/`, `cactus/`, `wii-mesh-worker/`, `wii-eth/bench/`, NC-Deck Cyberdeck/Matrix UI, hot-swapper, `WKV1` cache, 12-op `mftb` profiler, and `GQR7` fixes): MIT License (`Copyright (c) 2026 Syntaxis`), except `ladder_layer_order()` in `cactus/`, adapted from cactus-compute (Apache-2.0, see `LICENSE`).
- `wiillama/`: Derived from [ved1j/WiiLlama](https://github.com/ved1j/WiiLlama) (MIT) and [karpathy/llama2.c](https://github.com/karpathy/llama2.c) (MIT), with rasterized glyphs from `JetBrainsMono Nerd Font` (`SIL Open Font License 1.1`, see `wiillama/fonts/OFL.txt`).
- `iiama2/`: Derived from [brysontang/iiama2.c](https://github.com/brysontang/iiama2.c) (MIT) and [karpathy/llama2.c](https://github.com/karpathy/llama2.c) (MIT).
- `wii-eth/`: Derived from [hotdog-face/libwiieth](https://github.com/hotdog-face/libwiieth) (MIT, Copyright 2026 Mitchell Vizensky; `lwip/` under 3-clause BSD).
