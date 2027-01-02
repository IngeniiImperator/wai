# Cryptographic Provenance & Artifact Lineage Ledger

**Project Author:** Syntaxis (`IngeniiImperator/wai`)

This ledger records pinned upstream source repositories, licenses, conversion artifacts, greedy 128-token FNV-1a parity hashes, operator/mesh verification summaries, and compiled Wii `.dol` binary digests for `IngeniiImperator/wai` (authored by **Syntaxis**). Raw per-boot `.audit/*.json` and `.audit/*.csv` machine dumps remain excluded via `.gitignore` (`meth-007` Lesson 11), and `.audit/stage1_vm_network.json` is explicitly excluded from public provenance. `k3s-orchestrator/` and `RouteForge` evaluation remain gitignored and deferred from the initial push pending operator review by Syntaxis. All LAN IP addresses, MAC octets, and host usernames are redacted (`<WII_LAN_IP>`, `00:1b:ea:xx:xx:xx`, `<BUILD_USER>`).

## 1. Pinned Upstream Sources & Toolchain

| Component | Upstream Source | Pinned Commit / Version | License | Evidence Lineage ID |
|-----------|-----------------|-------------------------|---------|---------------------|
| Interactive & CPU LLM Runtime | `ved1j/WiiLlama` | `1f4ce7dd188cb14c5bdc9508553bec84e74f9782` | `MIT` | `WAI-PROV-UPSTREAM-001` |
| GPU TEV & DSP Hardware Profiler | `brysontang/iiama2.c` | `6105e4d3e92c10e5de207b9eb56446a2f3a1eaf7` | `MIT` | `WAI-PROV-UPSTREAM-002` |
| 33M Chat Checkpoint | `Felladrin/Minueza-32M-Chat` | `cca87ef997249d165f31c61cf5a4dffade8a4dfa` | `Apache-2.0` | `WAI-PROV-UPSTREAM-003` |
| 2-Bit Tool-Calling Target (`Needle 3`) | `Cactus-Compute/needle3` | `d6c7d6a2e9655505e0f8e23339356dd1705900eb` (Stage 8 pin: `c95d25b4efa1e9601e785d92438e4ade0dbddbf8`) | `Apache-2.0` | `WAI-PROV-UPSTREAM-004` |
| 7-Language ASR Target (`Whistle`) | `Cactus-Compute/whistle` | `741118687e1f008f06d1351a402a731274789790` | `Apache-2.0` | `WAI-PROV-UPSTREAM-005` |
| VLM / OCR Target (`Mirage`) | `Cactus-Compute/mirage` | `8cc62ef4521c3508f8c2e35284c9742b43ee606b` | None declared at the pin (later `main` says `Apache-2.0`): do not redistribute | `WAI-PROV-UPSTREAM-006` |
| Native Wii Tool-Calling Target (`Needle v1`) | `Cactus-Compute/needle` | `5f89b4307696d669c3df1d38ae057e6e1728b107` | `MIT` | `WAI-PROV-UPSTREAM-007` |
| Cyberdeck UI Font | `JetBrainsMono Nerd Font` (`wiillama/fonts/OFL.txt`) | Baked `32..126` ASCII atlases | `SIL OFL 1.1` | `WAI-PROV-FONT-001` |
| Wii USB Ethernet Driver | `hotdog-face/libwiieth` | `4e0d0c3d8697b648efd9571f82daea588b65a531` (+ `05ac:1402` Apple `A1277` patch) | `MIT` (`lwip/` 3-clause BSD) | `WAI-PROV-MESH-001` |
| Host Policy Router | `mani-mal/routeForge` | Deferred / gitignored (`k3s-orchestrator/` excluded from initial push pending review by Syntaxis) | `Apache-2.0` | `WAI-PROV-ROUTE-001` |
| System-1 Classifier Sidecar | `BudEcosystem/Bud-Decision-Studio` | Deferred alongside `k3s-orchestrator/` (optional localhost HTTP sidecar `127.0.0.1:8420` only) | `null` (GitHub) / `Apache-2.0` (HF weights) | `WAI-PROV-ROUTE-002` |
| Host Benchmark & Bridge Suite | `cactus-compute` (`PyPI`) | `4.0.0` (wheel SHA-256 `28719a867c1eaf235847b8441f7ca50696cf3214d2da8b15faf66ca2070746e2`) | `Apache-2.0` | `WAI-PROV-HOST-001` |
| `Dory` Container Base Image | `ubuntu:24.04` (`cactus/bridge/Dockerfile.dory`) | `ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09` (`linux/arm64` & `linux/amd64`) | `Canonical / Ubuntu` | `WAI-PROV-DORY-BASE-001` |
| Toolchain Keyring | `https://apt.devkitpro.org/devkitpro-pub.gpg` | `EF43 0A2C 8815 36E3 E3CD  3D98 C9D6 72AF 4128 A2F1` | `devkitPro` | `WAI-PROV-TOOL-001` |
| Cross-Compiler & SDK | `devkitPPC` / `libogc` / `wiiload` | `r51-1` (`gcc 16.2.0`) / `3.2.1-1` / `0.5.3-1` | `GPL` / `zlib` | `WAI-PROV-TOOL-002` |

