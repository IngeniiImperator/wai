# Wii Benchmarks & Norma Staging Area

Stage-end session checkpoints live in `scratchpad.md` (`Resume protocol`, `Confirmed stack & SHAs`, `Open tasks`, and dated stage summaries).
Condense every completed stage there before starting the next stage.

Raw machine telemetry (`*.json`, `*.csv`, `bench_out.txt`, and hash manifests) stays in `.audit/`, which `.gitignore` excludes from version control (`meth-007` Lesson 11).
Never paste raw dumps into curated prose.
One owner-approved exception applies: `courtyard_wii/` keeps source, binaries, raw results, and a few representative frames in git. Ask Syntaxis before extending that exception.

Norma-schema-ready operator notes live in `content/notes/` by section (`operations-runbooks/`, `site-version-control/`, `architecture-decisions/`, `enhancement-requests/`, `lessons-learned/`) alongside `content/changelog/`, `content/persona-outputs/` for Gaia Council assessments, and `upstream-contributions/`. `runstamp/` holds the pilot for stamped, recorded runs.
Stdlib helper scripts `ftp_deploy.py` (`selftest`, `put`, `get`), `nand_archive.py` (`--selftest`, `status`, `archive`, `restore`, `usb-copy`), and `roofline_cactus.py` (`--selftest`, `--audit-dir`, `--out`) live at the root of this directory (`benchmarks/`).

All notes follow Norma house rules: quoted `order`, `created`, and `updated` strings, `slug` matching the filename stem, `version: "v0.1.0"`, C2-squared echelon order (`Objective -> Function -> Process -> Task -> Structure -> Physical`), full-line `<!-- echelon: ... -->` tags on ADRs and ERs, zero em dashes or en dashes, and no real emails, secrets, or unredacted personal LAN identifiers in public-ready notes.

Execute builds, conversions, host parity checks, and `wiiload` or passive `PASV` FTP transfers as a non-root `<BUILD_USER>`.
Keep `sudo` restricted to operator-confirmed `apt`, `ufw`, and `dkp-pacman` operations under `default deny incoming` and per-port `default deny outgoing`.

If this guide disagrees with the files in this directory, fix the guide in the same change.
Run this check: `rg -n '\x{2014}|\x{2013}' AGENTS.md scratchpad.md PROVENANCE.md content/ upstream-contributions/ courtyard_wii/ runstamp/ && echo "FAIL: dash found" || echo "PASS: zero em/en dashes"`
