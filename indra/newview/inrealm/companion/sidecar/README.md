# InRealm Stream Sidecar (Mobile Web Stream)

Reference implementation of the PC-side peer required by
[`docs/contracts/mobile-web-stream-v1.md`](../../../../../docs/contracts/mobile-web-stream-v1.md)
and [`mobile-web-stream-gateway-v1.md`](../../../../../docs/contracts/mobile-web-stream-gateway-v1.md).

The Second Life Viewer stays free of WebRTC, FFmpeg, codec libraries and
`glReadPixels`; this **external process** does capture, encoding and WebRTC on
the PC next to the Viewer and connects out to the Streaming Gateway. It never
listens on a port.

```
Second Life Viewer window / desktop
        |  ffmpeg x11grab | gdigrab | lavfi (self-test)   raw yuv420p frames
        v
ScreenCaptureTrack  --VP8 (aiortc / libvpx)-->  RTCPeerConnection  --SRTP-->
        |                                              |  (P2P or TURN; media never hits the gateway)
        |  WebSocket signaling (hello/offer/answer/ice) v
Streaming Gateway  (inrealm2back: /api/v1/stream/...)   one-shot watch link -> phone /watch/#t=<ticket>
```

## What works now (phase 1 + phase 2 control plane)

- Creates a stream session with the Owner API key and keeps the returned
  publisher token in memory only.
- Issues a one-shot, short-lived watch link (`<viewer>/watch/#t=<ticket>`) and
  prints it (and optionally writes it to `--ready-file`).
- Publisher WebSocket handshake (`hello` -> `hello_ok`), one RTCPeerConnection
  per watcher, `offer`/`answer`/trickled `ice`, `bye`, `watcher_left`.
- Real screen capture through an ffmpeg subprocess (`x11` on Linux/X11,
  `gdigrab` on Windows, optionally limited to a window title, `lavfi` for a
  synthetic self-test without a display).
- VP8 software encoding via aiortc, ~real-time at the configured preset.
- Optional live audio (`--audio lavfi|pulse|alsa|dshow`, Opus 48 kHz stereo via
  aiortc): enabled with `--audio pulse` on Linux or `--audio dshow
  --audio-device "<name>"` on Windows; `--audio lavfi` sends a 440 Hz self-test
  tone. Off by default (`--audio none`).
- `set_quality` re-negotiates a fresh capture track at the requested Companion
  preset (`480p24` / `540p30` / `720p30`) **only for the requesting watcher**:
  each watcher keeps its own preset (`watcher_presets[watcher_id]`), new
  watchers start on the session default (`--preset`), and `set_quality_result`
  is addressed only to the requesting watcher.

## Mobile display and media modes

- Each watcher can switch independently between `video`, `voice_only`, and
  `text_only` without replacing its RTCPeerConnection or DataChannel.
- `voice_only` stops the video capture subprocess and pauses video frame
  production while keeping the audio track live. The browser retains a local
  snapshot of the last decoded frame.
- `text_only` stops video capture and pauses the audio capture subprocess;
  signaling and the mobile text/chat channel remain available.
- Voice mode is offered to the phone only when a desktop audio capture track and
  the configured microphone return sink are both available. The default audio
  source is `none`, so Voice mode stays disabled until audio is explicitly set up.
- `voice_only` preserves desktop-to-phone audio and can optionally receive
  the phone microphone through `--audio-uplink-device`. On Windows, route that
  output to a virtual cable playback endpoint (for example, VB-CABLE
  `CABLE Input`) and select its matching recording endpoint (`CABLE Output`)
  as the SL Viewer Voice input device. The phone must explicitly enable its
  microphone while in Voice mode; permission is never requested automatically.
  Uplink is advertised only when the configured virtual output device opens.
  The Viewer exposes `InRealmStreamAudioUplinkDevice` for this setting; it is
  empty by default.
- Returning to `video` restarts capture on the existing media tracks. The
  browser removes its frozen snapshot only after the user requests live video.
