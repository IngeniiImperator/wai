# Wii courtyard feasibility benchmarks (2027-01-02)

Record of four exploratory benchmarks for [WAI #6](https://github.com/IngeniiImperator/wai/issues/6). Source, the exact binaries that ran, raw results, and a few representative capture-card frames per test are kept here at the owner's request. This is a deliberate exception to the usual rule that raw telemetry stays in `.audit/` and binaries ship through Releases.

All runs used one retail Wii 4.3U at NTSC 480p with a 640 x 480 framebuffer, built with devkitPPC 16.2.0 and libogc 3.2.1 at `-O2`. Each test ran once. These are exploratory measurements and do not replace the longer runbooks in #8 and #9.

| Folder | Question | Result |
|---|---|---|
| `quick_bench/` | How much CPU do the #8 and #9 workloads use? | 59.94 FPS, 3.0 to 5.3 ms per frame, checksums match |
| `gx_bench/` | How much 3D geometry can GX draw? | Courtyard 0.71 ms; about 190,000 triangles at 60 FPS |
| `net_bench/` | Can a host drive the courtyard over the network? | Passes all four targets, with input stalls up to 3.8 s |
| `net_bench/echo.*` | Is the stall caused by the client or the link? | The link: UDP lost 6.4% of round trips |

## 1. CPU workloads (`quick_bench/`)

Combines the workloads from #8 (`332fa32`) and #9 (`a4023bc`), 75 seconds each, splitting workload and checksum timing. `comment.md` holds the summary posted to #8. Raw output is in `run_084032/wii.txt` and the host reference is in `host.txt`.

`points.h` contains 7,674 building coordinates derived from the public Asciilands API for zone `explore-p24-m20`. That data comes from a third party, its reuse terms are unestablished, and it is not covered by this repository's MIT license.

## 2. GX load (`gx_bench/`)

Ramps individually transformed boxes, batched static boxes, spheres, and full-screen blended layers in 3-second steps. See `comment.md` and `run_084853/wii.txt`. One shared texture, one light, and repeated geometry make this close to a best case.

## 3. Networked courtyard (`net_bench/`)

`host.py` runs a 30 Hz world and sends 64-byte snapshots (WMSH framing, opcodes `0x100` to `0x105`) to the Wii on TCP 4311 at 15 Hz. The Wii generates synthetic inputs about three times per second. In most phases the host also sends a snapshot on the next tick after an input. `core.c` is shared by the Wii client (`wii.c`) and the local test client (`hostc.c`).

Raw output is in `run_090831/result.json`. Client times are in microseconds, and percentiles are rounded up to 0.25 ms.

- 59.94 FPS across 16,198 frames with no late frames.
- Frame work 0.7 ms, or 6.1 ms with 4,000 extra boxes.
- 118 of 118 checkpoints matched.
- Recovered 67 ms after reconnecting from a 5-second drop.

Input-to-display latency in milliseconds:

| Phase | p50 | p95 | Max |
|---|---:|---:|---:|
| base_1 | 84 | 217 | 1,034 |
| fixed_15hz | 117 | 500 | 1,668 |
| load_4000 | 117 | 3,804 | 3,804 |
| disconnect | 67 | 267 | 1,185 |
| base_2 | 67 | 117 | 150 |

The two identical base phases differ widely, so differences between phases should not be attributed to load or send policy. The run was about 5 minutes in total, and no hands-on controller check was done.

## 4. TCP and UDP echo (`net_bench/echo.*`)

A minimal blocking echo server with no graphics. The host sent 64-byte messages at 15 Hz for 30 seconds per round. Raw output is in `echo.json`. Times are round trips in milliseconds.

| Round | p50 | p95 | Max | Lost |
|---|---:|---:|---:|---:|
| TCP 1 | 14.7 | 492.0 | 1,165.6 | 0/450 |
| UDP 1 | 11.2 | 35.7 | 87.6 | 48/450 |
| TCP 2 | 22.1 | 423.8 | 1,074.3 | 0/450 |
| UDP 2 | 9.5 | 27.9 | 49.4 | 10/450 |

The path ran from a VirtualBox NAT guest over Wi-Fi to the Wii. The test does not locate where packets were lost. A separate check of 200 TCP connects from the same guest to the capture host had a median of 5.6 ms and a maximum of 43 ms; only that summary was kept.

## Capture frames

Thirteen of the 223 captured frames are kept. The rest stay in the local `.audit/` folder.

- `quick_bench/run_084032/`: one frame per workload and the results screen.
- `gx_bench/run_084853/`: `f003` courtyard, `f012` moving boxes, `f025` static boxes, `f038` spheres, `f051` blended layers.
- `net_bench/run_090831/`: `f038` baseline, `f151` with 4,000 extra boxes, `f206` disconnected (red walls).

## Rerunning

Set `WII_IP` to the console address, or store it in `benchmarks/.audit/wii_target.env`. Optionally set `WII_CAPTURE_URL` to an HTTP endpoint that returns a JPEG frame. Open the Homebrew Channel, then run `python3 run.py` in a folder, or `python3 echo.py` in `net_bench/`. The host needs outbound access to TCP 4299 and 4311, plus UDP 4312 for the echo test. These servers have no authentication, so use them only on a private network.

`make` rebuilds a `.dol` and overwrites the recorded binary. `SHA256SUMS` lists the binaries used.

For a local check without a Wii:

    cd net_bench
    gcc -O2 core.c hostc.c -lpthread -o /tmp/hostc
    /tmp/hostc 14311 &
    python3 host.py --port 14311 --scale 0.1 --out /tmp/local.json
