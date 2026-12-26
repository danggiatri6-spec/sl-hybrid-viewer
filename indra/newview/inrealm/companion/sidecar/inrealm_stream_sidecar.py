#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""InRealm Mobile Web Stream Sidecar (phase 1: video only).

Runs next to the InRealm-enabled Second Life Viewer on the PC and provides the PC-side WebRTC
endpoint required by ``docs/contracts/mobile-web-stream-v1.md`` without adding
any capture, codec or network code to the Viewer itself:

  screen capture (ffmpeg)  ->  VP8 encode (aiortc/FFmpeg)  ->  WebRTC (DTLS/SRTP)
  Gateway: create session, one-shot view ticket, signaling WebSocket

By default the sidecar never accepts incoming connections (zero listening
sockets). When started with explicit `--enable-companion-bridge` (or legacy `--allow-control`) it binds a loopback-only
(127.0.0.1) HTTP bridge protected by a random token so the InRealm-enabled Second Life Viewer can
poll Companion control commands and post Companion events back to mobile
watchers. The publisher token is never written to disk and the operator gets the
watch link on stdout (the companion token is ONLY written to a 0600 discovery file).
to share (QR/message). Media flows peer-to-peer (or via the configured TURN
server); the gateway only relays signaling.

Usage (development host with an X display):

    python inrealm_stream_sidecar.py --api-base http://127.0.0.1:8000 \
        --owner-key "$INREALM_OWNER_API_KEY" --source x11 --display :99.0 \
        --preset 480p24

