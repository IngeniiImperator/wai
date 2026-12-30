# cactus-bridge

`cactus_bridge.py` is a single-file WMSH TCP daemon that lets a Wii offload speech, vision, and tool calls to a
Linux host or to **Dory**, an ARM64 container for the NVIDIA Jetson Nano. It runs `cactus-compute==4.0.0`:

| Opcode | Name | Engine | Request | Reply |
| --- | --- | --- | --- | --- |
| 1 | `HELLO` | none | empty | 32-byte `MeshHelloInfo` |
| 6 | `PING` | none | any | same bytes |
| 8 | `ASR_WHISTLE` | Whistle | `MeshAsrHdr` + s16 PCM | UTF-8 JSON |
| 9 | `VLM_MIRAGE` | Mirage | `MeshVlmHdr` + PNG or RGB24 | UTF-8 JSON |
| 10 | `TOOL_NEEDLE3` | Needle 3 | UTF-8 JSON | UTF-8 JSON |

There is no authentication or encryption on WMSH frames. By default `--host` binds to `127.0.0.1` only; binding to a
non-loopback address (`0.0.0.0` or LAN IP) fails closed at startup unless you pass `--allow <WII_LAN_IP>` (repeatable),
set `WAI_BRIDGE_ALLOW=<WII_LAN_IP>`, or pass explicit `--allow-any` on an isolated trusted LAN.

