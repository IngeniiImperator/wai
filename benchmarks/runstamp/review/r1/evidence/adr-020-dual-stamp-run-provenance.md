---
title: "ADR-020 - Dual On-Screen Stamp and Shared Caption Channel for Recorded Runs"
description: "Stamps recorded Wii runs on both the console and the capture host, keeps a clean and a stamped copy, and routes live text through one token-protected caption API."
section: architecture-decisions
sectionLabel: "Architecture Decisions"
order: "020"
slug: "adr-020-dual-stamp-run-provenance"
tags: [adr, wii, provenance, video, captions, security]
status: published
draft: false
created: "2027-01-02"
updated: "2027-01-02"
version: "v0.1.0"
maturity: seedling
epistemic_status: working
relatedNotes: ["er-042-citable-run-recording-and-screen-stamp", "rb-004-recorded-wii-test-runs", "les-006-wiillama-embedded-tokenizer-and-mem2"]
---

# ADR-020 - Dual On-Screen Stamp and Shared Caption Channel for Recorded Runs

<!-- C2-squared echelon tags (meth-001): invisible when rendered; guide authoring. -->

<!-- echelon: Objective/Function -->
## Status

Accepted by Syntaxis on 2027-01-02 for implementation. The Gaia Council advisory review of this design is recorded separately.

<!-- echelon: Objective/Function -->
## Context

[[er-042-citable-run-recording-and-screen-stamp]] needs footage that can be tied to a specific run. Three machines take part: the Wii renders, a Linux VM drives the test, and a separate capture host owns the capture card. The VM can only open outbound connections, and the link to the Wii loses packets. The operator also asked for a way to pass text live, originally through a QR code, that agents could use as well.

<!-- echelon: Process -->
## Decision

1. **Stamp in both places.** The console draws identity and time into its own framebuffer, which binds the label to what the hardware rendered. The recorder adds a second label from its own clock, which also covers screens the project does not control. A recorder-only label was rejected because it cannot show that a frame came from the intended program.
2. **Keep two copies.** `clean.mp4` preserves the capture for editing, and `stamped.mp4` carries the recorder overlay and captions.
3. **One caption API.** People type into the viewer page and agents call the same endpoint. A webcam QR reader and speech input were deferred because they add hardware or transcription error, and either can post to this endpoint later.
4. **Token-protected control.** Every control call carries a bearer token held outside git.
5. **Best-effort by default.** A run continues with a warning when the recorder is absent, unless the caller requires recording.
6. **Opt-in builds.** Stamping is compiled in with `-DRUNSTAMP` and written to a separate build directory, so archived benchmark binaries keep their recorded hashes.
7. **Video outside git.** Only manifests with SHA-256 digests are candidates for version control.

<!-- echelon: Function/Task -->
## Consequences

Any frame from a stamped run identifies itself, and chapters make long runs navigable. The cost is a second video encode, roughly double the storage, and some per-frame work on the console that has not yet been measured. The console strip covers the bottom of the picture. The token travels over plain HTTP on the private network, and the console's caption listener has no authentication, so the author name on a caption is a label and proves nothing. The stamp is an aid to citation and is not tamper evidence.

<!-- echelon: Structure -->
## Known constraints

`wiiload` places the first argument in `argv[0]`, as recorded in [[les-006-wiillama-embedded-tokenizer-and-mem2]], so the parser scans from index zero. Only the demo and the networked benchmark accept live captions on the console, because the other two benchmarks reuse port 4311 to return results. Those runs rely on the recorder overlay for captions.
