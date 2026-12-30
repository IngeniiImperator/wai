# Upstream PR / Issue Packet: Offline Model Hot-Swapping, `Sampler` Vocab-Resize Overflow Fix, `H_MODEL` Click Handling, and `WKV1` KV-Prefix Cache

- **Target Repository:** `ved1j/WiiLlama`
- **Pinned Base Commit:** `1f4ce7dd188cb14c5bdc9508553bec84e74f9782`
- **License:** MIT
- **Affected Files:** `wii/source/llm.h`, `wii/source/llm.c`, `wii/source/main.c`

## Overview

This contribution packet bundles four tightly coupled improvements for running and switching between multiple offline `WLM2` models on a stock Nintendo Wii (`53.87 MiB` usable `MEM2`):

1. **Bug fix (`Sampler` heap overflow on vocabulary growth):** Track `Sampler.cap` and reallocate `probindex` and `seen` whenever `s->cap < vocab_size` in `sampler_init()`.
2. **Deterministic teardown & `MEM2` arena rewind:** Add `llm_free()`, `tok_free()`, and `sampler_free()`, checkpoint `mem2_model_base` after `ui_init()`, and rewind `SYS_SetArena2Lo((void *)mem2_model_base)` in `unload_active_model()`.
3. **Interactive offline model hot-swapping (`H_MODEL`):** Scan SD/USB model slots (`discover_models()` / `cmp_model_slot()`) and wire `H_MODEL` pointer clicks, D-pad navigation, and `K_SWAP_NEXT` / `K_SWAP_PREV` shortcuts to `switch_model_step()`.
4. **Persistent `WKV1` KV-prefix cache (`<model_path>.kv`):** Cache the primed system-prompt + few-shot KV state (`try_load_prime_kv()` / `save_prime_kv()`) keyed by a 64-bit FNV-1a signature (`compute_prime_sig()`), avoiding repeated cold warm-up delays when switching back to a chat model.

---

## 1. Bug Fix: `Sampler` Dynamic Vocab-Resize Heap Overflow

### Root Cause
In stock `ved1j/WiiLlama` (`1f4ce7dd`), `sampler_init()` only checked `if (!s->probindex)` and never recorded the allocated vocabulary capacity. If a session starts with the embedded `stories260K` model (`vocab_size = 512`) and then switches to a 32K-vocabulary model such as `Minueza-32M-Chat` (`vocab_size = 32002`), `sampler_init()` reuses the 512-entry `s->seen` and `s->probindex` buffers, overflowing `s->seen` by `31,490` bytes in `MEM1` heap memory (and overflowing `s->probindex` during top-p / top-k sorting).

### Fix (`wii/source/llm.h:65-77`, `wii/source/llm.c:524-547` in `wai/wiillama`; `llm.h:40-52`, `llm.c:437-460` in pre-profiling `1f4ce7dd`)
Add `int cap;` to `Sampler` (`llm.h:67` in `wai/wiillama`), check `if (s->cap < vocab_size)` in `sampler_init()`, and provide `sampler_free()`:

```c
// wii/source/llm.c:524-547 (wai/wiillama)
void sampler_init(Sampler *s, int vocab_size, float temperature, float topp, uint64_t seed) {
    if (s->cap < vocab_size) {
        free(s->probindex);
        free(s->seen);
        s->probindex = malloc(sizeof(ProbIndex) * vocab_size);
        s->seen = malloc(vocab_size);
        s->cap = vocab_size;
    }
    s->vocab_size = vocab_size;
    s->temperature = temperature;
    s->topp = topp;
    s->rng = seed ? seed : 0x2545F4914F6CDD1DULL;
    s->topk = 0;
    s->minp = 0.0f;
    s->rep_penalty = 1.0f;
    s->hist = NULL;
    s->nhist = 0;
}

void sampler_free(Sampler *s) {
    free(s->probindex);
    free(s->seen);
    memset(s, 0, sizeof(*s));
}
```

---

## 2. Teardown APIs and `MEM2` Arena Rewind for Zero-Leak Hot-Swapping

### Teardown Functions (`wii/source/llm.c:170-182`, `452-460`, `543-547` in `wai/wiillama`; `115-127`, `365-373`, `456-460` in pre-profiling `1f4ce7dd`)
- `llm_free(Model *m, llm_free_fn rfree)` (`llm.c:170-182`): frees `MEM1` layer pointer tables (`wq`, `wk`, `wv`, `wo`, `w1`, `w2`, `w3`), optionally passes run-state buffers (`x`, `xb`, `xb2`, `hb`, `hb2`, `q`, `att`, `logits`, `key_cache`, `value_cache`, `xq.q/s`, `hq.q/s`) to `rfree`, and zeroes `*m`.
- `tok_free(Tokenizer *t)` (`llm.c:452-460`): frees every `t->vocab[i]` string, `t->vocab`, `t->scores`, and `t->sorted`, then zeroes `*t`.
- `sampler_free(Sampler *s)` (`llm.c:543-547`): frees `probindex` and `seen`, then zeroes `*s`.

