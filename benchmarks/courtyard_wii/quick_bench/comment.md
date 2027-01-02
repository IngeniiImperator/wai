## First physical Wii results for #8 and #9 (shortened run)

The owner chose to run the benchmarks before the 3D test proposed above. This was one 5-minute run on 2027-01-02, using a local harness that combines both workloads. It does not replace the three 20-minute runs in either runbook.

**Setup:** Retail Wii 4.3U, NTSC 480p, 640 x 480 framebuffer, devkitPPC 16.2.0 at `-O2`. Each case ran for 75 seconds in a fixed order. The harness splits the original `replay()` into workload and checksum steps so each can be timed. It draws the same way as the PRs and sends results over the network after all cases finish. A capture card confirmed that each scene rendered.

**Result:** Every case held 59.94 FPS over 4,496 frames, with no frame missing a refresh. The longest frame interval was 16.69 ms. All four checksums matched the host.

Mean milliseconds per frame:

| Case | Workload | Checksum | Clear | Draw | Total CPU | p95 CPU | Checksum value |
|---|---:|---:|---:|---:|---:|---:|---|
| #8, 80 x 60 | 0.12 | 0.04 | 2.53 | 0.29 | 2.98 | 3.24 | e4814107 |
| #8, 160 x 120 | 0.13 | 0.16 | 2.53 | 0.24 | 3.06 | 3.24 | dd92ad7c |
| #9, flat | 0.42 | 0.18 | 2.53 | 1.90 | 5.03 | 5.03 | b0384500 |
| #9, waves | 0.70 | 0.18 | 2.53 | 1.90 | 5.31 | 5.31 | 7efe837c |

### Observations
- The vsync-bound frame interval is identical in all four cases, so separate CPU timing is needed to compare them.
- The finer grid costs under 0.1 ms more in total. The ripple simulation adds about 0.28 ms.
- `VIDEO_ClearFrameBuffer` on uncached memory is the largest single cost. In #9 the drawing overwrites most of that area immediately.
- The heaviest case leaves about 11 ms of a 16.7 ms frame.

### Correction
My earlier comment said the checksum was most of the replay cost, based on a rough host measurement. On the Wii it is about 25% of workload plus checksum at 80 x 60 and about 55% at 160 x 120. Both are small next to the framebuffer clear.

### Limits
One run, fixed order, and no long-duration or memory measurements. Splitting the fused loop in #9 may shift its timing slightly. These are CPU and 2D framebuffer results and do not predict GX or network performance. A GX load test is next.