- Portrait presets (`portrait480p24`, `portrait720p30`) and per-watcher
  `set_viewport` dimensions are supported. The mobile watch page defaults to
  a 1280-pixel long edge (720p-class) and preserves the actual video-stage
  aspect ratio. Requests are even-pixel bounded to 320–1920 wide and 180–1920
  high so compact landscape phone layouts do not get forced into a square-ish
  minimum. Capture scales and center-crops rather than stretching the
  desktop image. The existing video track is reconfigured in place, so an
  orientation change does not replace the WebRTC peer or DataChannel.
- A mobile viewport request is passed through the authenticated loopback
  Companion bridge to the native Viewer. The Viewer temporarily resizes its
  native render window to the phone's even-pixel viewport dimensions, causing
  the normal Viewer reshape path to update the projection, viewport and UI
  layout. Desktop menus, toolbars, navigation/status bars and floaters are
  hidden while streaming because the phone page supplies its own controls; the
  prior UI visibility and camera mode are restored with the desktop window
  size when the last watcher leaves or mobile stream control detaches. The
  Sidecar reports whether the resize command was accepted by the local bridge;
  actual HWND resize behavior still requires Windows runtime verification.
  This reduces the rendered window area rather than merely stretching a
  desktop frame, but it temporarily changes the visible desktop Viewer window
  while mobile streaming is active.
- Per-watcher Sidecar output dimensions remain independently tracked. If
  several watchers request different orientations, the native Viewer window
  follows the most recently applied viewport while each watcher receives its
  own aspect-preserving crop; a future multi-view render target would be
  required to render multiple orientations simultaneously.

- Publisher sends periodic application `ping` frames (at 75% of the gateway's
  `heartbeat_seconds`) so gateway presence TTL (including Redis publisher
  keys in multi-worker mode) never expires while the sidecar is idle.
- FFmpeg stderr pipes are drained continuously by a daemon `StderrDrain`
  thread (bounded 50-line ring buffer for diagnostics), preventing the OS
  stderr pipe buffer from filling and stalling video stdout.
- On exit or remote close/revoke it stops capture, closes peers and closes the
  session on the gateway (revoking viewers if the session was closed locally).

## Not implemented yet (honest status)

- **Hardware encoding is not implemented.** This phase-1 reference path is
  software VP8 (libvpx through aiortc). Hardware-first encoding
  (NVENC/QSV/AMF/VideoToolbox or Media Foundation) with software fallback is
  the next milestone for production performance and must keep the same
  signaling contract.
- No dedicated audio device picker (configure the Viewer debug settings or Sidecar CLI), no audio
  level/echo control, no QR image rendering (the link text is printed), no
  adaptive bitrate beyond what aiortc's congestion control does, and no
  embedded viewer-overlay compositing. Mobile touch control is implemented
  through the authenticated loopback Companion bridge, but still needs a
  physical-phone end-to-end validation.
- Linux/X11 capture is the only path verified in this change set. Windows
  `gdigrab` HWND capture is implemented but still needs a real Viewer test;
  macOS screen capture is not implemented yet.
- Capture is desktop/window based, not an in-process render-target share; a
  hidden or minimized window cannot be captured with `gdigrab`/`x11grab`.

## Windows Viewer packaging

The Windows Viewer build workflow runs `build_windows.ps1` to produce a
frozen `inrealm-stream-sidecar.exe` containing the Python runtime and WebRTC
dependencies. It passes the output directory to `viewer_manifest.py` through
`INREALM_SIDECAR_FROZEN_DIR`, so the executable is included in the packaged
Viewer. FFmpeg remains an external executable and can be configured through
`InRealmStreamFfmpegPath`.

## Safety invariants kept

- No long-lived secret is written to any web page or URL. The watch link
  carries a single-use ticket in the URL fragment; the phone exchanges it for a
  short-lived view credential.
- Publisher token and view credential are never written to disk or logs;
  `--ready-file` contains only `session_id` and the one-time `watch_url`.
- The Viewer Owner API key is passed only in the Sidecar child environment;
  it is absent from argv/logs, removed from preflight children, and cleared on
  Viewer logout/shutdown. The parent process environment is never mutated.
