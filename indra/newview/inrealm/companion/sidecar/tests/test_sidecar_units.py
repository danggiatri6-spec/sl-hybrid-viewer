# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Unit tests for the Stream Sidecar helpers (no network or display needed)."""
from __future__ import annotations

import os
import sys
import json
import unittest
import pathlib
import subprocess
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import inrealm_stream_sidecar as sidecar  # noqa: E402


class CapturePlanningTests(unittest.TestCase):
    def test_companion_bridge_can_be_enabled_without_gameplay_permission(self) -> None:
        args = sidecar.parse_args([
            "--api-base", "https://api.example.test", "--owner-key", "k" * 24,
            "--enable-companion-bridge",
        ])
        self.assertTrue(args.enable_companion_bridge)
        self.assertFalse(args.allow_control)

    def test_dependency_preflight_does_not_require_owner_api_key(self) -> None:
        with patch.dict(os.environ, {"INREALM_OWNER_API_KEY": ""}):
            args = sidecar.parse_args(["--check-deps", "--ffmpeg", "ffmpeg"])
        self.assertTrue(args.check_deps)
        self.assertEqual(args.owner_key, "")

        with patch.dict(os.environ, {"INREALM_OWNER_API_KEY": ""}):
            with self.assertRaises(SystemExit):
                sidecar.parse_args(["--source", "lavfi"])

    def test_resolve_preset_defaults_and_overrides(self) -> None:
        self.assertEqual(sidecar.resolve_preset("480p24", None, None), (854, 480, 24))
        self.assertEqual(sidecar.resolve_preset("720p30", None, None), (1280, 720, 30))
        self.assertEqual(sidecar.resolve_preset("480p24", "640x360", 12), (640, 360, 12))
        with self.assertRaises(ValueError):
            sidecar.resolve_preset("480p24", "641x360", None)
        with self.assertRaises(ValueError):
            sidecar.resolve_preset("480p24", "wide", None)
        with self.assertRaises(ValueError):
            sidecar.resolve_preset("480p24", None, 0)

    def test_x11_command_uses_local_display_and_raw_output(self) -> None:
        spec = sidecar.CaptureSpec(source="x11", width=640, height=360, fps=12, display=":99.0", x=10, y=20)
        command = sidecar.build_capture_command(spec)
        self.assertEqual(command[0], "ffmpeg")
        self.assertIn("x11grab", command)
        self.assertIn(":99.0+10,20", command)
        self.assertIn("640x360", command)
        self.assertEqual(command[-1], "pipe:1")
        self.assertIn("rawvideo", command)
        self.assertIn("yuv420p", command)
        # Never binds a port or asks ffmpeg to listen.
        self.assertNotIn("-listen", command)

    def test_gdigrab_can_target_a_window_title(self) -> None:
        spec = sidecar.CaptureSpec(source="gdigrab", width=854, height=480, fps=24, window_title="InRealm Viewer")
        command = sidecar.build_capture_command(spec)
        self.assertIn("gdigrab", command)
        self.assertIn("title=InRealm Viewer", command)

    def test_gdigrab_prefers_native_window_handle_over_title(self) -> None:
        spec = sidecar.CaptureSpec(
            source="gdigrab", width=854, height=480, fps=24,
            window_title="Ignored title", window_handle="0x1234",
        )
        command = sidecar.build_capture_command(spec)
        self.assertIn("hwnd=0x1234", command)
        self.assertNotIn("title=Ignored title", command)
        self.assertTrue(any("crop=854:480" in arg for arg in command), command)

    def test_gdigrab_without_window_selector_uses_desktop_only_for_explicit_fallback(self) -> None:
        desktop = sidecar.build_capture_command(sidecar.CaptureSpec(source="gdigrab", width=854, height=480, fps=24))
        self.assertIn("desktop", desktop)

    def test_window_handle_is_rejected_for_non_gdigrab_sources(self) -> None:
        spec = sidecar.CaptureSpec(
            source="lavfi", width=320, height=180, fps=5, window_handle="0x1234"
        )
        with self.assertRaisesRegex(ValueError, "only with the Windows gdigrab"):
            sidecar.build_capture_command(spec)

    def test_portrait_presets_keep_phone_aspect_ratio(self) -> None:
        self.assertEqual(sidecar.resolve_preset("portrait480p24", None, None), (480, 854, 24))
        self.assertEqual(sidecar.resolve_preset("portrait720p30", None, None), (720, 1280, 30))

    def test_lavfi_command_is_a_synthetic_self_test_source(self) -> None:
        command = sidecar.build_capture_command(sidecar.CaptureSpec(source="lavfi", width=320, height=180, fps=5))
        self.assertIn("testsrc2=size=320x180:rate=5", " ".join(command))

    def test_unsupported_source_is_rejected(self) -> None:
        with self.assertRaises(ValueError):
            sidecar.build_capture_command(sidecar.CaptureSpec(source="rtsp", width=640, height=360, fps=12))


