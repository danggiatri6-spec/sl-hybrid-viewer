#!/usr/bin/env python3

# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# Second Life Viewer Source Code
# Copyright (C) 2026, SL Hybrid Viewer contributors.
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License as published by the Free Software Foundation;
# version 2.1 of the License only.
#
# This library is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with this library; if not, write to the Free Software
# Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
#
# $/LicenseInfo$

"""
Automated Two-Client End-to-End Integration Test for M4 Otherlife Localhost Sync Server.
Tests:
1. Client A & B connect and join world
2. Client A moves -> Client B receives position/motion_state
3. Client B moves -> Client A receives position/motion_state
4. Out-of-order sequence & forbidden SL asset payload rejected
5. Client B disconnects -> Client A receives peer_remove (no ghost)
6. Client B reconnects and resumes sync
"""

import asyncio
import base64
import json
import os
import time
from server import OtherlifeSyncServer, encode_ws_frame, read_ws_frame


async def ws_connect(host: str, port: int):
    reader, writer = await asyncio.open_connection(host, port)
    key = base64.b64encode(os.urandom(16)).decode("ascii")
    req = (
        f"GET / HTTP/1.1\r\n"
        f"Host: {host}:{port}\r\n"
        f"Upgrade: websocket\r\n"
        f"Connection: Upgrade\r\n"
        f"Sec-WebSocket-Key: {key}\r\n"
        f"Sec-WebSocket-Version: 13\r\n\r\n"
    )
    writer.write(req.encode("ascii"))
    await writer.drain()
    resp = await reader.readuntil(b"\r\n\r\n")
    assert b"101 Switching Protocols" in resp, f"Handshake failed: {resp!r}"
    return reader, writer


async def ws_send_json(writer, obj: dict):
    writer.write(encode_ws_frame(json.dumps(obj).encode("utf-8")))
    await writer.drain()


async def ws_recv_json(reader, timeout: float = 3.0) -> dict:
    opcode, payload = await asyncio.wait_for(read_ws_frame(reader), timeout=timeout)
    assert opcode == 0x1, f"Unexpected opcode: {opcode}"
    return json.loads(payload.decode("utf-8"))


async def run_test():
    srv = OtherlifeSyncServer(timeout_sec=10.0)
    server = await asyncio.start_server(srv.handle_client, "127.0.0.1", 0)
    port = server.sockets[0].getsockname()[1]
    server_task = asyncio.create_task(server.serve_forever())

    try:
        ra, wa = await ws_connect("127.0.0.1", port)
        rb, wb = await ws_connect("127.0.0.1", port)

        pkt_a0 = {
            "protocol_version": 1,
            "type": "join",
            "world_id": "otherlife_hub_001",
            "session_id": "sess_a",
            "otherlife_user_id": "user_a",
            "avatar_instance_id": "av_a",
            "sequence": 1,
            "timestamp_ms": int(time.time() * 1000),
            "position": [0.0, 0.0, 0.0],
            "rotation": [0.0, 0.0, 0.0, 1.0],
            "motion_state": "idle",
            "grounded": True,
        }
        pkt_b0 = {
            "protocol_version": 1,
            "type": "join",
            "world_id": "otherlife_hub_001",
            "session_id": "sess_b",
            "otherlife_user_id": "user_b",
            "avatar_instance_id": "av_b",
            "sequence": 1,
            "timestamp_ms": int(time.time() * 1000),
            "position": [5.0, 5.0, 0.0],
            "rotation": [0.0, 0.0, 0.0, 1.0],
            "motion_state": "idle",
            "grounded": True,
        }
        await ws_send_json(wa, pkt_a0)
        await asyncio.sleep(0.05)
        await ws_send_json(wb, pkt_b0)
        join_a = await ws_recv_json(ra)
        assert join_a["otherlife_user_id"] == "user_b" and join_a["type"] == "join"

        # Client B must immediately receive existing peer snapshot of user_a
        snap_b = await ws_recv_json(rb)
        assert snap_b["otherlife_user_id"] == "user_a" and snap_b["position"] == [0.0, 0.0, 0.0]

        pkt_a1 = dict(pkt_a0, type="state_update", sequence=2, position=[10.0, 20.0, 0.0], motion_state="walk")
        await ws_send_json(wa, pkt_a1)
        recv_b = await ws_recv_json(rb)
        assert recv_b["otherlife_user_id"] == "user_a" and recv_b["position"] == [10.0, 20.0, 0.0]

        pkt_b1 = dict(pkt_b0, type="state_update", sequence=2, position=[15.0, 22.0, 1.5], rotation=[0.0, 0.0, 0.707, 0.707], motion_state="run")
        await ws_send_json(wb, pkt_b1)
        recv_a = await ws_recv_json(ra)
        assert recv_a["otherlife_user_id"] == "user_b" and recv_a["motion_state"] == "run"

        # Test out-of-order sequence rejection
        await ws_send_json(wa, pkt_a1)
        err_ooo = await ws_recv_json(ra)
        assert err_ooo["type"] == "error" and err_ooo["error"] == "invalid_or_out_of_order_sequence"

        # Test forbidden SL asset payload rejection
        bad_pkt = dict(pkt_a1, sequence=3, asset_uuid="00000000-0000-0000-0000-000000000001")
        await ws_send_json(wa, bad_pkt)
        err_asset = await ws_recv_json(ra)
        assert err_asset["type"] == "error" and err_asset["error"] == "forbidden_sl_asset_payload"

        # Disconnect Client B -> Client A must receive peer_remove
        wb.write(encode_ws_frame(b"", opcode=0x8))
        await wb.drain()
        wb.close()
        remove_msg = await ws_recv_json(ra)
        assert remove_msg["type"] == "peer_remove" and remove_msg["otherlife_user_id"] == "user_b"

        # Reconnect Client B and resume sync
        rb2, wb2 = await ws_connect("127.0.0.1", port)
        pkt_b2 = dict(pkt_b1, sequence=3, position=[18.0, 25.0, 0.0], motion_state="idle")
        await ws_send_json(wb2, pkt_b2)
        recv_a2 = await ws_recv_json(ra)
        assert recv_a2["otherlife_user_id"] == "user_b" and recv_a2["position"] == [18.0, 25.0, 0.0]

        wa.close()
        wb2.close()
        print("M4 TWO-CLIENT WEBSOCKET SYNC TEST PASSED")
    finally:
        server.close()
        server_task.cancel()


if __name__ == "__main__":
    asyncio.run(run_test())