- Mobile touch control is opt-in and requires an active SL region. The command
  allowlist covers movement, view, pick, touch/sit, and nearby chat; it does not
  allow payment, private chat, build/edit, or InRealm mode switching.
- The current Viewer flow issues one single-use watch ticket, so it supports
  one watcher until multi-link rotation is added.
  If that ticket has already been redeemed or expires, stop and start the
  stream again to create a fresh session and link.
- The sidecar makes outbound connections only.
- Media is never relayed, recorded or transcoded by the gateway.

## Run

```bash
python -m venv .venv && . .venv/bin/activate
pip install -r requirements.txt
# Dev / E2E extras (Chrome CDP probe):
# pip install -r requirements-dev.txt

# Linux/X11 (SL Viewer on the same desktop), owner key from the environment:
INREALM_OWNER_API_KEY=... python inrealm_stream_sidecar.py \
    --api-base https://api.example --source x11 --display :0 \
    --preset 480p24 --duration 3600

# Windows: capture only the SL Viewer window (title match):
python inrealm_stream_sidecar.py --api-base https://api.example \
    --source gdigrab --window-title "InRealm" --preset 540p30

# Optional mobile microphone uplink via a virtual audio cable:
python inrealm_stream_sidecar.py --api-base https://api.example \
    --source gdigrab --window-title "InRealm" --audio dshow \
    --audio-device "Stereo Mix" --audio-uplink-device "CABLE Input"

# Self-test without any display or viewer:
python inrealm_stream_sidecar.py --api-base http://127.0.0.1:8000 \
    --owner-key dev-owner-key-change-me --source lavfi --size 640x360 --fps 12
```

Events are emitted as JSON lines on stdout: `ready` (with `watch_url`),
`publisher_ready`, `watcher_connected`, `answer_applied`, `peer_state`,
`ice_state`, `stats` (every 2 s: captured/encoded frames, video bytes sent,
`audio_frames_captured`/`audio_bytes_sent`/`audio_packets_sent`),
`watcher_left`, `quality_changed`, `session_closed`, `summary`.

Each watcher needs its own ticket (`POST /api/v1/stream/sessions/{id}/view-tickets`)
when `--max-watchers` > 1. `--size`/`--fps` overrides still apply on top of
per-watcher presets when explicitly set. QR rendering remains a follow-up phase.

## Local Viewer bridge and optional mobile touch control

The Viewer launcher starts the authenticated loopback bridge with
`--enable-companion-bridge` even when gameplay control is disabled. This is
required for native viewport resizing, viewport restoration, and nearby text
chat. The bridge binds only to `127.0.0.1`, never `0.0.0.0`, and uses a
short-lived random token.

`--allow-control` is a separate permission. When enabled, the Gateway session
also permits mobile avatar movement, camera, picking, and safe object actions.
When disabled, gameplay commands remain rejected by the Gateway, while
`set_viewport`, `reset_viewport`, and nearby `send_chat` remain available
through their own validation paths.

Standalone Sidecar users can omit both flags for a pure watch-only session,
pass only `--enable-companion-bridge` for viewport/chat integration, or pass
`--allow-control` for backward-compatible bridge startup plus remote gameplay
control.

In the clean Viewer integration branch, the C++ Companion bridge,
authenticated loopback transport, Sidecar process host, and shutdown cleanup
are present. Set the session-only `InRealmOwnerApiKey` Viewer debug setting
before starting a stream; it is deliberately not persisted to disk. The default
API base is `https://inrealm2-api.onrender.com` and can be overridden with
`InRealmCloudApiBase`.

Start a stream from local chat with
`/inrealm stream on [gdigrab|x11|lavfi] [480p24|540p30|720p30|idle5] [control]`;
check it with `/inrealm stream status` (which displays the one-shot watch URL
once ready), and stop it with `/inrealm stream off`. The Viewer main loop drives
Sidecar discovery/attach, child reaping, and remote-movement deadman cleanup.
The Viewer attaches to the Sidecar's authenticated `127.0.0.1` bridge
automatically; no manual token copy is needed. Protocol details:
`docs/contracts/companion-loopback-control-v1.md`.