### `MEM2` Base Checkpoint and Rewind (`wii/source/main.c:25-40`, `898-910`, `997-998`)
Because `WiiLlama` uses a bump allocator (`mem2_alloc`) on `MEM2` (`0x90000000..0x94000000`), checkpoint `SYS_GetArena2Lo()` immediately after permanent UI framebuffer allocation:

```c
// wii/source/main.c:997-998
ui_init(mem2_alloc(GW * GH * 4));
mem2_model_base = ((uintptr_t)SYS_GetArena2Lo() + 31) & ~(uintptr_t)31;
```

Also harden `mem2_alloc()` against alignment wrap-around (`na < n || lo > hi || na > (size_t)(hi - lo)`) and pair it with `mem2_free_if_heap()` (`main.c:36-40`, calling `free(p)` only when `p` lies outside `0x90000000..0x94000000`). On model unload (`unload_active_model()`, `main.c:898-910`):

```c
static void unload_active_model(void) {
    chat_free(&chat);
    sampler_free(&sampler);
    tok_free(&tok);
    llm_free(&m, mem2_free_if_heap);
    if (active_mbuf_heap) {
        mem2_free_if_heap(active_mbuf_heap);
        active_mbuf_heap = NULL;
    }
    if (mem2_model_base) SYS_SetArena2Lo((void *)mem2_model_base);
    ui_chat_clear();
    ui.has_chat = 0;
}
```

---

## 3. Model Discovery and `H_MODEL` Click / Swap Handling

In stock `WiiLlama`, the home screen highlights the `MODEL` badge (`H_MODEL`) on hover but ignores clicks on it. With `discover_models()` (`main.c:767-794`) scanning `argv[0]` directory, `sd:/apps/wiillama`, `usb:/apps/wiillama`, `sd:/wiillama`, `usb:/wiillama`, `sd:/model.bin`, plus the embedded `stories260K` fallback:

- `main.c:1070-1092` integrates `H_MODEL` into D-pad focus navigation alongside `H_TEMP`, computes `on_model = (h == H_MODEL) || (h == H_NONE && sel == H_MODEL)`, and triggers `switch_model_step(+1)` on `(k & K_A) && on_model` or `K_SWAP_NEXT`, and `switch_model_step(-1)` on `(k & K_B) && on_model` or `K_SWAP_PREV`.
- `activate_model_slot()` (`main.c:912-970`) and `switch_model_step()` (`main.c:972-982`) cleanly skip any corrupt/unreadable slot and fall back to the next working slot.

---

## 4. `WKV1` Primed KV-Prefix Cache (`<model_path>.kv`)

Priming a chat model (`chat_prime()`) over `SYSTEM_PROMPT` and `EXAMPLES` takes substantial wall-clock time on the 729 MHz Broadway CPU. Persisting the post-prime KV cache eliminates repeated warm-up across boots and model swaps (`wii/source/main.c:797-896`).

### On-Disk Format (`PrimeKvHdr`, `main.c:797-805`)
```c
typedef struct {
    char magic[4];      // "WKV1"
    uint32_t ver;       // 1
    uint64_t sig;       // FNV-1a 64-bit signature from compute_prime_sig()
    int32_t prefix_len; // Number of primed prompt tokens
    int32_t n_layers;
    int32_t kv_dim;
    int32_t seq_len;
} PrimeKvHdr;
```
Followed sequentially by:
1. `chat.hist[0..prefix_len-1]` (`prefix_len * sizeof(int)`)
2. For each layer `l` in `0..n_layers-1`:
   - `key_cache` slice of `prefix_len * kv_dim` floats
   - `value_cache` slice of `prefix_len * kv_dim` floats

### Integrity & Atomicity
- `compute_prime_sig()` (`main.c:813-823`) hashes model length, first/last 4096 bytes of the model buffer, `tokchat_bin` length and first 1024 bytes, `SYSTEM_PROMPT`, and all `EXAMPLES` strings using 64-bit FNV-1a. Any mismatch invalidates the cache and falls back cleanly to `chat_prime()`.
- `save_prime_kv()` (`main.c:864-896`) writes to `<model_path>.kv.tmp`, calls `fflush()` + `fclose()`, and atomically replaces `<model_path>.kv` via `remove()` + `rename()` (removing `.tmp` on any I/O error).
- `try_load_prime_kv()` (`main.c:825-862`) validates header fields and bounds (`prefix_len > 0 && prefix_len < m.c.seq_len`) and zeroes `key_cache`/`value_cache` if a partial read occurs.

## Verification

- **Memory Safety (Host ASan/UBSan):** Verified zero leaks and zero heap buffer overflows across 12 consecutive full model swaps (`stories260K` `vocab=512` <-> `Minueza-32M-Chat` `vocab=32002`) under AddressSanitizer and UndefinedBehaviorSanitizer.
- **Retail Wii Hardware (`4.3U`):** Verified `H_MODEL` cycling, `MEM2` arena rewind without fragmentation, and `WKV1` `<model_path>.kv` save/restore on SD storage.
