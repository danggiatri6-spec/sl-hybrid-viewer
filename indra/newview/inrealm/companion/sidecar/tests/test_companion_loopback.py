# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Unit and loopback HTTP tests for the Sidecar Companion bridge."""
from __future__ import annotations

import asyncio
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import aiohttp  # noqa: E402
import inrealm_stream_sidecar as sidecar  # noqa: E402


class CompanionLoopbackTests(unittest.IsolatedAsyncioTestCase):
    async def test_loopback_http_auth_queue_and_event_forwarding(self) -> None:
        forwarded = []

        async def on_event(event_type, data, target):
            forwarded.append((event_type, data, target))
            return True

        with tempfile.TemporaryDirectory() as tmp:
            discovery = str(Path(tmp) / "companion.json")
            token = "test-token-0123456789abcdef"
            bridge = sidecar.CompanionLoopbackBridge(
                port=0, token=token, session_id="ss_loop", forward_event=on_event, discovery_file=discovery
            )
            await bridge.start()
            try:
                self.assertTrue(bridge.port > 0)
                meta = json.loads(Path(discovery).read_text())
                self.assertEqual(meta["host"], "127.0.0.1")
                self.assertEqual(meta["port"], bridge.port)
                self.assertEqual(meta["token"], token)
                if os.name != "nt":
                    mode = os.stat(discovery).st_mode & 0o777
                    self.assertEqual(mode, 0o600, f"expected 0600, got {oct(mode)}")

                url = f"http://127.0.0.1:{bridge.port}"
                timeout = aiohttp.ClientTimeout(total=5)
                async with aiohttp.ClientSession(timeout=timeout) as http:
                    # 1. Missing or wrong token rejected with 401.
                    r = await http.get(url + "/poll?wait=0")
                    self.assertEqual(r.status, 401)
                    r = await http.get(url + "/poll?wait=0", headers={"X-InRealm-Companion-Token": "wrong-token-1234"})
                    self.assertEqual(r.status, 401)
                    r = await http.post(url + "/events", json={}, headers={"X-InRealm-Companion-Token": "bad-token-123456"})
                    self.assertEqual(r.status, 401)

                    headers = {"X-InRealm-Companion-Token": token}
                    # 2. Coalescing move commands for same watcher keeps only latest stick state.
                    self.assertTrue(bridge.enqueue_control("view_a", "move", {"x": 0.2, "y": 0.5, "run": False, "fly": False, "stand_up": False}))
                    self.assertTrue(bridge.enqueue_control("view_a", "move", {"x": 0.9, "y": 0.1, "run": True, "fly": False, "stand_up": False}))
                    self.assertTrue(bridge.enqueue_control("view_b", "move", {"x": -0.5, "y": 0.0, "run": False, "fly": False, "stand_up": False}))
                    self.assertTrue(bridge.enqueue_control("view_a", "tap_pick", {"u": 0.4, "v": 0.6}, client_seq=7))
                    self.assertEqual(len(bridge._queue), 3)

                    # 3. First batch returns coalesced move for A, move for B and tap_pick.
                    resp = await http.get(url + "/poll?wait=0", headers=headers)
                    self.assertEqual(resp.status, 200)
                    data = await resp.json()
                    raws = [json.loads(item["raw"]) for item in data["commands"]]
                    self.assertEqual([r["type"] for r in raws], ["move", "move", "tap_pick"])
                    self.assertEqual(raws[0]["v"], 1)
                    self.assertEqual(raws[0]["payload"]["x"], 0.9)
                    self.assertEqual(raws[2]["payload"], {"u": 0.4, "v": 0.6})

                    # Queue drained: long-poll blocks until a NEW command arrives.
                    async def delayed_enqueue():
                        await asyncio.sleep(0.05)
                        bridge.enqueue_control("view_a", "send_chat", {"channel": "0", "target_id": "", "text": "hi"}, client_seq=9)

                    enqueue_task = asyncio.create_task(delayed_enqueue())
                    resp = await http.get(url + "/poll?wait=5", headers=headers)
                    await enqueue_task
                    data = await resp.json()
                    raws = [json.loads(item["raw"]) for item in data["commands"]]
                    self.assertEqual(len(raws), 1)
                    self.assertEqual(raws[0]["type"], "send_chat")
                    self.assertEqual(data["commands"][0]["client_seq"], 9)

                    # Queue drained: short poll returns empty list.
                    resp = await http.get(url + "/poll?wait=0", headers=headers)
                    self.assertEqual((await resp.json())["commands"], [])

                    # 4. Events from Viewer Companion envelope are forwarded to Gateway with last watcher target.
                    resp = await http.post(
                        url + "/events",
                        json={"v": 1, "type": "pick_result", "payload": {"object_id": "abc-1", "name": "Cube"}},
                        headers=headers,
                    )
                    self.assertEqual(resp.status, 200)
                    self.assertEqual(forwarded[-1], ("pick_result", {"object_id": "abc-1", "name": "Cube"}, "view_a"))

                    # Disallowed event types rejected.
                    resp = await http.post(
                        url + "/events",
                        json={"v": 1, "type": "build_started", "payload": {}}, headers=headers,
                    )
                    self.assertEqual(resp.status, 400)

                # Drop on watcher leave purges their pending commands.
                bridge.enqueue_control("view_gone", "send_chat", {"channel": "0", "target_id": "", "text": "bye"})
                bridge.drop_watcher("view_gone")
                self.assertEqual(len(bridge._queue), 0)
            finally:
                await bridge.stop()

            # Discovery file removed and port closed after stop.
            self.assertFalse(Path(discovery).exists())
            with self.assertRaises(OSError):
                reader, writer = await asyncio.open_connection("127.0.0.1", bridge.port)
                writer.close()

    async def test_shutdown_endpoint_auth_csrf_guard_and_callback(self) -> None:
        stop_calls: list[int] = []
        token = "shutdown-test-token-123456"
        with tempfile.TemporaryDirectory() as tmp:
            bridge = sidecar.CompanionLoopbackBridge(
                port=0, token=token, session_id="ss_shutdown",
                discovery_file=str(Path(tmp) / "disc.json"),
                stop_callback=lambda: stop_calls.append(1),
            )
            await bridge.start()
            try:
                url = f"http://127.0.0.1:{bridge.port}/shutdown"
                async with aiohttp.ClientSession(timeout=aiohttp.ClientTimeout(total=5)) as http:
                    r = await http.post(url)
                    self.assertEqual(r.status, 401)
                    r = await http.post(url, headers={"X-InRealm-Companion-Token": token, "Origin": "https://evil.example"})
                    self.assertEqual(r.status, 403)
                    r = await http.post(url, headers={"X-InRealm-Companion-Token": token, "Sec-Fetch-Site": "cross-site"})
                    self.assertEqual(r.status, 403)
                    r = await http.get(f"http://127.0.0.1:{bridge.port}/poll?wait=0",
                                       headers={"X-InRealm-Companion-Token": token, "Origin": "http://localhost:9999"})
                    self.assertEqual(r.status, 403, "browser Origin must also be rejected on loopback /poll")
                    await asyncio.sleep(0.05)
                    self.assertEqual(stop_calls, [])

                    r = await http.post(url, headers={"X-InRealm-Companion-Token": token})
                    self.assertEqual(r.status, 200)
                    body = await r.json()
                    self.assertEqual(body, {"ok": True, "stopping": True})
                    await asyncio.sleep(0.05)
                    self.assertEqual(stop_calls, [1])
            finally:
                await bridge.stop()

    async def test_chat_event_bridge_type_is_supported(self) -> None:
        from inrealm_stream_sidecar import COMPANION_BRIDGE_EVENT_MAP
        self.assertEqual(COMPANION_BRIDGE_EVENT_MAP.get("chat"), "chat_event")
        self.assertEqual(COMPANION_BRIDGE_EVENT_MAP.get("pick_result"), "pick_result")

    async def test_queue_cap_bounds_memory(self) -> None:
        bridge = sidecar.CompanionLoopbackBridge(port=0, token="0123456789abcdef", session_id="ss", queue_max=5)
        bridge._running = True  # allow enqueue without opening a socket
        for i in range(50):
            self.assertTrue(bridge.enqueue_control("view_x", "tap_pick", {"u": 0.1 * (i % 10), "v": 0.2}))
        self.assertEqual(len(bridge._queue), 5)
        # Non-allowlisted commands cannot enter even if loopback is active.
        self.assertFalse(bridge.enqueue_control("view_x", "build", {}))