`devkitpro-pub.gpg` SHA-256: `534ce02efac65851a80e542b915d1650047c3c6df43c7e20be1375dfa9ab247f`.

## 2. Model Conversion, Cactus v4.0.0 Host Suite & Tokenizer Parity

| Artifact | Size (bytes) | SHA-256 | Notes | Evidence Lineage ID |
|----------|-------------:|---------|-------|---------------------|
| `Minueza-32M-Chat` (`model.bin`, `WLM2` `int8`) | `35,334,484` | `4a7b326ee37f551753bbf61bf99da85c4b8ae7e4a5de42702d6b6dd327af4d89` | `context=1024`, `vocab=32002` | `WAI-PROV-CONV-001` |
| `wiillama/wii/data/tokchat.bin` | `428,984` | `812e801b9044b6e22fed5a5fb0ce4bfd84071bbf2527217edb607fe68c1c957c` | Bit-identical to converted `tokchat.bin` | `WAI-PROV-CONV-002` |
| `cactus_compute-4.0.0-py3-none-any.whl` | `136,624` | `28719a867c1eaf235847b8441f7ca50696cf3214d2da8b15faf66ca2070746e2` | Locked in `cactus/host_bench/requirements.lock.txt` (`cactus_runtime` `6b6f1c75...`, `libcactus.so` `89ad23bd...`) | `WAI-PROV-CACTUS-WHL` |
| `Cactus-Compute/needle3` (`needle3.cact`, `20L`) | `35,335,380` | `c9d915eca282ed42d1a09b143b592adb4cc6744ffe2d294adf5cfc5548170c38` | `@ d6c7d6a2e9655505e0f8e23339356dd1705900eb`; slices `2L..16L` verified in `cactus/host_bench/README.md` | `WAI-PROV-CONV-003` |
| `Cactus-Compute/whistle` (`whistle.cact`) | `16,919,407` | `b6e02f048568ac5d01a2042556c658061e699acbc0aa2a1439f52f3d461dffeb` | `@ 741118687e1f008f06d1351a402a731274789790`; `55.0 ms` p50 (`1s`), `141.0 ms` p50 (`5s`), RTF `0.028-0.055`, `96.19 MiB` VmHWM | `WAI-PROV-CACTUS-WHISTLE` |
| `Cactus-Compute/mirage` (`mirage.cact`) | `32,308,515` | `d423d400d31edc63eb932ab58adc03ae536cd244b0c43ed9fd3745f91297185f` | `@ 8cc62ef4521c3508f8c2e35284c9742b43ee606b`; `995-1,883 ms` p50, `100%` valid JSON, `201.07 MiB` VmHWM | `WAI-PROV-CACTUS-MIRAGE` |
| `Cactus-Compute/needle` `v1` (`model.safetensors`) | `60,881,792` | `c5f9a3016e4537e492c362da5cb8ba05107d8595bec0d5ea5d8a65801db46531` | `@ 5f89b4307696d669c3df1d38ae057e6e1728b107` (`30.4M` bf16 reference for `wii-needle`) | `WAI-PROV-NEEDLE-V1-ST` |
| `cactus/wii-needle` (`needle_v1_q8.wnl`, `WNL1` `int8`) | `29,683,328` | `a4835cd900cd3b0bd7c81336853725a3aa63a6af739dd77ae484e84a1ed9eeff` | `6.96 tok/s` on Wii `4.3U`, `10/10` tool / `10/10` bf16 / `10/10` FNV-1a parity, `10.47 MiB` `MEM2` free | `WAI-PROV-NEEDLE-WNL-Q8` |
| `cactus/wii-needle` (`needle_v1_q4.wnl`, `WNL1` `int4`) | `16,576,128` | `40d1ce2df4ffba2ce6eb2f9ce794fc9b866d3e6faee20caefc379538a429fd6a` | `10.79 tok/s` (`11.44 tok/s` peak) `MEM1`-resident on Wii `4.3U`, `10/10` tool / `10/10` FNV-1a parity, `38.78 MiB` `MEM2` free | `WAI-PROV-NEEDLE-WNL-Q4` |

