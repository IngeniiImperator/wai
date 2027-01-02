---
title: "RB-004 - Run, Record, and Cite a Stamped Wii Test"
description: "Procedure for building stamped Wii benchmarks, running them with recording and live captions, and exporting a reviewed run record for citation."
section: operations-runbooks
sectionLabel: "Operations Runbooks"
order: "004"
slug: "rb-004-recorded-wii-test-runs"
tags: [runbook, wii, benchmarking, provenance, video]
status: published
draft: false
created: "2027-01-02"
updated: "2027-01-02"
version: "v0.1.2"
maturity: seedling
epistemic_status: working
relatedNotes: ["er-042-citable-run-recording-and-screen-stamp", "adr-020-dual-stamp-run-provenance", "rb-002-wii-native-llm-target"]
---

# RB-004 - Run, Record, and Cite a Stamped Wii Test

## Objective and Prerequisites

This runbook produces a Wii test run whose footage, log, and results share one run ID. It applies [[er-042-citable-run-recording-and-screen-stamp]] under the pilot limits in [[adr-020-dual-stamp-run-provenance]]. The stamped network build has run several times on the Wii. The other stamped builds have not. The recorder exists, but a full recorded run has not been done.

Have the devkitPro environment loaded, the Homebrew Channel open, and the firewall rules from [[rb-002-wii-native-llm-target]] in place for `<WII_LAN_IP>` on ports `4299/tcp` and `4311/tcp`.

## Function: Configuration

Store settings in `benchmarks/.audit/runstamp.env` with mode `600`. Environment variables override the file.

| Setting | Purpose |
|---|---|
| `WII_IP` | Console address. Falls back to `benchmarks/.audit/wii_target.env`. |
| `WII_RECORDER_URL` | Base URL of the recorder on the capture host. |
| `WII_RECORDER_TOKEN_FILE` | Path to a private file holding the bearer token issued by the capture host. |

Check the connection with `python3 runstamp.py health`. Without the last two settings, runs proceed unrecorded and print a warning.

## Process: Build and Run

Run these from `benchmarks/runstamp/`.

```bash
python3 test_runstamp.py
make
python3 run_bench.py demo
python3 run_bench.py net --scale 0.2 --shots
python3 run_bench.py gx --require-recording
```

`run_bench.py` accepts `demo`, `quick`, `gx`, and `net`. It prints the run ID and saves everything under `benchmarks/.audit/runs/<run_id>/`. The demo exits on its own after two minutes. `--shots` reads two frames back from the console after measuring. Readback is optional and can fail on a weak link without losing results.

The second line of the stamp reads like `v0.2.0 wai@fc885c6+ #2579c6a2 2027-01-02 15:01Z run-stamp-and-recording`: the version from `benchmarks/runstamp/VERSION`, the repository and commit, a `+` when uncommitted edits were present, a build ID derived from the sources, the build time, and the branch. Run `make -B` after committing so the line picks up the new commit.

## Task: Captions and Citation

During a run, type captions on the recorder's viewer page, or send one from the shell with `python3 runstamp.py say "text"`. Add `--wii` to reach the demo directly. Captions are limited to 110 ASCII characters.

Before citing a run, watch the footage and read `events.jsonl`. Then run `python3 runstamp.py export <run_id>`, which copies the record to `benchmarks/runstamp/runs/<run_id>/` for review and commit. Cite the run ID together with the chapter offset.

## Structure and Physical: Failures and Rollback

- **"running without video recording":** check the recorder settings and that the capture service is up.
- **"recording incomplete":** the recorder stopped early or returned no manifest. `stop_reason` in the log says why.
- **"build record does not match the binary":** run `make -B`.
- **"results do not carry this run ID":** discard the results and confirm the stamped binary was launched.
- **Connection refused after launch:** the console occasionally fails to open port 4311. Relaunch once it is back in the Homebrew Channel.
- **Rollback:** the unstamped binaries in `benchmarks/courtyard_wii/` are untouched and can be launched as before.
