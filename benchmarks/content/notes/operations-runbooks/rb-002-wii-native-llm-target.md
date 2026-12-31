---
title: "RB-002 - Provision and Benchmark a Nintendo Wii Native Small-LLM Target"
description: "Step-by-step operator runbook for hardening an Ubuntu 24.04 VM, installing devkitPPC without root scripts, deploying WiiLlama and iiama2.c over ephemeral transfer, and capturing deterministic hardware telemetry."
section: operations-runbooks
sectionLabel: "Operations Runbooks"
order: "002"
slug: "rb-002-wii-native-llm-target"
tags: [runbook, wii, devkitpro, powerpc, llm, benchmarking, ufw, security]
status: published
draft: false
created: "2026-12-24"
updated: "2026-12-31"
version: "v0.1.0"
maturity: budding
epistemic_status: established
relatedNotes: ["svc-022-wii-llm-benchmark-harness", "adr-018-wii-native-llm-runtime-and-transfer", "les-006-wiillama-embedded-tokenizer-and-mem2", "er-040-wii-cactus-needle-2bit-port", "er-041-sd-nand-archive-vault"]
---

# RB-002 - Provision and Benchmark a Nintendo Wii Native Small-LLM Target

This runbook configures an isolated Ubuntu 24.04 LTS VirtualBox guest to compile, deploy, and benchmark native small language models (`ved1j/WiiLlama` and `brysontang/iiama2.c`) on a stock Nintendo Wii (`4.3U`, Homebrew Channel + BootMii, no cIOS required). All builds, conversions, and network pushes run unprivileged; `sudo` is restricted strictly to `apt`, `ufw`, and `dkp-pacman`.

## Objective and Prerequisites

- **Console baseline:** Retail Nintendo Wii (`RVL-001` or `RVL-101`) with Homebrew Channel (`1.1.2+`) and BootMii NAND backup stored offline outside the VM. Assign a router DHCP reservation to the console MAC (`00:1b:ea:xx:xx:xx`) at `<WII_LAN_IP>`.
- **SD and USB NAND archive (`ER-041`):** BackupMii writes `nand.bin` and `keys.bin` to the SD root and replaces those two files on a later dump. Before a new BackupMii dump, archive the current pair from NC-Deck home screen `NAND VAULT` (or `Tools -> NAND vault`, choosing SD, USB, or both) or on the host with `python3 benchmarks/nand_archive.py archive --sd <SD_MOUNT> [--usb <USB_MOUNT> --to both] --label 4.3U`. The first archive on each selected volume lands in `wai/nand-archive/golden/`. Later archives use dated folders. Keep one copy offline. WAI copies those FAT files only and does not write console NAND.
- **Host and VM isolation:** Disconnect corporate VPNs on the host so VirtualBox NAT routes RFC1918 LAN traffic cleanly. Configure the Ubuntu 24.04 VM with a single NAT interface (`10.0.2.15/24`) and disable shared folders, clipboard sharing, USB passthrough, and inbound port forwarding.
- **Storage:** FAT32-formatted front SD card (`<= 32 GB` SDHC recommended) inserted in the Wii.

## Function: Least-Privilege Firewall Posture

Lock down UFW with default-deny on both inbound and outbound chains, opening only required egress ports:

```bash
sudo ufw default deny incoming
sudo ufw default deny outgoing
sudo ufw allow out to 10.0.2.3 port 53
sudo ufw allow out 67/udp
sudo ufw allow out 80/tcp
sudo ufw allow out 443/tcp
sudo ufw allow out 123/udp
sudo ufw allow out to <WII_LAN_IP> port 4299 proto tcp
sudo ufw enable
sudo ufw status verbose
```

Do not probe Homebrew Channel port `4299` with zero-byte `nc -vz` checks repeatedly; HBC expects the `HAXX` header immediately on connect, and empty probes can stall its listener until HBC restarts. If `<WII_LAN_IP>:4299` times out at `21.1s` after ~20 minutes of Wi-Fi idle (`802.11g` PS-Poll + Windows Winsock ARP expiry), wake the link from the host (`Test-NetConnection <WII_LAN_IP> -Port 4299`) or toggle HBC's network init via the **Home** overlay.

## Process: Manual devkitPro Toolchain Provisioning

Never pipe upstream `install-devkitpro-pacman` to `sudo bash`. Fetch and inspect the signing key unprivileged first (`apt.devkitpro.org` sits behind a Cloudflare WAF rule that blocks default `curl`/`wget` User-Agents unless `-U "dkp apt"` is passed, matching upstream `install-devkitpro-pacman`):

```bash
wget -U "dkp apt" -O ~/devkitpro-pub.gpg https://apt.devkitpro.org/devkitpro-pub.gpg
sha256sum ~/devkitpro-pub.gpg
# Expected SHA-256: 534ce02efac65851a80e542b915d1650047c3c6df43c7e20be1375dfa9ab247f
gpg --show-keys --with-fingerprint ~/devkitpro-pub.gpg
# Expected fingerprint: EF43 0A2C 8815 36E3 E3CD  3D98 C9D6 72AF 4128 A2F1
```

Install the keyring and APT source with explicit root ownership and `0644` permissions, then install `wii-dev`:

