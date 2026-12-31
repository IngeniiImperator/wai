# WAI Session Continuation Prompt (`NC-Deck v2.5`: Ethernet, MEM2, and Remaining Hardware Gates)

**Project:** `IngeniiImperator/wai` (`<REPO_ROOT>`)
**Author:** `Syntaxis`
**Active Branch:** `feat/wii-eth-wifi-baseline` (based on `origin/main` @ `28354f1`; open PR `#5`)
**Target:** Finish the remaining live Wii `4.3U` gates after the Wi-Fi before-picture: MEM2 high-window walk, wired Ethernet bench, UAC1, cactus-bridge on a LAN host, board photos, boot1 inspect, and `CS1#`.

---

## Copy-Paste Continuation Prompt

```text
Continue work on IngeniiImperator/wai on branch feat/wii-eth-wifi-baseline as Author Syntaxis.
Read benchmarks/AGENTS.md, benchmarks/PROVENANCE.md, benchmarks/scratchpad.md, benchmarks/CONTINUATION_PROMPT.md, and benchmarks/content/notes/site-version-control/svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge.md first.

### 1. Identity, Governance & Strict House Rules
- Project & Author: IngeniiImperator/wai, Author = Syntaxis (git config user.useConfigOnly = true, user.name = Syntaxis).
- Scope Boundary: k3s-orchestrator/ and mani-mal/routeForge are intentionally in .gitignore and excluded pending review by Syntaxis. Bud-Decision-Studio (license: null) is NEVER vendored (optional localhost HTTP sidecar only). Keep external reference repositories untouched. Work stays in /home/syntaxis/Tools/Wai.
- RULE 9 (Zero Dashes): NEVER emit Unicode em dashes (\u2014) or en dashes (\u2013) anywhere in code, comments, plans, docs, or chat responses. Use ASCII hyphens (-), colons, or parentheses.
- RULE 7 (Redaction & Attribution): Always redact the Wii LAN IP as <WII_LAN_IP>, MAC as 00:1b:ea:xx:xx:xx, and local username as <BUILD_USER> in all committed files, logs, and responses. ZERO legacy author-alias references anywhere. Author = Syntaxis explicitly.
- Safety & Permissions: Explain every command in visible prose before running it, and wait for explicit Syntaxis confirmation before running any sudo command. On Linux 7.0.0-56-generic, pass required_permissions: ["all"] on Shell calls and use /usr/bin/git for HTTPS remote operations. Always wrap ftpii-sd FTP sessions in try ... finally: client.site_exit() so HBC reopens 4299/tcp cleanly.
- Do not empty-probe HBC 4299/tcp. wiiload only after Syntaxis confirms Homebrew Channel is on screen. Do not invent MB/s, MEM2 verdicts, or SD hashes. Do not commit unless asked.

### 2. Verified State After the 2026-12-31 Measurement Pass
Live SD (SITE SHA256):
- SD:/apps/wiillama/boot.dol: 2,543,296 B, sha256 e7cc39c872f1424e71380406937d68fe75a8a10185d783f5d6f42cf74ff4fe8b (v2.5)
- SD:/apps/wiillama/meta.xml: 697 B, sha256 21b7f7f1faf391dfcc305ccdf98d2c6ab22bec38192835f1c65056e20570b115 (version 2.5, coder still dual credit)
- SD:/apps/wiillama/icon.png: 4,120 B, sha256 9ec8bbd1b1cc102cd29e8df2ef0702a3912fea78dffb2315951aa5e8448630b5
- SD:/wai/config.ini: missing, so the cactus-bridge is off
- Staged dist boot.dol remains 2,544,864 B, sha256 1dbeb417d429eeff30c5f6ff45d425a4f7e57587168edaf6c443845c87d88bf4 and was not written to SD

Hardware now on hand:
- 4 Apple USB Ethernet adapters (intended A1277 / 05ac:1402; VID:PID still unconfirmed on a USB host)
- 4 Wii consoles
- 1 Sabrent HB-UMP3 for mic and keyboard testing
- Topology: Ethernet on Wii USB port 0, powered hub on port 1

Wi-Fi before-picture on DOL ef7cc41a03582833cf6ff8a35a39e14ddf7c0beb75691a94f1411a8a02333098 (472,352 B):
- IOS Wi-Fi sockets desync when a WMSH frame exceeds 4096 B, so the live suite used TCP payloads 512/1024/2048/3072/4076 and UDP payloads 512/1024/1400
- HELLO nic_name=wifi, mem2_free=56209056
- Best TCP 0.0296 MB/s at payload 4076
- Best UDP 0.0525 MB/s at payload 1024, 16/16 echoes
- Host client: benchmarks/wii_eth_bench_host.py (TCP 4311, UDP 4312). Outbound UFW 4311/tcp and 4312/udp to <WII_LAN_IP> are required. Inbound-only 4312/udp does not open the host client path.

Host helpers ready:
- benchmarks/mem2_walk/mem2-walk.dol: 443,392 B, sha256 a5ed59ff8d79b69badf087fde1f66d65eef40b9007de43b93f490fb7525b031c (host selftest PASS; live stock walk not yet run)
- benchmarks/boot1_inspect.py --selftest PASS; no offline boot1 dump is in the workspace yet
- Guest remains VirtualBox NAT 10.0.2.15 with no USB passthrough. This guest cannot accept a Wii-dialed inbound 4310/tcp connection. Prefer cactus-bridge on the physical i7-12650H LAN host.

### 3. Next Hardware Validation Steps
1. After HOME and HBC confirm, wiiload benchmarks/mem2_walk/mem2-walk.dol and log the expected stock fail for 0x94000000-0x97FFFFFF.
2. Start cactus/bridge/cactus_bridge.py on a LAN-reachable host the Wii can dial, then write SD:/wai/config.ini [bridge] ip. Do not point the Wii at this NAT guest.
3. Plug one Apple adapter into Wii USB port 0, confirm 05ac:1402 when a USB host can see it, wiiload wii-eth/build/wii-eth-bench.dol, and record wired TCP/UDP MB/s.
4. If the HB-UMP3 or a USB mic is present, validate UAC1 capture. Voice stays off until [bridge] ip is set.
5. Copy board photos and the offline BootMii boot1 dump in for inspect. Continuity-test CS1# only after that inspect. Hold RAM buys and solder until those measurements exist.
```

