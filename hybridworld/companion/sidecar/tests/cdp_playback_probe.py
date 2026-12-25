#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Drive a Chrome DevTools Protocol target to a watch URL and report real playback evidence.

This is a development verification harness for the Mobile Web Stream sidecar;
it is not part of the Viewer build. It opens the given watch URL in a running
Chrome/Chromium instance that was started with ``--remote-debugging-port``,
waits for the page's <video> element to decode frames, samples decoded pixels
through a 2D canvas (to prove that actual video, not just an element, exists),
and saves a screenshot.

Example:
    chrome --headless=new --remote-debugging-port=9333 --user-data-dir=/tmp/cdp about:blank &
    python cdp_playback_probe.py --cdp http://127.0.0.1:9333 \
        --url 'http://127.0.0.1:3000/watch/#t=<ticket>' --out-dir /tmp/e2e --seconds 20
"""
from __future__ import annotations

import argparse
import base64
import json
import sys
import time
import urllib.parse
import urllib.request
from pathlib import Path

from websockets.sync.client import connect

PROBE_JS = r"""
(() => {
  const v = document.getElementById('video');
  if (!v) return { error: 'no-video-element' };
  const q = v.getVideoPlaybackQuality ? v.getVideoPlaybackQuality() : {};
  let pixels = null;
  try {
    if (v.videoWidth && v.videoHeight) {
      const c = document.createElement('canvas');
      c.width = 64; c.height = 36;
      const ctx = c.getContext('2d', { willReadFrequently: true });
      ctx.drawImage(v, 0, 0, c.width, c.height);
      const d = ctx.getImageData(0, 0, c.width, c.height).data;
      let sum = 0, min = 255, max = 0, nonBlack = 0;
      const buckets = new Set();
      for (let i = 0; i < d.length; i += 4) {
        const l = Math.round((d[i] + d[i + 1] + d[i + 2]) / 3);
        sum += l; if (l < min) min = l; if (l > max) max = l;
        if (l > 8) nonBlack++;
        buckets.add((d[i] >> 4) + ',' + (d[i + 1] >> 4) + ',' + (d[i + 2] >> 4));
      }
      pixels = { meanLuma: +(sum / (d.length / 4)).toFixed(2), min, max, nonBlackRatio: +(nonBlack / (d.length / 4)).toFixed(3), colorBuckets: buckets.size };
    }
  } catch (e) { pixels = { error: String(e) }; }
  return {
    srcObject: !!v.srcObject,
    audioTracks: v.srcObject && v.srcObject.getAudioTracks ? v.srcObject.getAudioTracks().map(t => ({ kind: t.kind, muted: t.muted, enabled: t.enabled, readyState: t.readyState })) : [],
    videoTracks: v.srcObject && v.srcObject.getVideoTracks ? v.srcObject.getVideoTracks().length : 0,
    videoWidth: v.videoWidth, videoHeight: v.videoHeight,
    currentTime: +v.currentTime.toFixed(3), readyState: v.readyState,
    paused: v.paused, muted: v.muted,
    totalVideoFrames: q.totalVideoFrames ?? null,
    droppedVideoFrames: q.droppedVideoFrames ?? null,
    liveText: (document.getElementById('liveText') || {}).textContent || null,
    statusTitle: (document.getElementById('statusTitle') || {}).textContent || null,
    statusVisible: !!(document.getElementById('status') || {}).classList && document.getElementById('status').classList.contains('visible'),
    pixels
  };
})()
"""


class Cdp:
    def __init__(self, ws_url: str):
        self.ws = connect(ws_url, max_size=32 * 1024 * 1024)
        self.next_id = 0

    def _read_until(self, predicate):
        while True:
            message = json.loads(self.ws.recv())
            if predicate(message):
                return message

    def send(self, method: str, params: dict | None = None, session_id: str | None = None) -> dict:
        self.next_id += 1
        request_id = self.next_id
        message = {"id": request_id, "method": method, "params": params or {}}
        if session_id:
            message["sessionId"] = session_id
        self.ws.send(json.dumps(message))
        response = self._read_until(lambda m: m.get("id") == request_id)
        if "error" in response:
            raise RuntimeError(f"{method} failed: {response['error']}")
        return response.get("result", {})

    def evaluate(self, session_id: str, expression: str, await_promise: bool = False):
        result = self.send(
            "Runtime.evaluate",
            {"expression": expression, "returnByValue": True, "awaitPromise": await_promise},
            session_id,
        )
        return result.get("result", {}).get("value")


def browser_ws(cdp_http: str) -> str:
    with urllib.request.urlopen(cdp_http + "/json/version", timeout=5) as response:
        return json.loads(response.read())["webSocketDebuggerUrl"]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cdp", default="http://127.0.0.1:9333")
    parser.add_argument("--url", required=True)
    parser.add_argument("--out-dir", required=True)
    parser.add_argument("--seconds", type=float, default=20.0)
    parser.add_argument("--settle", type=float, default=1.0)
    args = parser.parse_args()

    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    cdp = Cdp(browser_ws(args.cdp.rstrip("/")))
    target_id = cdp.send("Target.createTarget", {"url": "about:blank"})["targetId"]
    session_id = cdp.send("Target.attachToTarget", {"targetId": target_id, "flatten": True})["sessionId"]
    cdp.send("Page.enable", session_id=session_id)
    cdp.send("Runtime.enable", session_id=session_id)
    cdp.send("Emulation.setDeviceMetricsOverride", {"width": 412, "height": 915, "deviceScaleFactor": 2, "mobile": True}, session_id)
    cdp.send("Page.navigate", {"url": args.url}, session_id=session_id)

    deadline = time.monotonic() + args.seconds
    samples = []
    best = None
    while time.monotonic() < deadline:
        time.sleep(args.settle)
        snapshot = cdp.evaluate(session_id, PROBE_JS)
        snapshot["t"] = round(args.seconds - (deadline - time.monotonic()), 2)
        samples.append(snapshot)
        if isinstance(snapshot, dict) and snapshot.get("pixels") and snapshot.get("videoWidth"):
            frames = snapshot.get("totalVideoFrames") or 0
            if best is None or frames >= (best.get("totalVideoFrames") or 0):
                best = snapshot
            if frames >= 5 and snapshot["pixels"].get("nonBlackRatio", 0) > 0.05:
                break

    report = {
        "url": args.url,
        "samples": samples,
        "best": best,
        "video_decoded": bool(best and best.get("videoWidth", 0) > 0 and (best.get("totalVideoFrames") or 0) > 0),
        "audio_track_received": bool(best and len(best.get("audioTracks") or []) > 0),
    }
    (out_dir / "playback-report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")

    shot = cdp.send("Page.captureScreenshot", {"format": "png"}, session_id)
    (out_dir / "watch-screenshot.png").write_bytes(base64.b64decode(shot["data"]))

    # Leave the page so the sidecar sees watcher_left, but keep the target for inspection.
    summary = {k: best.get(k) for k in ("videoWidth", "videoHeight", "currentTime", "totalVideoFrames",
                                         "droppedVideoFrames", "muted", "liveText", "statusTitle", "pixels",
                                         "audioTracks", "videoTracks")} if best else None
    print(json.dumps({"video_decoded": report["video_decoded"], "best": summary, "samples": len(samples)}, indent=2))
    return 0 if report["video_decoded"] else 1


if __name__ == "__main__":
    sys.exit(main())
