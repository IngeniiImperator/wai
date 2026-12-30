# WAI Session Continuation Prompt (`NC-Deck v2.5`: Functional Wii + Cactus Trio + Dory)

**Project:** `IngeniiImperator/wai` (`/home/syntaxis/Tools/Wai/wai`)
**Author:** `Syntaxis`
**Target:** Functional end-to-end Nintendo Wii (`4.3U`, `RVL-001`) Cyberdeck (`NC-Deck v2.5`) integrating all 3 Cactus Compute small models (`Needle`, `Whistle`, `Mirage`) alongside `Dory` (NVIDIA Jetson Nano `ARM64` container) and the Linux VM.
**Execution Plan:** `/home/syntaxis/.cursor/plans/wai_08_functional_wii_cactus_trio.plan.md`

---

## Copy-Paste Continuation Prompt

```text
Continue work on IngeniiImperator/wai at /home/syntaxis/Tools/Wai/wai as Author Syntaxis.
Read /home/syntaxis/.cursor/plans/wai_08_functional_wii_cactus_trio.plan.md first, then execute NC-Deck v2.5: functional end-to-end Wii Cyberdeck integration with all 3 Cactus Compute small models (Needle, Whistle, Mirage) + Dory (NVIDIA Jetson Nano ARM64 container).

### 1. Identity, Governance & Strict House Rules
- Project & Author: IngeniiImperator/wai (/home/syntaxis/Tools/Wai/wai), Author = Syntaxis (local git config user.name = Syntaxis). Note: pre-existing un-rebased commits b162a1b and 76d4970 still carry verbosai until rebased/reset-author onto origin/main @ 69216462 if Syntaxis chooses.
- Scope Boundary: k3s-orchestrator/ and mani-mal/routeForge are intentionally in .gitignore and excluded from the initial push until Syntaxis reviews RouteForge. Bud-Decision-Studio (license: null) is NEVER vendored (optional localhost HTTP sidecar only). Keep Verbos completely untouched.
- RULE 9 (Zero Dashes): NEVER emit Unicode em dashes (\u2014) or en dashes (\u2013) anywhere in code, comments, plans, docs, or chat responses. Use ASCII hyphens (-), colons, or parentheses.
- RULE 7 (Redaction & Attribution): Always redact the Wii LAN IP as <WII_LAN_IP> and MAC as 00:1b:ea:xx:xx:xx in all committed files, logs, and responses. ZERO legacy author-alias references anywhere. Author = Syntaxis explicitly.
- Safety & Permissions: Provide a clear prose explanation and wait for explicit Syntaxis confirmation before running any sudo command. On Linux 7.0.0-56-generic, pass required_permissions: ["all"] on Shell calls that talk to <WII_LAN_IP> (4299/tcp wiiload, 2121/tcp ftpii-sd, 4310/tcp WMSH; all outbound UFW rules are already active) and always wrap FTP sessions in try ... finally: client.site_exit() so HBC reopens 4299/tcp cleanly.
- Gaia Proportionate Subagent Routing:
  - Gemini 4 Neon (gemini-4-neon-medium / gemini-4-neon-low): Discovery, file inventory, Titan RULE 9 / RULE 7 gates, and FTP pulls.
  - Gemini 4 Hydrogen (gemini-4-hydrogen-high): C99 / Python implementation, Cactus bridge / WMSH / UI coding, and 3x independent Prometheus adversarial reviews.
  - Gemini 4 Carbon (gemini-4-carbon-high): PowerPC GQR / isync / lfsx alignment, IOS58 MEM1/MEM2 safety, USB mic/UVC bounds, and Artemis license/security gates.

### 2. Verified Current Baseline Snapshot (Hardware-Proven on Wii 4.3U)
Do not re-verify already-proven baselines unless a regression occurs; build directly on these verified artifacts:
- WiiLlama // NC-Deck v2.4 (SD:/apps/wiillama/boot.dol, 2,153,056 B, sha256 8959bbfee99f49339a4818559eb7ecc0e6c9f295a6d6dd04145d40b148411e39):
  - stories260K: 231.00 tok/s profiled (231.27 tok/s Pass A), stories15M: 6.84 tok/s, Minueza-32M-Chat: 4.60 tok/s.
  - mftb (60.75 MHz) 12-op profiler: <= 0.117% overhead (0.117% 260K, 0.006% 15M, 0.008% 32M), 1.48x-2.50x matmul_ps.S speedup.
- iiama2.c (SD:/apps/iiama2/boot.dol, 653,792 B, sha256 9393e5c15835f1628ee62e2aef271a7fab09fd902ffbc29278fdbcb08c40df41):
  - stories15M: 61.89 tok/s TEV GPU (GQR7 + isync fix).
- cactus/wii-needle (wii-needle.dol f172211c...):
  - Native C99 + paired-single Cactus-Compute/needle (v1, 30.4M) verified on Wii 4.3U:
    - WNL1 int4 (16,576,128 B): 10.79 tok/s decode (11.44 tok/s peak), 100% MEM1-resident (16.13 MiB / 16,918,336 B MEM1 used, 6,113,472 B MEM1 headroom, 38.78 MiB / 40,658,784 B MEM2 free!).
    - WNL1 int8 (29,683,328 B): 6.96 tok/s decode, 10.47 MiB (10,975,456 B) MEM2 free.
    - 10/10 tool-call accuracy, 10/10 greedy FNV-1a host parity, rd_be32 lfsx odd-offset alignment fix verified.
- cactus/host_bench (cactus-compute==4.0.0 on Linux x86_64):
  - Needle 3 (2L..20L): 100-340 ms p50 (6L 100.0 ms, 10L 159.2 ms, 20L 340.0 ms), 100% accepted tool accuracy at tau=0.75 on 10L & 20L.
  - Whistle (16.9 MB / 16,919,407 B ASR): 55.0 ms p50 (1s), 141.0 ms p50 (5s), RTF 0.028-0.055, 96.19 MiB VmHWM.
  - Mirage (32.3 MB / 32,308,515 B VLM/OCR): 995 ms - 1,883 ms (1.0-1.9s) p50, 100% valid JSON, 201.07 MiB VmHWM.
- wii-mesh-worker & wii-eth:
  - hotdog-face/libwiieth (4e0d0c3d... + 05ac:1402 Apple A1277 patch) + live 2-stage Ubuntu VM -> Wii 1 Wi-Fi (4310/tcp) pipeline verified at 100% (128/128) FNV-1a parity (5.19 tok/s FP16 576 B/tok on stories15M, 28.46 tok/s FP16 128 B/tok on 260K, WMSH_OP_SHUTDOWN auto-return to HBC 4299/tcp).

### 3. Next Feature Architecture: NC-Deck v2.5 (Needle + Whistle + Mirage + Dory)
Implement wai_08_functional_wii_cactus_trio.plan.md in order:
1. Co-Residency Breakthrough on 1 Wii (MEM1 + MEM2 Split):
   - Keep Needle v1 (WNL1 int4, ~16.1 MiB) inside MEM1 (21.57 MiB usable) while WiiLlama (stories15M 19.8 MiB or Minueza-32M-Chat 42.0 MiB with trimmed Needle KV) lives in MEM2 (53.87 MiB usable).
   - Wire instant local Needle tool-calling / intent routing (10.8 tok/s) + local WiiLlama chat in the interactive Cyberdeck UI (SCR_CHAT / SCR_TOOLS), with optional WMSH escalation to Needle 3 (10L/20L) on the Linux VM or Dory.
2. Functional Needle (Interactive Wii Tool Execution):
   - Wire Needle into SCR_CHAT and a new SCR_TOOLS / Cyberdeck tool-card overlay to execute real local & mesh tools:
     - system_status: live Broadway temp, MEM1/MEM2 free bytes, FPS, NIC mode & RTT.
     - sd_notes: read / write / search markdown notes under SD:/wai/notes/.
     - math_eval: exact deterministic expression calculator.
     - timer_alarm: live HUD countdown timer.
     - vision_inspect & voice_transcribe: triggers into Mirage and Whistle workflows.
3. Functional Whistle (16.9 MB Voice-to-Intent Push-to-Talk):
   - Add IOS58 USB Microphone capture (16 kHz, 16-bit mono PCM while holding Wiimote B trigger) plus pre-recorded SD:/wai/audio/*.wav fallback for testing without a USB mic.
   - Stream compact PCM frames (160 KB for 5s) over WMSH (WMSH_OP_ASR_WHISTLE = 8) to a lightweight cactus-bridge daemon (running on the Linux VM now, drop-in portable to Dory NVIDIA Jetson Nano ARM64 Ubuntu 22.04/24.04 container), returning transcript in ~140 ms straight into Needle + WiiLlama.
   - Optional Phase B: probe .cact Whistle tensor layout for feasibility of native Wii offline ASR.
4. Functional Mirage (32.3 MB VLM / OCR Sketchpad, SD Inspector & Frame Reader):
   - Because Mirage needs ~201 MiB vision activation RAM (> 53.87 MiB MEM2), add WMSH_OP_VLM_MIRAGE = 9 sending compressed 640x480 PNG (~5-25 KB in 1 TCP burst) to cactus-bridge on VM/Dory for two visual modes:
     - SCR_SKETCH (Wiimote IR Whiteboard / Diagram & Equation Reader): Draw notes, tables, diagrams, or equations on the 640x480 Cyberdeck grid with the Wiimote IR pointer (A draw, B erase, 1 send to Mirage) -> Mirage extracts OCR text / structured JSON straight into SCR_CHAT context.
     - SCR_VISION (SD Image / Screenshot & Optional USB Camera Inspector): Select any PNG/BMP image on SD:/wai/images/ (or capture from an optional UVC USB camera) -> Mirage returns structured OCR/scene JSON displayed in the Matrix HUD and actionable by Needle.
5. Verification & Gates:
   - Host unit/selftest + ASan checks for C99 & Python bridge, live Wii 4.3U hardware test via wiiload/ftpii-sd (<WII_LAN_IP>), 3x independent Prometheus review, Artemis safety/license audit, and Titan RULE 9 (0 em/en dashes) + RULE 7 (0 leaked IPs/MACs, 0 legacy alias strings) checks.
```

