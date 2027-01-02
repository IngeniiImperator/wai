# WAI capture recorder: setup request and API contract (R1)

Hand this file to the agent on the computer that runs `~/Tools/Streaming/wii-capture`. The WAI agent in the VM already implements the client side in `runstamp.py`.

## Objective
Record every Wii test run as citable video, stamp it with identity and time, and let both the owner and the WAI agent put live captions on screen.

## Function
Extend the existing capture service on port 8765. Keep `/status.json`, `/latest.jpg`, `/frames/...`, `/stream.mjpg` and `/` working unchanged.

1. **Recording on demand.** One recording at a time, 720x480 at 60 fps, H.264 MP4, video only.
2. **Two outputs per run.** `clean.mp4` holds the untouched capture. `stamped.mp4` adds a top strip with `WAI | <run_id> | <task> | <UTC time from the recorder clock>` and a caption line. The Wii draws its own strip in the bottom 64 pixels, so keep the recorder overlay in the top 64 pixels.
3. **Chapters.** Store chapter marks with offsets from the recording start and embed them in both MP4 files.
4. **Live captions.** Add a text box and an author field to the viewer page. Captions appear in `/stream.mjpg`, `/latest.jpg` and `stamped.mp4`, never in `clean.mp4`.
5. **Event log.** Append every start, stop, chapter and caption to `events.jsonl` with UTC time, offset, author and source.

## API
JSON over HTTP. Every `/api/` call requires `Authorization: Bearer <token>`. Errors return a 4xx or 5xx status with `{"error": "..."}`.

| Call | Body | Response |
|---|---|---|
| `POST /api/recordings` | `{"run_id","task","project"}` | `{"run_id","started_utc"}`. 409 if another run is recording. Repeating the same active `run_id` returns 200. |
| `POST /api/recordings/{run_id}/chapters` | `{"title"}` | `{"offset_s"}` |
| `POST /api/recordings/{run_id}/stop` | `{}` | The manifest below, after files are finalized. Repeating returns the same manifest. |
| `GET /api/recordings/{run_id}` | | The manifest. |
| `GET /api/recordings/{run_id}/files/{name}` | | The file. |
| `POST /api/captions` | `{"text","author","ttl_s","source"}` | The stored caption with `id` and `utc`. |
| `GET /api/captions?since=N` | | `{"captions":[...],"last":N}` with ids greater than N. |

Manifest: `{"run_id","task","started_utc","stopped_utc","duration_s","stop_reason","chapters":[{"title","offset_s"}],"files":[{"name","bytes","sha256"}]}`.

## Limits
- `run_id` matches `^[a-z0-9-]{1,40}$`. File names come only from the manifest.
- Caption text is at most 140 characters, author at most 15, `ttl_s` between 1 and 600. Treat text strictly as data: pass it to the overlay through a text file or equivalent, never by interpolating into a shell command or filter string.
- Stop automatically after 60 minutes or when free disk falls below 10 GB, and record why in `stop_reason`.
- Never delete recordings automatically.
- Generate a random token of at least 32 bytes, store it with mode 600, and do not print it in logs or chat. The viewer page asks the owner for the token once before accepting captions.
- Keep the service on the private network. Do not expose it to the internet.
- The 30-minute auto-stop of the snapshot feed must not cut off an active recording.

## Acceptance
1. A call without the token returns 401.
2. A 20-second recording with two chapters and one caption produces both files, valid hashes, and embedded chapters.
3. The caption is visible in `stamped.mp4` and absent from `clean.mp4`.
4. A caption containing quotes, colons, `%{pts}` and `$(id)` is shown literally.
5. A second concurrent start returns 409, and a repeated stop returns the same manifest.

## Handoff
Tell the owner where the token file is. The owner copies it into the VM as `WII_RECORDER_TOKEN=...` alongside `WII_RECORDER_URL=...` in `benchmarks/.audit/runstamp.env` (mode 600, gitignored).
