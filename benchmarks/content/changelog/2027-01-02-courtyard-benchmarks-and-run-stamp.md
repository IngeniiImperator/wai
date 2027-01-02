---
title: "Archive courtyard benchmarks and add a citable run stamp"
slug: "2027-01-02-courtyard-benchmarks-and-run-stamp"
date: "2027-01-02"
version: "v0.1.2"
session_scope: "Measure Wii CPU, GX, and network headroom for the shared courtyard, archive the evidence, and build opt-in run stamping and recording control."
pr: [11]
changed:
  - "benchmarks/courtyard_wii/README.md (NEW): archive of the CPU, GX, network, and echo benchmarks with source, binaries, results, and representative frames."
  - "benchmarks/runstamp/runstamp.py (NEW): run controller, console stamp library, stamped builds, recorder contract R3, and the Gaia review ledger."
  - "benchmarks/courtyard_wii/gx_bench/gxbench.c: opt-in RUNSTAMP hooks, also added to quick.c, wii.c, core.c, core.h, and host.py."
  - "benchmarks/content/notes/enhancement-requests/er-042-citable-run-recording-and-screen-stamp.md (NEW): with ADR-020, RB-004, SVC-025, and LES-007."
  - "benchmarks/content/persona-outputs/ (NEW): eleven Gaia Council and Prometheus assessments of run stamp R1."
  - "benchmarks/AGENTS.md: records the owner's exception for archiving benchmark evidence and the new documentation folders."
stable:
  - "Archived courtyard binaries keep the digests in benchmarks/courtyard_wii/SHA256SUMS, and unstamped builds behave as before."
opened:
  - "runstamp-first-recorded-run"
  - "runstamp-r2-council-review"
  - "courtyard-udp-transport"
resolved: []
filing: ["er-042"]
tags: [wii, benchmarking, gx, networking, provenance, gaia-council]
draft: false
---

# Archive courtyard benchmarks and add a citable run stamp

**Author:** Syntaxis

Four exploratory benchmarks ran on the physical Wii and were archived, and a pilot for recording and identifying future runs was built and reviewed.

## Why

Issue #6 had no hardware evidence for the courtyard, and the owner wants later footage to be traceable to the work that produced it.

## Key design decisions

- Benchmark evidence is kept in git at the owner's request, with a few frames per test.
- Runs are stamped on both the console and the recorder, as set out in [[adr-020-dual-stamp-run-provenance]].
- After the council declined to adopt R1, the design gained build provenance and separate stamp timing and was narrowed to a pilot.

## Verification

- All four benchmarks completed on a Wii 4.3U.
- Nine host tests for the run controller and stamp pass against a mock recorder.
- Four stamped binaries build with devkitPPC.
- Stamped run `270102-1501-netben-6380` on the Wii measured 0.23 ms per frame for the stamp. Later runs confirmed the clock fix and repeated relaunching. In `270102-1521-netben-0367` all 92 checkpoints matched and the worst input delay was 383 ms. Frame readback over the network still fails intermittently, and one launch in five never opened its port.
- Run `270102-1551-verify-ec8f` confirmed the stamp is legible through the capture card. Its optional frame readback timed out afterwards.
- New notes were checked against the Norma frontmatter schema.

## Status

The benchmark archive merged in PR #11. The run stamp and this documentation follow on `feat/run-stamp-and-recording`. The capture host reports that the R3 recorder is built. A full recorded run and a second council review remain open.

## Related

- [[er-042-citable-run-recording-and-screen-stamp]]
- [[svc-025-courtyard-feasibility-benchmarks]]
- [[rb-004-recorded-wii-test-runs]]
- [[les-007-wii-vsync-timing-and-tcp-stalls]]
