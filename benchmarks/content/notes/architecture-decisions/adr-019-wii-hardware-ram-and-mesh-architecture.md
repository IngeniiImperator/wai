---
title: "ADR-019 - Wii Hardware RAM Budget, 128 MB Expansion, libwiieth Mesh, and RouteForge Policy Isolation"
description: "Defines physical retail Wii memory limits, 4-Wii mesh capacity, ReflowOven/Wee_Wii#1 128 MB MEM2 and pico-gecko expansion paths, METH-010 BitBuilt #5837 dissent, libwiieth outbound-pull NAT security, and strict RouteForge + Bud-Decision-Studio HTTP-sidecar license isolation."
section: architecture-decisions
sectionLabel: "Architecture Decisions"
order: "019"
slug: "adr-019-wii-hardware-ram-and-mesh-architecture"
tags: [adr, wii, memory, hardware, mesh, libwiieth, routeforge, licensing, security]
status: published
draft: false
created: "2026-12-30"
updated: "2026-12-30"
version: "v0.1.0"
maturity: budding
epistemic_status: established
relatedNotes: ["adr-018-wii-native-llm-runtime-and-transfer", "svc-022-wii-llm-benchmark-harness", "svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge", "rb-003-cactus-suite-and-multi-wii-mesh", "er-040-wii-cactus-needle-2bit-port", "les-006-wiillama-embedded-tokenizer-and-mem2"]
---

# ADR-019 - Wii Hardware RAM Budget, 128 MB Expansion, libwiieth Mesh, and RouteForge Policy Isolation

<!-- C2-squared echelon tags (meth-001): invisible when rendered; guide authoring. -->

<!-- echelon: Objective/Function -->
## Status

Accepted (2026-12-30). Establishes physical RAM invariants, hardware expansion options, multi-Wii mesh networking boundaries, and host policy-routing license isolation for `IngeniiImperator/wai`.

<!-- echelon: Objective/Function -->
## Context

Single-console `4.3U` benchmarks ([[svc-022-wii-llm-benchmark-harness]]) established exact usable RAM ceilings:
- **`MEM1` (`0x80000000`, 1T-SRAM):** `21.57 MiB` (`22,616,292` bytes) free at boot (`408 MB/s` CPU stream, `498.5 MB/s` DSP DMA).
- **`MEM2` (`0x90000800..0x935e0000`, GDDR3):** `53.87 MiB` (`56,489,984` bytes) usable below the `0x935e0000` IOS ceiling (`147 MB/s` CPU stream, `168.9 MB/s` DSP DMA).
- **Total usable RAM per retail Wii:** `75.44 MiB`.

Consequently, `stories42M` (`int8`) cannot fit on a single retail Wii in stock `iiama2.c` (`MEM1` CPU weights + `MEM2` expanded Hollywood TEV textures exceed single-bank limits). Scaling beyond `38M` `int8` or `121M` 2-bit (`Cactus-Compute/needle3`) requires either hardware RAM expansion, multi-Wii pipeline parallelism (`4x` retail Wiis = `215.48 MiB` usable `MEM2` and `301.76 MiB` total usable RAM), or host-orchestrated escalation.

<!-- echelon: Process -->
## Decision

Adopt a four-part architecture for memory scaling, mesh networking, and host-side policy routing:

1. **Hardware Expansion Paths (Optional, Zero-cIOS):**
   - **Internal `128 MB` `MEM2` swap (`ReflowOven/Wee_Wii#1`):** Retail `U3` GDDR3 (`64 MB`) can be upgraded to NDEV-equivalent `128 MB` using dual-rank `CS0# + CS1#` `1 Gbit` Xbox 360 GDDR3 parts (`K4J10324QD-HC14`, `H5RS1H23MFR-14C`, `HYB18H1G321AF-14`) because `boot1` probes `CS1#` on an unused `Hollywood` ball, paired with `BootMii/MINI` or `0x0d8b4200` + `0x80003118` software unlock.
   - **Solderless `pico-gecko` EXI co-processor:** For unmodified `RVL-001` consoles, a `pico-gecko` (`RP2040`/`RP2350` PIO `EXI` at `27 MHz`, `~3 MB/s`) in a GameCube Memory Card shell bridges to a compact Linux/NPU module (`RV1106`, `SG2000`, or `Orange Pi Zero 2W`) running `0.5B-3B` models offline at `15-50+ tok/s`.

