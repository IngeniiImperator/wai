## GX load test on physical Wii

Follow-up to the CPU results above. One run on 2027-01-02 with a local GX test program on the same Wii 4.3U at NTSC 480p. A capture card confirmed that every scene rendered.

**Setup:** One shared 64 x 64 RGB565 texture, one light, back-face culling, and 32-byte float vertices in display lists. The camera orbits a fixed 40 x 40 m field, and objects shrink as their count grows. Each load step ran for 3 seconds until p95 frame work passed 40 ms. Frame work runs from the start of submission to `GX_DrawDone`, so CPU and GPU work are not overlapped across frames.

The nine-box courtyard from the plan above took **0.71 ms per frame** (p95 0.74 ms) over 10 seconds at 59.94 FPS.

Highest tested load that held each rate:

| Load | 60 FPS | 30 FPS |
|---|---|---|
| Individually transformed boxes | 9,600 (13.4 ms) | 19,200 (26.2 ms) |
| Static boxes, 256 per display list | 16,384 / 196,608 tris (15.2 ms) | 32,768 / 393,216 tris (29.8 ms) |
| Individually transformed spheres, 384 tris | 480 / 184,320 tris (14.4 ms) | 960 / 368,640 tris (28.3 ms) |
| Full-screen alpha-blended layers | 48 (16.3 ms) | 96 (31.8 ms) |

### Observations
- Cost grows roughly linearly: about 1.3 microseconds per transformed box, 13 million triangles per second for batched geometry, and 0.32 ms per full-screen layer.
- About 100,000 triangles or 5,000 transformed objects use roughly half of a 60 FPS frame.
- 19.7 MiB of MEM1 and 53.8 MiB of MEM2 were free after setup.
- This suggests 60 FPS is a reasonable target for the courtyard, and that the simple scene in draft R1 will not stress rendering.

### Limits
One run with coarse load steps. A single texture, one light, and repeated geometry make this close to a best case. Shadows, varied textures, skinning, and game logic were not measured. The networked test is next.
