---
title: "Run stamp R1: Apollo (reject)"
slug: "2027-01-02-wai-runstamp-r1-05-apollo"
date: "2027-01-02"
persona_slug: "apollo"
persona_role: "Science, evidence, analysis"
output_type: review
session_id: "wai-runstamp-r1"
session_index: "05"
invoked_by: "Syntaxis"
model: "Grok 5"
model_run_date: "2027-01-02"
prompt_ref: "IngeniiImperator/Gaia-council@c9b34f3"
status: draft
human_reviewed: false
tags: [gaia-council, runstamp, review]
---

# Run stamp R1: Apollo (reject)

**Advisory response:** reject

**Rationale.** Apollo judges that three mock-based tests and successful builds justify a pilot only. The stamp redraws and invalidates all GX textures every frame inside the timed work of the GX and network builds, where baseline work is about 0.7 ms. The quick build excludes that cost. The controller logs only the binary's file name, so clips cannot be traced to exact code, and it never checks that collected results carry the same run ID. The console clock is sampled before upload, lags by the launch delay, and is still marked Z. The contract sets no limits on dropped frames or clock skew, and captions relayed to the console appear in clean.mp4.

**Failure mode.** Publicly cited footage presents stamp-biased benchmark results as comparable with unstamped baselines.

**Required test.** On the Wii, run at least five interleaved pairs of stamped and unstamped builds per benchmark, report paired differences in p50 and p95 frame work, and check run ID, clock offset, and chapter alignment across video, log, and results.

**Condition.** Resubmit after timing the stamp separately, logging binary and commit hashes, verifying run IDs in results, and adding clock, frame-drop, and caption criteria to the contract.

**Evidence.** MOTION.md, er-042-citable-run-recording-and-screen-stamp.md, adr-020-dual-stamp-run-provenance.md, RECORDER_SPEC.md, hooks.diff, stamp.c, stamp_gx.c, runstamp.py, run_bench.py, test_runstamp.py, courtyard_README.md

Separate agent invocation `b6d9e658-99d3-4c12-9465-dbe3f43f5357` on a shared model. Advisory only.