Requires: pip install -r requirements.txt
"""
from __future__ import annotations

import argparse
import asyncio
import collections
import json
import os
import fractions
import hmac
import inspect
import platform
import shutil
import secrets
import signal
import subprocess
import tempfile
import sys
import threading
import time
import urllib.parse
from dataclasses import dataclass
from typing import Any
import importlib


def collect_dependency_status(ffmpeg_bin: str | None = None) -> dict[str, Any]:
    """Check WebRTC/PortAudio runtime imports (including native DLLs) and ffmpeg."""
    missing: list[str] = []
    for module_name in ("aiohttp", "av", "aiortc", "sounddevice"):
        try:
            importlib.import_module(module_name)
        except Exception:
            missing.append(module_name)
    ff_path = shutil.which(ffmpeg_bin or os.environ.get("INREALM_FFMPEG", "ffmpeg"))
    if ff_path is None:
        missing.append("ffmpeg")
    return {
        "ok": not missing,
        "missing": missing,
        "python": sys.executable,
        "ffmpeg": ff_path or "",
    }


# Handle --check-deps BEFORE the heavy try-import block below, so a missing or
# broken `av`/`aiortc` install still produces clean machine-readable JSON on stdout.
if "--check-deps" in sys.argv[1:]:
    _ff = None
    if "--ffmpeg" in sys.argv[1:]:
        _idx = sys.argv.index("--ffmpeg")
        if _idx + 1 < len(sys.argv):
            _ff = sys.argv[_idx + 1]
    _status = collect_dependency_status(_ff)
    print(json.dumps(_status, separators=(",", ":")), flush=True)
    raise SystemExit(0 if _status["ok"] else 2)


try:
    import aiohttp
    from aiohttp import web
    import av
    from aiortc import (
        RTCConfiguration,
        RTCIceServer,
        RTCPeerConnection,
        RTCSessionDescription,
        RTCRtpSender,
        MediaStreamTrack,
    )
    from aiortc.mediastreams import VIDEO_TIME_BASE, MediaStreamError
    from aiortc.sdp import candidate_from_sdp
except ImportError as exc:  # pragma: no cover - import guard
    print(
        "Missing sidecar dependencies (%s). Install them with:\n"
        "  pip install -r requirements.txt" % exc,
        file=sys.stderr,
    )
    raise SystemExit(2)

ENVELOPE_VERSION = 1

# Mobile Companion commands allowed through the local loopback bridge (strict
# non-authoring allowlist; no build/upload/delete/publish/pay command exists).
COMPANION_COMMANDS = frozenset({
    "move", "camera", "tap_pick", "object_action", "send_chat", "request_friends", "set_mode", "set_viewport", "reset_viewport",
})
COMPANION_BRIDGE_EVENT_MAP = {
    "pick_result": "pick_result",
    "friends_list": "friends_list",
    "im_message": "im_message",
    "world_state": "world_state",
    "chat_event": "chat_event",
    "chat": "chat_event",
    "control_ack": "control_ack",
    "control_result": "control_ack",
}
COMPANION_MAX_INNER_BYTES = 16000  # below CompanionBridge 16 KiB envelope cap
COMPANION_QUEUE_MAX = 256

# Companion StreamQualityPreset values -> (width, height, fps).
PRESETS: dict[str, tuple[int, int, int]] = {
    "480p24": (854, 480, 24),
    "540p30": (960, 540, 30),
    "720p30": (1280, 720, 30),
    "portrait480p24": (480, 854, 24),
    "portrait720p30": (720, 1280, 30),
}
STREAM_VIEW_MODES = frozenset({"video", "voice_only", "text_only"})

MAX_MESSAGE_BYTES = 64 * 1024

AUDIO_SAMPLE_RATE = 48000
AUDIO_CHANNELS = 2
AUDIO_SAMPLES_PER_FRAME = 960  # 20 ms at 48 kHz, as required by Opus/WebRTC
AUDIO_BYTES_PER_FRAME = AUDIO_SAMPLES_PER_FRAME * AUDIO_CHANNELS * 2  # s16le

# Application-level ping cadence; refreshed from gateway heartbeat_seconds.
DEFAULT_HEARTBEAT_INTERVAL = 10.0


class StderrDrain:
    """Continuously consume an ffmpeg stderr pipe so it can never fill up.

    Without a consumer the OS pipe buffer (~64 KiB on Linux) eventually fills
    when ffmpeg logs warnings/errors, blocking ffmpeg's video stdout. A daemon
    thread reads lines as they arrive and keeps only a bounded tail for
    diagnostics (never unbounded memory growth).
    """

    def __init__(self, pipe: Any):
        self.pipe = pipe
        self._lines: collections.deque[str] = collections.deque(maxlen=50)
        self.lines_read = 0
        self._thread = threading.Thread(target=self._run, name="ffmpeg-stderr-drain", daemon=True)

    def start(self) -> None:
        self._thread.start()

    def _run(self) -> None:
        try:
            for raw in iter(self.pipe.readline, b""):
                if not raw:
                    break
                text = raw.decode("utf-8", errors="replace").rstrip("\r\n")
                self.lines_read += 1
                self._lines.append(text[-500:])
        except (ValueError, OSError):
            # Pipe closed during stop().
            pass

    def tail(self) -> list[str]:
        return list(self._lines)

    def join(self, timeout: float = 1.0) -> None:
        if self._thread.is_alive():
            self._thread.join(timeout=timeout)


class GatewayError(RuntimeError):
    pass


@dataclass
class CaptureSpec:
    source: str
    width: int
    height: int
    fps: int
    display: str = ":0"
    x: int = 0
    y: int = 0
    window_title: str = ""
    window_handle: str = ""
    ffmpeg: str = "ffmpeg"


@dataclass
class AudioSpec:
    source: str  # lavfi | pulse | alsa | dshow
    device: str = ""
    ffmpeg: str = "ffmpeg"


def build_audio_capture_command(spec: AudioSpec) -> list[str]:
    """Build the ffmpeg command that emits 48 kHz stereo s16le PCM on stdout."""
    common_out = ["-vn", "-sn", "-dn", "-ac", str(AUDIO_CHANNELS), "-ar", str(AUDIO_SAMPLE_RATE),
                  "-f", "s16le", "pipe:1"]
    if spec.source == "lavfi":
        # Self-test tone; keeps audio path testable without any sound device.
        return [
            spec.ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin",
            "-re", "-f", "lavfi", "-i", f"sine=frequency=440:sample_rate={AUDIO_SAMPLE_RATE}",
            *common_out,
        ]
    if spec.source == "pulse":
        return [
            spec.ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin",
            "-f", "pulse", "-i", spec.device or "default",
            *common_out,
        ]
    if spec.source == "alsa":
        return [
            spec.ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin",
            "-f", "alsa", "-i", spec.device or "default",
            *common_out,
        ]
    if spec.source == "dshow":
        if not spec.device:
            raise ValueError("--audio dshow requires --audio-device \"audio=<name>\"")
        device = spec.device.strip()
        if device.lower().startswith("audio="):
            device = device[6:]
        return [
            spec.ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin",
            "-f", "dshow", "-i", f"audio={device}",
            *common_out,
        ]
    if spec.source == "loopback":
        return []
    raise ValueError(f"Unsupported audio source: {spec.source}")


def resolve_preset(preset: str, size_override: str | None, fps_override: int | None) -> tuple[int, int, int]:
    width, height, fps = PRESETS[preset]
    if size_override:
        parts = size_override.lower().split("x")
        if len(parts) != 2 or not all(part.isdigit() for part in parts):
            raise ValueError("--size must look like 854x480")
        width, height = int(parts[0]), int(parts[1])
        if width < 160 or height < 120 or width > 3840 or height > 2160 or width % 2 or height % 2:
            raise ValueError("--size must be even dimensions between 160x120 and 3840x2160")
    if fps_override is not None:
        if fps_override < 1 or fps_override > 60:
            raise ValueError("--fps must be between 1 and 60")
        fps = fps_override
    return width, height, fps


def compute_gdigrab_crop(window_handle: str, target_w: int, target_h: int) -> tuple[int, int, int, int, int, int] | None:
    """Return ``(offset_x, offset_y, crop_w, crop_h, cw, ch)`` for portrait center-crop, or ``None`` for full window."""
    if not window_handle or target_h <= target_w:
        return None
    ok, _reason, (cw, ch) = inspect_windows_hwnd(window_handle)
    if not ok or cw <= 0 or ch <= 0:
        return None
    crop_h = ch & ~1
    crop_w = min(cw & ~1, max(64, int(crop_h * target_w / target_h) & ~1))
    if crop_w < cw:
        offset_x = max(0, (cw - crop_w) // 2)
        return (offset_x, 0, crop_w, crop_h, cw, ch)
    return None


def build_capture_command(spec: CaptureSpec) -> list[str]:
    """Build the ffmpeg command that emits raw yuv420p frames on stdout."""
    if spec.window_handle and spec.source != "gdigrab":
        raise ValueError("--window-hwnd is supported only with the Windows gdigrab source")
    w, h, fps = spec.width, spec.height, spec.fps
    common_out = ["-an", "-sn", "-dn", "-f", "rawvideo", "-pix_fmt", "yuv420p", "pipe:1"]
    if spec.source == "x11":
        return [
            spec.ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin",
            "-f", "x11grab", "-draw_mouse", "0", "-framerate", str(fps),
            "-video_size", f"{w}x{h}", "-i", f"{spec.display}+{spec.x},{spec.y}",
            "-vf", f"scale={w}:{h}:force_original_aspect_ratio=increase:flags=fast_bilinear,crop={w}:{h},format=yuv420p",
            *common_out,
        ]
    if spec.source == "gdigrab":
        target = f"hwnd={spec.window_handle}" if spec.window_handle else (f"title={spec.window_title}" if spec.window_title else "desktop")
        region_args: list[str] = []
        crop = compute_gdigrab_crop(spec.window_handle, w, h)
        if crop is not None:
            offset_x, offset_y, crop_w, crop_h, _cw, _ch = crop
            region_args = ["-offset_x", str(offset_x), "-offset_y", str(offset_y), "-video_size", f"{crop_w}x{crop_h}"]
        return [
            spec.ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin",
            "-fflags", "nobuffer", "-flags", "low_delay",
            "-f", "gdigrab", "-draw_mouse", "0", "-framerate", str(fps), *region_args, "-i", target,
            "-vf", f"scale={w}:{h}:force_original_aspect_ratio=increase:flags=fast_bilinear,crop={w}:{h},format=yuv420p",
            *common_out,
        ]
    if spec.source == "lavfi":
        return [
            spec.ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin",
            "-re", "-f", "lavfi", "-i", f"testsrc2=size={w}x{h}:rate={fps}",
            "-vf", f"scale={w}:{h}:force_original_aspect_ratio=increase:flags=fast_bilinear,crop={w}:{h},format=yuv420p",
            *common_out,
        ]
    raise ValueError(f"Unsupported capture source: {spec.source}")


def inspect_windows_hwnd(window_handle: str) -> tuple[bool, str, tuple[int, int]]:
    """Validate a Windows HWND for gdigrab capture.

    Returns ``(capturable, reason, (client_width, client_height))``.
    On non-Windows hosts or empty handles, returns ``(True, "unchecked", (0, 0))``.
    """
    if not window_handle or sys.platform != "win32":
        return True, "unchecked", (0, 0)
    try:
        hwnd_val = int(window_handle.strip(), 0)
    except (ValueError, AttributeError):
        return False, "invalid_hwnd", (0, 0)
    if hwnd_val <= 0:
        return False, "invalid_hwnd", (0, 0)
    import ctypes
    from ctypes import wintypes

    user32 = ctypes.windll.user32
    hwnd = wintypes.HWND(hwnd_val)
    if not user32.IsWindow(hwnd):
        return False, "window_closed", (0, 0)
    if user32.IsIconic(hwnd):
        return False, "window_minimized", (0, 0)
    rect = wintypes.RECT()
    if not user32.GetClientRect(hwnd, ctypes.byref(rect)):
        return False, "rect_unavailable", (0, 0)
    cw = max(0, int(rect.right - rect.left))
    ch = max(0, int(rect.bottom - rect.top))
    if cw < 2 or ch < 2:
        return False, "zero_client_area", (cw, ch)
    return True, "ok", (cw, ch)


class ScreenCaptureTrack(MediaStreamTrack):
    """Paced raw-frame video track backed by an ffmpeg capture subprocess."""

    kind = "video"

    def __init__(self, spec: CaptureSpec):
        super().__init__()
        self.spec = spec
        self.command = build_capture_command(spec)
        self._proc: subprocess.Popen[bytes] | None = None
        self._stderr_drain: StderrDrain | None = None
        self._frame_index = 0
        self._started_at = 0.0
        self.frames_read = 0
        self.started_at = 0.0
        self._capture_generation = 0
        self._paused = False
        self._pause_event: asyncio.Event | None = None
        self._loopback_pa: Any = None
        self._loopback_stream: Any = None
        self._loopback_buf = bytearray()
        self._loopback_lock = threading.Lock()
        self._loopback_rate = AUDIO_SAMPLE_RATE
        self._loopback_channels = AUDIO_CHANNELS

    @property
    def paused(self) -> bool:
        return self._paused

    def _stop_proc(self) -> None:
        proc = self._proc
        self._proc = None
        if proc is not None:
            try:
                proc.terminate()
                proc.wait(timeout=2)
            except Exception:
                try:
                    proc.kill()
                except Exception:
                    pass
            finally:
                for stream in (proc.stdout, proc.stderr):
                    try:
                        stream.close()
                    except Exception:
                        pass
        if self._stderr_drain is not None:
            self._stderr_drain.join(timeout=1.0)
            self._stderr_drain = None
        stream = self._loopback_stream
        self._loopback_stream = None
        if stream is not None:
            try:
                stream.stop_stream()
                stream.close()
            except Exception:
                pass
        pa = self._loopback_pa
        self._loopback_pa = None
        if pa is not None:
            try:
                pa.terminate()
            except Exception:
                pass
        with self._loopback_lock:
            self._loopback_buf.clear()

    def set_viewport(self, width: int, height: int) -> bool:
        """Reconfigure the capture dimensions without renegotiating the peer."""
        if not (320 <= width <= 1920 and 180 <= height <= 1920 and width % 2 == 0 and height % 2 == 0):
            return False
        if self.spec.width == width and self.spec.height == height:
            return True
        # Invalidate any in-flight read before terminating FFmpeg. Its EOF is
        # treated as a reconfiguration, not as a permanently ended media track.
        self._capture_generation += 1
        self._stop_proc()
        self.spec.width = width
        self.spec.height = height
        self.command = build_capture_command(self.spec)
        return True

    def pause(self) -> None:
        """Pause capture subprocess and frame emission without ending the track."""
        if self._paused:
            return
        self._paused = True
        # A recv() may still be awaiting a blocking read on the old FFmpeg
        # stdout pipe. Invalidate that read before stopping the process so its
        # EOF cannot be mistaken for a permanent end-of-track if the user
        # switches back to video before the executor thread returns.
        self._capture_generation += 1
        if self._pause_event is not None:
            self._pause_event.clear()
        self._stop_proc()

    def resume(self) -> None:
        """Resume capture immediately on the existing live WebRTC track."""
        if not self._paused:
            return
        self._paused = False
        # Keep frame PTS monotonic across pause/resume. FFmpeg paces the
        # restarted capture process; the old frame index is only the RTP clock.
        self._started_at = time.monotonic()
        self.started_at = self._started_at
        if self._pause_event is not None:
            self._pause_event.set()

    def _start(self) -> None:
        if self._proc is not None:
            return
        if shutil.which(self.spec.ffmpeg) is None:
            raise RuntimeError(f"ffmpeg executable not found: {self.spec.ffmpeg}")
        self._proc = subprocess.Popen(
            self.command,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            bufsize=self.spec.width * self.spec.height * 3,
        )
        self._stderr_drain = StderrDrain(self._proc.stderr)
        self._stderr_drain.start()
        self._started_at = time.monotonic()
        self.started_at = self._started_at

    def _read_frame(
        self,
        proc: subprocess.Popen[bytes] | None = None,
        expected_size: int | None = None,
    ) -> bytes | None:
        if proc is None:
            proc = self._proc
        if proc is None or proc.stdout is None:
            return None
        size = expected_size if expected_size is not None else (self.spec.width * self.spec.height * 3 // 2)
        chunks: list[bytes] = []
        remaining = size
        while remaining > 0:
            chunk = proc.stdout.read(remaining)
            if not chunk:
                break
            chunks.append(chunk)
            remaining -= len(chunk)
        data = b"".join(chunks)
        return data if len(data) == size else None

    @staticmethod
    def _fill_plane(plane: Any, source: bytes, rows: int, row_bytes: int) -> None:
        view = memoryview(plane)
        stride = plane.line_size
        if stride == row_bytes:
            view[: rows * row_bytes] = source
            return
        for row in range(rows):
            dst = row * stride
            src = row * row_bytes
            view[dst : dst + row_bytes] = source[src : src + row_bytes]

    def _frame_from_yuv(self, data: bytes) -> av.VideoFrame:
        w, h = self.spec.width, self.spec.height
        frame = av.VideoFrame(w, h, "yuv420p")
        y_size = w * h
        c_size = y_size // 4
        self._fill_plane(frame.planes[0], data[:y_size], h, w)
        self._fill_plane(frame.planes[1], data[y_size : y_size + c_size], h // 2, w // 2)
        self._fill_plane(frame.planes[2], data[y_size + c_size : y_size + 2 * c_size], h // 2, w // 2)
        return frame

    async def recv(self) -> av.VideoFrame:
        while True:
            if self.readyState != "live":
                raise MediaStreamError
            if self._pause_event is None:
                self._pause_event = asyncio.Event()
                if not self._paused:
                    self._pause_event.set()
            while self._paused:
                if self.readyState != "live":
                    raise MediaStreamError
                await self._pause_event.wait()
            if self.readyState != "live":
                raise MediaStreamError
            if self.spec.source == "gdigrab" and self.spec.window_handle:
                capturable, reason, _ = inspect_windows_hwnd(self.spec.window_handle)
                if not capturable:
                    if reason == "window_closed":
                        self.stop()
                        raise MediaStreamError
                    # Minimized or zero-sized HWND causes ffmpeg gdigrab to abort
                    # with I/O error; wait cleanly until restored.
                    self._stop_proc()
                    await asyncio.sleep(0.25)
                    continue
            self._start()
            generation = self._capture_generation
            proc = self._proc
            width, height = self.spec.width, self.spec.height
            expected_size = width * height * 3 // 2
            loop = asyncio.get_running_loop()
            data = await loop.run_in_executor(None, self._read_frame, proc, expected_size)
            if generation != self._capture_generation and self.readyState == "live":
                continue
            if data is None:
                if self._paused and self.readyState == "live":
                    continue
                self.stop()
                raise MediaStreamError
            frame = self._frame_from_yuv(data)
            frame.pts = int(self._frame_index * 90000 / self.spec.fps)
            frame.time_base = VIDEO_TIME_BASE
            self._frame_index += 1
            self.frames_read += 1
            # ffmpeg paces real-time capture itself; sleep only if frames arrive early.
            target = self._started_at + self._frame_index / self.spec.fps
            delay = target - time.monotonic()
            if delay > 0.001:
                await asyncio.sleep(delay)
            return frame

    def stop(self) -> None:
        self._paused = False
        if self._pause_event is not None:
            self._pause_event.set()
        self._stop_proc()
        super().stop()


class AudioCaptureTrack(MediaStreamTrack):
    """Paced 48 kHz stereo PCM track backed by an ffmpeg audio capture subprocess."""

    kind = "audio"

    def __init__(self, spec: AudioSpec):
        super().__init__()
        self.spec = spec
        self.command = build_audio_capture_command(spec)
        self._proc: subprocess.Popen[bytes] | None = None
        self._stderr_drain: StderrDrain | None = None
        self._frame_index = 0
        self._started_at = 0.0
        self.frames_read = 0
        self._capture_generation = 0
        self._paused = False
        self._pause_event: asyncio.Event | None = None
        self._loopback_pa: Any = None
        self._loopback_stream: Any = None
        self._loopback_buf = bytearray()
        self._loopback_lock = threading.Lock()
        self._loopback_rate = AUDIO_SAMPLE_RATE
        self._loopback_channels = AUDIO_CHANNELS

    @property
    def paused(self) -> bool:
        return self._paused

    def _stop_proc(self) -> None:
        proc = self._proc
        self._proc = None
        if proc is not None:
            try:
                proc.terminate()
                proc.wait(timeout=2)
            except Exception:
                try:
                    proc.kill()
                except Exception:
                    pass
            finally:
                for stream in (proc.stdout, proc.stderr):
                    try:
                        stream.close()
                    except Exception:
                        pass
        if self._stderr_drain is not None:
            self._stderr_drain.join(timeout=1.0)
            self._stderr_drain = None
        stream = self._loopback_stream
        self._loopback_stream = None
        if stream is not None:
            try:
                stream.stop_stream()
                stream.close()
            except Exception:
                pass
        pa = self._loopback_pa
        self._loopback_pa = None
        if pa is not None:
            try:
                pa.terminate()
            except Exception:
                pass
        with self._loopback_lock:
            self._loopback_buf.clear()

    def pause(self) -> None:
        if self._paused:
            return
        self._paused = True
        # Invalidate a blocking PCM read before closing its FFmpeg pipe. A
        # quick switch back to video must not let that stale EOF end the track.
        self._capture_generation += 1
        if self._pause_event is not None:
            self._pause_event.clear()
        self._stop_proc()

    def resume(self) -> None:
        if not self._paused:
            return
        self._paused = False
        # Keep audio sample PTS monotonic across pause/resume.
        self._started_at = time.monotonic()
        if self._pause_event is not None:
            self._pause_event.set()

    def _start(self) -> None:
        if self.spec.source == "loopback":
            if self._loopback_stream is not None:
                return
            pyaudio = importlib.import_module("pyaudiowpatch")
            pa = pyaudio.PyAudio()
            try:
                wasapi = pa.get_host_api_info_by_type(pyaudio.paWASAPI)
                default_out = pa.get_device_info_by_index(wasapi["defaultOutputDevice"])
                loopback_dev = None
                for lb in pa.get_loopback_device_info_generator():
                    if default_out["name"] in lb["name"]:
                        loopback_dev = lb
                        break
                if loopback_dev is None:
                    for lb in pa.get_loopback_device_info_generator():
                        loopback_dev = lb
                        break
                if loopback_dev is None:
                    raise RuntimeError("No Windows WASAPI loopback audio device found")
                rate = int(round(float(loopback_dev.get("defaultSampleRate", AUDIO_SAMPLE_RATE))))
                channels = max(1, min(2, int(loopback_dev.get("maxInputChannels", AUDIO_CHANNELS))))
                self._loopback_rate = rate
                self._loopback_channels = channels
                frames_per_buf = max(256, int(rate * 0.02))
                max_buf_bytes = AUDIO_BYTES_PER_FRAME * 12

                def _cb(in_data: bytes, _frame_count: int, _time_info: Any, _status: int) -> tuple[None, int]:
                    if in_data:
                        with self._loopback_lock:
                            self._loopback_buf.extend(in_data)
                            if len(self._loopback_buf) > max_buf_bytes:
                                del self._loopback_buf[: len(self._loopback_buf) - max_buf_bytes]
                    return (None, pyaudio.paContinue)

                self._loopback_pa = pa
                self._loopback_stream = pa.open(
                    format=pyaudio.paInt16,
                    channels=channels,
                    rate=rate,
                    input=True,
                    input_device_index=int(loopback_dev["index"]),
                    frames_per_buffer=frames_per_buf,
                    stream_callback=_cb,
                )
                self._loopback_stream.start_stream()
                self._started_at = time.monotonic()
            except Exception:
                try:
                    pa.terminate()
                except Exception:
                    pass
                self._loopback_pa = None
                self._loopback_stream = None
                raise
            return
        if self._proc is not None:
            return
        if shutil.which(self.spec.ffmpeg) is None:
            raise RuntimeError(f"ffmpeg executable not found: {self.spec.ffmpeg}")
        self._proc = subprocess.Popen(
            self.command,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            bufsize=AUDIO_BYTES_PER_FRAME * 4,
        )
        self._stderr_drain = StderrDrain(self._proc.stderr)
        self._stderr_drain.start()
        self._started_at = time.monotonic()

    def _read_loopback_frame(self) -> bytes:
        src_rate = self._loopback_rate
        src_ch = self._loopback_channels
        src_samples = max(1, int(round(src_rate * 0.02)))
        src_bytes = src_samples * src_ch * 2
        with self._loopback_lock:
            if len(self._loopback_buf) >= src_bytes:
                raw = bytes(self._loopback_buf[:src_bytes])
                del self._loopback_buf[:src_bytes]
            else:
                return b"\x00" * AUDIO_BYTES_PER_FRAME
        if src_rate == AUDIO_SAMPLE_RATE and src_ch == AUDIO_CHANNELS and len(raw) == AUDIO_BYTES_PER_FRAME:
            return raw
        # Resample / upmix to 48 kHz stereo s16le if the playback device uses 44.1 kHz or mono.
        import array
        samples = array.array("h")
        samples.frombytes(raw)
        out = array.array("h", [0] * (AUDIO_SAMPLES_PER_FRAME * AUDIO_CHANNELS))
        for i in range(AUDIO_SAMPLES_PER_FRAME):
            src_i = min(src_samples - 1, int(i * src_samples / AUDIO_SAMPLES_PER_FRAME))
            if src_ch == 1:
                v = samples[src_i]
                out[i * 2] = v
                out[i * 2 + 1] = v
            else:
                out[i * 2] = samples[src_i * src_ch]
                out[i * 2 + 1] = samples[src_i * src_ch + 1]
        return out.tobytes()

    def _read_frame(self, proc: subprocess.Popen[bytes] | None = None) -> bytes | None:
        if proc is None:
            proc = self._proc
        if proc is None or proc.stdout is None:
            return None
        chunks: list[bytes] = []
        remaining = AUDIO_BYTES_PER_FRAME
        while remaining > 0:
            chunk = proc.stdout.read(remaining)
            if not chunk:
                break
            chunks.append(chunk)
            remaining -= len(chunk)
        data = b"".join(chunks)
        return data if len(data) == AUDIO_BYTES_PER_FRAME else None

    async def recv(self) -> av.AudioFrame:
        while True:
            if self.readyState != "live":
                raise MediaStreamError
            if self._pause_event is None:
                self._pause_event = asyncio.Event()
                if not self._paused:
                    self._pause_event.set()
            while self._paused:
                if self.readyState != "live":
                    raise MediaStreamError
                await self._pause_event.wait()
            if self.readyState != "live":
                raise MediaStreamError
            self._start()
            generation = self._capture_generation
            if self.spec.source == "loopback":
                data = self._read_loopback_frame()
            else:
                proc = self._proc
                loop = asyncio.get_running_loop()
                data = await loop.run_in_executor(None, self._read_frame, proc)
            if generation != self._capture_generation and self.readyState == "live":
                continue
            if data is None:
                if self._paused and self.readyState == "live":
                    continue
                self.stop()
                raise MediaStreamError
            frame = av.AudioFrame(format="s16", layout="stereo", samples=AUDIO_SAMPLES_PER_FRAME)
            frame.sample_rate = AUDIO_SAMPLE_RATE
            frame.planes[0].update(data)
            frame.pts = self._frame_index * AUDIO_SAMPLES_PER_FRAME
            frame.time_base = fractions.Fraction(1, AUDIO_SAMPLE_RATE)
            self._frame_index += 1
            self.frames_read += 1
            target = self._started_at + self._frame_index * 0.02
            delay = target - time.monotonic()
            if delay > 0.001:
                await asyncio.sleep(delay)
            return frame

    def stop(self) -> None:
        self._paused = False
        if self._pause_event is not None:
            self._pause_event.set()
        self._stop_proc()
        super().stop()


class AudioUplinkSink:
    """Route a remote WebRTC microphone track to a selected local playback device.

    On Windows this is intended for a virtual cable playback endpoint (for example,
    CABLE Input); the Viewer selects the matching recording endpoint (CABLE Output)
    as its Voice input device. No physical speaker output is used.
    """

    def __init__(self, device: str):
        if not device.strip():
            raise ValueError("an explicit audio uplink output device is required")
        sounddevice = importlib.import_module("sounddevice")
        self._stream = sounddevice.RawOutputStream(
            device=device, samplerate=AUDIO_SAMPLE_RATE, channels=1,
            dtype="int16", blocksize=AUDIO_SAMPLES_PER_FRAME,
        )
        self._stream.start()
        self._resampler = av.AudioResampler(format="s16", layout="mono", rate=AUDIO_SAMPLE_RATE)
        self._closed = False
        self._lock = threading.Lock()

    def write_frame(self, frame: av.AudioFrame) -> None:
        # A cancelled asyncio.to_thread call cannot stop its worker thread.
        # Serialize writes with close() so teardown never closes PortAudio
        # while a final frame is still being written.
        with self._lock:
            if self._closed:
                return
            for output in self._resampler.resample(frame):
                self._stream.write(output.to_ndarray().tobytes())

    def close(self) -> None:
        with self._lock:
            if self._closed:
                return
            self._closed = True
            try:
                self._stream.stop()
            finally:
                self._stream.close()


def _ice_server_objects(ice_servers: list[dict[str, Any]]) -> list[RTCIceServer]:
    servers: list[RTCIceServer] = []
    for entry in ice_servers or []:
        urls = entry.get("urls")
        if isinstance(urls, str):
            urls = [urls]
        if not urls:
            continue
        kwargs: dict[str, Any] = {"urls": list(urls)}
        if entry.get("username"):
            kwargs["username"] = entry["username"]
        if entry.get("credential"):
            kwargs["credential"] = entry["credential"]
        servers.append(RTCIceServer(**kwargs))
    return servers


def _prefer_vp8(pc: RTCPeerConnection) -> None:
    """Restrict the video transceiver to VP8 (phase 1 baseline codec)."""
    capabilities = RTCRtpSender.getCapabilities("video")
    if capabilities is None:
        return
    vp8 = [codec for codec in capabilities.codecs if codec.mimeType.lower() == "video/vp8"]
    rtx = [codec for codec in capabilities.codecs if codec.mimeType.lower() == "video/rtx"]
    if not vp8:
        return
    try:
        for transceiver in pc.getTransceivers():
            sender_track = getattr(transceiver.sender, "track", None)
            if sender_track is not None and getattr(sender_track, "kind", "") == "video":
                transceiver.setCodecPreferences(vp8 + rtx)
                break
    except Exception:
        # Codec preference is an optimisation; negotiation still works without it.
        pass


class PeerSession:
    """One RTCPeerConnection serving exactly one watcher."""

    def __init__(self, sidecar: "StreamSidecar", watcher_id: str):
        self.sidecar = sidecar
        self.watcher_id = watcher_id
        self.pc: RTCPeerConnection | None = None
        self.track: ScreenCaptureTrack | None = None
        self.audio_track: AudioCaptureTrack | None = None
        self.audio_uplink_sink: AudioUplinkSink | None = None
        self.audio_uplink_task: asyncio.Task | None = None
        self.preset = sidecar.watcher_presets.get(watcher_id, sidecar.preset)
        self.mode = sidecar.watcher_modes.get(watcher_id, "video")
        self.state = "new"
        self.stats_task: asyncio.Task | None = None
        self._stopping = False

    def set_viewport(self, width: int, height: int) -> bool:
        if self.track is None:
            return False
        return self.track.set_viewport(width, height)

    def set_mode(self, mode: str) -> bool:
        """Switch media policy without renegotiating or dropping the peer/data channel."""
        if mode not in STREAM_VIEW_MODES:
            return False
        self.mode = mode
        if self.track is not None:
            if mode == "video":
                self.track.resume()
            else:
                self.track.pause()
        if self.audio_track is not None:
            if mode == "text_only":
                self.audio_track.pause()
            else:
                self.audio_track.resume()
        return True

    def _build_track(self) -> ScreenCaptureTrack:
        w, h, fps = resolve_preset(self.preset, self.sidecar.args.size, self.sidecar.args.fps)
        viewport = self.sidecar.watcher_viewports.get(self.watcher_id)
        if viewport is not None:
            w, h = viewport
        base = self.sidecar.capture
        spec = CaptureSpec(
            source=base.source, width=w, height=h, fps=fps, display=base.display,
            x=base.x, y=base.y, window_title=base.window_title, window_handle=base.window_handle, ffmpeg=base.ffmpeg,
        )
        return ScreenCaptureTrack(spec)

    async def start(self) -> None:
        config = RTCConfiguration(iceServers=_ice_server_objects(self.sidecar.ice_servers))
        pc = RTCPeerConnection(configuration=config)
        self.pc = pc
        track = self._build_track()
        self.track = track
        pc.addTrack(track)
        if self.sidecar.audio_spec is not None:
            try:
                audio_track = AudioCaptureTrack(self.sidecar.audio_spec)
                self.audio_track = audio_track
                pc.addTrack(audio_track)
            except Exception as exc:
                self.sidecar.emit("audio_error", watcher_id=self.watcher_id, error=str(exc))
        elif self.sidecar.audio_uplink_device:
            # Offer a receive-only audio m-line so the browser can explicitly send
            # a microphone track later without renegotiating the peer connection.
            pc.addTransceiver("audio", direction="recvonly")
        if self.sidecar.audio_uplink_device:
            try:
                self.audio_uplink_sink = AudioUplinkSink(self.sidecar.audio_uplink_device)
            except Exception as exc:
                self.sidecar.emit("audio_uplink_error", watcher_id=self.watcher_id, error=str(exc))
                self.audio_uplink_sink = None

        @pc.on("track")
        def on_remote_track(remote_track: MediaStreamTrack) -> None:
            if remote_track.kind != "audio" or self.audio_uplink_sink is None:
                remote_track.stop()
                return
            if self.audio_uplink_task is not None:
                self.audio_uplink_task.cancel()
            self.audio_uplink_task = asyncio.create_task(self._consume_microphone(remote_track))

        self.set_mode(self.mode)
        _prefer_vp8(pc)

        @pc.on("connectionstatechange")
        async def on_connection_state() -> None:
            self.state = pc.connectionState
            self.sidecar.emit("peer_state", watcher_id=self.watcher_id, state=self.state)
            if self.state in {"failed", "closed"}:
                await self.stop()

        @pc.on("iceconnectionstatechange")
        async def on_ice_state() -> None:
            self.sidecar.emit("ice_state", watcher_id=self.watcher_id, state=pc.iceConnectionState)

        offer = await pc.createOffer()
        await pc.setLocalDescription(offer)
        await self.sidecar.send({
            "v": ENVELOPE_VERSION, "type": "offer",
            "payload": {"to": self.watcher_id, "sdp": pc.localDescription.sdp},
        })
        self.stats_task = asyncio.create_task(self._sample_stats())

    async def _consume_microphone(self, track: MediaStreamTrack) -> None:
        try:
            while self.pc is not None and self.audio_uplink_sink is not None:
                frame = await track.recv()
                if self.mode == "voice_only":
                    await asyncio.to_thread(self.audio_uplink_sink.write_frame, frame)
        except (MediaStreamError, asyncio.CancelledError):
            pass
        except Exception as exc:
            self.sidecar.emit("audio_uplink_error", watcher_id=self.watcher_id, error=str(exc))
        finally:
            track.stop()

    async def handle_answer(self, sdp: str) -> None:
        if self.pc is None:
            return
        await self.pc.setRemoteDescription(RTCSessionDescription(sdp=sdp, type="answer"))

    async def handle_remote_candidate(self, candidate: dict[str, Any] | None) -> None:
        if self.pc is None:
            return
        if candidate is None:
            return
        try:
            text = candidate.get("candidate", "")
            if not text:
                return
            # aiortc parses "candidate:..." strings; some browsers send "a=candidate:".
            if text.startswith("a="):
                text = text[2:]
            parsed = candidate_from_sdp(text)
            parsed.sdpMid = candidate.get("sdpMid")
            parsed.sdpMLineIndex = candidate.get("sdpMLineIndex")
            await self.pc.addIceCandidate(parsed)
        except Exception as exc:
            self.sidecar.emit("candidate_error", watcher_id=self.watcher_id, error=str(exc))

    async def _sample_stats(self) -> None:
        try:
            while self.pc is not None and self.pc.connectionState not in {"closed", "failed"}:
                await asyncio.sleep(2.0)
                await self.emit_stats()
        except asyncio.CancelledError:
            pass

    async def emit_stats(self) -> dict[str, Any]:
        summary: dict[str, Any] = {
            "watcher_id": self.watcher_id,
            "frames_captured": self.track.frames_read if self.track else 0,
            "audio_frames_captured": self.audio_track.frames_read if self.audio_track else 0,
            "state": self.state,
            "bytes_sent": 0,
            "frames_encoded": 0,
            "packets_sent": 0,
            "audio_bytes_sent": 0,
            "audio_packets_sent": 0,
        }
        if self.pc is not None:
            try:
                report = await self.pc.getStats()
                for stat in report.values():
                    if getattr(stat, "type", None) == "outbound-rtp":
                        if getattr(stat, "kind", "video") == "audio":
                            summary["audio_bytes_sent"] = max(summary["audio_bytes_sent"], int(getattr(stat, "bytesSent", 0) or 0))
                            summary["audio_packets_sent"] = max(summary["audio_packets_sent"], int(getattr(stat, "packetsSent", 0) or 0))
                            continue
                        summary["bytes_sent"] = max(summary["bytes_sent"], int(getattr(stat, "bytesSent", 0) or 0))
                        summary["frames_encoded"] = max(summary["frames_encoded"], int(getattr(stat, "framesEncoded", 0) or 0))
                        summary["packets_sent"] = max(summary["packets_sent"], int(getattr(stat, "packetsSent", 0) or 0))
            except Exception:
                pass
        self.sidecar.emit("stats", **summary)
        return summary

    async def stop(self) -> None:
        if self._stopping:
            return
        self._stopping = True
        stats_task, self.stats_task = self.stats_task, None
        if stats_task is not None:
            stats_task.cancel()
            await asyncio.gather(stats_task, return_exceptions=True)
        uplink_task, self.audio_uplink_task = self.audio_uplink_task, None
        if uplink_task is not None:
            # The consumer may be inside asyncio.to_thread(write_frame). Cancellation
            # cannot stop that worker, so close() below also synchronizes on the
            # sink lock before touching the PortAudio stream.
            uplink_task.cancel()
            await asyncio.gather(uplink_task, return_exceptions=True)
        sink, self.audio_uplink_sink = self.audio_uplink_sink, None
        if sink is not None:
            try:
                await asyncio.to_thread(sink.close)
            except Exception as exc:
                self.sidecar.emit("audio_uplink_error", watcher_id=self.watcher_id, error=str(exc))
        pc, self.pc = self.pc, None
        if pc is not None:
            try:
                await pc.close()
            except Exception:
                pass
        track, self.track = self.track, None
        if track is not None:
            track.stop()
        audio_track, self.audio_track = self.audio_track, None
        if audio_track is not None:
            audio_track.stop()


@web.middleware
async def _companion_auth_middleware(request: web.Request, handler: Any) -> web.StreamResponse:
    bridge: CompanionLoopbackBridge = request.app["bridge"]
    if not bridge._authorized(request):
        return web.json_response({"error": "unauthorized"}, status=401)
    # Browser-originated HTTP requests carry Origin or Sec-Fetch-Site. Viewer C++
    # (LLCore HTTP) sends neither, so reject them to block local web CSRF attempts.
    if "Origin" in request.headers or "Sec-Fetch-Site" in request.headers:
        return web.json_response({"error": "browser_origin_forbidden"}, status=403)
    return await handler(request)


class CompanionLoopbackBridge:
    """Loopback-only (127.0.0.1) HTTP bridge between Gateway WS and Viewer Companion.

    - Created only when ``--enable-companion-bridge`` or legacy ``--allow-control`` is passed.
    - Requires header ``X-InRealm-Companion-Token`` on every request (prevents
      malicious web pages on the PC from driving localhost requests via CSRF).
    - Queues validated Companion envelopes and coalesces queued ``move`` vectors
      per watcher so joystick updates never build up a stale movement backlog.
    """

    def __init__(
        self,
        port: int,
        token: str,
        session_id: str,
        forward_event: Any = None,
        discovery_file: str | None = None,
        queue_max: int = COMPANION_QUEUE_MAX,
        stop_callback: Any = None,
    ) -> None:
        self.requested_port = port
        self._stop_callback = stop_callback
        self.token = token
        self.session_id = session_id
        self._forward_event = forward_event
        self.port = 0
        self._queue_max = queue_max
        self._queue: collections.deque[dict[str, Any]] = collections.deque()
        self._seq = 0
        self._running = False
        self._event = asyncio.Event()
        self._runner: web.AppRunner | None = None
        self._last_control_watcher: tuple[str, float] | None = None
        self._forwarded_events = 0
        self._dropped_events = 0
        self._shutdown_requests = 0
        self.discovery_path = discovery_file or os.path.join(
            tempfile.gettempdir(), f"inrealm-companion-{os.getpid()}.json"
        )

    def _authorized(self, request: web.Request) -> bool:
        peer = (request.transport.get_extra_info("peername") or ("", 0))[0] if request.transport else ""
        if peer not in ("127.0.0.1", "::1"):
            return False
        presented = request.headers.get("X-InRealm-Companion-Token", "")
        try:
            return hmac.compare_digest(presented.encode("ascii"), self.token.encode("ascii"))
        except UnicodeEncodeError:
            return False

    async def _handle_poll(self, request: web.Request) -> web.Response:
        try:
            wait_s = min(15.0, max(0.0, float(request.query.get("wait", "10"))))
        except ValueError:
            wait_s = 10.0
        try:
            max_items = min(64, max(1, int(request.query.get("max", "32"))))
        except ValueError:
            max_items = 32
        loop = asyncio.get_running_loop()
        deadline = loop.time() + wait_s
        while not self._queue and self._running:
            self._event.clear()
            remaining = deadline - loop.time()
            if remaining <= 0:
                break
            try:
                await asyncio.wait_for(self._event.wait(), timeout=min(remaining, 1.0))
            except asyncio.TimeoutError:
                pass
        items = []
        while self._queue and len(items) < max_items:
            items.append(self._queue.popleft())
        return web.json_response({"session_id": self.session_id, "commands": items})

    async def _handle_event_post(self, request: web.Request) -> web.Response:
        try:
            envelope = await request.json()
        except Exception:
            return web.json_response({"ok": False, "error": "invalid_json"}, status=400)
        if not isinstance(envelope, dict) or envelope.get("v") != ENVELOPE_VERSION:
            return web.json_response({"ok": False, "error": "invalid_envelope"}, status=400)
        bridge_type = envelope.get("type")
        payload = envelope.get("payload")
        if not isinstance(bridge_type, str) or not isinstance(payload, dict):
            return web.json_response({"ok": False, "error": "invalid_envelope"}, status=400)
        event_type = COMPANION_BRIDGE_EVENT_MAP.get(bridge_type)
        if event_type is None:
            self._dropped_events += 1
            return web.json_response({"ok": False, "error": "unsupported_event_type"}, status=400)
        if self._forward_event is not None:
            result = self._forward_event(event_type, payload, self.last_control_watcher())
            ok = bool(await result) if inspect.isawaitable(result) else bool(result)
        else:
            ok = False
        if ok:
            self._forwarded_events += 1
            return web.json_response({"ok": True})
        return web.json_response({"ok": False, "error": "gateway_unavailable"}, status=503)

    async def _handle_shutdown(self, request: web.Request) -> web.Response:
        if self._stop_callback is None:
            return web.json_response({"ok": False, "error": "shutdown_not_configured"}, status=503)
        # Respond 200 first, then run stop_event.set() on the next loop turn so the
        # HTTP response flushes before main run() begins graceful session close.
        asyncio.get_running_loop().call_soon(self._stop_callback)
        self._shutdown_requests += 1
        return web.json_response({"ok": True, "stopping": True})

    async def start(self) -> None:
        app = web.Application(client_max_size=32 * 1024, middlewares=[_companion_auth_middleware])
        app["bridge"] = self
        app.router.add_get("/poll", self._handle_poll)
        app.router.add_post("/events", self._handle_event_post)
        app.router.add_post("/shutdown", self._handle_shutdown)
        self._runner = web.AppRunner(app)
        await self._runner.setup()
        # Bind strictly to IPv4 loopback; never 0.0.0.0 or a LAN address.
        site = web.TCPSite(self._runner, "127.0.0.1", self.requested_port)
        await site.start()
        addresses = self._runner.addresses
        self.port = int(addresses[0][1])
        self._running = True
        self._write_discovery_file()

    def _write_discovery_file(self) -> None:
        payload = {
            "version": 1,
            "host": "127.0.0.1",
            "port": self.port,
            "token": self.token,
            "session_id": self.session_id,
            "pid": os.getpid(),
        }
        tmp_path = self.discovery_path + f".tmp.{os.getpid()}"
        try:
            with open(tmp_path, "w", encoding="utf-8") as handle:
                json.dump(payload, handle)
            if os.name != "nt":
                os.chmod(tmp_path, 0o600)
            os.replace(tmp_path, self.discovery_path)
            if os.name != "nt":
                os.chmod(self.discovery_path, 0o600)
        finally:
            if os.path.exists(tmp_path):
                try:
                    os.unlink(tmp_path)
                except OSError:
                    pass

    def enqueue_control(
        self, watcher_id: str, command: str, args: dict[str, Any], client_seq: int | None = None
    ) -> bool:
        if not self._running or command not in COMPANION_COMMANDS or not isinstance(args, dict) or not watcher_id:
            return False
        inner = json.dumps(
            {"v": ENVELOPE_VERSION, "type": command, "payload": args},
            ensure_ascii=False, allow_nan=False, separators=(",", ":"),
        )
        if len(inner.encode("utf-8")) > COMPANION_MAX_INNER_BYTES:
            return False
        if command == "move":
            # Coalesce unpolled stick vectors from the same phone.
            kept = [item for item in self._queue if not (item["from"] == watcher_id and item["type"] == "move")]
            self._queue = collections.deque(kept)
        while len(self._queue) >= self._queue_max:
            self._queue.popleft()
        self._seq += 1
        item: dict[str, Any] = {"seq": self._seq, "from": watcher_id, "type": command, "raw": inner}
        if client_seq is not None:
            item["client_seq"] = client_seq
        self._queue.append(item)
        self._last_control_watcher = (watcher_id, time.monotonic())
        self._event.set()
        return True

    def drop_watcher(self, watcher_id: str) -> None:
        self._queue = collections.deque(item for item in self._queue if item["from"] != watcher_id)

    def last_control_watcher(self) -> str | None:
        if self._last_control_watcher is None:
            return None
        wid, ts = self._last_control_watcher
        return wid if time.monotonic() - ts <= 30.0 else None

    async def stop(self) -> None:
        self._running = False
        self._event.set()
        if self._runner is not None:
            await self._runner.cleanup()
            self._runner = None
        try:
            with open(self.discovery_path, "r", encoding="utf-8") as handle:
                current = json.load(handle)
            if isinstance(current, dict) and current.get("token") == self.token:
                os.unlink(self.discovery_path)
        except (OSError, ValueError):
            pass


class StreamSidecar:
    def __init__(self, args: argparse.Namespace):
        self.args = args
        self.preset = args.preset
        self.watcher_presets: dict[str, str] = {}
        self.watcher_modes: dict[str, str] = {}
        self.watcher_viewports: dict[str, tuple[int, int]] = {}
        self._heartbeat_interval = DEFAULT_HEARTBEAT_INTERVAL
        self._last_ping_at = 0.0
        self.ice_servers: list[dict[str, Any]] = []
        self.session_id: str = ""
        self.publisher_token: str = ""
        self.ws: Any = None
        self.peers: dict[str, PeerSession] = {}
        self.stop_event = asyncio.Event()
        self.watchers_seen = 0
        self.last_stats: dict[str, Any] = {}
        width, height, fps = resolve_preset(args.preset, args.size, args.fps)
        source = args.source or _default_source()
        self.capture = CaptureSpec(
            source=source, width=width, height=height, fps=fps,
            display=args.display or os.environ.get("DISPLAY", ":0"),
            x=args.x, y=args.y, window_title=args.window_title or "", window_handle=args.window_hwnd or "", ffmpeg=args.ffmpeg,
        )
        self.audio_uplink_device = args.audio_uplink_device or ""
        self.audio_spec: AudioSpec | None = None
        if args.audio != "none":
            try:
                self.audio_spec = AudioSpec(source=args.audio, device=args.audio_device or "", ffmpeg=args.ffmpeg)
                build_audio_capture_command(self.audio_spec)  # validate early
            except ValueError as exc:
                raise SystemExit(f"error: {exc}") from exc
        self.api_base = args.api_base.rstrip("/")
        self._closed_remotely = False
        self.loopback: CompanionLoopbackBridge | None = None
        self.control_forwarded_count = 0

    # -- output -----------------------------------------------------------

    def emit(self, event: str, **fields: Any) -> None:
        line = json.dumps({"event": event, **fields}, ensure_ascii=False, separators=(",", ":"))
        print(line, flush=True)

    # -- gateway HTTP -----------------------------------------------------

    async def _http(self, session: aiohttp.ClientSession, method: str, path: str, headers: dict[str, str]) -> dict[str, Any]:
        url = self.api_base + path
        async with session.request(method, url, headers={"Accept": "application/json", **headers}) as response:
            text = await response.text()
            if response.status >= 400:
                raise GatewayError(f"{method} {path} -> HTTP {response.status}: {text[:300]}")
            return json.loads(text) if text else {}

    async def create_session(self, http: aiohttp.ClientSession) -> None:
        if self.args.room_code and self.args.room_password:
            body = {
                "room_code": self.args.room_code,
                "password": self.args.room_password,
                "quality_preset": self.args.preset,
                "allow_control": bool(self.args.allow_control),
            }
            async with http.post(
                self.api_base + "/api/v1/stream/public-sessions",
                headers={"Accept": "application/json"},
                json=body,
            ) as response:
                text = await response.text()
                if response.status >= 400:
                    raise GatewayError(f"create public session -> HTTP {response.status}: {text[:300]}")
                created = json.loads(text)
            self.session_id = str(created["id"])
            self.publisher_token = str(created["publisher_token"])
            self.ws_url = _signaling_url(created, self.api_base)
            return
        body = {
            "quality_preset": self.args.preset,
            "max_watchers": self.args.max_watchers,
            "allow_control": bool(self.args.allow_control),
        }
        async with http.post(
            self.api_base + "/api/v1/stream/sessions",
            headers={"Accept": "application/json", "X-API-Key": self.args.owner_key},
            json=body,
        ) as response:
            text = await response.text()
            if response.status >= 400:
                raise GatewayError(f"create session -> HTTP {response.status}: {text[:300]}")
            created = json.loads(text)
        self.session_id = created["id"]
        self.publisher_token = created["publisher_token"]
        self.ws_url = _signaling_url(created, self.api_base)

    async def issue_watch_link(self, http: aiohttp.ClientSession) -> dict[str, Any]:
        ticket = await self._http(
            http, "POST", f"/api/v1/stream/sessions/{urllib.parse.quote(self.session_id)}/view-tickets",
            {"X-InRealm-Stream-Publisher": self.publisher_token},
        )
        return ticket

    async def close_session(self, http: aiohttp.ClientSession, revoke_viewers: bool = False) -> None:
        if not self.session_id:
            return
        headers = {"X-InRealm-Stream-Publisher": self.publisher_token}
        try:
            if revoke_viewers:
                await self._http(http, "POST", f"/api/v1/stream/sessions/{self.session_id}/revoke-viewers", headers)
            await self._http(http, "POST", f"/api/v1/stream/sessions/{self.session_id}/close", headers)
            self.emit("session_closed", session_id=self.session_id)
        except Exception as exc:
            self.emit("session_close_error", error=str(exc))

    # -- signaling --------------------------------------------------------

    async def send(self, frame: dict[str, Any]) -> None:
        ws = self.ws
        if ws is None or ws.closed:
            return
        await ws.send_str(json.dumps(frame, separators=(",", ":")))

    async def _forward_companion_event(self, event_type: str, data: dict[str, Any], target: str | None) -> bool:
        if self.ws is None or self.ws.closed or not self.session_id:
            return False
        payload: dict[str, Any] = {"event_type": event_type, "data": data}
        if target:
            payload["to"] = target
        try:
            await self.send({"v": ENVELOPE_VERSION, "type": "control_event", "payload": payload})
            return True
        except Exception as exc:
            self.emit("companion_event_error", error=str(exc))
            return False

    async def start_peer(self, watcher_id: str) -> None:
        old = self.peers.pop(watcher_id, None)
        if old is not None:
            await old.stop()
        peer = PeerSession(self, watcher_id)
        self.peers[watcher_id] = peer
        self.watchers_seen += 1
        preset = self.watcher_presets.get(watcher_id, self.preset)
        width, height, fps = resolve_preset(preset, self.args.size, self.args.fps)
        self.emit("watcher_connected", watcher_id=watcher_id, preset=preset,
                  size=f"{width}x{height}@{fps}")
        try:
            await peer.start()
            await self.send({
                "v": ENVELOPE_VERSION, "type": "control_event",
                "payload": {
                    "to": watcher_id,
                    "event_type": "media_capabilities",
                    "data": {
                        "audio_downlink": peer.audio_track is not None,
                        "audio_uplink": peer.audio_uplink_sink is not None,
                    },
                },
            })
        except Exception as exc:
            self.emit("peer_error", watcher_id=watcher_id, error=str(exc))
            self.peers.pop(watcher_id, None)
            await peer.stop()

    async def handle_frame(self, frame: dict[str, Any]) -> None:
        if frame.get("v") != ENVELOPE_VERSION:
            return
        message_type = frame.get("type")
        payload = frame.get("payload") or {}
        if message_type == "hello_ok":
            self.ice_servers = payload.get("ice_servers") or []
            hb = payload.get("heartbeat_seconds")
            if isinstance(hb, (int, float)) and not isinstance(hb, bool) and hb > 0:
                self._heartbeat_interval = max(5.0, min(30.0, float(hb) * 0.75))
            self._last_ping_at = time.monotonic()
            self.emit("publisher_ready", session_id=self.session_id, status=payload.get("status"))
            return
        if message_type in {"error", "pong"}:
            if message_type == "error":
                self.emit("gateway_error", code=payload.get("code"), message=payload.get("message"))
            return
        if message_type == "session_ended":
            self._closed_remotely = True
            self.emit("session_ended", reason=payload.get("reason"))
            self.stop_event.set()
            return
        if message_type == "watcher_joined":
            await self.start_peer(str(payload.get("watcher_id", "")))
            return
        if message_type == "watcher_left":
            watcher_id = str(payload.get("watcher_id", ""))
            self.watcher_presets.pop(watcher_id, None)
            self.watcher_modes.pop(watcher_id, None)
            self.watcher_viewports.pop(watcher_id, None)
            if self.loopback is not None:
                self.loopback.drop_watcher(watcher_id)
            peer = self.peers.pop(watcher_id, None)
            if peer is not None:
                stats = await peer.emit_stats()
                self.last_stats[watcher_id] = stats
                await peer.stop()
            if not self.peers and self.loopback is not None:
                self.loopback.enqueue_control(watcher_id, "reset_viewport", {}, None)
            self.emit("watcher_left", watcher_id=watcher_id)
            if self.args.exit_on_watcher_leave and self.watchers_seen > 0 and not self.peers:
                self.stop_event.set()
            return
        if message_type == "answer":
            peer = self.peers.get(str(payload.get("from", "")))
            if peer is not None:
                await peer.handle_answer(str(payload.get("sdp", "")))
                self.emit("answer_applied", watcher_id=peer.watcher_id)
            return
        if message_type == "ice":
            peer = self.peers.get(str(payload.get("from", "")))
            if peer is not None:
                await peer.handle_remote_candidate(payload.get("candidate"))
            return
        if message_type == "bye":
            watcher_id = str(payload.get("from", ""))
            self.watcher_presets.pop(watcher_id, None)
            self.watcher_modes.pop(watcher_id, None)
            self.watcher_viewports.pop(watcher_id, None)
            peer = self.peers.pop(watcher_id, None)
            if peer is not None:
                await peer.stop()
                self.emit("watcher_bye", watcher_id=watcher_id)
            if not self.peers and self.loopback is not None:
                self.loopback.enqueue_control(watcher_id, "reset_viewport", {}, None)
            return
        if message_type == "control":
            # Gateway already validated command type, per-command permission and
            # rate limits; re-check the local allowlist before loopback dispatch.
            command = payload.get("command")
            args = payload.get("args")
            watcher_id = str(payload.get("from", ""))
            seq = payload.get("seq")
            client_seq = seq if isinstance(seq, int) and not isinstance(seq, bool) else None
            if self.loopback is not None and isinstance(command, str) and command in COMPANION_COMMANDS and isinstance(args, dict):
                forwarded_args = args
                if command == "tap_pick" and isinstance(args.get("u"), (int, float)) and isinstance(args.get("v"), (int, float)):
                    peer = self.peers.get(watcher_id)
                    if peer is not None and peer.track.spec.source == "gdigrab":
                        crop = compute_gdigrab_crop(peer.track.spec.window_handle, peer.track.spec.width, peer.track.spec.height)
                        if crop is not None:
                            offset_x, _offset_y, crop_w, _crop_h, cw, _ch = crop
                            u_full = (offset_x + float(args["u"]) * crop_w) / float(cw)
                            forwarded_args = {**args, "u": max(0.0, min(1.0, u_full))}
                if self.loopback.enqueue_control(watcher_id, command, forwarded_args, client_seq):
                    self.control_forwarded_count += 1
            return
        if message_type == "set_quality":
            watcher_id = str(payload.get("from", ""))
            preset = str(payload.get("preset", ""))
            applied = bool(watcher_id) and preset in PRESETS
            if applied:
                # Quality is per watcher: changing A's preset never alters B's
                # capture resolution, bitrate or peer session.
                self.watcher_presets[watcher_id] = preset
            peer = self.peers.get(watcher_id)
            if peer is not None and applied:
                # Re-negotiate only this watcher's peer at its new preset.
                await self.start_peer(watcher_id)
            await self.send({
                "v": ENVELOPE_VERSION, "type": "set_quality_result",
                "payload": {"to": watcher_id, "preset": preset, "applied": applied},
            })
            self.emit("quality_changed", watcher_id=watcher_id, preset=preset, applied=applied)
            return
        if message_type == "set_mode":
            watcher_id = str(payload.get("from", ""))
            mode = str(payload.get("mode", ""))
            applied = bool(watcher_id) and mode in STREAM_VIEW_MODES
            if applied:
                self.watcher_modes[watcher_id] = mode
                peer = self.peers.get(watcher_id)
                if peer is not None:
                    peer.set_mode(mode)
                # Media mode is owned by the Sidecar; it must not be treated as a
                # Viewer gameplay command.
            await self.send({
                "v": ENVELOPE_VERSION, "type": "set_mode_result",
                "payload": {"to": watcher_id, "mode": mode, "applied": applied},
            })
            self.emit("mode_changed", watcher_id=watcher_id, mode=mode, applied=applied)
            return
        if message_type == "set_viewport":
            watcher_id = str(payload.get("from", ""))
            width = payload.get("width")
            height = payload.get("height")
            valid_ints = (
                isinstance(width, int) and not isinstance(width, bool)
                and isinstance(height, int) and not isinstance(height, bool)
                and 320 <= width <= 1920 and 180 <= height <= 1920
                and width % 2 == 0 and height % 2 == 0
            )
            applied = bool(watcher_id) and valid_ints
            native_viewer_queued = False
            if applied:
                self.watcher_viewports[watcher_id] = (width, height)
                if self.loopback is not None:
                    native_viewer_queued = self.loopback.enqueue_control(
                        watcher_id, "set_viewport",
                        {"width": width, "height": height, "portrait": height > width}, None,
                    )
                peer = self.peers.get(watcher_id)
                if peer is not None:
                    applied = peer.set_viewport(width, height) and applied
            await self.send({
                "v": ENVELOPE_VERSION, "type": "set_viewport_result",
                "payload": {
                    "to": watcher_id, "width": width, "height": height,
                    "applied": applied, "native_viewer_queued": native_viewer_queued,
                },
            })
            self.emit(
                "viewport_changed",
                watcher_id=watcher_id,
                width=width,
                height=height,
                orientation=("portrait" if height > width else "landscape"),
                capture_mode=("center_crop" if height > width else "full_window"),
                applied=applied,
            )

    # -- main loop --------------------------------------------------------

    async def maybe_heartbeat(self, now: float | None = None) -> bool:
        """Send an application ping so backend publisher presence TTL refreshes."""
        now = time.monotonic() if now is None else now
        if self._last_ping_at and now - self._last_ping_at < self._heartbeat_interval:
            return False
        self._last_ping_at = now
        await self.send({"v": ENVELOPE_VERSION, "type": "ping", "payload": {}})
        return True

    async def run(self) -> int:
        timeout = aiohttp.ClientTimeout(total=20)
        async with aiohttp.ClientSession(timeout=timeout) as http:
            try:
                await self.create_session(http)
                if self.args.room_code and self.args.room_password:
                    ticket = {
                        "watch_url": f"https://inrealm2-web.onrender.com/watch/#r={self.args.room_code}",
                        "expires_at": "",
                    }
                else:
                    ticket = await self.issue_watch_link(http)
            except Exception as exc:
                self.emit("fatal", error=str(exc))
                return 1

            companion_info: dict[str, Any] = {"enabled": False}
            if self.args.allow_control or self.args.enable_companion_bridge:
                token = self.args.companion_token or secrets.token_urlsafe(24)
                self.loopback = CompanionLoopbackBridge(
                    port=self.args.companion_port, token=token, session_id=self.session_id,
                    forward_event=self._forward_companion_event,
                    discovery_file=self.args.companion_discovery_file,
                    stop_callback=self.stop_event.set,
                )
                try:
                    await self.loopback.start()
                except Exception as exc:
                    self.emit("fatal", error=f"companion loopback bind failed: {exc}")
                    await self.close_session(http, revoke_viewers=True)
                    self.loopback = None
                    return 1
                companion_info = {
                    "enabled": True, "host": "127.0.0.1", "port": self.loopback.port,
                    "discovery_file": self.loopback.discovery_path,
                }

            self.emit(
                "ready", session_id=self.session_id, watch_url=ticket["watch_url"],
                ticket_expires_at=ticket["expires_at"], preset=self.preset,
                capture={"source": self.capture.source, "width": self.capture.width,
                         "height": self.capture.height, "fps": self.capture.fps},
                audio=None if self.audio_spec is None else {"source": self.audio_spec.source},
                companion=companion_info,
            )
            if self.args.ready_file:
                with open(self.args.ready_file, "w", encoding="utf-8") as handle:
                    json.dump({
                        "session_id": self.session_id, "watch_url": ticket["watch_url"],
                        "companion": companion_info,
                    }, handle)

            try:
                async with http.ws_connect(self.ws_url, heartbeat=10, max_msg_size=MAX_MESSAGE_BYTES) as ws:
                    self.ws = ws
                    await self.send({
                        "v": ENVELOPE_VERSION, "type": "hello",
                        "payload": {"role": "publisher", "credential": self.publisher_token},
                    })
                    loop = asyncio.get_running_loop()
                    for sig_name in (signal.SIGINT, signal.SIGTERM):
                        try:
                            loop.add_signal_handler(sig_name, self.stop_event.set)
                        except (NotImplementedError, RuntimeError):
                            pass
                    deadline = loop.time() + self.args.duration if self.args.duration else None
                    self._last_ping_at = time.monotonic()
                    while not self.stop_event.is_set():
                        wait_for = 1.0
                        if deadline is not None:
                            remaining = deadline - loop.time()
                            if remaining <= 0:
                                break
                            wait_for = min(wait_for, remaining)
                        try:
                            message = await ws.receive(timeout=wait_for)
                        except asyncio.TimeoutError:
                            await self.maybe_heartbeat()
                            continue
                        if message.type == aiohttp.WSMsgType.TEXT:
                            try:
                                frame = json.loads(message.data)
                            except ValueError:
                                continue
                            await self.handle_frame(frame)
                        elif message.type in {
                            aiohttp.WSMsgType.CLOSE, aiohttp.WSMsgType.CLOSING,
                            aiohttp.WSMsgType.CLOSED, aiohttp.WSMsgType.ERROR,
                        }:
                            self.emit("signaling_closed", code=ws.close_code)
                            if not self._closed_remotely and not self.args.exit_on_watcher_leave:
                                self.emit("signaling_lost", code=ws.close_code)
                            break
            except Exception as exc:
                self.emit("signaling_error", error=str(exc))

            self.ws = None
            if self.loopback is not None:
                await self.loopback.stop()
                self.loopback = None
            for watcher_id in list(self.peers):
                peer = self.peers.pop(watcher_id)
                self.last_stats[watcher_id] = await peer.emit_stats()
                await peer.stop()
            await self.close_session(http, revoke_viewers=not self._closed_remotely)
            self.emit("summary", session_id=self.session_id, watchers_served=self.watchers_seen,
                      control_forwarded=self.control_forwarded_count, stats=self.last_stats)
            return 0


def _default_source() -> str:
    system = platform.system().lower()
    if system == "windows":
        return "gdigrab"
    if system == "linux" and os.environ.get("DISPLAY"):
        return "x11"
    return "lavfi"


def _signaling_url(created: dict[str, Any], api_base: str) -> str:
    parsed = urllib.parse.urlsplit(api_base)
    scheme = "wss" if parsed.scheme == "https" else "ws"
    return f"{scheme}://{parsed.netloc}/api/v1/stream/sessions/{urllib.parse.quote(created['id'])}/signal"


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="InRealm Mobile Web Stream Sidecar (video, optional audio)")
    parser.add_argument("--api-base", default=os.environ.get("INREALM_API_BASE", "http://127.0.0.1:8000"))
    parser.add_argument("--owner-key", default=os.environ.get("INREALM_OWNER_API_KEY", ""))
    parser.add_argument("--room-code", default=os.environ.get("INREALM_ROOM_CODE", ""),
                        help="Permanent room code (svr_...) for zero-key password-protected streaming")
    parser.add_argument("--room-password", default=os.environ.get("INREALM_ROOM_PASSWORD", ""),
                        help="User-chosen password (env INREALM_ROOM_PASSWORD) for zero-key room mode")
    parser.add_argument("--preset", choices=sorted(PRESETS), default="480p24")
    parser.add_argument("--size", default=None, help="Capture size override WxH (even dimensions)")
    parser.add_argument("--fps", type=int, default=None, help="Capture fps override")
    parser.add_argument("--source", choices=["x11", "gdigrab", "lavfi"], default=None)
    parser.add_argument("--display", default=None, help="X11 display for x11grab, e.g. :99.0")
    parser.add_argument("--x", type=int, default=0)
    parser.add_argument("--y", type=int, default=0)
    parser.add_argument("--window-title", default="", help="gdigrab: capture only the window with this title")
    parser.add_argument("--window-hwnd", default="", help="gdigrab: capture only the native Windows window handle (hex or decimal)")
    parser.add_argument("--audio", choices=["none", "lavfi", "pulse", "alsa", "dshow", "loopback"], default="none",
                        help="Optional audio capture source (lavfi is a self-test tone)")
    parser.add_argument("--audio-device", default="", help="Device name for pulse/alsa/dshow audio capture")
    parser.add_argument("--audio-uplink-device", default=os.environ.get("INREALM_AUDIO_UPLINK_DEVICE", ""),
                        help="Optional local playback device for browser microphone uplink; use a virtual cable input")
    parser.add_argument("--ffmpeg", default=os.environ.get("INREALM_FFMPEG", "ffmpeg"))
    parser.add_argument("--check-deps", action="store_true", help="Check runtime deps and exit without creating a session")
    parser.add_argument("--max-watchers", type=int, default=1, choices=[1, 2, 3, 4])
    parser.add_argument("--duration", type=float, default=0.0, help="Auto close the session after N seconds")
    parser.add_argument("--exit-on-watcher-leave", action="store_true")
    parser.add_argument("--ready-file", default=None, help="Write session_id/watch_url JSON when ready")
    parser.add_argument("--allow-control", action="store_true",
                        help="Grant remote mobile gameplay control for this session")
    parser.add_argument("--enable-companion-bridge", action="store_true",
                        help="Enable authenticated 127.0.0.1 Viewer bridge for viewport and chat without granting gameplay control")
    parser.add_argument("--companion-port", type=int, default=int(os.environ.get("INREALM_COMPANION_PORT", "18741")),
                        help="Loopback TCP port for Viewer Companion polling (0 = ephemeral OS-assigned port)")
    parser.add_argument("--companion-token", default=os.environ.get("INREALM_COMPANION_TOKEN", ""),
                        help="Shared ASCII token (>=16 chars) for loopback HTTP auth (default: random per run)")
    parser.add_argument("--companion-discovery-file", default=None,
                        help="Path of 0600 JSON file with loopback port/token for the Viewer (default: tempdir)")
    args = parser.parse_args(argv)
    if not args.owner_key and not (args.room_code and args.room_password) and not args.check_deps:
        parser.error("--owner-key/INREALM_OWNER_API_KEY or --room-code + INREALM_ROOM_PASSWORD is required")
    if not (0 <= args.companion_port <= 65535):
        parser.error("--companion-port must be between 0 and 65535")
    if args.companion_token and (len(args.companion_token) < 16 or not args.companion_token.isascii()):
        parser.error("--companion-token must be ASCII and at least 16 characters")
    resolve_preset(args.preset, args.size, args.fps)  # validate early
    return args


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if getattr(args, "check_deps", False):
        status = collect_dependency_status(args.ffmpeg)
        print(json.dumps(status, separators=(",", ":")), flush=True)
        return 0 if status["ok"] else 2
    return asyncio.run(StreamSidecar(args).run())


if __name__ == "__main__":
    raise SystemExit(main())
