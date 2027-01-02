# Physical Wii water test for [issue 6](https://github.com/IngeniiImperator/wai/issues/6)

Compare a flat control with a deterministic ripple simulation at 120 x 60 cells. This is an independent C workload using the grid dimensions of [Diogo Bastos's GBA pool](https://github.com/diogodebastos/demo-gba/blob/da46bda1c2316ee975623467a5773afd25304adb/src/water.s). The [upstream preview](https://github.com/diogodebastos/demo-gba/blob/da46bda1c2316ee975623467a5773afd25304adb/docs/water.gif) helps identify the reference. The original ARM, ROM, artwork and audio are excluded. For the timing harness this uses the same approach as [WAI #8](https://github.com/IngeniiImperator/wai/pull/8), without a build dependency on that branch.

## Build and launch

Use a non-root development shell with GCC, Make, devkitPro wii-dev, libogc and elf2dol. From the repository root, enter the test directory and build the CPU reference.

    cd benchmarks/water_wii
    gcc -O2 -Wall -Wextra -Werror -std=gnu99 source/main.c -o replay
    ./replay

Check the first 3,600 frames per case. Expect flat b0384500 and waves 7efe837c. Host throughput excludes display and sync. Load your devkitPro environment and build the standalone executable. Record the commit, toolchain and binary digest alongside the trial.

    source /etc/profile.d/devkit-env.sh
    make -B
    git rev-parse HEAD
    powerpc-eabi-gcc --version
    sha256sum boot.dol

1. On a Wii already running Homebrew Channel, use a separate SD:/apps/wai_water_test/ directory. Copy boot.dol into that directory and verify its SHA-256 on the SD before ejecting. Keep other apps intact.
2. Pair remote 1. Launch wai_water_test through Homebrew Channel. Expect an undistorted tiled surface for ten minutes followed by ten minutes of ripples. This fixed order is a possible warm-up bias. The app needs no network or input files. HOME cancels without saving.
3. Photograph the summary before pressing HOME. Repeat three cold launches with the same DOL and video mode. Save raw evidence locally under benchmarks/.audit/. Post a redacted summary to #6.
4. Compare the two host checksums to the corresponding console values. Fewer than 3,600 frames gives an incomplete checksum. A timing pass alone is insufficient.

## Measurements

| Trial | Video mode | Case | Frames | Average FPS | Mean CPU us | p50/p95/p99/max ms | Over 33.3 ms | Checksum |
|---|---|---|---|---|---|---|---|---|
| 1 | | flat | | | | | | |
| 1 | | waves | | | | | | |

Both paths shade and checksum the same number of cells, then draw into the Wii framebuffer and wait for video sync. The active case adds a deterministic disturbance every eight steps and updates damped velocity and height with fixed boundaries. Mean CPU time includes shading and checksum work. Subtract the flat value within each pair to estimate incremental cost. Frame intervals include input, drawing and video sync. Displayed rates measure iterations, which can differ from complete frames on interlaced video. Percentiles round up to 0.1 ms. Values above 1,000 ms share an overflow bin. The maximum is separate.

Require matching checksums, at least 30 iterations/s and p95 at most 33.3 ms in all three runs for each case. Report failed trials. Height and velocity occupy 28,800 bytes combined. Luma adds 7,200 bytes. The histogram, framebuffers, runtime and stack are additional. Actual MEM1 and MEM2 peaks need separate instrumentation.

This tests surface waves only. Buoyancy, currents, water volume, world persistence, GX rendering, network synchronization and parity with the original GBA program are outside this test.