On Windows, Viewer-managed launches pass the native Viewer HWND directly to
FFmpeg `gdigrab`, so capture is restricted to the actual Viewer window without
depending on a localized or changing title-bar string. The optional
`InRealmStreamWindowTitle` setting overrides HWND targeting when title-based
capture is explicitly needed. For standalone Sidecar use, pass `--window-hwnd`
or `--window-title`; omitting both falls back to desktop capture. If FFmpeg is
not on `PATH`, set `InRealmStreamFfmpegPath` to the full `ffmpeg.exe` path.
Capture remains external FFmpeg window capture, not an in-process GPU
render-target export; minimized/hidden windows are not guaranteed to capture.

Remote control never exposes Build/upload/delete/publish/rezz or payment: the Gateway,
Sidecar and Companion Bridge all enforce non-authoring command allowlists.

## Tests

```bash
python -m unittest discover -s tests -p 'test_*.py'   # unit tests, no network/display
```

End-to-end playback check on a development VM (backend + static viewer + a
CDP-enabled Chromium are already running):

```bash
python tests/cdp_playback_probe.py --cdp http://127.0.0.1:9333 \
    --url "$(python -c 'import json;print(json.load(open("/tmp/ready.json"))["watch_url"])')" \
    --out-dir /tmp/e2e
```

The probe reports `videoWidth/videoHeight/currentTime/totalVideoFrames`, samples
decoded pixels through a 2D canvas (mean luma, non-black ratio, colour buckets)
and writes `watch-screenshot.png` plus `playback-report.json`. On this
change's validation VM it decoded 640x360 VP8 video from a live X11 capture and
observed 654 encoded frames / ~1.06 MB sent over 60 s (~141 kbit/s) at 12 fps.
With `--audio lavfi` the probe also reported a live remote audio track and the
sidecar sent 439 video frames (721 KB) plus 1825 Opus audio frames (531 KB) to
the headless Chrome page; the page keeps the element muted until the user taps
Unmute.

## Preflight & Viewer packaging (InRealm)

- `python inrealm_stream_sidecar.py --check-deps` prints one JSON line
  (`{"ok":true,"missing":[],"python":"...","ffmpeg":"..."}`) and exits `0` when
  `aiohttp`, `av`, `aiortc`, `sounddevice` and `ffmpeg` are all importable/present, or exit code `2`
  with `ok:false` otherwise. It never creates a session or opens any socket.
- `viewer_manifest.py` packages this folder into `<Viewer install>/sidecar/`.
  `InRealmSidecarHost` prefers `<Viewer install>/sidecar/inrealm-stream-sidecar(.exe)`
  (PyInstaller frozen build, no system Python required) or `inrealm_stream_sidecar.py`.
- The Windows Viewer job in `.github/workflows/build.yaml` runs
  `sidecar/build_windows.ps1`, verifies the frozen executable with
  `--check-deps`, and sets `INREALM_SIDECAR_FROZEN_DIR` for the subsequent
  Viewer packaging step. The manifest then copies the executable into
  `<Viewer install>/sidecar/`. No separate artifact run ID is required.
- For manual local packaging, set `INREALM_SIDECAR_FROZEN_DIR` to the
  `dist/inrealm-sidecar-package` folder, or place it at
  `<build>/../packages/sidecar-frozen` (the manifest's default lookup).
- The frozen executable bundles Python and WebRTC dependencies, **not FFmpeg**.
  Install FFmpeg separately and set `InRealmStreamFfmpegPath` in Viewer settings.
- Viewer-side process lifecycle and Companion integration are in
  `feat/inrealm-mobile-stream-sidecar-clean`; this includes the local chat
  start/stop/status command and main-loop lifecycle ticks.
- The current Viewer command issues one single-use watch ticket and therefore
  caps the session at one watcher. Backend multi-watcher capacity exists, but
  issuing/rotating multiple single-use links is not yet integrated into Viewer UI.