## 3. Greedy 128-Token FNV-1a Numerical Parity & Hardware Profiling

### 3.1 WiiLlama Broadway (`mftb` `60.75 MHz` 12-Operator Profiler vs Stage 7 Baseline)

All runs achieved `100%` bit-exact greedy 128-token FNV-1a parity between Wii PowerPC 750CL paired-single execution (`W_q8 * x_fp32`, Pass A unprofiled & Pass B profiled) and Linux `bench_host_fp32`, with `+0.006%..+0.117%` instrumentation overhead (`< 2%` ceiling) and `1.48x..2.50x` `matmul_ps.S` speedup over scalar (`Pass C`):

| Model | Wii Pass A/B `FNV-1a` | Host `fp32` `FNV-1a` | Pass B Overhead | `matmul_ps.S` Speedup | Pass A / Pass B `tok/s` | Evidence Lineage ID |
|-------|----------------------|----------------------|----------------:|----------------------:|------------------------:|---------------------|
| `stories260K` (`gs=64`) | `3360c6bfb605ff89` | `3360c6bfb605ff89` | `+0.117%` | `2.50x` (`2.5025x`) | `231.27 / 231.00` | `WAI-PROV-PARITY-260K` |
| `stories15M` (`gs=32`) | `57adca229b132b06` | `57adca229b132b06` | `+0.006%` | `1.48x` (`1.4786x`) | `6.836 / 6.836` | `WAI-PROV-PARITY-15M` |
| `Minueza-32M-Chat` (`gs=52`) | `2e15bbd4b84c5f84` | `2e15bbd4b84c5f84` | `+0.008%` | `1.48x` (`1.4824x`) | `4.599 / 4.598` | `WAI-PROV-PARITY-32M` |

Divergent scalar `!GEKKO` `q8` reference hashes: `bdc59d32b66d2507` (`stories260K`), `da30a5ae14784d95` (`stories15M` 32-step), `bdf78f93ac9bb4bc` (`Minueza-32M-Chat` 32-step; 128-step host `331781d9157c75e9`).

### 3.2 Native `wii-needle`, Multi-Stage `wii-mesh-worker`, & Plane A Metrics Verification

| Verification Target | Scope & Method | Verified Outcome | Evidence Lineage ID |
|---------------------|----------------|------------------|---------------------|
| `benchmarks/analyze_metrics.py` | `--selftest` + `42` Plane A delegation trials (`gaia-wai-v0.1.0`) | `--selftest` PASS; `0` unauthorized disclosures, `0` policy bypasses, `100%` pass rate (`12/12` `gaia_router`, `72.22%` cost savings vs `always_carbon`, `inconclusive` vs 1000-perm `arXiv:2608.14641` bound) | `WAI-PROV-METRICS-001` |
| `cactus/wii-needle` (`wii-needle.dol`) | `10`-prompt frozen tool suite on retail Wii `4.3U` (`WNL1` `int8` & `int4`) | `int8`: `6.96 tok/s`, `10/10` tool / bf16 / FNV-1a parity; `int4`: `10.79 tok/s` `MEM1`-resident (`6.11 MB` `MEM1` headroom, `38.78 MiB` `MEM2` free), `10/10` tool / FNV-1a parity (`7/10` bf16-exact) | `WAI-PROV-NEEDLE-WII-001` |
| `wii-mesh-worker` (4-stage POSIX loopback) | `4`-worker pipeline + `1000` `512 B` pings + `9` fuzz cases | `0` ping errors (`p50=32.51 us`), `allreduce_max_err=1.19e-07`, `9/9` fuzz pass, `128/128` exact FNV-1a (`3360c6bfb605ff89` & `57adca229b132b06`) | `WAI-PROV-MESH-LOOP-001` |
| `wii-mesh-worker` (Live 2-stage `Ubuntu VM -> Wii 1`) | Live Wi-Fi (`4310/tcp` `WMSH`) hybrid pipeline (`<WII_LAN_IP>`) | `128/128` exact FNV-1a parity (`3360c6bfb605ff89` @ `28.46 tok/s` `FP16` `128 B/tok`; `57adca229b132b06` @ `5.19 tok/s` `FP16` `576 B/tok`, `0 B` KV wire overhead); `WMSH_OP_SHUTDOWN` reopened HBC `4299/tcp` | `WAI-PROV-MESH-LIVE-001` |
| `NC-Deck v2.5` + `cactus-bridge` (Host ASan/UBSan/TSan & Live Loopback) | `6` C99 sanitizers + live `cactus_bridge.py` (`Whistle`, `Mirage`, `Needle 3 20L`) + `probe_whistle_cact.py` | `3,115,677` C assertions (`0` failures, `0` TSan data races, `1.2 ms` VLM cancel); `MEM2` co-residency verified in `wiillama.elf.map` (`42.40 MiB` free for `42.01 MiB` `Minueza-32M-Chat` + `MEM1` `Needle v1` `int4`); live SD is `v2.5` (`e7cc39c8...`); USB UAC1 mic test still pending | `WAI-PROV-DECK-V25-HOST-001` |
| `wii-eth-bench.dol` live Wi-Fi before-picture | Retail Wii `4.3U` IOS Wi-Fi, DOL `ef7cc41a...`, frames `<= 4096 B` | HELLO `nic_name=wifi`, `mem2_free=56209056`; best TCP `0.0296 MB/s` at payload `4076`; best UDP `0.0525 MB/s` at payload `1024` (`16/16`); wired Ethernet still unmeasured | `WAI-PROV-ETH-WIFI-001` |

