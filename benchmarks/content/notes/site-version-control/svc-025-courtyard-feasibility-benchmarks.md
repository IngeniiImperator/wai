---
title: "SVC-025 - Wii Courtyard Feasibility Benchmarks and Baseline"
description: "Describes the CPU, GX, and network benchmarks archived for the shared courtyard and summarizes the single-run baseline measured on 2027-01-02."
section: site-version-control
sectionLabel: "Site / Version Control"
order: "025"
slug: "svc-025-courtyard-feasibility-benchmarks"
tags: [wii, benchmarking, gx, networking, courtyard]
status: published
draft: false
created: "2027-01-02"
updated: "2027-01-02"
version: "v0.1.0"
maturity: seedling
epistemic_status: working
relatedNotes: ["svc-022-wii-llm-benchmark-harness", "les-007-wii-vsync-timing-and-tcp-stalls", "er-042-citable-run-recording-and-screen-stamp"]
---

# SVC-025 - Wii Courtyard Feasibility Benchmarks and Baseline

## Objective: What Was Measured

These benchmarks establish whether a retail Wii can take part in the shared courtyard proposed in issue #6. They extend the measurement practice of [[svc-022-wii-llm-benchmark-harness]] from language models to rendering and game networking. Each test ran once on a Wii 4.3U at NTSC 480p, so the figures are an exploratory baseline.

## Function: Components

| Path under `benchmarks/courtyard_wii/` | Role |
|---|---|
| `quick_bench/` | CPU cost of the projection and water workloads from PRs #8 and #9 |
| `gx_bench/` | GX load ramp over boxes, spheres, and blended layers |
| `net_bench/` | Host-driven courtyard over TCP, plus a TCP and UDP echo comparison |
| `SHA256SUMS` | Digests of the binaries that produced the baseline |

## Process: How Results Are Collected

The host launches each program with `wiiload` and collects results over TCP port 4311. A capture card on another machine supplied still frames for visual confirmation. At the owner's request the archive keeps source, binaries, raw results, and thirteen representative frames in git.

## Task: Baseline

- **CPU:** all four workloads held 59.94 FPS using 3.0 to 5.3 ms per frame, and every checksum matched the host.
- **GX:** a nine-box courtyard took 0.71 ms. About 190,000 batched triangles, or 9,600 separately transformed boxes, held 60 FPS.
- **Network:** the courtyard held 59.94 FPS, matched 118 of 118 checkpoints, and recovered 67 ms after reconnecting. Input latency reached 3.8 s in the worst phase.
- **Link:** a plain echo test showed TCP stalls near one second and 6.4% loss over UDP.

## Structure and Physical: Limits

The GX scene reused one texture and one light, which flatters the result. The network path crossed a VirtualBox NAT and Wi-Fi, and the point of loss is unknown. [[les-007-wii-vsync-timing-and-tcp-stalls]] records what these runs taught. Later runs can carry an on-screen identity through [[er-042-citable-run-recording-and-screen-stamp]].