```bash
sudo install -d -m 0755 -o root -g root /usr/share/keyring
sudo install -m 0644 -o root -g root ~/devkitpro-pub.gpg /usr/share/keyring/devkitpro-pub.gpg
printf 'deb [signed-by=/usr/share/keyring/devkitpro-pub.gpg] https://apt.devkitpro.org stable main\n' | \
  sudo tee /etc/apt/sources.list.d/devkitpro.list >/dev/null
sudo chmod 0644 /etc/apt/sources.list.d/devkitpro.list

sudo apt update
sudo apt install devkitpro-pacman
sudo dkp-pacman -Syu
sudo dkp-pacman -S wii-dev
```

Load `/etc/profile.d/devkit-env.sh` in user shells (`source /etc/profile.d/devkit-env.sh`) and keep `/opt/devkitpro` owned by `root:root`.

## Task: Build, Convert, Deploy, and Capture Telemetry

### 1. Walking Skeleton (`WiiLlama` 260K Embedded)

```bash
source /etc/profile.d/devkit-env.sh
make -C wiillama/wii
WIILOAD=tcp:<WII_LAN_IP> wiiload wiillama/wii/wiillama.dol
```

With no `SD:/apps/wiillama/model.bin` present, `wiillama.dol` falls back to embedded `stories260K` and streams tokens on TV. Note: exiting stock `wiillama.dol` via **Home** leaves an IOS `/dev/usb/oh0` handle open from `KEYBOARD_Init()`, which prevents HBC from re-binding `4299` until you exit HBC to the Wii System Menu and re-enter HBC (see [[les-006-wiillama-embedded-tokenizer-and-mem2]]).

### 2. Convert `Minueza-32M-Chat` (`WLM2` `int8`)

```bash
python3 -m venv wiillama/.venv
wiillama/.venv/bin/pip install numpy sentencepiece
# After downloading Felladrin/Minueza-32M-Chat @ cca87ef997249d165f31c61cf5a4dffade8a4dfa:
wiillama/.venv/bin/python wiillama/tools/convert.py hf \
  wiillama/models/Minueza-32M-Chat \
  wiillama/models/model.bin \
  wiillama/models/tokchat.bin 1024
cmp -s wiillama/models/tokchat.bin wiillama/wii/data/tokchat.bin && echo "tokchat parity OK"
```

If converting a different Hugging Face checkpoint whose generated `tokchat.bin` differs from `wii/data/tokchat.bin`, overwrite `wii/data/tokchat.bin` and run `make -C wiillama/wii clean all` because `WiiLlama` links `tokchat_bin` into `.dol` via `bin2o` and ignores `SD:/apps/wiillama/tokchat.bin` at runtime.

### 3. Ephemeral SD Deployment and Telemetry Pull

Open a temporary outbound UFW rule to `<WII_LAN_IP>` port `2121` only for the transfer window:

```bash
sudo ufw allow out to <WII_LAN_IP> port 2121,21210:21229 proto tcp
```

Push `ftpii-sd.dol` via `wiiload` with a random one-session password, upload `/apps/wiillama/{boot.dol,meta.xml,icon.png,model.bin,tokchat.bin}` via `ftp_deploy.py put --exit-after` (`MEM2`-staged `SITE PUTAT` + on-console RFC 6234 `SITE SHA256` verification), run `wiillama-bench.dol` and `iiama2-bench.dol` over `wiiload`, pull raw `.json`, `.csv`, `probe_out.txt`, and `bench_out.txt` artifacts into gitignored `benchmarks/.audit/`, and immediately delete the temporary firewall rule:

```bash
sudo ufw delete allow out to <WII_LAN_IP> port 2121,21210:21229 proto tcp
```

## Structure and Physical Optional Notes

- **Interactive offline launch and multi-model hot-swapping (`WiiLlama // NC-Deck` `v2.4`):** Open Homebrew Channel on the Wii (no Wi-Fi required) and select **WiiLlama** (`SD:/apps/wiillama/boot.dol`). All `WLM1`/`WLM2` `.bin` models in `sd:/apps/wiillama/`, `usb:/apps/wiillama/`, `sd:/wiillama/`, and `usb:/wiillama/` (`model.bin` = `33M` `Minueza-32M-Chat`, `stories15M.bin` = `15M` `TinyStories-15M`, plus built-in `260K` `stories260K`) are auto-discovered at boot under the Cyberdeck HUD (`SCR_LOADING`, `SCR_HOME`, `SCR_INPUT`) and Matrix digital-rain inference terminal (`SCR_STORY`, `SCR_CHAT`). Point at the **`MODEL`** parameter badge in the bottom-right corner and press **A** (or navigate down to `MODEL` with the D-Pad + **A**, or press **2** on Wiimote / **Z** on GameCube controller / **Tab** on USB keyboard; **B** on `MODEL` or **1** steps backward) to hot-swap models offline. After the first `33M` warm-up, an atomic `WKV1` KV-prefix snapshot (`model.bin.kv`, `3.12 MiB`) restores `chat_prime` in `~0.30s` instead of `15.45s`.
- **Optional appliance boot (not installed by default):** Operators who want dedicated appliance power-on into `WiiLlama` may optionally configure Priiloader on Systems with BootMii/boot2 or verified recovery paths. Leave stock boot order unchanged for general console use.
