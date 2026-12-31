# NAND archive vault

Copy-only helper for BootMii `nand.bin` and `keys.bin`. It never reads or writes console NAND, OTP, or SEEPROM.

The NC-Deck GUI is the operator surface. On the home screen choose **NAND VAULT**, or open Tools and choose **NAND vault**, then select **SD**, **USB**, or both before archiving. Firmware and BootMii stay unchanged.

## Layout

| Path | Use |
|---|---|
| `sd:/nand.bin` or `usb:/nand.bin` | Live BootMii dump. The helper prefers the SD pair when both exist. |
| `sd:/keys.bin` or `usb:/keys.bin` | Live BootMii keys |
| `sd:/wai/nand-archive/golden/` | First SD restore point |
| `usb:/wai/nand-archive/golden/` | First USB restore point |
| `sd:/wai/nand-archive/YYYY-MM-DD-label/` | Later SD restore points |
| `usb:/wai/nand-archive/YYYY-MM-DD-label/` | Later USB restore points |

Each selected volume needs about `530 MiB` free. Fail closed if a selected volume is missing, full, or if SHA-256 of the copy does not match.

## Host helper

```bash
python3 benchmarks/nand_archive.py --selftest
python3 benchmarks/nand_archive.py status --sd /path/to/sd --usb /path/to/usb
python3 benchmarks/nand_archive.py archive --sd /path/to/sd --usb /path/to/usb --to both --label 4.3U
python3 benchmarks/nand_archive.py restore --sd /path/to/sd --from golden
```

`--to sd`, `--to usb`, and `--to both` choose the destinations. Omitting `--to` still archives on SD.

## On-console helper

```bash
source /etc/profile.d/devkit-env.sh
make -C nand-archive
make -C nand-archive host-selftest
```

WiiLlama NC-Deck is the GUI path: home screen **NAND VAULT**, toggle SD and USB, then Archive.

`nand-archive.dol` remains a Homebrew Channel fallback. **Left** toggles SD, **Right** toggles USB, **A** archives to the selected volumes, **1** restores SD `golden/`, **HOME** exits.

BootMii restore still reads SD-root `nand.bin` and `keys.bin`. Keep one copy of `golden/` off the console.
