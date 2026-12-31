# WiiLlama

A language model that runs natively on a Nintendo Wii. Chat with **Llami**, a tiny AI assistant, on the Wii's 729 MHz PowerPC CPU. No network, no PC, just the console.

![Chat screen](dist/screenshots/chat.png)

| Home | On-screen keyboard | Story mode |
|---|---|---|
| ![](dist/screenshots/chat_home.png) | ![](dist/screenshots/ui_input.png) | ![](dist/screenshots/ui_story_gen.png) |

## Features

- **Chat** with [Minueza-32M-Chat](https://huggingface.co/Felladrin/Minueza-32M-Chat), a 32M-parameter Mistral-architecture model with multi-turn memory (1024-token context, KV cache kept between turns). On a physical Wii (`4.3U`, 729 MHz Broadway) it decodes at **5.35 tokens/s** and prefills at **5.57 tokens/s** (about 10-15 tokens/s decode and 35 tokens/s prefill in Dolphin). When the memory fills up, only the oldest exchanges are forgotten.
- **Built-in skills**: sums ("what is 12 times 7?"), the time and date, and which console it is on are answered exactly by ordinary code, because a model this small gets them wrong. These answers are not added to the model's memory.
- **Story mode** with TinyStories 15M (**11.55 tokens/s** on physical Wii `4.3U`, about 31 tokens/s in Dolphin) or the built-in 260K model (**167.22 tokens/s** on physical Wii `4.3U`).
- **Int8 weights** with hand-written **paired-single** assembly kernels (four rows at a time) for matmul and attention for the Broadway CPU.
- **Wii-Menu-style UI**: software renderer with anti-aliased rounded shapes, shadows and a rounded font.
- **Input**: Wii Remote pointer, GameCube controller, an on-screen keyboard, or a USB keyboard (also works with Dolphin's emulated keyboard).

## NC-Deck v2.5: tools, voice and pictures

Everything lives under `SD:/wai/` (or `usb:/wai/` when there is no SD card):

| Path | Use |
|---|---|
| `config.ini` | `[bridge] ip`, `port`; `[needle] layers` (10 or 20), `tau`, `local` |
| `notes/` | Notes, one text file each |
| `audio/*.wav` | Voice input when no USB microphone is attached |
| `images/*.png`, `*.bmp` | Pictures for the Vision screen |
| `models/needle_v1_q4.wnl` | Needle v1, loaded into MEM1 |
| `nand-archive/` | Dated copies of BootMii `nand.bin` and `keys.bin` so a new BackupMii dump can keep earlier restore points. See `ER-041` and `nand-archive/`. |

- **Tools** (Chat and the Tools screen): status, notes, sums, timer, vision, voice. Plain rules run first. The model only
  names a tool; the arguments always come from your own words, in C.
- **Needle v1** runs on the console next to the chat model, at about 25 s per call. It is therefore used on the Tools
  screen, and in chat only with `[needle] local = always`.
- **Voice** (hold B in chat), **Sketch** and **Vision** need the [bridge](../cactus/bridge/README.md): Whistle, Mirage and
  Needle 3 do not run on the Wii.
- **Limits**: no CPU temperature (shown as n/a), no USB camera. USB microphone code is untested on real hardware.
  Text recognition often misreads digits.

## Install (real Wii with the Homebrew Channel)

1. Download `wiillama-sd.zip` from [Releases](../../releases).
2. Unzip it to the root of your SD card, so you get `apps/wiillama/`.
3. Launch **WiiLlama** from the Homebrew Channel.

To use the story generator instead, put `stories15M.bin` in place of `apps/wiillama/model.bin`. With no `model.bin` at all, it falls back to the built-in 260K story model.

It also runs in [Dolphin](https://dolphin-emu.org/): enable the SD card with folder sync, or load `boot.dol` directly.

## Build

You need [devkitPro](https://devkitpro.org/) (devkitPPC + libogc), or Docker:

```bash
docker run --rm -v "$PWD/wii":/src -w /src devkitpro/devkitppc make
```

This produces `wii/wiillama.dol`. Rename it to `boot.dol` for the Homebrew Channel.

### Converting models

`tools/convert.py` writes big-endian int8 model files that the Wii reads in place:

```bash
python3 tools/convert.py hf path/to/Minueza-32M-Chat model.bin tokchat.bin 1024   # Hugging Face Llama/Mistral chat model
python3 tools/convert.py model stories15M.bin model.bin                          # llama2.c checkpoint
python3 tools/convert.py tok tokenizer.bin tok32k.bin                            # llama2.c tokenizer
```

`tools/gen_fonts.py` regenerates `wii/source/font_data.c` from the JetBrainsMono Nerd Font TTFs (put them in `fonts/`).

### Tests

```bash
cc -o skills_test tools/skills_test.c wii/source/skills.c -lm && ./skills_test
```

Building with `-DAUTOTEST` in `CFLAGS` checks every assembly kernel against plain C at startup and runs a scripted chat, logging to Dolphin's OSREPORT log.

## Layout

```
wii/source/llm.c        inference engine (Q8, RoPE, GQA, SwiGLU, sampling, ChatML chat)
wii/source/matmul_ps.S  paired-single matmul and attention kernels
wii/source/skills.c     calculator, clock and console answers
wii/source/gfx.c, ui.c  software renderer and Wii-style UI
wii/source/main.c       video, input, model loading, app flow
tools/                  model converter, font generator, host (Mac/PC) test harnesses
```

## Credits

- Engine based on [llama2.c](https://github.com/karpathy/llama2.c) by Andrej Karpathy (MIT).
- [Minueza-32M-Chat](https://huggingface.co/Felladrin/Minueza-32M-Chat) by Felladrin (Apache-2.0).
- TinyStories models from llama2.c (MIT).
- [JetBrainsMono Nerd Font](https://www.jetbrains.com/lp/mono/) (SIL OFL 1.1; see `fonts/OFL.txt`).
- Wired USB Ethernet transport via [libwiieth](https://github.com/hotdog-face/libwiieth) by Mitchell Vizensky (MIT) and lwIP (3-clause BSD; see `../wii-eth/lwip/COPYING`).
- Built with [libogc](https://github.com/devkitPro/libogc) / devkitPro.

Not affiliated with or endorsed by Nintendo. "Wii" is a trademark of Nintendo.

Code is MIT-licensed; see [LICENSE](LICENSE).