class FrameAssemblyTests(unittest.TestCase):
    def test_yuv_frame_assembly_handles_padded_line_stride(self) -> None:
        # 854 wide produces a 864-byte Y line stride in PyAV; the filler must
        # copy row by row instead of assuming tightly packed planes.
        spec = sidecar.CaptureSpec(source="lavfi", width=854, height=480, fps=24)
        track = sidecar.ScreenCaptureTrack(spec)
        w, h = spec.width, spec.height
        # Give each row a distinct value so the test detects accidental
        # contiguous copies that ignore PyAV's padded plane stride.
        y = b"".join(bytes([row % 250 + 1]) * w for row in range(h))
        u = bytes([16]) * (w * h // 4)
        v = bytes([240]) * (w * h // 4)
        frame = track._frame_from_yuv(y + u + v)
        self.assertEqual(frame.width, w)
        self.assertEqual(frame.height, h)
        self.assertEqual(frame.format.name, "yuv420p")
        y_plane = memoryview(frame.planes[0])
        stride = frame.planes[0].line_size
        self.assertGreater(stride, w)
        self.assertEqual(y_plane[0], 1)
        self.assertEqual(y_plane[w - 1], 1)
        self.assertEqual(y_plane[stride], 2)  # second row starts at the padded stride
        self.assertEqual(y_plane[stride * (h - 1)], (h - 1) % 250 + 1)  # last row honors the stride
        u_plane = memoryview(frame.planes[1])
        self.assertEqual(u_plane[0], 16)
        v_plane = memoryview(frame.planes[2])
        self.assertEqual(v_plane[0], 240)
        track.stop()


class AudioCaptureTests(unittest.TestCase):
    def test_audio_commands_emit_48k_stereo_s16le(self) -> None:
        lavfi = sidecar.build_audio_capture_command(sidecar.AudioSpec(source="lavfi"))
        joined = " ".join(lavfi)
        self.assertIn("sine=frequency=440:sample_rate=48000", joined)
        self.assertIn("-ac 2", joined)
        self.assertIn("-ar 48000", joined)
        self.assertEqual(lavfi[-2:], ["s16le", "pipe:1"])
        self.assertIn("pulse", sidecar.build_audio_capture_command(sidecar.AudioSpec(source="pulse")))
        alsa = sidecar.build_audio_capture_command(sidecar.AudioSpec(source="alsa", device="hw:1,0"))
        self.assertIn("hw:1,0", alsa)
        dshow = sidecar.build_audio_capture_command(sidecar.AudioSpec(source="dshow", device="Stereo Mix"))
        self.assertIn("audio=Stereo Mix", dshow)
        with self.assertRaises(ValueError):
            sidecar.build_audio_capture_command(sidecar.AudioSpec(source="dshow"))
        with self.assertRaises(ValueError):
            sidecar.build_audio_capture_command(sidecar.AudioSpec(source="wasapi"))

    def test_audio_track_reads_20ms_frames_from_lavfi(self) -> None:
        import asyncio
        import shutil

        if shutil.which("ffmpeg") is None:
            self.skipTest("ffmpeg not installed")
        track = sidecar.AudioCaptureTrack(sidecar.AudioSpec(source="lavfi"))

        async def read_two() -> list[object]:
            try:
                first = await track.recv()
                second = await track.recv()
                return [first, second]
            finally:
                track.stop()

        frames = asyncio.run(read_two())
        self.assertEqual(frames[0].sample_rate, 48000)
        self.assertEqual(frames[0].samples, 960)
        self.assertEqual(frames[0].format.name, "s16")
        self.assertEqual(frames[0].layout.name, "stereo")
        self.assertEqual(frames[1].pts, 960)
        self.assertGreater(track.frames_read, 0)

    def test_parse_args_audio_defaults_and_validation(self) -> None:
        parsed = sidecar.parse_args(["--owner-key", "k"])
        self.assertEqual(parsed.audio, "none")
        parsed = sidecar.parse_args(["--owner-key", "k", "--audio", "lavfi"])
        self.assertEqual(parsed.audio, "lavfi")
        uplink = sidecar.parse_args(["--owner-key", "k", "--audio-uplink-device", "CABLE Input"])
        self.assertEqual(uplink.audio_uplink_device, "CABLE Input")
        with self.assertRaises(SystemExit):
            sidecar.parse_args(["--owner-key", "k", "--audio", "wasapi"])



class AudioUplinkSinkTests(unittest.TestCase):
    def test_sink_opens_only_the_explicit_virtual_output_device_and_closes_once(self) -> None:
        import types

        class FakeOutputStream:
            def __init__(self, **kwargs):
                self.kwargs = kwargs
                self.started = 0
                self.stopped = 0
                self.closed = 0

            def start(self):
                self.started += 1

            def stop(self):
                self.stopped += 1

            def close(self):
                self.closed += 1

        created: list[FakeOutputStream] = []

        def make_stream(**kwargs):
            s = FakeOutputStream(**kwargs)
            created.append(s)
            return s

        fake_sounddevice = types.SimpleNamespace(RawOutputStream=make_stream)
        with patch("inrealm_stream_sidecar.importlib.import_module", return_value=fake_sounddevice):
            sink = sidecar.AudioUplinkSink("CABLE Input")
        stream = created[0]
        self.assertEqual(stream.kwargs["device"], "CABLE Input")
        self.assertEqual(stream.kwargs["samplerate"], 48000)
        self.assertEqual(stream.kwargs["channels"], 1)
        self.assertEqual(stream.kwargs["dtype"], "int16")
        self.assertEqual(stream.started, 1)
        sink.close()
        sink.close()
        self.assertEqual(stream.stopped, 1)
        self.assertEqual(stream.closed, 1)

    def test_sink_close_waits_for_inflight_worker_thread_write(self) -> None:
        import threading

        started = threading.Event()
        release = threading.Event()
        closed = threading.Event()
        order: list[str] = []

        class FakeArray:
            def tobytes(self) -> bytes:
                return b"pcm"

        class FakeFrame:
            def to_ndarray(self) -> FakeArray:
                return FakeArray()

        class FakeResampler:
            def resample(self, frame):
                return [FakeFrame()]

        class FakeStream:
            def write(self, data: bytes) -> None:
                started.set()
                release.wait(timeout=2)
                order.append("write_finished")

            def stop(self) -> None:
                order.append("stopped")

            def close(self) -> None:
                order.append("closed")
                closed.set()

        sink = sidecar.AudioUplinkSink.__new__(sidecar.AudioUplinkSink)
        sink._stream = FakeStream()
        sink._resampler = FakeResampler()
        sink._closed = False
        sink._lock = threading.Lock()
        writer = threading.Thread(target=sink.write_frame, args=(object(),))
        closer = threading.Thread(target=sink.close)
        writer.start()
        self.assertTrue(started.wait(timeout=1))
        closer.start()
        self.assertFalse(closed.wait(timeout=0.05))
        release.set()
        writer.join(timeout=1)
        closer.join(timeout=1)
        self.assertFalse(writer.is_alive())
        self.assertFalse(closer.is_alive())
        self.assertEqual(order, ["write_finished", "stopped", "closed"])

    def test_sink_rejects_an_implicit_or_empty_device(self) -> None:
        with self.assertRaisesRegex(ValueError, "explicit audio uplink output device"):
            sidecar.AudioUplinkSink(" ")



class AudioUplinkPeerTests(unittest.TestCase):
    def test_remote_microphone_frames_are_forwarded_to_the_configured_sink(self) -> None:
        import asyncio
        import types

        emitted = []

        class FakeTrack:
            kind = "audio"

            def __init__(self):
                self.frames = [object(), object()]
                self.stopped = False

            async def recv(self):
                if self.frames:
                    return self.frames.pop(0)
                raise sidecar.MediaStreamError

            def stop(self):
                self.stopped = True

        class FakeSink:
            def __init__(self):
                self.frames = []

            def write_frame(self, frame):
                self.frames.append(frame)

        async def scenario():
            fake_sidecar = types.SimpleNamespace(
                watcher_presets={}, watcher_modes={}, preset="480p24",
                emit=lambda event, **fields: emitted.append((event, fields)),
            )
            peer = sidecar.PeerSession(fake_sidecar, "watcher-1")
            peer.pc = object()
            peer.audio_uplink_sink = FakeSink()
            peer.mode = "voice_only"
            track = FakeTrack()
            await peer._consume_microphone(track)
            self.assertEqual(len(peer.audio_uplink_sink.frames), 2)
            self.assertTrue(track.stopped)
            peer.mode = "video"
            muted_track = FakeTrack()
            await peer._consume_microphone(muted_track)
            self.assertEqual(len(peer.audio_uplink_sink.frames), 2)
            self.assertTrue(muted_track.stopped)
            peer.pc = None
            peer.audio_uplink_sink = None

        asyncio.run(scenario())


class PeerTeardownTests(unittest.TestCase):
    def test_stop_awaits_microphone_consumer_before_closing_sink(self) -> None:
        import asyncio

        async def scenario() -> list[str]:
            order: list[str] = []

            class FakeSink:
                def close(self) -> None:
                    order.append("sink_closed")

            class FakePeerConnection:
                async def close(self) -> None:
                    order.append("peer_closed")

            fake_sidecar = type("FakeSidecar", (), {
                "watcher_presets": {}, "watcher_modes": {}, "preset": "480p24",
                "emit": lambda self, *args, **kwargs: None,
            })()
            peer = sidecar.PeerSession(fake_sidecar, "watcher-stop")
            peer.pc = FakePeerConnection()
            peer.audio_uplink_sink = FakeSink()

            async def consume_until_cancelled() -> None:
                try:
                    await asyncio.Event().wait()
                finally:
                    order.append("uplink_stopped")

            peer.audio_uplink_task = asyncio.create_task(consume_until_cancelled())
            await asyncio.sleep(0)
            await peer.stop()
            return order

        order = asyncio.run(scenario())
        self.assertEqual(order, ["uplink_stopped", "sink_closed", "peer_closed"])


class GatewayHelperTests(unittest.TestCase):
    def test_signaling_url_maps_http_schemes(self) -> None:
        created = {"id": "ss_abc"}
        self.assertEqual(
            sidecar._signaling_url(created, "http://127.0.0.1:8000"),
            "ws://127.0.0.1:8000/api/v1/stream/sessions/ss_abc/signal",
        )
        self.assertEqual(
            sidecar._signaling_url(created, "https://api.inrealm.cc"),
            "wss://api.inrealm.cc/api/v1/stream/sessions/ss_abc/signal",
        )

    def test_ice_servers_convert_to_aiortc_objects(self) -> None:
        servers = sidecar._ice_server_objects([
            {"urls": "stun:stun.example:3478"},
            {"urls": ["turns:turn.example:5349"], "username": "u", "credential": "c"},
            {"urls": []},
        ])
        self.assertEqual(len(servers), 2)
        self.assertEqual(servers[0].urls, ["stun:stun.example:3478"])
        self.assertEqual(servers[1].username, "u")
        self.assertEqual(servers[1].credential, "c")
        self.assertEqual(sidecar._ice_server_objects([]), [])

    def test_presets_match_companion_quality_values(self) -> None:
        self.assertEqual(
            set(sidecar.PRESETS),
            {"480p24", "540p30", "720p30", "portrait480p24", "portrait720p30"},
        )

    def test_parse_args_requires_owner_key(self) -> None:
        previous = os.environ.pop("INREALM_OWNER_API_KEY", None)
        try:
            with self.assertRaises(SystemExit):
                sidecar.parse_args(["--api-base", "http://127.0.0.1:8000"])
        finally:
            if previous is not None:
                os.environ["INREALM_OWNER_API_KEY"] = previous
        parsed = sidecar.parse_args(["--owner-key", "k", "--preset", "540p30", "--size", "640x360", "--fps", "12"])
        self.assertEqual(parsed.preset, "540p30")
        self.assertEqual(parsed.size, "640x360")


class PerWatcherQualityTests(unittest.TestCase):
    def test_quality_change_is_isolated_per_watcher(self) -> None:
        import asyncio

        args = sidecar.parse_args([
            "--owner-key", "k", "--preset", "540p30", "--source", "lavfi", "--max-watchers", "3",
        ])
        sc = sidecar.StreamSidecar(args)

        class DummyWS:
            closed = False

            def __init__(self) -> None:
                self.sent = []

            async def send_str(self, text: str) -> None:
                self.sent.append(sidecar.json.loads(text))

        ws = DummyWS()
        sc.ws = ws

        async def scenario() -> None:
            try:
                # Watcher A joins at default 540p30, then A switches to 720p30.
                await sc.handle_frame({"v": 1, "type": "watcher_joined", "payload": {"watcher_id": "wA"}})
                peer_a_default = sc.peers["wA"]
                await sc.handle_frame({"v": 1, "type": "set_quality", "payload": {"from": "wA", "preset": "720p30"}})
                peer_a = sc.peers["wA"]
                self.assertIsNot(peer_a, peer_a_default)
                self.assertEqual(peer_a.preset, "720p30")
                self.assertEqual((peer_a.track.spec.width, peer_a.track.spec.height), (1280, 720))

                # Watcher B joins and explicitly chooses 480p24; A must be untouched.
                await sc.handle_frame({"v": 1, "type": "watcher_joined", "payload": {"watcher_id": "wB"}})
                peer_b = sc.peers["wB"]
                await sc.handle_frame({"v": 1, "type": "set_quality", "payload": {"from": "wB", "preset": "480p24"}})
                self.assertIs(sc.peers["wA"], peer_a)
                self.assertEqual(sc.peers["wB"].preset, "480p24")
                self.assertEqual((sc.peers["wB"].track.spec.width, sc.peers["wB"].track.spec.height), (854, 480))
                self.assertEqual(sc.preset, "540p30")  # default preset itself unchanged

                # New watcher C inherits the default, not B's last choice.
                await sc.handle_frame({"v": 1, "type": "watcher_joined", "payload": {"watcher_id": "wC"}})
                self.assertEqual(sc.peers["wC"].preset, "540p30")

                # Invalid preset for B is rejected and B's peer is not restarted.
                peer_b_after = sc.peers["wB"]
                await sc.handle_frame({"v": 1, "type": "set_quality", "payload": {"from": "wB", "preset": "8k60"}})
                self.assertIs(sc.peers["wB"], peer_b_after)
                results = [f for f in ws.sent if f["type"] == "set_quality_result"]
                self.assertEqual(results[-1]["payload"], {"to": "wB", "preset": "8k60", "applied": False})
                # Results are addressed to the requesting watcher.
                self.assertEqual(results[0]["payload"]["to"], "wA")
            finally:
                for peer in list(sc.peers.values()):
                    await peer.stop()
                sc.peers.clear()

        asyncio.run(scenario())

    def test_audio_track_pause_resume_preserves_track_and_monotonic_pts(self) -> None:
        track = sidecar.AudioCaptureTrack(sidecar.AudioSpec(source="lavfi"))
        track._frame_index = 9600
        generation = track._capture_generation
        track.pause()
        self.assertTrue(track.paused)
        self.assertEqual(track._capture_generation, generation + 1)
        track.resume()
        self.assertFalse(track.paused)
        self.assertEqual(track._frame_index, 9600)
        track.stop()

    def test_video_track_pause_resume_preserves_monotonic_pts(self) -> None:
        track = sidecar.ScreenCaptureTrack(
            sidecar.CaptureSpec(source="lavfi", width=320, height=180, fps=5)
        )
        track._frame_index = 25
        generation = track._capture_generation
        track.pause()
        self.assertTrue(track.paused)
        # Pause invalidates a recv() that may still be blocked on the old
        # FFmpeg pipe; otherwise a fast resume can turn that EOF into a
        # terminal MediaStreamError.
        self.assertEqual(track._capture_generation, generation + 1)
        track.resume()
        self.assertFalse(track.paused)
        self.assertEqual(track._frame_index, 25)
        track.stop()

    def test_video_track_viewport_reconfigures_capture_without_replacing_track(self) -> None:
        track = sidecar.ScreenCaptureTrack(
            sidecar.CaptureSpec(source="lavfi", width=320, height=180, fps=5)
        )
        generation = track._capture_generation
        self.assertTrue(track.set_viewport(540, 960))
        self.assertTrue(track.set_viewport(320, 180))
        self.assertFalse(track.set_viewport(320, 178))
        self.assertFalse(track.set_viewport(320, 181))
        self.assertTrue(track.set_viewport(540, 960))
        self.assertEqual((track.spec.width, track.spec.height), (540, 960))
        self.assertEqual(track._capture_generation, generation + 3)
        self.assertTrue(any("crop=540:960" in arg for arg in track.command), track.command)
        track.stop()

    def test_set_mode_pauses_and_resumes_existing_peer_without_reconnect(self) -> None:
        import asyncio
        import unittest.mock as mock

        class FakeWebSocket:
            closed = False

            def __init__(self) -> None:
                self.sent: list[dict] = []

            async def send_json(self, frame: dict) -> None:
                self.sent.append(frame)

            async def send_str(self, text: str) -> None:
                self.sent.append(sidecar.json.loads(text))

        class FakeTrack:
            def __init__(self) -> None:
                self.paused = False

            def pause(self) -> None:
                self.paused = True

            def resume(self) -> None:
                self.paused = False

        class FakePeer:
            def __init__(self, sc: sidecar.StreamSidecar, watcher_id: str) -> None:
                self.watcher_id = watcher_id
                self.mode = sc.watcher_modes.get(watcher_id, "video")
                self.track = FakeTrack()
                self.audio_track = FakeTrack()
                self.audio_uplink_sink = None
                self.viewport = None

            async def start(self) -> None:
                pass

            async def stop(self) -> None:
                pass

            async def emit_stats(self) -> dict:
                return {}

            def set_viewport(self, width: int, height: int) -> bool:
                self.viewport = (width, height)
                return True

            def set_mode(self, mode: str) -> bool:
                if mode not in sidecar.STREAM_VIEW_MODES:
                    return False
                self.mode = mode
                if mode == "video":
                    self.track.resume()
                else:
                    self.track.pause()
                if mode == "text_only":
                    self.audio_track.pause()
                else:
                    self.audio_track.resume()
                return True

        class FakeLoopback:
            def __init__(self) -> None:
                self.controls: list[tuple[str, str, dict]] = []

            def enqueue_control(self, watcher_id: str, command: str, args: dict, seq: int | None) -> bool:
                self.controls.append((watcher_id, command, args))
                return True

            def drop_watcher(self, watcher_id: str) -> None:
                pass

        async def scenario() -> None:
            args = sidecar.parse_args(["--api-base", "https://api.example.test", "--owner-key", "k" * 24])
            sc = sidecar.StreamSidecar(args)
            ws = FakeWebSocket()
            sc.ws = ws
            fake_loopback = FakeLoopback()
            sc.loopback = fake_loopback
            with mock.patch.object(sidecar, "PeerSession", FakePeer):
                await sc.handle_frame({"v": 1, "type": "watcher_joined", "payload": {"watcher_id": "wA"}})
                peer_a = sc.peers["wA"]
                capabilities = [frame for frame in ws.sent if frame["type"] == "control_event"]
                self.assertEqual(capabilities[-1]["payload"]["event_type"], "media_capabilities")
                self.assertTrue(capabilities[-1]["payload"]["data"]["audio_downlink"])
                self.assertFalse(capabilities[-1]["payload"]["data"]["audio_uplink"])
                await sc.handle_frame({"v": 1, "type": "set_mode", "payload": {"from": "wA", "mode": "voice_only"}})
                self.assertIs(sc.peers["wA"], peer_a)
                self.assertEqual(peer_a.mode, "voice_only")
                self.assertTrue(peer_a.track.paused)
                self.assertFalse(peer_a.audio_track.paused)
                await sc.handle_frame({"v": 1, "type": "set_mode", "payload": {"from": "wA", "mode": "text_only"}})
                self.assertIs(sc.peers["wA"], peer_a)
                self.assertEqual(peer_a.mode, "text_only")
                self.assertTrue(peer_a.track.paused)
                self.assertTrue(peer_a.audio_track.paused)
                await sc.handle_frame({"v": 1, "type": "set_mode", "payload": {"from": "wA", "mode": "video"}})
                self.assertIs(sc.peers["wA"], peer_a)
                self.assertEqual(peer_a.mode, "video")
                self.assertFalse(peer_a.track.paused)
                self.assertFalse(peer_a.audio_track.paused)
                await sc.handle_frame({"v": 1, "type": "set_mode", "payload": {"from": "wA", "mode": "invalid"}})
                self.assertEqual(peer_a.mode, "video")
                results = [f for f in ws.sent if f["type"] == "set_mode_result"]
                self.assertEqual(results[-1]["payload"], {"to": "wA", "mode": "invalid", "applied": False})

                await sc.handle_frame({"v": 1, "type": "set_viewport", "payload": {"from": "wA", "width": 540, "height": 960}})
                vp_results = [f for f in ws.sent if f["type"] == "set_viewport_result"]
                self.assertEqual(
                    vp_results[-1]["payload"],
                    {
                        "to": "wA", "width": 540, "height": 960,
                        "applied": True, "native_viewer_queued": True,
                    },
                )
                self.assertEqual(sc.watcher_viewports["wA"], (540, 960))
                self.assertIs(sc.peers["wA"], peer_a)
                await sc.handle_frame({"v": 1, "type": "set_viewport", "payload": {"from": "wA", "width": 320, "height": 180}})
                self.assertEqual(sc.watcher_viewports["wA"], (320, 180))
                self.assertEqual(peer_a.viewport, (320, 180))
                await sc.handle_frame({"v": 1, "type": "set_viewport", "payload": {"from": "wA", "width": 540, "height": 960}})
                self.assertEqual(peer_a.viewport, (540, 960))
                self.assertEqual(
                    fake_loopback.controls[-1],
                    ("wA", "set_viewport", {"width": 540, "height": 960, "portrait": True}),
                )
                self.assertTrue(all(command != "set_mode" for _, command, _ in fake_loopback.controls))
                await sc.handle_frame({"v": 1, "type": "watcher_left", "payload": {"watcher_id": "wA"}})
                self.assertNotIn("wA", sc.peers)
                self.assertEqual(fake_loopback.controls[-1], ("wA", "reset_viewport", {}))

        asyncio.run(scenario())


class StderrDrainTests(unittest.TestCase):
    def test_drain_prevents_stderr_pipe_deadlock(self) -> None:
        import subprocess

        line_count = 20000
        proc = subprocess.Popen(
            [sys.executable, "-u", "-c",
             f"import sys\nfor i in range({line_count}): sys.stderr.write('ffmpeg-warning-%06d-' % i + 'x'*400 + '\\n')\n"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        drain = sidecar.StderrDrain(proc.stderr)
        drain.start()
        self.assertEqual(proc.wait(timeout=15), 0)
        drain.join(3.0)
        proc.stdout.close()
        proc.stderr.close()
        self.assertEqual(drain.lines_read, line_count)
        self.assertLessEqual(len(drain.tail()), 50)

    def test_video_frames_still_flow_during_heavy_stderr_output(self) -> None:
        import asyncio
        import stat
        import tempfile

        if sys.platform == "win32":
            self.skipTest("POSIX shebang fake-FFmpeg executable is not runnable by CreateProcess on Windows")
        spec = sidecar.CaptureSpec(source="lavfi", width=64, height=48, fps=30)
        frame_size = spec.width * spec.height * 3 // 2
        with tempfile.TemporaryDirectory() as tmp:
            fake_ffmpeg = Path(tmp) / "fake_ffmpeg"
            fake_ffmpeg.write_text(
                "#!" + sys.executable + "\n"
                "import sys\n"
                "for i in range(12000):\n"
                "    sys.stderr.write('continuous ffmpeg error line %d ' % i + 'x'*200 + '\\n')\n"
                "sys.stderr.flush()\n"
                f"sys.stdout.buffer.write(bytes([128]) * {frame_size * 3})\n"
                "sys.stdout.flush()\n",
                encoding="utf-8",
            )
            fake_ffmpeg.chmod(fake_ffmpeg.stat().st_mode | stat.S_IEXEC)
            spec.ffmpeg = str(fake_ffmpeg)
            track = sidecar.ScreenCaptureTrack(spec)

            async def read_two() -> list[int]:
                try:
                    first = await asyncio.wait_for(track.recv(), timeout=10)
                    second = await asyncio.wait_for(track.recv(), timeout=10)
                    return [first.width, second.height]
                finally:
                    track.stop()

            self.assertEqual(asyncio.run(read_two()), [64, 48])
            self.assertEqual(track.frames_read, 2)
            self.assertIsNotNone(track._stderr_drain)
            self.assertGreater(track._stderr_drain.lines_read, 0)


class PublisherHeartbeatTests(unittest.TestCase):
    def test_periodic_ping_and_hello_heartbeat_negotiation(self) -> None:
        import asyncio

        sc = sidecar.StreamSidecar(sidecar.parse_args(["--owner-key", "k", "--source", "lavfi"]))

        class DummyWS:
            closed = False

            def __init__(self) -> None:
                self.sent = []

            async def send_str(self, text: str) -> None:
                self.sent.append(sidecar.json.loads(text))

        ws = DummyWS()
        sc.ws = ws

        async def run() -> None:
            await sc.handle_frame({"v": 1, "type": "hello_ok", "payload": {"heartbeat_seconds": 20}})
            self.assertAlmostEqual(sc._heartbeat_interval, 15.0)
            base = sc._last_ping_at
            self.assertFalse(await sc.maybe_heartbeat(base + 5))
            self.assertEqual(ws.sent, [])
            self.assertTrue(await sc.maybe_heartbeat(base + 16))
            self.assertEqual(ws.sent[-1], {"v": 1, "type": "ping", "payload": {}})

        asyncio.run(run())


class DependencyPreflightTests(unittest.TestCase):
    def test_preflight_helper_ok_and_missing_ffmpeg(self) -> None:
        ok = sidecar.collect_dependency_status()
        self.assertTrue(ok["ok"], ok)
        self.assertEqual(ok["missing"], [])
        bad = sidecar.collect_dependency_status(ffmpeg_bin="definitely-missing-ffmpeg-xyz-999")
        self.assertFalse(bad["ok"])
        self.assertIn("ffmpeg", bad["missing"])

    def test_preflight_cli_json_and_zero_side_effects(self) -> None:
        script = pathlib.Path(sidecar.__file__).resolve()
        proc = subprocess.run(
            [sys.executable, str(script), "--check-deps"],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        data = json.loads(proc.stdout.strip().splitlines()[-1])
        self.assertTrue(data["ok"])
        self.assertEqual(data["missing"], [])
    def test_broken_native_import_reported(self) -> None:
        import unittest.mock as mock
        real_import = __import__("importlib").import_module
        def fake_import(name):
            if name == "av":
                raise OSError("DLL load failed")
            return real_import(name)
        with mock.patch("importlib.import_module", side_effect=fake_import):
            st = sidecar.collect_dependency_status()
        self.assertFalse(st["ok"])
        self.assertIn("av", st["missing"])


class SidecarLifecycleRegressionTests(unittest.TestCase):
    def test_dshow_device_strips_duplicate_audio_prefix(self) -> None:
        cmd1 = sidecar.build_audio_capture_command(sidecar.AudioSpec(source="dshow", device="CABLE Output"))
        cmd2 = sidecar.build_audio_capture_command(sidecar.AudioSpec(source="dshow", device="audio=CABLE Output"))
        self.assertIn("audio=CABLE Output", cmd1)
        self.assertIn("audio=CABLE Output", cmd2)
        self.assertNotIn("audio=audio=", " ".join(cmd2))

    def test_video_recv_loop_handles_many_invalidations_without_recursion(self) -> None:
        import asyncio

        spec = sidecar.CaptureSpec(source="lavfi", width=320, height=180, fps=30)
        track = sidecar.ScreenCaptureTrack(spec)
        track._start = lambda: None
        calls = {"n": 0}

        def fake_read(proc=None, expected_size=None):
            calls["n"] += 1
            if calls["n"] <= 1200:
                track._capture_generation += 1
                return None
            return b"\x00" * expected_size

        track._read_frame = fake_read
        frame = asyncio.run(track.recv())
        self.assertEqual(calls["n"], 1201)
        self.assertEqual(track.frames_read, 1)
        self.assertEqual(frame.pts, 0)

    def test_peer_session_stop_is_idempotent(self) -> None:
        import asyncio

        fake_sidecar = type("FakeSidecar", (), {
            "watcher_presets": {}, "watcher_modes": {}, "preset": "480p24",
            "emit": lambda self, *args, **kwargs: None,
        })()
        session = sidecar.PeerSession(fake_sidecar, "watcher-idempotent")
        close_calls = {"n": 0}

        class FakePC:
            async def close(self) -> None:
                close_calls["n"] += 1
                await session.stop()

        session.pc = FakePC()
        asyncio.run(session.stop())
        self.assertEqual(close_calls["n"], 1)

    def test_inspect_windows_hwnd_rejects_invalid_and_closed_handles(self) -> None:
        ok, reason, _ = sidecar.inspect_windows_hwnd("not-a-handle")
        if sidecar.sys.platform == "win32":
            self.assertFalse(ok)
            self.assertEqual(reason, "invalid_hwnd")
            ok_zero, reason_zero, _ = sidecar.inspect_windows_hwnd("0x0")
            self.assertFalse(ok_zero)
            self.assertEqual(reason_zero, "invalid_hwnd")
            ok_live, reason_live, dims = sidecar.inspect_windows_hwnd("0xdeadbeef")
            self.assertFalse(ok_live)
            self.assertEqual(reason_live, "window_closed")
            self.assertEqual(dims, (0, 0))
        else:
            self.assertTrue(ok)
            self.assertEqual(reason, "unchecked")


if __name__ == "__main__":
    unittest.main()
