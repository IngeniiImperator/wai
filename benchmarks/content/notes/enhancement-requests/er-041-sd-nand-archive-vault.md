---
title: "ER-041 - SD and USB NAND Archive Vault for BootMii Restore Points"
description: "Copies existing BootMii nand.bin and keys.bin into dated folders on SD, USB, or both, with an NC-Deck GUI destination choice, so a later BackupMii dump can keep earlier restore points."
section: enhancement-requests
sectionLabel: "Enhancement Requests"
order: "041"
slug: "er-041-sd-nand-archive-vault"
tags: [enhancement-request, wii, sd, bootmii, nand, backup, recovery]
status: published
draft: false
created: "2026-12-31"
updated: "2026-12-31"
version: "v0.1.0"
maturity: seedling
epistemic_status: working
relatedNotes: ["rb-002-wii-native-llm-target", "adr-019-wii-hardware-ram-and-mesh-architecture", "svc-024-wii-cyberdeck-v2-5-cactus-trio-and-dory-bridge"]
relatedPrompts: ["steward"]
er_type: feature
er_priority: P1
er_status: accepted
er_format: rfc-lite
ux_surface: mixed
---

# ER-041 - SD and USB NAND Archive Vault for BootMii Restore Points

<!-- C2-squared echelon tags (meth-001): invisible when rendered; guide authoring. -->

<!-- echelon: Objective -->
## Summary

Adds a copy-only NAND archive vault for `IngeniiImperator/wai`: copy existing BootMii `nand.bin` and `keys.bin` into dated folders on SD, USB, or both so a later BackupMii dump can write a fresh pair while earlier restore points stay available. The NC-Deck home screen `NAND VAULT` tile (and `Tools -> NAND vault`) lets the operator select SD, USB, or both. Firmware and BootMii stay unchanged. WAI copies FAT files that BootMii already wrote. Console NAND, OTP, and SEEPROM stay untouched. Syntaxis accepted this ER on 2026-12-31. Physical FAT32 readback is still pending.

<!-- echelon: Objective/Function -->
## Motivation

BackupMii always writes `nand.bin` and `keys.bin` to the SD root. A second dump replaces those two files. The Wii internal NAND is unchanged during a backup. The lost restore point is the previous SD copy.

Current WAI SD policy covers `SD:/wai/` notes, images, audio, `config.ini`, Needle weights, and `SD:/apps/wiillama/` models. BootMii dumps sit at the SD root as operator recovery files. `RB-002` already requires a BootMii NAND backup stored offline. The missing SD feature is a vault that keeps more than one dump on the card.

Each BootMii `nand.bin` is `0x21000000` bytes (`528 MiB`) including spare ECC. `keys.bin` is `1024` bytes and stays constant for one console. A card that also holds WAI models needs about `530 MiB` free per archived dump. `8 GB` or larger FAT32 SDHC is the practical size for more than one dump plus the live catalog.

<!-- echelon: Function/Process -->
## Proposal

Add a copy-only NAND archive vault with this layout:

| Path | Use |
|---|---|
| `SD:/nand.bin` | Live BootMii dump. BackupMii writes this name. |
| `SD:/keys.bin` | Live BootMii keys for this console. |
| `SD:/wai/nand-archive/golden/` | Earliest known-good dump. Never auto-deleted. |
| `SD:/wai/nand-archive/YYYY-MM-DD-label/` | Later restore points, each with `nand.bin` and `keys.bin`. |
| `USB:/nand.bin` and `USB:/keys.bin` | Optional USB-root pair when the dump is on the Wii USB drive. |
| `USB:/wai/nand-archive/golden/` | First USB restore point. |
| `USB:/wai/nand-archive/YYYY-MM-DD-label/` | Later USB restore points. |

Rules:

1. Copy FAT files only. Link zero NAND, OTP, SEEPROM, DVD, or extra USB NAND libraries. `ftpii-sd` keeps its current zero-NAND posture.
2. If `SD:/nand.bin` or `SD:/keys.bin` exists, copy both into a new dated folder before any step that would run BackupMii or otherwise replace the SD-root pair.
3. Fail closed when free space is below `530 MiB`, when either source file is missing after a dump was expected, or when the copy SHA-256 does not match the source. Leave the SD-root files in place on failure.
4. Keep `golden/` immutable after the first successful archive. Later dumps create new dated folders.
5. BootMii restore still reads SD-root `nand.bin` and `keys.bin`. Restoring an earlier snapshot means copying that archive pair back to those two root names.
6. Keep independent vaults on SD and USB. The operator chooses SD, USB, or both in the NC-Deck GUI. Each selected volume is a full backup, not a RAID stripe.
7. Provide a host helper for PC-side archive before deploy, and an NC-Deck Tools action that performs the same copy on the Wii.

Relevant `ux-*` laws: `UX-000` (show the archive path and free space), `UX-004` (confirm before copying a `528 MiB` dump), `UX-012` (fail closed with the missing file or free-space reason).

<!-- echelon: Task -->
## Acceptance criteria

- [x] Syntaxis accepts `ER-041` (`er_status: accepted`) before host or Wii implementation begins.
- [x] Document `SD:/wai/nand-archive/` in the WiiLlama SD layout, `RB-002`, and catalog Storage text.
- [x] Host helper copies existing SD-root `nand.bin` and `keys.bin` into `golden/` on the first archive and into `YYYY-MM-DD-label/` after that.
- [x] Host helper refuses to proceed when free space is below `530 MiB` or when SHA-256 of the copy differs from the source.
- [x] On-console helper performs the same copy with zero NAND, OTP, or SEEPROM libraries linked.
- [x] Restore staging copies a chosen archive pair back to SD-root `nand.bin` and `keys.bin` without writing console NAND.
- [x] `golden/` survives a later BackupMii dump that replaces the SD-root pair.
- [x] Optional USB overflow copies the archive folders and leaves the live catalog on SD.
- [x] NC-Deck home screen NAND VAULT, and Tools, NAND vault, lets the operator select SD, USB, or both destinations without changing BootMii firmware.
- [ ] Verify on FAT32 SD and USB: archive to each selected volume, fail-closed free-space path, SHA-256 match, and restore staging. Record results only after a real card readback.
- [x] Update `RB-002` so a new BackupMii dump happens only after the previous SD-root pair is archived or stored offline.

<!-- echelon: Structure -->
## Out of scope

- Patching BootMii, BackupMii, or the HackMii installer.
- Writing, restoring, or dumping console NAND from WAI code.
- Treating a dump from another Wii as a restore image for this console.
- RAID across SD and USB. Each selected volume keeps its own complete copy.

<!-- echelon: Physical -->
## Operator notes

Keep at least one copy of `golden/` off the SD card, on a PC or other offline store. A failed or full card can still lose every dump that lives only on that card. `keys.bin` is console-specific. Label archives with the system version when it is known, for example `2026-12-31-4.3U`.
