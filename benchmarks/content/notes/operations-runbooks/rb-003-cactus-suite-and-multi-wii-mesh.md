---
title: "RB-003 - Cactus Host Suite, cactus-bridge / Dory, Native wii-needle, and Multi-Wii Mesh"
description: "Unprivileged operator runbook for running cactus-compute==4.0.0 and cactus-bridge on Linux or Dory (Jetson Nano ARM64), provisioning SD:/wai/ for NC-Deck v2.5, deploying wii-needle, bringing up libwiieth Ethernet, and operating WMSH pipeline workers with UFW rules and rollback."
section: operations-runbooks
sectionLabel: "Operations Runbooks"
order: "003"
slug: "rb-003-cactus-suite-and-multi-wii-mesh"
tags: [runbook, wii, cactus-compute, cactus-bridge, dory, needle3, libwiieth, mesh, ufw]
status: published
draft: false
created: "2026-12-30"
updated: "2026-12-30"
version: "v0.2.0"
maturity: budding
epistemic_status: established
relatedNotes: ["rb-002-wii-native-llm-target", "svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge", "adr-019-wii-hardware-ram-and-mesh-architecture", "er-040-wii-cactus-needle-2bit-port", "svc-022-wii-llm-benchmark-harness"]
---

# RB-003 - Cactus Host Suite, cactus-bridge / Dory, Native wii-needle, and Multi-Wii Mesh

This runbook covers host-side `cactus-compute==4.0.0` verification, running `cactus/bridge/cactus_bridge.py` on Linux or **Dory** (`Dockerfile.dory` for NVIDIA Jetson Nano `ARM64` / `amd64`), provisioning `SD:/wai/` for `NC-Deck v2.5` ([[svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge]]), standalone `wii-needle` deployment, `libwiieth` USB Ethernet bring-up, `2-to-4` Wii pipeline execution, and optional deferred K3s `RouteForge` orchestration (`k3s-orchestrator/` remains gitignored and deferred pending operator review by Syntaxis). All builds and Python commands run unprivileged as `<BUILD_USER>`; `sudo` is restricted to operator-confirmed `ufw`, `apt`, and `dkp-pacman` operations.

## Objective and Prerequisites

- Baseline VM and `devkitPPC r51-1` / `libogc 3.2.1-1` toolchain provisioned per [[rb-002-wii-native-llm-target]].
- `1` to `4` retail Nintendo Wii (`4.3U`) consoles with router DHCP reservations (`<WII_LAN_IP>`, `<WII_LAN_IP_2>`..`<WII_LAN_IP_4>`).
- Optional USB Ethernet adapters (`ASIX AX88772` or Apple `A1277` `05ac:1402`) connected to Wii USB Port 0 under stock `IOS58` (no cIOS required).

## Function: Host `cactus-compute==4.0.0` Suite & `cactus-bridge` (`Whistle`, `Mirage`, `Needle 3`)

### 1. Locked Host Virtualenv & Reference Benchmarks

Provision the hash-pinned `cactus-compute==4.0.0` environment and run the offline and live selftests:

```bash
python3 -m venv cactus/host_bench/.venv
cactus/host_bench/.venv/bin/pip install --require-hashes --no-deps -r cactus/host_bench/requirements.lock.txt
cactus/host_bench/.venv/bin/python benchmarks/roofline_cactus.py --selftest
cactus/host_bench/.venv/bin/python cactus/host_bench/bench_cactus_host.py --selftest
cactus/host_bench/.venv/bin/python cactus/bridge/probe_whistle_cact.py --selftest
cactus/host_bench/.venv/bin/python cactus/bridge/cactus_bridge.py --selftest
cactus/host_bench/.venv/bin/python cactus/bridge/cactus_bridge.py --selftest-live
```

This verifies `Needle 3` (`Cactus-Compute/needle3` @ `d6c7d6a2e9655505e0f8e23339356dd1705900eb`, lossless `2L..20L` slices), `Whistle` (`@ 741118687e1f008f06d1351a402a731274789790`), and `Mirage` (`@ 8cc62ef4521c3508f8c2e35284c9742b43ee606b`; note that the pinned revision declares no license on Hugging Face, so never redistribute `mirage.cact`).

### 2. Run `cactus-bridge` on Linux or `Dory` (`Jetson Nano ARM64`)

`cactus_bridge.py` binds to `127.0.0.1` by default and fails closed if bound to `0.0.0.0` or a LAN IP without an explicit `--allow <WII_LAN_IP>` (or `WAI_BRIDGE_ALLOW=<WII_LAN_IP>`) client allowlist:

```bash
# Direct Linux execution (bridged VM or bare-metal LAN host):
cactus/host_bench/.venv/bin/python cactus/bridge/cactus_bridge.py \
  --host 0.0.0.0 --port 4310 --allow <WII_LAN_IP>

# Portable Dory container (linux/arm64 Jetson Nano or linux/amd64):
cd cactus/bridge
docker build -f Dockerfile.dory -t wai/cactus-bridge:dory .
docker run -d --name dory --restart unless-stopped --network host \
  -e WAI_BRIDGE_ALLOW=<WII_LAN_IP> -v dory-data:/data wai/cactus-bridge:dory
docker exec dory python3 /app/cactus_bridge.py --ping 127.0.0.1:4310
```