---

## Quick Reference: Verified Key Paths & Endpoints
- **Wii LAN Target:** `<WII_LAN_IP>` (`00:1b:ea:xx:xx:xx`), ports `4299/tcp` (`wiiload`), `2121/tcp` (`ftpii-sd`), `4310/tcp` (`WMSH`)
- **Primary Wii App:** `/home/syntaxis/Tools/Wai/wai/wiillama/wii/source/` (`main.c`, `ui.c`, `ui.h`, `llm.c`, `skills.c`, `gfx.c`)
- **Native Wii Needle:** `/home/syntaxis/Tools/Wai/wai/cactus/wii-needle/source/` (`needle.c`, `needle.h`, `matmul_ps.S`, `export_needle_wii.py`)
- **Mesh Protocol & Worker:** `/home/syntaxis/Tools/Wai/wai/wii-mesh-worker/include/mesh_proto.h`, `source/mesh_worker.c`, `source/mesh_net.c`
- **Host Cactus Benchmark:** `/home/syntaxis/Tools/Wai/wai/cactus/host_bench/bench_cactus_host.py`
- **Audit Telemetry:** `/home/syntaxis/Tools/Wai/wai/benchmarks/.audit/` (`wii_needle_bench.json`, `cactus_host_bench.json`, `mesh_part3a_hybrid.json`, `wiillama_wii_op_rollup.json`)