class SidecarControlIntegrationTests(unittest.IsolatedAsyncioTestCase):
    def _args(self, allow_control: bool):
        base = sidecar.parse_args(["--owner-key", "k", "--source", "lavfi"] + (["--allow-control", "--companion-port", "0"] if allow_control else []))
        return base

    def test_default_has_no_loopback_and_create_session_sends_flag(self) -> None:
        self.assertFalse(self._args(False).allow_control)
        self.assertTrue(self._args(True).allow_control)
        with self.assertRaises(SystemExit):
            sidecar.parse_args(["--owner-key", "k", "--companion-token", "short"])
        with self.assertRaises(SystemExit):
            sidecar.parse_args(["--owner-key", "k", "--companion-port", "70000"])

    async def test_create_session_sends_allow_control_and_handle_frame_routes_control(self) -> None:
        captured = {}

        class FakeResp:
            status = 201

            async def text(self):
                return json.dumps({"id": "ss_x", "publisher_token": "spt_test"})

            async def __aenter__(self):
                return self

            async def __aexit__(self, *a):
                return False

        class FakeHttp:
            def post(self, url, headers=None, json=None):
                captured["url"] = url
                captured["json"] = json
                return FakeResp()

        s = sidecar.StreamSidecar(self._args(True))
        await s.create_session(FakeHttp())
        self.assertEqual(captured["json"]["allow_control"], True)
        self.assertEqual(s.session_id, "ss_x")

        bridge = sidecar.CompanionLoopbackBridge(port=0, token="0123456789abcdef", session_id="ss_x")
        bridge._running = True
        s.loopback = bridge
        await s.handle_frame({
            "v": 1, "type": "control",
            "payload": {"from": "view_1", "command": "move", "args": {"x": 0.5, "y": 1, "run": False, "fly": False, "stand_up": False}, "seq": 3},
        })
        self.assertEqual(s.control_forwarded_count, 1)
        self.assertEqual(len(bridge._queue), 1)
        # Creator command type never accepted by sidecar even if sent on WS.
        await s.handle_frame({"v": 1, "type": "control", "payload": {"from": "view_1", "command": "build", "args": {}}})
        self.assertEqual(s.control_forwarded_count, 1)

        # Without loopback (allow_control False), control frames ignored cleanly.
        s2 = sidecar.StreamSidecar(self._args(False))
        await s2.handle_frame({"v": 1, "type": "control", "payload": {"from": "view_1", "command": "move", "args": {}}})
        self.assertEqual(s2.control_forwarded_count, 0)


if __name__ == "__main__":
    unittest.main()
