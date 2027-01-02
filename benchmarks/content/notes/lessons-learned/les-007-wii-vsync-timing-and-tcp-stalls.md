---
title: "LES-007 - Vsync Hides Wii Frame Cost and Packet Loss Stalls TCP Game Traffic"
description: "Lessons from the courtyard benchmarks on measuring frame cost, judging 30 FPS on NTSC, and choosing a transport for live state."
section: lessons-learned
sectionLabel: "Lessons Learned"
order: "007"
slug: "les-007-wii-vsync-timing-and-tcp-stalls"
tags: [wii, benchmarking, networking, timing, debugging]
status: published
draft: false
created: "2027-01-02"
updated: "2027-01-02"
version: "v0.1.1"
maturity: budding
epistemic_status: working
lesson_category: hardware-and-runtime
rule_established: "Time Wii frame work separately from the vsync wait, express frame-rate targets in whole refreshes, and measure loss on the link before choosing TCP for live state."
relatedNotes: ["svc-025-courtyard-feasibility-benchmarks", "les-006-wiillama-embedded-tokenizer-and-mem2"]
---

# LES-007 - Vsync Hides Wii Frame Cost and Packet Loss Stalls TCP Game Traffic

## What happened

The benchmarks in [[svc-025-courtyard-feasibility-benchmarks]] exposed five traps.

1. **Vsync flattens results.** Four workloads costing between 3.0 and 5.3 ms all reported an identical 16.68 ms frame interval, because the interval included the wait for the next refresh.
2. **A 33.3 ms limit rejects 30 FPS on NTSC.** Two refreshes take 33.37 ms, or 29.97 FPS, so a limit of 33.3 ms and 30 FPS in effect demands 60.
3. **Host profiles mislead.** A rough host measurement suggested checksum hashing dominated. On the Wii, clearing the uncached framebuffer cost 2.53 ms and dwarfed everything else.
4. **TCP turns loss into freezes.** Streaming 64-byte updates at 15 Hz over TCP produced stalls near one second. The same traffic over UDP arrived within 88 ms but lost 6.4% of round trips.

5. **Bulk sends over non-blocking sockets corrupt the stream.** Reading a framebuffer back in many small non-blocking sends broke message framing, the same hazard noted in [[les-006-wiillama-embedded-tokenizer-and-mem2]]. Switching to blocking sends fixed it.

Ping was also useless for finding the console, since it failed while the Homebrew Channel was accepting connections.

## Why this matters

Each trap yields a confident but wrong conclusion: that two designs cost the same, that a healthy 30 FPS scene fails, that the wrong code needs optimizing, or that the client is at fault for a weak link.

## Rule established

- Report frame work measured before the vsync wait, alongside the frame interval.
- State frame-rate targets as a number of refreshes for the video mode in use.
- Confirm any cost attribution on the console before publishing it.
- Measure round-trip loss with a plain echo test before building live state on TCP, and prefer UDP for replaceable updates.
- Send bulk data on Wii sockets in blocking mode.
- Check reachability with a TCP port the firewall allows, other than `4299`.

## Related

- [[svc-025-courtyard-feasibility-benchmarks]]
- [[les-006-wiillama-embedded-tokenizer-and-mem2]]
