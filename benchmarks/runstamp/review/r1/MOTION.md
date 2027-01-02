# Motion wai_runstamp_r1, revision 1

Motion: Adopt the citable run recording design (ADR-020, ER-042) and its recorder contract as the standard way to record WAI test runs, and hand RECORDER_SPEC.md to the capture host for implementation.

Context: The owner wants video of each task so agent work can be cited in Substack and social posts. The WAI repository is public. The owner authorized building the feature before this review. The console and host code exists and is uncommitted. The recorder does not exist yet.

Evidence in this directory:
- er-042 and adr-020 notes: intent and decisions.
- RECORDER_SPEC.md: contract for the capture host.
- stamp.h, stamp.c, stamp_gx.c, demo.c, stamp_preview.c: console stamp.
- runstamp.py, run_bench.py, test_runstamp.py, Makefile: host controller.
- hooks.diff: opt-in hooks in the benchmarks.
- courtyard_README.md: earlier benchmark evidence.

Verified so far: 3 host unit tests pass against a mock recorder; four stamped .dol files build. Nothing stamped has run on the Wii. Per-frame cost is unmeasured. In the GX and network builds the stamp cost falls inside the measured frame work; in the quick build it falls outside.
