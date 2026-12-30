# wai // Native Nintendo Wii Cyberdeck & Matrix Small-LLM Suite

Native C99 small language model runtime, Terminator Cyberdeck + Matrix CRT interface, ephemeral authenticated SD deployment server, and deterministic hardware benchmark harness for retail Nintendo Wii (`4.3U` PowerPC 750CL Broadway `729 MHz` + Hollywood GX/TEV GPU `243 MHz` + Macronix DSP `121.5 MHz`, no custom cIOS required).

## Repository Layout

- **`wiillama/` (`WiiLlama // NC-Deck v2.4`):**
  - Terminator Cyberdeck HUD (`#07080F`, `#FCEE0A`, `#00F0FF`, `#FF003C`, `#00FF9F`) on boot, home, and OSK input screens (`SCR_LOADING`, `SCR_HOME`, `SCR_INPUT`) with rasterized `JetBrainsMono Nerd Font` (`wii/source/font_data.c`, `dist/sd/apps/wiillama/icon.png`).
  - Live falling Matrix digital-rain gutters and `#00FF41` CRT phosphor terminal during raw inference (`SCR_STORY` and `SCR_CHAT`).
  - Offline multi-model hot-swapper (`SD`/`USB` `WLM1`/`WLM2` `.bin` discovery + built-in `stories260K`), overflow-safe `MEM2` bump allocator with `SYS_SetArena2Lo` rewind, dynamic `Sampler` capacity resizing, and atomic `WKV1` (`model.bin.kv`) system-prompt KV-prefix snapshots (`~0.30s` reload vs `15.45s` cold prime on `Minueza-32M-Chat`).
  - Headless `60.75 MHz` hardware timebase benchmark target (`wii/Makefile.bench`, `wii/source_bench/bench_main.c`).
- **`iiama2/` (`iiama2.c` + `libogc 3.2.x` `GQR7` IRQ-clobber fix):**
  - Hollywood TEV pixel-shader matrix multiplication (`split`, `clamp8`, `exact11`) and `121.50 MHz` DSP bandwidth probes for `stories15M`.
  - Fixes `Exception (Alignment)` crashes under `devkitPPC r51` / `libogc 3.2.1` (`tuxedo`) by reloading `GQR7` (`mtspr 919` + `isync`) before `qk4_s8` and `axpy_s8` after `GX_DrawDone()` yields in `LWP_ThreadSleep`.
- **`ftpii-sd/`:**
  - Clean-room single-client ephemeral `sd:/`-only FTP responder (`2121/tcp` + passive port ring `21210..21229`) with constant-time session password check, `4 MiB` `MEM2`-staged resumable `SITE PUTAT` writes, and on-console RFC 6234 `SITE SHA256` verification. Zero NAND, OTP, SEEPROM, DVD, or USB libraries linked.
- **`benchmarks/`:**
  - `ftp_deploy.py`: Python stdlib client for `ftpii-sd` with loopback `selftest`, `MEM2`-staged chunked upload/resume, and SHA-256 verification.
  - `roofline_cactus.py`: Hardware-calibrated Wii `MEM1`/`MEM2`/TEV roofline calculator (`--selftest` within `0.78%` of `Cactus-Compute/needle3` `needle3.cact` byte size) modeling 2-bit `Needle-3` (`121M`) and vocabulary-pruned `Qwen3.8` / `Qwen4` hybrid DeltaNet architectures.
  - `content/`: Architecture Decision Record (`adr-018`), Operations Runbook (`rb-002`), Hardware Baseline (`svc-022`), Enhancement Request (`er-040`), and Lessons Learned (`les-006`).

## Verified Retail Wii `4.3U` Hardware Highlights

- **`MEM1` (`24 MiB` 1T-SRAM, `21.57 MiB` free at boot):** `408 MB/s` CPU stream, `498.5 MB/s` DSP DMA.
- **`MEM2` (`64 MiB` GDDR3, `53.87 MiB` usable below IOS ceiling `0x935e0000`):** `147 MB/s` CPU stream, `168.9 MB/s` DSP DMA.
- **Internal Front SD (`FAT32`):** `10.20 - 10.26 MiB/s` sequential read (`3.30s` cold read for `33.7 MiB` `Minueza-32M-Chat`).
- **Broadway CPU (`wiillama-bench.dol`, 100% greedy 128-token FNV-1a parity vs Linux `fp32`):**
  - `stories260K`: `231.00 tok/s` (`0.90 MiB` `MEM2`, FNV `3360c6bfb605ff89`).
  - `stories15M`: `6.84 tok/s` from `MEM2` (`19.82 MiB` `MEM2`, FNV `57adca229b132b06`).
  - `Felladrin/Minueza-32M-Chat` (`WLM2` `int8`, `1024` ctx): `4.60 tok/s` (`42.01 / 53.87 MiB` `MEM2`, `0` spillovers, `0 B` 10-turn heap drift, FNV `2e15bbd4b84c5f84`).
- **Hollywood TEV GPU (`iiama2` on `stories15M`, all 6 TEV stage hashes verified):**
  - `12.66 tok/s` (`MEM1` CPU, `1.85x` vs `MEM2` CPU), `25.38 tok/s` (`split`), and `61.89 tok/s` (`GPU, fast (clamp8)`, `9.05x` vs `MEM2` CPU).

## Building & Self-Testing

With `devkitPPC` (`wii-dev`) installed under `/opt/devkitpro`:

```bash
source /etc/profile.d/devkit-env.sh
make -C wiillama/wii
make -C iiama2
make -C ftpii-sd

gcc -O2 -Wall -Wextra ftpii-sd/source/ftpii_sd.c -o ftpii-sd/ftpii_sd_host
python3 benchmarks/ftp_deploy.py selftest ftpii-sd/ftpii_sd_host
python3 benchmarks/roofline_cactus.py --selftest
```

## License & Credits

See [LICENSE](LICENSE) for full details:
- Original components (`ftpii-sd/`, `benchmarks/`, NC-Deck Cyberdeck/Matrix UI, hot-swapper, `WKV1` cache, and `GQR7` fixes): MIT License (`Copyright (c) 2026 IngeniiImperator`).
- `wiillama/`: Derived from [ved1j/WiiLlama](https://github.com/ved1j/WiiLlama) (MIT) and [karpathy/llama2.c](https://github.com/karpathy/llama2.c) (MIT), with rasterized glyphs from `JetBrainsMono Nerd Font` (`SIL Open Font License 1.1`, see `wiillama/fonts/OFL.txt`).
- `iiama2/`: Derived from [brysontang/iiama2.c](https://github.com/brysontang/iiama2.c) (MIT) and [karpathy/llama2.c](https://github.com/karpathy/llama2.c) (MIT).
