# NAND archive vault

Copy-only helper for BootMii `nand.bin` and `keys.bin` on a Wii SD card. It never reads or writes console NAND, OTP, or SEEPROM.

## SD layout

| Path | Use |
|---|---|
| `sd:/nand.bin` | Live BootMii dump |
| `sd:/keys.bin` | Live BootMii keys |
| `sd:/wai/nand-archive/golden/` | First archived restore point |
| `sd:/wai/nand-archive/YYYY-MM-DD-label/` | Later restore points |
| `usb:/wai/nand-archive/` | Optional overflow copy |

## Host helper

Mount the SD card on a PC, then:

```bash
python3 benchmarks/nand_archive.py --selftest
python3 benchmarks/nand_archive.py status --sd /path/to/sd
python3 benchmarks/nand_archive.py archive --sd /path/to/sd --label 4.3U
python3 benchmarks/nand_archive.py restore --sd /path/to/sd --from golden
python3 benchmarks/nand_archive.py usb-copy --sd /path/to/sd --usb /path/to/usb
```

## On-console helper

```bash
source /etc/profile.d/devkit-env.sh
make -C nand-archive
make -C nand-archive host-selftest
```

Copy `nand-archive/nand-archive.dol` to `sd:/apps/nand-archive/boot.dol`. In the app: **A** archives the current SD-root pair, **1** restores `golden/`, **2** copies archive folders to USB, **HOME** exits. Confirm with **A** before a copy.

BootMii restore still reads SD-root `nand.bin` and `keys.bin`. Keep one copy of `golden/` off the card.
