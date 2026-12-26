#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Cross-component E2E for mobile touch control (manual/CI harness, not unittest discover).

Starts real Gateway uvicorn, real Sidecar (lavfi source), real headless Chrome /watch
and a loopback HTTP mock Viewer speaking CompanionLoopbackBridge protocol v1.

Required for default venv paths: aiohttp available to interpreter running this script.
Env overrides:
  INREALM_E2E_BACKEND_DIR, INREALM_E2E_FRONT_WEB_DIR, INREALM_E2E_SIDECAR_SCRIPT,
  INREALM_E2E_BACKEND_PYTHON, INREALM_E2E_SIDECAR_PYTHON, INREALM_E2E_CHROME,
  INREALM_E2E_WORK_DIR
"""

import asyncio
import json
import os
import shutil
import signal
import subprocess
import time
from pathlib import Path

import aiohttp

import os as _os
ROOT = Path(_os.environ.get("INREALM_E2E_WORK_DIR", "/tmp/inrealm-stage4-e2e"))
BACKEND_DIR = Path(_os.environ.get("INREALM_E2E_BACKEND_DIR", "/home/user/inrealm/inrealm2back"))
FRONT_WEB_DIR = Path(_os.environ.get("INREALM_E2E_FRONT_WEB_DIR", "/home/user/inrealm/inrealm2front/web"))
SIDECAR_SCRIPT = Path(_os.environ.get("INREALM_E2E_SIDECAR_SCRIPT", str(Path(__file__).resolve().parents[1] / "inrealm_stream_sidecar.py")))
BACKEND_PYTHON = _os.environ.get("INREALM_E2E_BACKEND_PYTHON", str(BACKEND_DIR / ".venv/bin/python"))
SIDECAR_PYTHON = _os.environ.get("INREALM_E2E_SIDECAR_PYTHON", str(Path(__file__).resolve().parents[3] / ".venv/bin/python"))
CHROME_BIN = _os.environ.get("INREALM_E2E_CHROME", "/opt/browser/chrome")
API_BASE = "http://127.0.0.1:8012"
STATIC_PORT = 8095
OWNER_KEY = "test-owner-e2e-key"
CHROME_PORT = 9333

summary = {"checks": {}, "errors": []}


def check(name, cond, detail=None):
    summary["checks"][name] = bool(cond)
    if not cond:
        summary["errors"].append(f"{name}: {detail}")
    print(f"[{'PASS' if cond else 'FAIL'}] {name}" + (f" -- {detail}" if detail and not cond else ""), flush=True)


async def wait_http(session, url, timeout=30):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            async with session.get(url) as r:
                if r.status < 500:
                    return True
        except Exception:
            pass
        await asyncio.sleep(0.3)
    return False


class CDP:
    def __init__(self, ws):
        self.ws = ws
        self.seq = 0
        self.events = []

    async def call(self, method, params=None):
        self.seq += 1
        mid = self.seq
        await self.ws.send_json({"id": mid, "method": method, "params": params or {}})
        while True:
            msg = await asyncio.wait_for(self.ws.receive(), timeout=20)
            if msg.type != aiohttp.WSMsgType.TEXT:
                continue
            data = json.loads(msg.data)
            if data.get("id") == mid:
                if "error" in data:
                    raise RuntimeError(f"CDP error: {data['error']}")
                return data.get("result", {})
            self.events.append(data)

    async def eval(self, expr):
        r = await self.call("Runtime.evaluate", {"expression": expr, "returnByValue": True, "awaitPromise": True})
        return r.get("result", {}).get("value")


async def main():
    # Clean previous temp state (keep run_e2e.py)
    for item in ROOT.iterdir():
        if False:
            continue
        if item.is_dir():
            shutil.rmtree(item)
        else:
            item.unlink()

    shutil.copytree(FRONT_WEB_DIR, ROOT / "web")
    idx = ROOT / "web/watch/index.html"
    idx.write_text(idx.read_text().replace("http://127.0.0.1:8000", API_BASE))
    (ROOT / "data").mkdir()
    (ROOT / "sidecar-cwd").mkdir()

    procs = []
    loop = asyncio.get_running_loop()
    session = aiohttp.ClientSession()

    # 1. Start backend uvicorn (latest branch code)
    env_back = os.environ.copy()
    env_back.update({"INREALM_DATA_DIR": str(ROOT / "data"), "INREALM_ENV": "development", "INREALM_OWNER_API_KEY": OWNER_KEY, "INREALM_PUBLIC_BASE_URL": API_BASE, "INREALM_CORS_ORIGINS": f"http://127.0.0.1:{STATIC_PORT}"})
    back_log = open(ROOT / "backend.log", "w")
    back = subprocess.Popen(
        [BACKEND_PYTHON, "-m", "uvicorn", "backend.app.main:app", "--host", "127.0.0.1", "--port", "8012"],
        cwd=str(BACKEND_DIR), env=env_back, stdout=back_log, stderr=subprocess.STDOUT,
    )
    procs.append((back, back_log))

    # 2. Static web server
    web_log = open(ROOT / "web.log", "w")
    web_srv = subprocess.Popen(
        ["python3", "-m", "http.server", str(STATIC_PORT), "--bind", "127.0.0.1", "--directory", str(ROOT / "web")],
        stdout=web_log, stderr=subprocess.STDOUT,
    )
    procs.append((web_srv, web_log))

    # 3. Isolated headless Chrome (no proxy)
    chrome_log = open(ROOT / "chrome.log", "w")
    chrome = subprocess.Popen([
        CHROME_BIN, "--headless=new", "--no-sandbox", "--disable-gpu", "--no-proxy-server",
        "--disable-dev-shm-usage", "--autoplay-policy=no-user-gesture-required",
        f"--remote-debugging-port={CHROME_PORT}", "--remote-allow-origins=*",
        f"--user-data-dir={ROOT / 'chrome-profile'}", "about:blank",
    ], stdout=chrome_log, stderr=subprocess.STDOUT)
    procs.append((chrome, chrome_log))

    sidecar = None
    try:
        check("backend_ready", await wait_http(session, API_BASE + "/api/v1/stream/sessions"))
        check("web_ready", await wait_http(session, f"http://127.0.0.1:{STATIC_PORT}/watch/"))

        # Start Sidecar using the bundled script on migration branch
        side_log = open(ROOT / "sidecar.log", "w")
        sidecar = subprocess.Popen([
            SIDECAR_PYTHON, str(SIDECAR_SCRIPT),
            "--api-base", API_BASE, "--owner-key", OWNER_KEY,
            "--source", "lavfi", "--audio", "none", "--preset", "480p24", "--max-watchers", "4",
            "--allow-control", "--companion-port", "0",
            "--ready-file", str(ROOT / "ready.json"),
            "--companion-discovery-file", str(ROOT / "discovery.json"),
        ], cwd=str(ROOT / "sidecar-cwd"), stdout=side_log, stderr=subprocess.STDOUT)
        procs.append((sidecar, side_log))

        for _ in range(120):
            if (ROOT / "ready.json").exists() and (ROOT / "discovery.json").exists():
                break
            await asyncio.sleep(0.5)
        check("sidecar_ready_and_discovery", (ROOT / "ready.json").exists() and (ROOT / "discovery.json").exists())
        ready = json.loads((ROOT / "ready.json").read_text())
        disc = json.loads((ROOT / "discovery.json").read_text())
        sid = ready["session_id"]
        port = disc["port"]
        token = disc["token"]
        summary["session_id"] = sid
        summary["loopback_port"] = port

        # Verify loopback HTTP listener reachable only with token, and bound on 127.0.0.1
        async with session.get(f"http://127.0.0.1:{port}/poll?wait=0") as r:
            check("loopback_rejects_missing_token_401", r.status == 401, f"got {r.status}")

        import socket
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("8.8.8.8", 80))
        lan_ip = s.getsockname()[0]
        s.close()
        reachable_lan = True
        try:
            c = socket.create_connection((lan_ip, port), timeout=0.5)
            c.close()
        except Exception:
            reachable_lan = False
        check("loopback_not_bound_on_lan", not reachable_lan)

        # Mock Viewer poll loop (exact protocol v1 client as C++ InRealmLocalLoopbackTransport)
        received = []
        poll_running = True
        hdr = {"X-InRealm-Companion-Token": token}

        async def mock_viewer_loop():
            async with aiohttp.ClientSession() as ms:
                while poll_running:
                    try:
                        async with ms.get(f"http://127.0.0.1:{port}/poll?wait=2&max=32", headers=hdr, timeout=aiohttp.ClientTimeout(total=8)) as r:
                            if r.status != 200:
                                await asyncio.sleep(0.5)
                                continue
                            data = await r.json()
                        for item in data.get("commands", []):
                            inner = json.loads(item["raw"])
                            received.append(inner)
                            if inner.get("type") == "tap_pick":
                                ev = {"v": 1, "type": "pick_result", "payload": {"object_id": "a1b2c3-obj1", "name": "E2E Cube", "actions": ["touch", "sit"]}}
                                await ms.post(f"http://127.0.0.1:{port}/events", json=ev, headers=hdr)
                            elif inner.get("type") == "send_chat" and inner.get("payload", {}).get("text") == "hello from mobile":
                                # Mock the Viewer echoing a public Nearby Chat event back to the phone.
                                ev = {"v": 1, "type": "chat_event", "payload": {"channel": "local", "sender_id": "viewer-resident", "sender_name": "Viewer Resident", "text": "hello from mobile", "ts": int(time.time())}}
                                await ms.post(f"http://127.0.0.1:{port}/events", json=ev, headers=hdr)
                    except Exception:
                        await asyncio.sleep(0.3)

        viewer_task = asyncio.create_task(mock_viewer_loop())

        # Launch tab in Chrome
        target_url = f"http://127.0.0.1:{STATIC_PORT}/watch/#t=" + ready["watch_url"].split("#t=")[1]
        async with session.put(f"http://127.0.0.1:{CHROME_PORT}/json/new?about:blank") as r:
            page_info = await r.json()
        async with session.ws_connect(page_info["webSocketDebuggerUrl"], timeout=30) as ws:
            cdp = CDP(ws)
            await cdp.call("Page.enable")
            await cdp.call("Runtime.enable")
            await cdp.call("Emulation.setDeviceMetricsOverride", {"width": 412, "height": 915, "deviceScaleFactor": 1, "mobile": True})
            await cdp.call("Emulation.setTouchEmulationEnabled", {"enabled": True})
            await cdp.call("Page.navigate", {"url": target_url})

            # Wait for touchControls visible (allow_control from redeem or hello_ok)
            deadline = time.monotonic() + 35
            tc_visible = False
            last_err = ""
            while time.monotonic() < deadline:
                tc_visible = await cdp.eval("!document.getElementById('touchControls').hidden")
                if tc_visible:
                    break
                last_err = await cdp.eval("(document.getElementById('statusDetail')||{}).textContent || ''")
                await asyncio.sleep(0.5)
            check("phone_touch_overlay_visible_when_allow_control", tc_visible, last_err)

            # Give WebRTC signaling a moment (not required for control but verifies co-existence)
            await asyncio.sleep(2.0)

            # A. Joystick pointerdown/drag/pointerup via real PointerEvents
            stick_rect = await cdp.eval("JSON.stringify(document.getElementById('joyBase').getBoundingClientRect())")
            sr = json.loads(stick_rect)
            cx, cy = sr["left"] + sr["width"] / 2, sr["top"] + sr["height"] / 2
            tx, ty = sr["left"] + sr["width"] * 0.9, sr["top"] + sr["height"] * 0.2
            await cdp.eval(f"""
              (() => {{
                const el = document.getElementById('joyBase');
                el.dispatchEvent(new PointerEvent('pointerdown', {{pointerId: 7, clientX: {tx}, clientY: {ty}, bubbles: true, cancelable: true}}));
              }})()
            """)
            await asyncio.sleep(0.35)
            await cdp.eval(f"""
              (() => {{
                document.getElementById('joyBase').dispatchEvent(new PointerEvent('pointerup', {{pointerId: 7, clientX: {tx}, clientY: {ty}, bubbles: true, cancelable: true}}));
              }})()
            """)
            await asyncio.sleep(0.5)
            moves = [m["payload"] for m in received if m.get("type") == "move"]
            check("joystick_produces_nonzero_move_and_zero_release", len(moves) >= 2 and any((abs(m["x"]) > 0.1 or abs(m["y"]) > 0.1) for m in moves) and moves[-1]["x"] == 0 and moves[-1]["y"] == 0, str(moves[:4]))
            check("all_moves_within_unit_range", all(-1 <= m["x"] <= 1 and -1 <= m["y"] <= 1 and isinstance(m["run"], bool) for m in moves))

            # B. Fly button sends fly:true
            before_fly = len([m for m in moves if m.get("fly")])
            await cdp.eval("document.getElementById('flyBtn').click()")
            await asyncio.sleep(0.6)
            moves = [m["payload"] for m in received if m.get("type") == "move"]
            check("fly_button_sends_fly_true", len([m for m in moves if m.get("fly")]) > before_fly)

            # C. Video tap -> tap_pick -> mock Viewer POST /events pick_result -> Touch/Sit bar appears
            vrect = json.loads(await cdp.eval("JSON.stringify(document.getElementById('video').getBoundingClientRect())"))
            await cdp.eval(f"""
              (() => {{
                const v = document.getElementById('video');
                const r = v.getBoundingClientRect();
                const x = r.left + r.width * 0.5, y = r.top + r.height * 0.5;
                v.dispatchEvent(new PointerEvent('pointerdown', {{pointerId: 9, clientX: x, clientY: y, bubbles: true, cancelable: true}}));
                v.dispatchEvent(new PointerEvent('pointerup', {{pointerId: 9, clientX: x, clientY: y, bubbles: true, cancelable: true}}));
              }})()
            """)
            bar_visible = False
            for _ in range(20):
                await asyncio.sleep(0.25)
                bar_visible = await cdp.eval("!document.getElementById('pickActions').hidden")
                if bar_visible:
                    break
            check("tap_pick_and_loopback_event_shows_touch_sit_bar", bar_visible, "pickActions still hidden")
            check("mock_viewer_received_tap_pick_uv", any(m.get("type") == "tap_pick" and 0 <= m["payload"]["u"] <= 1 for m in received))

            # D. Touch button -> object_action touch (never pay)
            await cdp.eval("document.getElementById('pickTouchBtn').click()")
            await asyncio.sleep(0.6)
            oa = [m["payload"] for m in received if m.get("type") == "object_action"]
            check("touch_button_sends_object_action_touch", any(o.get("action") == "touch" and o.get("object_id") == "a1b2c3-obj1" for o in oa), str(oa))
            check("no_pay_command_received_by_viewer", all(m["payload"].get("action") != "pay" for m in received if m.get("type") == "object_action"))

            # E. Text-only mode keeps the last video frame and enables chat.
            await cdp.eval("document.getElementById('modeText').click()")
            await asyncio.sleep(0.4)
            check("text_mode_freezes_last_video_frame", await cdp.eval("document.getElementById('frozenFrame').classList.contains('visible')"))
            check("text_mode_shows_chat_panel", await cdp.eval("document.getElementById('chatPanel').classList.contains('visible')"))

            # F. Chat send via UI; mock Viewer echoes a public Nearby Chat event.
            await cdp.eval("document.getElementById('chatBtn').click()")
            await cdp.eval("""
              (() => {
                document.getElementById('chatInput').value = 'hello from mobile';
                document.getElementById('chatBar').requestSubmit();
              })()
            """)
            await asyncio.sleep(0.6)
            chats = [m["payload"] for m in received if m.get("type") == "send_chat"]
            check("chat_ui_sends_send_chat", any(c.get("text") == "hello from mobile" for c in chats), str(chats))
            echo_visible = False
            for _ in range(20):
                echo_visible = await cdp.eval("document.getElementById('chatMessages').textContent.includes('Viewer Resident') && document.getElementById('chatMessages').textContent.includes('hello from mobile')")
                if echo_visible:
                    break
                await asyncio.sleep(0.25)
            check("viewer_nearby_chat_echo_returns_to_mobile", echo_visible)

            # Return to video mode; live video should replace the frozen still.
            await cdp.eval("document.getElementById('modeVideo').click()")
            resumed = False
            for _ in range(20):
                resumed = not await cdp.eval("document.getElementById('frozenFrame').classList.contains('visible')")
                if resumed:
                    break
                await asyncio.sleep(0.25)
            check("video_mode_removes_frozen_frame_after_resume", resumed)

            # F. Raw Python watcher WS negative tests: pay, build, rate-limit non-fatal
            async with session.post(f"{API_BASE}/api/v1/stream/sessions/{sid}/view-tickets", headers={"X-API-Key": OWNER_KEY}, json={}) as r:
                vt = await r.json()
            ticket2 = vt.get("ticket") or vt["watch_url"].split("#t=")[1]
            async with session.post(f"{API_BASE}/api/v1/stream/tickets/{ticket2}/redeem") as r:
                rd = await r.json()
            check("second_ticket_redeem_allow_control", rd.get("allow_control") is True)

            async with session.ws_connect(rd["signaling_url"]) as wws:
                await wws.send_json({"v": 1, "type": "hello", "payload": {"role": "watcher", "credential": rd["view_credential"]}})
                hello_ok = None
                werr = None
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline:
                    msg = await asyncio.wait_for(wws.receive(), timeout=5)
                    d = json.loads(msg.data)
                    if d.get("type") == "hello_ok":
                        hello_ok = d
                        break
                check("python_watcher_hello_ok_allow_control", hello_ok is not None and hello_ok["payload"].get("allow_control") is True)

                recv_ws = []
                async def collect_ws():
                    async for m in wws:
                        if m.type == aiohttp.WSMsgType.TEXT:
                            recv_ws.append(json.loads(m.data))
                ct = asyncio.create_task(collect_ws())
                before_oa = len(oa)
                await wws.send_json({"v": 1, "type": "control", "payload": {"command": "object_action", "args": {"object_id": "a1b2c3-obj1", "action": "pay"}}})
                await wws.send_json({"v": 1, "type": "control", "payload": {"command": "build", "args": {"x": 1}}})
                await asyncio.sleep(0.8)
                err_codes = [d.get("error", {}).get("code") or d.get("payload", {}).get("code") or d.get("payload", {}).get("error") for d in recv_ws if d.get("type") == "error"]
                summary["ws_negative_error_types"] = [d for d in recv_ws if d.get("type") == "error"][:4]
                check("pay_and_build_rejected_nonfatal", len(summary["ws_negative_error_types"]) >= 2 and not wws.closed, str(summary["ws_negative_error_types"]))
                check("pay_never_reaches_sidecar_or_viewer", len([m for m in received if m.get("type") == "object_action"]) == before_oa)

                # Rate limit burst: 150 rapid camera commands
                recv_ws.clear()
                for i in range(150):
                    await wws.send_json({"v": 1, "type": "control", "payload": {"command": "camera", "args": {"delta_yaw": 0.01, "delta_pitch": 0, "delta_zoom": 0, "toggle_mouselook": False}}})
                await asyncio.sleep(1.0)
                codes = [json.dumps(d) for d in recv_ws if d.get("type") == "error"]
                check("burst_triggers_rate_limit_without_disconnect", any("rate_limit" in c for c in codes) and not wws.closed, f"errors={len(codes)}, closed={wws.closed}")
                ct.cancel()
                try:
                    await ct
                except asyncio.CancelledError:
                    pass

            # G. Owner PATCH control false -> phone overlay hides and server blocks new control
            async with session.patch(f"{API_BASE}/api/v1/stream/sessions/{sid}/control", headers={"X-API-Key": OWNER_KEY}, json={"allow_control": False}) as r:
                check("patch_disable_control_http_200", r.status == 200, f"status {r.status}")
            hidden = False
            for _ in range(20):
                await asyncio.sleep(0.2)
                hidden = await cdp.eval("document.getElementById('touchControls').hidden")
                if hidden:
                    break
            check("phone_overlay_hides_immediately_on_control_disabled", hidden)

            # Try forged control from a fresh Python WS after disable -> rejected & zero new commands to Viewer
            async with session.post(f"{API_BASE}/api/v1/stream/sessions/{sid}/view-tickets", headers={"X-API-Key": OWNER_KEY}, json={}) as r:
                vt3 = await r.json()
            t3 = vt3.get("ticket") or vt3["watch_url"].split("#t=")[1]
            async with session.post(f"{API_BASE}/api/v1/stream/tickets/{t3}/redeem") as r:
                rd3 = await r.json()
            check("redeem_after_disable_has_allow_control_false", rd3.get("allow_control") is False)
            async with session.ws_connect(rd3["signaling_url"]) as w3:
                await w3.send_json({"v": 1, "type": "hello", "payload": {"role": "watcher", "credential": rd3["view_credential"]}})
                # wait hello_ok
                while True:
                    m = json.loads((await w3.receive()).data)
                    if m.get("type") == "hello_ok":
                        break
                before_forge = len(received)
                await w3.send_json({"v": 1, "type": "control", "payload": {"command": "move", "args": {"x": 1, "y": 1, "run": False, "fly": False, "stand_up": False}}})
                errs = []
                deadline = time.monotonic() + 2.0
                while time.monotonic() < deadline:
                    try:
                        m = await asyncio.wait_for(w3.receive(), timeout=0.4)
                        d = json.loads(m.data)
                        if d.get("type") == "error":
                            errs.append(d)
                            break
                    except asyncio.TimeoutError:
                        pass
                await asyncio.sleep(0.5)
                check("server_blocks_control_when_session_disabled", len(errs) >= 1 and len(received) == before_forge, f"errs={errs}, new_cmds={len(received)-before_forge}")

            # Re-enable -> overlay comes back
            async with session.patch(f"{API_BASE}/api/v1/stream/sessions/{sid}/control", headers={"X-API-Key": OWNER_KEY}, json={"allow_control": True}) as r:
                check("patch_reenable_control_http_200", r.status == 200)
            shown = False
            for _ in range(20):
                await asyncio.sleep(0.2)
                shown = await cdp.eval("!document.getElementById('touchControls').hidden")
                if shown:
                    break
            check("phone_overlay_restores_on_control_reenabled", shown)

            # Check video element state (real WebRTC playback worked or at least connected)
            video_state = await cdp.eval("JSON.stringify({readyState: document.getElementById('video').readyState, w: document.getElementById('video').videoWidth, h: document.getElementById('video').videoHeight})")
            summary["video_state"] = json.loads(video_state)

        poll_running = False
        viewer_task.cancel()

        # Discovery file cleaned up on sidecar shutdown
        sidecar.send_signal(signal.SIGINT)
        try:
            sidecar.wait(timeout=15)
        except subprocess.TimeoutExpired:
            sidecar.terminate()
        check("discovery_file_removed_on_sidecar_exit", not (ROOT / "discovery.json").exists())

    finally:
        await session.close()
        for p, f in procs:
            try:
                p.terminate()
            except Exception:
                pass
            try:
                p.wait(timeout=5)
            except Exception:
                try:
                    p.kill()
                except Exception:
                    pass
            try:
                f.close()
            except Exception:
                pass

    (ROOT / "e2e-summary.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False))
    failed = len(summary["errors"])
    print(f"\nE2E DONE: {len(summary['checks'])-failed}/{len(summary['checks'])} checks passed, video={summary.get('video_state')}", flush=True)
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    try:
        rc = asyncio.run(main())
    except Exception as exc:
        import traceback
        summary["errors"].append(f"uncaught: {exc}")
        summary["traceback"] = traceback.format_exc()
        (ROOT / "e2e-summary.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False))
        traceback.print_exc()
        rc = 1
    raise SystemExit(rc)
