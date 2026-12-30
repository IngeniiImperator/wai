# Cactus Compute v4.0.0 Linux Host Benchmark Suite

**Author:** Syntaxis (`IngeniiImperator/wai`)

Isolated Linux host benchmark and golden parity harness for `cactus-compute==4.0.0`, covering:
- **Needle 3** lossless depth-slice ladder (`2L`, `4L`, `6L`, `10L`, `16L`, `20L`) on a frozen 25-prompt tool-calling suite (`fixtures/needle3_tool_suite.json`), including `ECE` calibration and threshold sweep across `tau in {0.50, 0.65, 0.75, 0.85, 0.95}`.
- **Whistle** (`16.9 MB` 7-language ASR) on deterministic `16 kHz` 16-bit mono PCM WAV fixtures (`1s`, `5s`, `15s`, `silence_1s`).
- **Mirage** (`32.3 MB` in v4.0.0 VLM/OCR) on deterministic `640x480` RGB PNG fixtures (receipt, status HUD, bar chart).
- **Cactus-Compute/needle (`v1`, `30.4M` params, `safetensors`)** exact `float32` (`uint32(bf16) << 16`) reference forward pass exporting per-layer L2 norms, FNV-1a checksums, step-0 top-8 logits, and greedy outputs to `wai/benchmarks/.audit/needle_v1_golden.json` for the native Wii C99 port (`wai_05`).

## Setup & Execution

```bash
python3 -m venv wai/cactus/host_bench/.venv
wai/cactus/host_bench/.venv/bin/pip install --require-hashes -r wai/cactus/host_bench/requirements.lock.txt

# Offline self-test (no network or weights required; works with system python3)
python3 wai/cactus/host_bench/bench_cactus_host.py --selftest

# Full live benchmark + Needle v1 golden parity export
wai/cactus/host_bench/.venv/bin/python wai/cactus/host_bench/bench_cactus_host.py --suite all
```

All downloaded weights, `.venv`, and generated `.wav`/`.png`/`.cact` artifacts stay inside gitignored directories (`.venv/`, `.cache/`, and `wai/benchmarks/.audit/`). Telemetry is disabled (`CACTUS_TELEMETRY=0`) by `bench_cactus_host.py`.

## Verified Artifact Inventory (SHA-256)

| Artifact | Source / Repo | Commit / Version | Size (bytes) | SHA-256 |
|---|---|---|---:|---|
| `cactus_compute-4.0.0-py3-none-any.whl` | PyPI | `4.0.0` | 136624 | `28719a867c1eaf235847b8441f7ca50696cf3214d2da8b15faf66ca2070746e2` |
| `numpy-2.6.0-cp312-...whl` | PyPI | `2.6.0` | 16399483 | `9c1737987e8ec612b39a357447e3a6a4d5dbb385b05aa234ea913b2dacd3ecf4` |
| `safetensors-0.8.0-cp310-...whl` | PyPI | `0.8.0` | 516040 | `fd6f3f93c9a0a7cc2788ee63fb763353d4bd2e89b0751bc78fcf7dda00bea774` |
| `huggingface_hub-2.8.0-py3-none-any.whl` | PyPI | `2.8.0` | 874943 | `e70940e7dda7b2c49d5bfe521d380501322ba9b96c33745318ffd902793c5ad6` |
| `sentencepiece-0.2.3-cp312-...whl` | PyPI | `0.2.3` | 1716727 | `cc3189b79c1ffda767f71b04238c27ac746f3b7abc263eab9a41c4cf46aee49e` |
| `releases/4.0.0/manifest.json` | `Cactus-Compute/cactus` | `1a028f5a3972b67dd8d8752f882113d475e7ec4c` | 8896 | `b6a39fb21bc77780c029c45d4cc206b60f883146fa2dbc28bfcc9995fe72b871` |
| `cactus_runtime-4.0.0-py3-none-manylinux2014_x86_64.whl` | `Cactus-Compute/cactus` | `1a028f5a3972b67dd8d8752f882113d475e7ec4c` | 854907 | `6b6f1c75acf8eb35c465bfd1f845351448c33804933c806d3406e2be35a40e01` |
| `libcactus.so` | `Cactus-Compute/cactus` | `4.0.0` | 1933336 | `89ad23bdcfa5b8e62137175eb297664933d75a3095fc44a24043e0bf9bc574c7` |
| `needle3.cact` (20L base) | `Cactus-Compute/needle3` | `d6c7d6a2e9655505e0f8e23339356dd1705900eb` | 35335380 | `c9d915eca282ed42d1a09b143b592adb4cc6744ffe2d294adf5cfc5548170c38` |
| `needle3_2L.cact` | Lossless slice | `2L` | 8606080 | `8c1a560100d7d6a2289f2b8bae4e34813458da7f32e021cd8863b0da62865c47` |
| `needle3_4L.cact` | Lossless slice | `4L` | 9762688 | `31e3a8f4768f56ff30830421cde042994012f47b9843ac20eefe5a2c49cd03e7` |
| `needle3_6L.cact` | Lossless slice | `6L` | 10919360 | `8cc063cea87c01aa5c05718f80073dbf054bcaf2913b63d9e0bf2ea07ad8aeff` |
| `needle3_10L.cact` | Lossless slice | `10L` | 21392448 | `8f65edfda1ccfccd74a73e46b1eee8e945a54d0bdecc134d5664b454f465651b` |
| `needle3_16L.cact` | Lossless slice | `16L` | 28942208 | `b492ae55682634b004b178ccde5e0b4ef79ab34e18e019c291e166f71a8fb840` |
| `whistle.cact` | `Cactus-Compute/whistle` | `741118687e1f008f06d1351a402a731274789790` | 16919407 | `b6e02f048568ac5d01a2042556c658061e699acbc0aa2a1439f52f3d461dffeb` |
| `mirage.cact` | `Cactus-Compute/mirage` | `8cc62ef4521c3508f8c2e35284c9742b43ee606b` | 32308515 | `d423d400d31edc63eb932ab58adc03ae536cd244b0c43ed9fd3745f91297185f` |
| `model.safetensors` | `Cactus-Compute/needle` (`v1`) | `5f89b4307696d669c3df1d38ae057e6e1728b107` | 60881792 | `c5f9a3016e4537e492c362da5cb8ba05107d8595bec0d5ea5d8a65801db46531` |
| `config.json` | `Cactus-Compute/needle` (`v1`) | `5f89b4307696d669c3df1d38ae057e6e1728b107` | 777 | `670248e8493eeb4e073e4473df21d1eb27879d7b5eb83f62c909e7f8ae5499f4` |
| `tokenizer.model` | `Cactus-Compute/needle` (`v1`) | `5f89b4307696d669c3df1d38ae057e6e1728b107` | 124960 | `0823f5b9133c68a8140addc5d7a425fa9119c4c8cb4a550363b4bffa4ba1c8c7` |
| `tokenizer/needle.vocab` | `Cactus-Compute/needle` (`v1`) | `5f89b4307696d669c3df1d38ae057e6e1728b107` | 105748 | `7cf61fdf69759a8b6128da7724c3e6541a7671658de34a92b969c97aae700e75` |
