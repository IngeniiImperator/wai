# Asciilands building projection on physical Wii

Part of [WAI #6](https://github.com/IngeniiImperator/wai/issues/6). Measure how much time a native Wii application takes to project building centers and draw top-down markers. The Wii runs offline. Only the Linux host replay has been verified so far.

## Prepare one input on the development computer

Use a non-root shell with Python 3, curl, GCC, Make and devkitPro wii-dev (devkitPPC, libogc and elf2dol). Start at the repository root on the PR branch. Load the devkitPro environment if needed, then enter the benchmark directory and create a private capture directory.

    source /etc/profile.d/devkit-env.sh
    cd benchmarks/agon_wii
    set -e
    mkdir -p ../.audit/agon_wii
    capture=$(mktemp -d ../.audit/agon_wii/run.XXXXXX)
    echo "$capture"

Download one snapshot from the [read-only public API](https://asciilands.io/api). The importer validates the realm, zone, record count and coordinates. It generates source/points.h locally for both builds. Keep the same capture for the whole comparison. Stop if any command fails.

    curl -fsSL https://api-na.asciilands.io/v1/public/buildings/explore-p24-m20 -o "$capture/zone.json"
    python3 prepare.py "$capture/zone.json" > "$capture/input.json"
    cat "$capture/input.json"

Build the host reference and record its two first3600 checksums. Host FPS is unpaced loop throughput with no display. Use the checksums for parity only.

    gcc -O2 -Wall -Wextra -Werror -std=gnu99 source/main.c -o replay
    ./replay > "$capture/host.txt"
    cat "$capture/host.txt"

Build the Wii executable from the same generated header. Save its digest, revision and compiler version with the capture.

    make -B
    sha256sum boot.dol > "$capture/boot.sha256"
    git rev-parse HEAD > "$capture/revision.txt"
    powerpc-eabi-gcc --version > "$capture/toolchain.txt"

If devkitPPC or elf2dol is missing, verify the wii-dev installation and environment. If the API is unavailable, reuse a saved zone.json. A different capture may produce different checksums.

## Run on the physical Wii

1. Use a Wii with Homebrew Channel already available and a paired Wii Remote. On the SD card create a separate **SD:/apps/agon_wii_test/** directory. Copy only the new **boot.dol** into it. Leave existing WAI applications intact. Verify the copied file against boot.sha256 before safely ejecting the card.
2. Insert the card, open Homebrew Channel and launch the entry under agon_wii_test. The console needs no Internet connection. The program performs no filesystem writes.
3. Expect bright markers moving over a dark background. The first ten minutes use 80 x 60 cells. The next ten use 160 x 120. HOME on remote 1 aborts without saving intermediate results.
4. Photograph the final summary before pressing HOME. Record video mode, console revision, capture digest, DOL digest, source revision and toolchain. Repeat with the identical DOL for three cold launches, about 60 minutes total. Keep photos and raw data in the local audit directory.
5. Compare the displayed snapshot prefix and both first3600 values against the matching host run. Fewer than 3,600 frames means the checksum is incomplete. Report any mismatch even if timing passes.

## Interpret and report

Each frame scans all points in a moving 320 m by 240 m window. X and Y use signed 16-bit decimetres. Projected cells share a byte occupancy grid. The checksum covers each frame's grid over one 3,600-frame route. On Wii the application draws simple markers to alternating framebuffers and waits for video sync. The measured frame interval includes projection, hashing, display work, input and sync. It does not measure unique full frames on an interlaced display.

For each trial and grid record the following in a summary on #6. Omit personal identifiers and raw logs.

| Trial | Grid | Frames | Average FPS | p50 ms | p95 ms | p99 ms | Max ms | Frames over 33.3 ms | Checksum match |
|---|---|---|---|---|---|---|---|---|---|
| 1 | 80 x 60 | | | | | | | | |
| 1 | 160 x 120 | | | | | | | | |

Provisional timing pass requires at least 30 iterations/s and at least 95% of intervals at or below 33,300 microseconds. Percentiles round up to 0.1 ms with an overflow bin above 1,000 ms. The maximum is separate. Require timing and checksum parity in all three runs before recommending a grid. Investigate video mode and stalls on failures.

## Original host evidence and limits

The North American index sample contained 2,770 regions. Dawn Hollowmere Snowfields led by reported building count. The detail snapshot with SHA-256 prefix e94338ff8f888fb7 contained 7,674 records and 3,895 unique horizontal positions after quantization. The coordinate array used 30,696 bytes. Optimized and sanitizer builds matched at 80 x 60 (e4814107) and 160 x 120 (dd92ad7c). Raw data and generated files stay local.

This measures a marker overview. Height, building footprints, perspective glyphs, GX geometry, AI, physics, multiplayer and save recovery remain separate experiments. Measure peak MEM1 and MEM2, loading stalls and LAN traffic separately before the courtyard decision in #6.