Model weights are downloaded, not shipped. Their licences are in
[PROVENANCE.md](../../benchmarks/PROVENANCE.md#1-pinned-upstream-sources--toolchain). The pinned Mirage revision declares
none, so do not redistribute it.

## Run on Linux

```sh
cd wai
PY=cactus/host_bench/.venv/bin/python
$PY cactus/bridge/cactus_bridge.py --selftest        # offline, mock engines
$PY cactus/bridge/cactus_bridge.py --selftest-live   # real models over loopback
$PY cactus/bridge/cactus_bridge.py --host 0.0.0.0 --port 4310 --allow <WII_LAN_IP>
$PY cactus/bridge/cactus_bridge.py --ping 127.0.0.1:4310
```

If the bridge runs in a VM, use a bridged network adapter so the Wii can reach it, and scope the inbound firewall rule
to the Wii source IP (`sudo ufw allow in from <WII_LAN_IP> to any port 4310 proto tcp`).

The model cache is `cactus/host_bench/.cache` when it exists, otherwise `$XDG_CACHE_HOME` (`--cache-dir` overrides
both). Missing weights are downloaded on first start. The port opens once models are loaded; `--lazy` opens it
immediately and loads each model on first use.

## Run on Dory (Jetson Nano ARM64)

Build on the Jetson itself. The same file builds on amd64.

```sh
cd wai/cactus/bridge
docker build -f Dockerfile.dory -t wai/cactus-bridge:dory .
docker run -d --name dory --restart unless-stopped --network host \
  -e WAI_BRIDGE_ALLOW=<WII_LAN_IP> -v dory-data:/data wai/cactus-bridge:dory
docker inspect -f '{{.State.Health.Status}}' dory
docker exec dory python3 /app/cactus_bridge.py --selftest-live
```

- To cross-build from amd64 (needs buildx and QEMU binfmt): `docker buildx build --platform linux/arm64 -f Dockerfile.dory -t wai/cactus-bridge:dory --load .`
- `-p 4310:4310` works in place of `--network host` where Docker bridge networking is healthy.
- The first start needs internet access. `dory-data` then holds the engine, weights, and slices (about 185 MB).
- Inference is CPU only; no NVIDIA runtime is needed.
- JetPack 4 hosts need Docker 20.10.10 or newer. Older versions block `clone3`, so Ubuntu 24.04 containers cannot start threads.

## Point the Wii at the bridge

NC-Deck v2.5 (`wiillama/`) is the client. It reads `SD:/wai/config.ini`:

```ini
[bridge]
ip=<WII_BRIDGE_IP>
port=4310

[needle]
layers=20
tau=0.75
```

`<WII_BRIDGE_IP>` is the LAN address of the Linux host or Jetson. Give it a DHCP reservation, and keep real
addresses out of commits (write Wii addresses as `<WII_LAN_IP>`).

Mirage usually takes about 1 s per 640x480 frame on a 2-core x86 VM, and calls queue behind one inference lock. The
engine slows down sharply when its cores are shared: with one busy process on that VM, single frames took from 2 s to
52 s, and with the engine pinned to one core about 70 s. Keep other heavy work off the host and do not limit the
container with `--cpus` or `--cpuset-cpus`.

Clients should use `mesh_rpc_call_ex` with a timeout of 60 s for opcodes 8 to 10, because `mesh_rpc_call` gives up
after 10 s.

## Wire format

All header fields are big-endian. C definitions are in `wii-mesh-worker/include/mesh_proto.h`.

```text
MeshHdr    (20 B)  u32 magic=0x574D5348, u16 op, u16 flags, u32 req_id, u32 seq_pos, u32 payload_len (<= 65536)
MeshAsrHdr  (8 B)  u32 sample_rate_hz (8000..48000), u16 channels (1|2), u16 bits (16)
MeshVlmHdr  (8 B)  u16 width, u16 height (1..2048), u16 fmt (1=PNG, 2=RGB24), u16 mode (1=OCR, 2=SCENE, 3=SKETCH)
```

| Flag | Value | Meaning |
| --- | --- | --- |
| `CHUNK_CONT` | `0x0020` | More chunks follow |
| `CHUNK_END` | `0x0040` | Final chunk (optional on single-shot) |
| `PCM_BE` | `0x0080` | PCM is big-endian s16 (native on Wii); default is little-endian |
| `ERR` | `0x8000` | Reply is an error |

### Single-shot and chunked requests (opcodes 8 and 9)

If the sub-header plus data fits in 65536 bytes, send one frame without `CHUNK_CONT`. Otherwise:

| Frame | `seq_pos` | Flag | Payload | Reply |
| --- | --- | --- | --- | --- |
| first | 0 | `CHUNK_CONT` | 8-byte sub-header + data | `CHUNK_CONT`, empty |
| middle | 1, 2, ... | `CHUNK_CONT` | data | `CHUNK_CONT`, empty |
| last | k | `CHUNK_END` | data | JSON result |

- Caps per stream: 320,000 bytes of PCM, 524,288 bytes of image. A 640x480 RGB24 frame is over the cap, so send PNG.
- Up to 4 streams per connection, keyed by `(op, req_id)`. `seq_pos` 0 restarts a stream; an error reply discards it.
- A frame must arrive within 15 s. Idle connections close after 300 s.

### 8: ASR_WHISTLE

Audio is downmixed to mono and resampled to 16 kHz. `samples` counts 16 kHz samples.

```json
{"ok":true,"text":"Front, left.","lang":"en","samples":23680,"duration_s":1.48,"ms":49.6}
```

### 9: VLM_MIRAGE

PNG may be 1/2/4/8-bit grayscale or palette, or 8-bit gray+alpha, RGB, or RGBA. Interlaced and 16-bit PNG are
rejected. Alpha is composited over white. The PNG size must match `MeshVlmHdr`.

`SKETCH` inverts images whose mean pixel value is below 80, because Mirage reads dark ink on light better. It
then shrinks large handwriting to about 32 px per letter, and retries at full size if that finds no text. All modes
return the same fields. Mirage reports overlapping line and word spans, so words can repeat in `ocr_text`.

```json
{"ok":true,"mode":3,"ocr_text":"WII WII DECK DECK NODE 42","objects":["rectangle","text"],"span_count":6,"ms":837.4}
```

### 10: TOOL_NEEDLE3

Single-shot only. `prompt` and `tools` are required; the other values shown are defaults.

```json
{"prompt":"Set a timer for 10 minutes","tools":[{"name":"set_timer","description":"Set a countdown timer","parameters":{"type":"object","properties":{"minutes":{"type":"integer"}},"required":["minutes"]}}],"tau":0.75,"layers":10,"max_new_tokens":256}
```

```json
{"ok":true,"calls":[{"name":"set_timer","arguments":{"minutes":10}}],"text":"...","confidence":0.9466,"abstained":false,"layers":10,"ms":93.9}
```

- `layers` is 2, 4, 6, 10, 16, or 20. Slices are generated on first use.
- If `confidence < tau`, or the engine withholds its own calls, `calls` is empty, `abstained` is true, and the
  withheld calls are in `suppressed_calls`. Do not execute those.
- Write each tool as `name`, `description`, `parameters` in that order. Other orders lowered confidence in testing.
- Up to 6 `(layers, tools)` workers stay loaded, at roughly 80 MB (10L) to 120 MB (20L) each.

### Errors

Bad requests return `ERR` with `{"ok":false,"error":"..."}` and the connection stays open. A bad magic or oversized
`payload_len` gets one `ERR` reply and then the connection closes.