## Process: UFW Rules, `SD:/wai/` Layout, & `libwiieth` Bring-Up

### 1. UFW Rules: Outbound Worker Mode vs Inbound Bridge Mode

Keep `ufw default deny incoming` and `ufw default deny outgoing`:

```bash
# Outbound-pull mode (host dials wiiload 4299/tcp and wii-mesh-worker 4310/tcp on Wii):
sudo ufw allow out to <WII_LAN_IP> port 4299 proto tcp
sudo ufw allow out to <WII_LAN_IP> port 4310 proto tcp

# Inbound cactus-bridge mode (Wii dials cactus-bridge 4310/tcp on bridged host/Dory):
sudo ufw allow in from <WII_LAN_IP> to any port 4310 proto tcp
sudo ufw status verbose
```

### 2. Provision `SD:/wai/` & Build `NC-Deck v2.5` + `wii-needle`

Note that `cactus/wii-needle` implements `Cactus-Compute/needle` `v1` (`30.4M` encoder-decoder `WNL1` `int8`/`int4`), whereas 2-bit CACT v3 `Needle 3` native PowerPC execution remains `proposed` in [[er-040-wii-cactus-needle-2bit-port]].

Populate `SD:/wai/` (auto-created on boot if absent):
- `SD:/wai/config.ini`: `[bridge] ip=<WII_BRIDGE_IP>`, `port=4310`; `[needle] layers=20`, `tau=0.75`, `local=tools`
- `SD:/wai/models/needle_v1_q4.wnl`: `16,576,128 B` (`MEM1`-resident `Needle v1` `int4`)
- `SD:/wai/notes/`, `SD:/wai/audio/*.wav`, `SD:/wai/images/*.{png,bmp}`

Build and push `NC-Deck v2.5` (`wiillama.dol` or `wiillama-selftest.dol`) and standalone `wii-needle.dol`:

```bash
source /etc/profile.d/devkit-env.sh
make -C wiillama/wii
make -C wiillama/wii DECK_SELFTEST=1
make -C cactus/wii-needle
WIILOAD=tcp:<WII_LAN_IP> wiiload wiillama/wii/wiillama-selftest.dol
WIILOAD=tcp:<WII_LAN_IP> wiiload cactus/wii-needle/build/wii-needle.dol
```

### 3. `libwiieth` `AX88772` Bring-Up (`IOS58` `/dev/usb/ven`)

1. Plug the `AX88772` (or Apple `A1277` `05ac:1402` `VID:PID`) adapter into the Wii before launching Homebrew Channel.
2. Verify all `/dev/usb/ven` IPC descriptors and packet rings reside in `MEM2` ([[adr-019-wii-hardware-ram-and-mesh-architecture]]).
3. Confirm link-up and DHCP assignment (`<WII_LAN_IP>`) on-screen (`eth` vs `wifi` in the `NC-Deck` status HUD).

## Task: Multi-Wii Mesh (`4310/tcp`) & Optional Deferred Coordinator

### 1. Start `2-to-4` Wii Pipeline Workers

Build `wii-mesh-worker/build/wii-mesh-worker.dol` and push to each Wii worker via `wiiload` (`4299/tcp`):

```bash
source /etc/profile.d/devkit-env.sh
make -C wii-mesh-worker
WIILOAD=tcp:<WII_LAN_IP> wiiload wii-mesh-worker/build/wii-mesh-worker.dol --shard 0 --total-shards 2
WIILOAD=tcp:<WII_LAN_IP_2> wiiload wii-mesh-worker/build/wii-mesh-worker.dol --shard 1 --total-shards 2
```

### 2. Optional Deferred K3s `RouteForge` + `wai-coordinator` & `Bud-Decision-Studio` Sidecar

> **Deferred Scope:** `k3s-orchestrator/` and `mani-mal/routeForge` evaluation remain gitignored and excluded from git history pending operator review by Syntaxis.

If using `Bud-Decision-Studio` (`license: null` on GitHub), run it strictly as a separate localhost HTTP sidecar (`127.0.0.1:8420`) with zero source vendoring into `IngeniiImperator/wai`:

```bash
curl -sS -X POST http://127.0.0.1:8420/v1/systemone \
  -H "Content-Type: application/json" \
  -H "X-Basal-Extensions: 1" \
  -d '{"prompt":"ping"}'
```

## Structure and Physical: Rollback Steps

1. Exit `wiillama.dol` or `wii-mesh-worker.dol` cleanly via **Home** (or `WMSH_OP_SHUTDOWN`) so USB/network handles close and Homebrew Channel reopens `4299/tcp`.
2. Stop `cactus-bridge` / `dory` (`docker stop dory`) and remove temporary UFW rules when the session ends:

```bash
sudo ufw delete allow in from <WII_LAN_IP> to any port 4310 proto tcp
sudo ufw delete allow out to <WII_LAN_IP> port 4310 proto tcp
```

3. Standalone offline Wii chat, model hot-swap, notes, math, timer, and `MEM1`-resident `Needle v1` continue operating with zero network dependency.
