---
title: "RB-003 - Cactus Host Suite, Native wii-needle, libwiieth Bring-Up, and Multi-Wii K3s Mesh"
description: "Unprivileged operator runbook for running cactus-compute==4.0.0 on Linux, deploying native wii-needle, bringing up libwiieth AX88772 Ethernet, starting a 2-to-4 Wii pipeline mesh, and optional deferred K3s RouteForge + wai-coordinator with UFW rules and rollback."
section: operations-runbooks
sectionLabel: "Operations Runbooks"
order: "003"
slug: "rb-003-cactus-suite-and-multi-wii-mesh"
tags: [runbook, wii, cactus-compute, needle3, libwiieth, mesh, k3s, routeforge, ufw]
status: published
draft: false
created: "2026-12-30"
updated: "2026-12-30"
version: "v0.1.0"
maturity: seedling
epistemic_status: working
relatedNotes: ["rb-002-wii-native-llm-target", "adr-019-wii-hardware-ram-and-mesh-architecture", "er-040-wii-cactus-needle-2bit-port", "svc-022-wii-llm-benchmark-harness"]
---

# RB-003 - Cactus Host Suite, Native wii-needle, libwiieth Bring-Up, and Multi-Wii K3s Mesh

This runbook covers host-side `cactus-compute==4.0.0` verification, native `wii-needle` deployment, `libwiieth` USB Ethernet bring-up, `2-to-4` Wii pipeline execution, and optional deferred K3s `RouteForge` + `wai-coordinator` orchestration (`k3s-orchestrator/` and `RouteForge` evaluation are currently gitignored and deferred from the initial push pending operator review by Syntaxis). All builds and Python commands run unprivileged as `<BUILD_USER>`; `sudo` is restricted to operator-confirmed `ufw`, `apt`, and `dkp-pacman` operations.

## Objective and Prerequisites

- Baseline VM and `devkitPPC r51-1` / `libogc 3.2.1-1` toolchain provisioned per [[rb-002-wii-native-llm-target]].
- `1` to `4` retail Nintendo Wii (`4.3U`) consoles with router DHCP reservations (`<WII_LAN_IP>`, `<WII_LAN_IP_2>`..`<WII_LAN_IP_4>`).
- Optional USB Ethernet adapters (`ASIX AX88772` or Apple `A1277` `05ac:1402`) connected to Wii USB Port 0 under stock `IOS58` (no cIOS required).

## Function: Host `cactus-compute==4.0.0` Suite (`Needle 3`, `Whistle`, `Mirage`)

Run the Linux host reference suite inside an isolated virtualenv (`cactus/host_bench/.venv`) to generate golden parity outputs before touching Wii hardware:

```bash
python3 -m venv cactus/host_bench/.venv
cactus/host_bench/.venv/bin/pip install "cactus-compute==4.0.0"
cactus/host_bench/.venv/bin/python benchmarks/roofline_cactus.py --selftest
```

Verify `Needle 3` (`Cactus-Compute/needle3` @ `c95d25b4efa1e9601e785d92438e4ade0dbddbf8`), `Whistle`, and `Mirage` host baselines in `cactus/` and record parity hashes against gitignored `.audit/`.

## Process: UFW Outbound-Pull Allowlist & Native `wii-needle` / `libwiieth` Bring-Up

### 1. UFW Outbound-Pull Allowlist (`4299/tcp` + `4310/tcp`)

Keep `ufw default deny incoming` and `ufw default deny outgoing`. Before pushing `.dol` workers or dialing mesh nodes, allow outbound `4299/tcp` (`wiiload`) and `4310/tcp` (mesh RPC) from the Linux VM / K3s host to each Wii worker IP (`<WII_LAN_IP>`, `<WII_LAN_IP_2>`..`<WII_LAN_IP_4>`):