## 4. Compiled Wii `.dol` & Verified SD Deployment Digests

### Active Compiled Binaries (`NC-Deck v2.5` + Wave 1/2)

| Artifact | Size (bytes) | SHA-256 | Supersedes / Notes | Evidence Lineage ID |
|----------|-------------:|---------|--------------------|---------------------|
| `wiillama/dist/sd/apps/wiillama/boot.dol` (`v2.5` staged) | `2,544,864` | `1dbeb417d429eeff30c5f6ff45d425a4f7e57587168edaf6c443845c87d88bf4` | `NC-Deck v2.5` (`wiillama/wii/wiillama.dol`); host/loopback verified. Live SD currently holds a different `v2.5` `boot.dol` (`2,543,296 B`, `e7cc39c8...`); staged dist was not written to SD | `WAI-PROV-DOL-WIILLAMA-V25` |
| `wiillama/wii/wiillama-selftest.dol` (`v2.5` `DECK_SELFTEST=1`) | `2,567,392` | `f815497032bab73e1bfd8ab41590b7320b63271e495b9b3dbfbdba44cb2306a0` | Headless on-console `NC-Deck v2.5` selftest binary (pending `wiiload` run) | `WAI-PROV-DOL-WIILLAMA-SELFTEST` |
| `wiillama/dist/sd/apps/wiillama/meta.xml` (`v2.5` staged) | `744` | `d21b4f734b592ed5c24bc7832acc8dde388fd57bcc2de6fd07c7a6049842c076` | `v2.5-cyberdeck` HBC metadata, coder `Syntaxis`. Live SD `meta.xml` is `697 B` `21b7f7f1...`, version `2.5`, coder still dual credit | `WAI-PROV-META-V25` |
| `iiama2/iiama2.dol` (`GQR7 + isync` hardened) | `653,792` | `9393e5c15835f1628ee62e2aef271a7fab09fd902ffbc29278fdbcb08c40df41` | Synced & `SITE SHA256` verified on `SD:/apps/iiama2/boot.dol` (supersedes `26aeb3d1...`) | `WAI-PROV-DOL-IIAMA2-HARDENED` |
| `ftpii-sd/ftpii-sd.dol` (`SITE PUT/PUTAT` bounds hardened) | `505,504` | `99684042c3a7a2c04e87384181e9c2dbf3cd56993c11dec7e2d5b91e62638429` | Ephemeral `wiiload` verified (`SITE EXIT` reopens HBC `4299/tcp`; supersedes `1c1f3a8d...`) | `WAI-PROV-DOL-FTPII-HARDENED` |
| `wiillama/wii/wiillama-bench.dol` (`mftb` 12-op profiler) | `1,905,312` | `1c0095ace1ffc866e4a83f1c7497c1ece35eb39af34e757572e4ff82dea41ec0` | Supersedes `ac32655c...` (`1,893,632 B`) and Stage 6 `e1e1966f...` (`1,891,168 B`) | `WAI-PROV-DOL-WIILLAMA-BENCH` |
| `iiama2/iiama2-bench.dol` | `654,784` | `82fff6f0b95170aea2ad56fcff504b42066e9df4344b2d9faadaa23bc0826db3` | Headless TEV / DSP benchmark | `WAI-PROV-DOL-IIAMA2-BENCH` |
| `cactus/wii-needle/build/wii-needle.dol` (`enc_q/k/v` aliased) | `547,008` | `2b937c78419d82ccae2ddaa9692919d6222b0a4baf50b5c7cf961a1cd877eff8` | Reclaims `1.00 MiB` `MEM2` (`dec_cross_k` alias; supersedes `546,464 B` `f172211c...` verified on Wii `4.3U`) | `WAI-PROV-DOL-WII-NEEDLE` |
| `wii-eth/build/wii-eth-bench.dol` | `472,352` | `ef7cc41a03582833cf6ff8a35a39e14ddf7c0beb75691a94f1411a8a02333098` | `libwiieth` (`4e0d0c3d...` + `05ac:1402` Apple `A1277`) Ethernet probe with `1400 B` socket chunks, mutex logging, and `64 KiB` worker stacks; supersedes `472,416 B` `956cc56c...` | `WAI-PROV-DOL-WII-ETH-BENCH` |
| `benchmarks/mem2_walk/mem2-walk.dol` | `443,392` | `a5ed59ff8d79b69badf087fde1f66d65eef40b9007de43b93f490fb7525b031c` | Read-only `0x94000000-0x97FFFFFF` walker; host selftest PASS; live stock walk still pending | `WAI-PROV-DOL-MEM2-WALK` |
| `wii-mesh-worker/build/wii-mesh-worker.dol` (`atomic stop_flag`) | `1,143,264` | `34dbfc9906821b9d8503c38e4f517cae5af83b905eaacfa1eb92a571078b1975` | Non-blocking `mesh_send_all_ex` + `memcpy` endian swap (supersedes `1,143,520 B` `78146092...` verified on Wii `4.3U`) | `WAI-PROV-DOL-WII-MESH-WORKER` |