2. **Multi-Wii `libwiieth` Mesh & NAT Security Invariants:**
   - Use `hotdog-face/libwiieth` (`MIT`) for USB Ethernet (`AX88772`, adding `05ac:1402` `VID:PID` for Apple `A1277` adapters) under stock `IOS58` `/dev/usb/ven`.
   - Enforce **`MEM2`-only IPC buffer residency** for `/dev/usb/ven` descriptors and packet rings (`MEM1` buffers fault or corrupt IOS DMA).
   - Enforce **outbound-pull NAT security:** The Linux VM or K3s coordinator dials `<WII_LAN_IP>` on `4310/tcp`; Wii worker nodes never initiate inbound connections back into the NAT guest, preserving `ufw default deny incoming`.
   - **Realistic throughput posture:** Baseline SD transfer over `802.11g` is `~0.1-0.3 MiB/s` (and `~0.7 MB/s` sustained on early `libwiieth` SD tests); raw `MEM2`-to-`MEM2` `libwiieth` socket throughput for tensor/activation framing must be measured empirically on hardware before committing pipeline-parallel latency targets.

3. **Policy Routing & Strict License Isolation (`RouteForge` + `Bud-Decision-Studio`, Deferred from Initial Push):**
   - **Repository Status:** `k3s-orchestrator/` and `mani-mal/routeForge` evaluation are **gitignored and deferred from the initial repository push** pending operator review by Syntaxis. The architectural constraints below govern any future opt-in inclusion.
   - Evaluate `mani-mal/routeForge` (`Apache-2.0`) as a host/K3s policy router enforcing **fail-closed eligibility-before-scoring** (`onprem_only` raise-only escalation; never downgrade a sensitive/local-only request to cloud).
   - Keep `BudEcosystem/Bud-Decision-Studio` (whose GitHub repository carries `"license": null` despite `Apache-2.0` Hugging Face weights) **strictly isolated across a localhost HTTP sidecar boundary** (`POST http://127.0.0.1:8420/v1/systemone` with header `X-Basal-Extensions: 1`). Never vendor `Bud-Decision-Studio` source code into `MIT`-licensed `IngeniiImperator/wai`.

4. **Rejected Routing Alternatives (`METH-010` Lineage):**
   - `lm-sys/RouteLLM`: Rejected (lacks `onprem_only` fail-closed policy gating and raise-only escalation semantics).
   - `citadelgrad/llm-governance-gateway`: Rejected (heavyweight enterprise proxy assumptions incompatible with lightweight K3s/Wii edge orchestration).
   - `tensorzero/tensorzero`: Rejected (archived upstream state / unmaintained dependency surface for active WAI governance).

<!-- echelon: Task -->
## Consequences

**Easier**
- Clean `MIT` licensing inside the initial push of `IngeniiImperator/wai` (authored by Syntaxis) with `k3s-orchestrator/` and `RouteForge` evaluation cleanly deferred in `.gitignore` pending operator review.
- Zero inbound firewall exceptions on the Ubuntu VM or K3s host when scaling from `1` to `4` Wii nodes (`301.76 MiB` aggregate usable RAM).

**Harder**
- Operators opting into future `Bud-Decision-Studio` / `RouteForge` integration must run the `Bud-Decision-Studio` sidecar container/process separately on `127.0.0.1:8420` and handle fail-closed fallback to local policy rules when the sidecar is offline.
- `libwiieth` `MEM2`-to-`MEM2` socket throughput requires on-console measurement (`wii-eth` / `wii-mesh-worker`) before finalizing `2x-4x` Wii tensor-split schedules.

<!-- echelon: Structure -->
## Unresolved and conflicting findings

Per `METH-010` conflict-preservation rules, negative hardware findings are retained explicitly rather than overwritten:

- **BitBuilt Thread `#5837` vs Verified `ReflowOven/Wee_Wii#1` `CS1#` Evidence:** Earlier BitBuilt thread `#5837` posts claimed retail `Hollywood` packages lacked a wired `CS1#` ball or that `boot1` hardcoded single-rank `64 MB` `MEM2` initialization, concluding `128 MB` swaps were impossible on retail boards. Subsequent board-level tracing and `boot1` disassembly in `ReflowOven/Wee_Wii#1` refuted that claim, confirming `boot1` actively probes `CS1#` on the unused `Hollywood` ball and initializes dual-rank `128 MB` GDDR3 when populated and unlocked (`0x0d8b4200` + `0x80003118`). Until an operator-owned console undergoes physical BGA rework and passes `MEM2` readback tests, `128 MB` `MEM2` remains an unverified-on-local-unit expansion path.