```bash
sudo ufw allow out to <WII_LAN_IP> port 4299 proto tcp
sudo ufw allow out to <WII_LAN_IP> port 4310 proto tcp
# Repeat 4299/tcp and 4310/tcp for <WII_LAN_IP_2>..<WII_LAN_IP_4> as needed
sudo ufw status verbose
```

### 2. Build and Push `wii-needle` (Wave 1 / Phase 2 Target)

Once the `cactus/wii-needle` target (`er-040-wii-cactus-needle-2bit-port`) is merged:

```bash
source /etc/profile.d/devkit-env.sh
make -C cactus/wii-needle
WIILOAD=tcp:<WII_LAN_IP> wiiload cactus/wii-needle/wii-needle.dol
```

### 3. `libwiieth` `AX88772` Bring-Up (`IOS58` `/dev/usb/ven`)

1. Plug the `AX88772` (or Apple `A1277` `05ac:1402` `VID:PID`) adapter into the Wii before launching Homebrew Channel.
2. Verify all `/dev/usb/ven` IPC descriptors and packet rings reside in `MEM2` (`adr-019-wii-hardware-ram-and-mesh-architecture`).
3. Confirm link-up and DHCP assignment (`<WII_LAN_IP>`) on-screen before opening mesh traffic.
4. Measure raw `MEM2`-to-`MEM2` `libwiieth` socket throughput empirically on hardware before committing `2x-4x` pipeline-parallel latency or tensor-split schedules.

## Task: Multi-Wii Mesh (`4310/tcp`) & K3s `RouteForge` Coordinator

### 1. Start `2-to-4` Wii Pipeline Workers (Wave 1 / Phase 2 Target)

Push `wii-mesh-worker.dol` to each Wii via `wiiload` (`4299/tcp`) with its assigned shard index (`--shard` / `--total-shards`):

```bash
WIILOAD=tcp:<WII_LAN_IP> wiiload wii-mesh-worker/wii-mesh-worker.dol --shard 0 --total-shards 2
WIILOAD=tcp:<WII_LAN_IP_2> wiiload wii-mesh-worker/wii-mesh-worker.dol --shard 1 --total-shards 2
```

### 2. Optional Deferred K3s `RouteForge` + `wai-coordinator` & `Bud-Decision-Studio` Sidecar

> **Initial Push Status:** `k3s-orchestrator/` and `mani-mal/routeForge` evaluation are **gitignored and deferred from the initial repository push** pending operator review by Syntaxis. The steps below apply only when working with the local unpushed orchestrator directory or after future opt-in inclusion.

If using `Bud-Decision-Studio` (`license: null` on GitHub), run it strictly as a separate localhost HTTP sidecar (`127.0.0.1:8420`) with zero source vendoring into `IngeniiImperator/wai`:

```bash
# Sidecar health check (localhost only):
curl -sS -X POST http://127.0.0.1:8420/v1/systemone \
  -H "Content-Type: application/json" \
  -H "X-Basal-Extensions: 1" \
  -d '{"prompt":"ping"}'
```

Launch `RouteForge` (`Apache-2.0`) and `wai-coordinator` enforcing **eligibility-before-scoring** and **raise-only escalation** (`onprem_only` fail-closed eligibility so sensitive prompts never downgrade to cloud endpoints). If the `127.0.0.1:8420` sidecar is offline, fail closed to `RouteForge` local rules.

## Structure and Physical: Rollback Steps

1. Exit `wii-mesh-worker.dol` cleanly via **Home** (or power cycle) so `net_deinit()` releases IOS sockets.
2. Remove temporary outbound mesh and extra `wiiload` rules when the session ends:

```bash
sudo ufw delete allow out to <WII_LAN_IP> port 4310 proto tcp
# Also delete 4299/tcp and 4310/tcp rules added for <WII_LAN_IP_2>..<WII_LAN_IP_4>
```

3. Stop the `127.0.0.1:8420` sidecar and scale down `wai-coordinator` in K3s; `SD:/apps/wiillama/boot.dol` (`v2.4`) remains untouched for standalone offline Wii operation.