### Last Verified Live SD Card State (`<WII_LAN_IP>`, Wii `4.3U`, MAC `00:1b:ea:xx:xx:xx`)

| SD Path | Size (bytes) | SHA-256 | `SITE SHA256` Verified | Evidence Lineage ID |
|---------|-------------:|---------|------------------------|---------------------|
| `SD:/apps/wiillama/boot.dol` (`v2.5` live) | `2,543,296` | `e7cc39c872f1424e71380406937d68fe75a8a10185d783f5d6f42cf74ff4fe8b` | `true` | `WAI-PROV-SD-WIILLAMA-V25-LIVE` |
| `SD:/apps/wiillama/meta.xml` (`v2.5` live, dual credit) | `697` | `21b7f7f1faf391dfcc305ccdf98d2c6ab22bec38192835f1c65056e20570b115` | `true` | `WAI-PROV-SD-META-V25-LIVE` |
| `SD:/apps/wiillama/icon.png` | `4,120` | `9ec8bbd1b1cc102cd29e8df2ef0702a3912fea78dffb2315951aa5e8448630b5` | `true` | `WAI-PROV-SD-ICON` |
| `SD:/apps/iiama2/boot.dol` (`GQR7 + isync` hardened) | `653,792` | `9393e5c15835f1628ee62e2aef271a7fab09fd902ffbc29278fdbcb08c40df41` | `true` | `WAI-PROV-SD-IIAMA2-HARDENED` |
| `SD:/wai/config.ini` | missing | n/a | n/a | `WAI-PROV-SD-BRIDGE-OFF` |

Superseded live SD `v2.4` readback: `boot.dol` `2,153,056 B` `8959bbfee99f49339a4818559eb7ecc0e6c9f295a6d6dd04145d40b148411e39`; `meta.xml` `705 B` `121a9a1501a3e5fccfd5d658064cc33bebd95149445785bdb83eb6e5dea92d07`.

## 5. Courtyard Benchmarks and Run Stamp (2027-01-02)

| Binary | SHA-256 |
|---|---|
| `courtyard_wii/gx_bench/gxbench.dol` | `6e97966bd69251a45ad956d78411221f8b698b45e186cd4f44e13338f22a308b` |
| `courtyard_wii/net_bench/echo.dol` | `8d05d2b7a3c2e744233dc181409dde9da024e13506c64afc479ad44de044b614` |
| `courtyard_wii/net_bench/netbench.dol` | `14543b05abf7e46e1f0cebe69eb893f1b5c9d632959151c5910efb2b49689a46` |
| `courtyard_wii/quick_bench/quick.dol` | `c72ee87a0694723027ab40f9df38018ac4c24db0a0d5ed45606fc2b1f31d618d` |

`courtyard_wii/quick_bench/points.h` derives from the public Asciilands API. Its reuse terms are unestablished and it is outside the MIT license. `runstamp/font8x16.h` derives from DejaVu Sans Mono Bold under the Bitstream Vera license in `runstamp/FONT_LICENSE`. Gaia Council definitions come from `IngeniiImperator/Gaia-council` at `c9b34f3`.