---

## Quick Reference: Verified Key Paths & Endpoints
- **Wii LAN Target:** `<WII_LAN_IP>` (`00:1b:ea:xx:xx:xx`), ports `4299/tcp` (`wiiload`), `2121/tcp` plus `21210:21229/tcp` (`ftpii-sd`), `4310/tcp` (`WMSH`), `4311/tcp` and `4312/udp` (`wii-eth-bench`)
- **Primary Wii App (`NC-Deck v2.5`):** `wiillama/wii/source/` (`main.c`, `ui.c`, `deck_app.c`, `deck_tools.c`, `deck_media.c`, `bridge_client.c`, `needle_rt.c`, `audio_mic.c`, `llm.c`)
- **Ethernet Bench & MEM2 Walker:** `wii-eth/bench/source/main.c`, `benchmarks/wii_eth_bench_host.py`, `benchmarks/mem2_walk/`, `benchmarks/boot1_inspect.py`
- **Cactus Bridge & Dory:** `cactus/bridge/` (`cactus_bridge.py`, `Dockerfile.dory`, `probe_whistle_cact.py`, `README.md`)
- **Native Wii Needle:** `cactus/wii-needle/source/` (`needle.c`, `needle.h`, `matmul_ps.S`, `export_needle_wii.py`)
- **Mesh Protocol & Worker:** `wii-mesh-worker/include/mesh_proto.h`, `wii-mesh-worker/source/` (`mesh_worker.c`, `mesh_net.c`)
- **Norma Architecture & Runbooks:** `benchmarks/content/notes/site-version-control/svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge.md`, `benchmarks/content/notes/operations-runbooks/rb-003-cactus-suite-and-multi-wii-mesh.md`
- **Open PR:** `https://github.com/IngeniiImperator/wai/pull/5`
