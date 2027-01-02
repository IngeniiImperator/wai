---
title: "ER-042 - Citable Run Recording, On-Screen Stamp, and Live Captions"
description: "Gives every Wii test run a unique ID, draws that ID and UTC time on the console screen, records the run on the capture host, and lets the operator and agents add live captions."
section: enhancement-requests
sectionLabel: "Enhancement Requests"
order: "042"
slug: "er-042-citable-run-recording-and-screen-stamp"
tags: [enhancement-request, wii, benchmarking, provenance, video, captions]
status: published
draft: false
created: "2027-01-02"
updated: "2027-01-02"
version: "v0.1.3"
maturity: seedling
epistemic_status: working
relatedNotes: ["adr-020-dual-stamp-run-provenance", "rb-004-recorded-wii-test-runs", "svc-025-courtyard-feasibility-benchmarks"]
er_type: tooling
er_priority: P2
er_status: in-progress
er_format: rfc-lite
ux_surface: ui
---

# ER-042 - Citable Run Recording, On-Screen Stamp, and Live Captions

<!-- C2-squared echelon tags (meth-001): invisible when rendered; guide authoring. -->

<!-- echelon: Objective -->
## Summary

This request makes every Wii test run citable. Each run receives one identifier that appears on the console's own output, in the recorded video, in the event log, and in the result files, so that a clip shown later in an article or on social media can be traced back to the exact code and measurements behind it. Syntaxis asked for the feature on 2027-01-02 and told the agent to proceed with the recommended design.

<!-- echelon: Objective/Function -->
## Motivation

The courtyard benchmarks in [[svc-025-courtyard-feasibility-benchmarks]] produced numbers and a handful of still frames, but nothing on those frames says which run they came from. The capture feed samples one frame per second, which is adequate for supervision and unusable as footage. The console clock was also observed to be about two minutes off. Without a shared identifier and a trustworthy clock, citing a specific piece of agent work in public depends on memory and file names.

<!-- echelon: Function/Process -->
## Proposal

The design, justified in [[adr-020-dual-stamp-run-provenance]], has three parts.

1. **Console stamp.** A small C library draws a five-line strip at the bottom of the frame: project, run ID, UTC time and frame counter; version, repository, commit, build ID, build time and branch, all fixed at compile time; task and phase; and up to two lines of optional caption. The host passes the run ID and its clock as `wiiload` arguments.
2. **Host run controller.** A standard-library Python module creates the run ID, starts and stops recording, marks each phase as a chapter, writes a newline-delimited event log, and keeps the launched binary with a build-time record of its sources. A reviewed run can be exported to a tracked index under its run ID.
3. **Recorder contract.** A written API asks the separate capture host to record a clean and a stamped copy of each run and to offer a shared caption box on its viewer page. Captions typed there are relayed to console programs that listen for them.

Relevant `ux-*` laws: [[ux-004-law-of-proximity]] groups identity, time, and phase in one strip; [[ux-007-von-restorff-effect]] sets live captions in yellow so they stand apart from the fixed identity lines; [[ux-014-uniform-connectedness]] places the strip on one solid band; [[ux-016-postels-law]] accepts either `wiiload` argument layout and reduces caption text to printable ASCII.

<!-- echelon: Task -->
## Acceptance criteria

- [x] Syntaxis authorizes the work before implementation.
- [x] The stamp library parses run ID, task, clock, phase, and caption input, and passes host tests under ASan and UBSan.
- [x] Stamped builds of the three courtyard benchmarks compile without overwriting the archived binaries.
- [x] The run controller starts, chapters, and stops a recording against a mock of the recorder contract.
- [x] Each run records its binary hash and build sources, and results must carry the run ID.
- [x] The stamp shows version, repository, commit, build ID, and build time taken from the build itself.
- [x] On the physical Wii, the stamp renders legibly in a frame read back from the console, and its mean cost is at most 0.5 ms per frame (measured 0.23 ms, run `270102-1501-netben-6380`).
- [x] The stamp is legible in a capture-card frame from the physical Wii (run `270102-1551-verify-ec8f`).
- [x] The capture host implements the recorder contract and passes 10 of 10 acceptance checks in contract R3 (reported by the capture host agent, not yet independently verified).
- [ ] One full run produces video, chapters, captions, and results that share a run ID, with console and recorder clocks within 2 seconds.
- [ ] The Gaia Council reviews the R2 pilot against the 7 of 8 threshold, and Syntaxis decides whether to adopt it.

<!-- echelon: Structure -->
## Out of scope

Reading QR codes through a webcam and speech-to-text captions are deferred. Both can feed the same caption endpoint later. Video files are not stored in git.

<!-- echelon: Physical -->
## Operator notes

Operation is described in [[rb-004-recorded-wii-test-runs]]. Anything typed as a caption becomes part of the footage.
