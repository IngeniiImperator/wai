# WAI Session Continuation Prompt (`NC-Deck v2.5`: Live Hardware Verification & Next Steps)

**Project:** `IngeniiImperator/wai` (`<REPO_ROOT>`)
**Author:** `Syntaxis`
**Active Branch:** `feat/wii-cyberdeck-v2.5` (based on `origin/main` @ `dc859916`)
**Target:** Live retail Nintendo Wii (`4.3U`, `RVL-001`) deployment and physical console + USB UAC1 microphone validation of `NC-Deck v2.5` (`wiillama/` + `cactus/bridge/` + `Dory`).

---

## Copy-Paste Continuation Prompt

```text
Continue work on IngeniiImperator/wai on branch feat/wii-cyberdeck-v2.5 as Author Syntaxis.
Read benchmarks/AGENTS.md, benchmarks/PROVENANCE.md, benchmarks/scratchpad.md, and benchmarks/content/notes/site-version-control/svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge.md first.

### 1. Identity, Governance & Strict House Rules
- Project & Author: IngeniiImperator/wai, Author = Syntaxis (git config user.useConfigOnly = true, user.name = Syntaxis).
- Scope Boundary: k3s-orchestrator/ and mani-mal/routeForge are intentionally in .gitignore and excluded pending review by Syntaxis. Bud-Decision-Studio (license: null) is NEVER vendored (optional localhost HTTP sidecar only). Keep external reference repositories untouched.
- RULE 9 (Zero Dashes): NEVER emit Unicode em dashes (\u2014) or en dashes (\u2013) anywhere in code, comments, plans, docs, or chat responses. Use ASCII hyphens (-), colons, or parentheses.
- RULE 7 (Redaction & Attribution): Always redact the Wii LAN IP as <WII_LAN_IP>, MAC as 00:1b:ea:xx:xx:xx, and local username as <BUILD_USER> in all committed files, logs, and responses. ZERO legacy author-alias references anywhere. Author = Syntaxis explicitly.
- Safety & Permissions: Explain every command in visible prose before running it, and wait for explicit Syntaxis confirmation before running any sudo command. On Linux 7.0.0-56-generic, pass required_permissions: ["all"] on Shell calls and use /usr/bin/git for HTTPS remote operations. Always wrap ftpii-sd FTP sessions in try ... finally: client.site_exit() so HBC reopens 4299/tcp cleanly.

### 2. Verified NC-Deck v2.5 State on Branch feat/wii-cyberdeck-v2.5
All NC-Deck v2.5 implementation, Gaia council security/coherency remediations, Norma documentation (svc-024, rb-003 v0.2.0, changelogs), PowerPC .dol builds, and Linux ASan/UBSan/TSan + live cactus-compute==4.0.0 loopback suites are complete and passing:
- Compiled Wii Binaries (pending physical Wii 4.3U deployment):
  - wiillama/wii/wiillama.dol (also staged at wiillama/dist/sd/apps/wiillama/boot.dol): 2,544,864 B, sha256 1dbeb417d429eeff30c5f6ff45d425a4f7e57587168edaf6c443845c87d88bf4
  - wiillama/wii/wiillama-selftest.dol: 2,567,392 B, sha256 f815497032bab73e1bfd8ab41590b7320b63271e495b9b3dbfbdba44cb2306a0
  - wii-mesh-worker/build/wii-mesh-worker.dol: 1,143,264 B, sha256 34dbfc9906821b9d8503c38e4f517cae5af83b905eaacfa1eb92a571078b1975
  - cactus/wii-needle/build/wii-needle.dol: 547,008 B, sha256 2b937c78419d82ccae2ddaa9692919d6222b0a4baf50b5c7cf961a1cd877eff8
- Verified MEM1/MEM2 Co-Residency Budget (wiillama.elf.map):
  - Arena2 spans 0x90002000..0x933e0000 (51.87 MiB). Aliasing Needle enc_q/enc_k/enc_v inside dec_cross_k (-1.00 MiB) and sizing MEDIA_BYTES to 831,488 B leaves 44,458,752 B (42.40 MiB) above mem2_model_base, fitting Minueza-32M-Chat (42.01 MiB) + Needle v1 int4 (16.13 MiB in MEM1, MALLOC_MEM2 = 0) with 402.4 KiB spare MEM2 headroom.
- Verified Host & Live Loopback Suites:
  - audio_mic_test (131,441 checks), deck_tools_test (2,395,392 checks), deck_media_test (544,495 checks), ui_deck_test (43,937 checks), bridge_client_test (364/364 ASan+live, 277/277 TSan), deck_app_test (48/48 live), cactus_bridge.py --selftest & --selftest-live, and probe_whistle_cact.py --selftest: ALL PASS.

### 3. Next Hardware Validation Steps (When Wii <WII_LAN_IP> Is Powered On)
1. Push wiillama-selftest.dol via wiiload (4299/tcp) to <WII_LAN_IP> to verify on-console MEM1 Needle v1 + MEM2 Minueza-32M-Chat co-residency, tools, notes, PNG/BMP/WAV codecs, and optional LAN cactus-bridge RTT.
2. Start cactus/bridge/cactus_bridge.py --host 0.0.0.0 --port 4310 --allow <WII_LAN_IP> (with operator-confirmed inbound UFW rule from <WII_LAN_IP> to 4310/tcp on a bridged NIC or Dory container) and test live SCR_SKETCH, SCR_VISION, Needle 3 20L tool routing, and Whistle push-to-talk (USB UAC1 mic + SD:/wai/audio/*.wav fallback).
3. Once verified on console, deploy wiillama/dist/sd/apps/wiillama/{boot.dol,meta.xml} via ftpii-sd + SITE SHA256 readback and update PROVENANCE.md Section 4 SD table.
```

---

## Quick Reference: Verified Key Paths & Endpoints
- **Wii LAN Target:** `<WII_LAN_IP>` (`00:1b:ea:xx:xx:xx`), ports `4299/tcp` (`wiiload`), `2121/tcp` (`ftpii-sd`), `4310/tcp` (`WMSH`)
- **Primary Wii App (`NC-Deck v2.5`):** `wiillama/wii/source/` (`main.c`, `ui.c`, `deck_app.c`, `deck_tools.c`, `deck_media.c`, `bridge_client.c`, `needle_rt.c`, `audio_mic.c`, `llm.c`)
- **Cactus Bridge & Dory:** `cactus/bridge/` (`cactus_bridge.py`, `Dockerfile.dory`, `probe_whistle_cact.py`, `README.md`)
- **Native Wii Needle:** `cactus/wii-needle/source/` (`needle.c`, `needle.h`, `matmul_ps.S`, `export_needle_wii.py`)
- **Mesh Protocol & Worker:** `wii-mesh-worker/include/mesh_proto.h`, `wii-mesh-worker/source/` (`mesh_worker.c`, `mesh_net.c`)
- **Norma Architecture & Runbooks:** `benchmarks/content/notes/site-version-control/svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge.md`, `benchmarks/content/notes/operations-runbooks/rb-003-cactus-suite-and-multi-wii-mesh.md`
