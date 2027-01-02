# runstamp

Gives each Wii test run an ID, draws it on screen, and controls recording and live captions. This is a pilot (R2). The stamped network build has run on the Wii. `runs/270102-1501-netben-6380/` predates the clock fix and has readback delays in two phases; prefer `runs/270102-1521-netben-0367/`.

| File | Role |
|---|---|
| `stamp.c`, `stamp.h`, `stamp_gx.c` | Console stamp, command parser, and drawing |
| `runstamp.py` | Run controller and command line |
| `run_bench.py` | Runs a stamped benchmark end to end |
| `build_record.py`, `Makefile`, `VERSION` | Stamped builds with provenance and the on-screen build line |
| `runs/` | Exported run records |
| `demo.c`, `stamp_preview.c` | Console demo and host preview |
| `make_font.py`, `font8x16.h`, `FONT_LICENSE` | Bitmap font derived from DejaVu Sans Mono |
| `test_runstamp.py` | Host tests with a mock recorder |
| `RECORDER_SPEC.md` | Contract for the capture host |
| `review/` | Gaia Council review ledger |

Usage is in `benchmarks/content/notes/operations-runbooks/rb-004-recorded-wii-test-runs.md`.
