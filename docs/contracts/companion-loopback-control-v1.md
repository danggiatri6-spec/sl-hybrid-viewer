# Companion Loopback Control Bridge Contract (v1)

Scope: Sidecar (external Python process) <-> Second Life Viewer Companion Bridge over IPv4 loopback only.

## Security invariants

1. Sidecar binds ONLY `127.0.0.1` (`--companion-port`, default `18741`). Default startup (`allow_control=False`) opens zero listening sockets.
2. Every HTTP request must carry `X-InRealm-Companion-Token` matching the run token (`hmac.compare_digest`, constant-time). Mismatch or non-loopback peer -> HTTP 401.
3. Token is written only to a mode-`0600` JSON discovery file:
   `{"version":1,"host":"127.0.0.1","port":18741,"token":"...","session_id":"ss_...","pid":1234}`.
4. Only non-authoring command types pass: `move`, `camera`, `tap_pick`, `object_action` (`touch`|`sit`), `send_chat`, `toggle_inrealm`. Creator operations (build/upload/delete/publish/rezz/link/unlink/edit/buy/pay) are rejected at Gateway, Sidecar and Companion Bridge policy layers.

## Gateway WS relay frames

- Watcher -> Publisher: Gateway relays `{"v":1,"type":"control","payload":{"from":"view_...","command":"move","args":{...},"seq":N}}` only when session `allow_control` and connection `allow_control` are true and the per-watcher token bucket allows it.
- Publisher -> Watcher: `{"v":1,"type":"control_event","payload":{"to":"view_..." (optional, omit to broadcast),"event_type":"pick_result|world_state|chat_event|control_ack","data":{...}}}`.

## HTTP endpoints (all require `X-InRealm-Companion-Token`)

### `GET /poll?wait=10&max=32`

- Long-polls up to `wait` seconds (0..15) for queued commands. Returns up to `max` (1..64) items in FIFO order and removes them from the queue.
- Response:
  `{"session_id":"ss_...","commands":[{"seq":12,"from":"view_...","type":"move","raw":"{\"v\":1,\"type\":\"move\",\"payload\":{...}}","client_seq":5}]}`
- Each item's `raw` is a serialized Companion envelope (`v:1`, allowlisted `type`, `payload` object, <=16 KB) to pass directly to `InRealmCompanionBridge::handleIncomingJson(raw)`. `seq` is Sidecar monotonic delivery sequence.
- Sidecar coalesces queued `move` commands per watcher (latest stick vector replaces stale unpolled ones). Queue max 256 items.

### `POST /events`

- Body is a native Companion envelope produced by `InRealmCompanionBridge` (`transport_->sendJson`), e.g. `{"v":1,"type":"pick_result","payload":{"object_id":"...","name":"Cube"}}`.
- Sidecar maps `pick_result`/`world_state`/`chat_event` (`chat` -> `chat_event`)/`control_ack` (`control_result` -> `control_ack`) to Gateway `control_event`. Other bridge types (e.g. `radar`) return HTTP 400 without crashing.
- Destination watcher: most recent watcher who sent a control command in the last 30s, otherwise broadcast to all session watchers.
- Response `{"ok":true}` on 200, `{"ok":false,"error":"gateway_unavailable"}` on 503 (Viewer treats events as best-effort and never blocks main thread).

## Shutdown order

Viewer `/inrealm remote off` (or clean feed exit): set `DesktopLocal` control mode FIRST, then `stopTransport()` and restore Null transport. Sidecar exit: stop loopback HTTP server, remove discovery file (only if token matches), then close Gateway session (and revoke view credentials unless session already ended remotely).

## Local graceful shutdown (`POST /shutdown`)

- Header `X-InRealm-Companion-Token` required (401 otherwise). All loopback endpoints (`/poll`, `/events`, `/shutdown`) reject requests carrying `Origin` or `Sec-Fetch-Site` headers with HTTP 403 so browser pages on the PC cannot drive them via CSRF.
- Response `200 {"ok": true, "stopping": true}`: Sidecar schedules `stop_event.set()` on the next event-loop turn (after the response flushes), running the exact same graceful shutdown path as SIGINT/SIGTERM (close session on Gateway, stop capture/FFmpeg, remove discovery file). Returns 503 if shutdown callback not configured.
