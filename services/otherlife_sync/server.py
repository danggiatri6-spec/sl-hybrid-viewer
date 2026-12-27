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
Otherlife M4 Minimal Localhost WebSocket Sync Server (RFC 6455, pure stdlib asyncio).
Synchronizes only Otherlife world state (position, rotation, motion_state, grounded).
Never stores, relays, or accepts SL asset files or asset reconstruction payloads.
"""

import asyncio
import base64
import hashlib
import json
import math
import struct
import time
from dataclasses import dataclass
from typing import Dict, Optional, Tuple

WS_MAGIC = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
FORBIDDEN_KEYS = {"asset_uuid", "mesh_data", "texture_data", "sl_inventory", "sl_credentials"}


@dataclass
class ClientSession:
    reader: asyncio.StreamReader
    writer: asyncio.StreamWriter
    world_id: str = ""
    session_id: str = ""
    user_id: str = ""
    avatar_instance_id: str = ""
    last_sequence: int = 0
    last_seen: float = 0.0
    last_pos: Optional[Tuple[float, float, float]] = None


def encode_ws_frame(payload: bytes, opcode: int = 0x1) -> bytes:
    header = bytearray([0x80 | opcode])
    length = len(payload)
    if length < 126:
        header.append(length)
    elif length < 65536:
        header.append(126)
        header.extend(struct.pack("!H", length))
    else:
        header.append(127)
        header.extend(struct.pack("!Q", length))
    return bytes(header) + payload


async def read_ws_frame(reader: asyncio.StreamReader) -> Tuple[int, bytes]:
    b1, b2 = await reader.readexactly(2)
    opcode = b1 & 0x0F
    masked = (b2 & 0x80) != 0
    length = b2 & 0x7F
    if length == 126:
        length = struct.unpack("!H", await reader.readexactly(2))[0]
    elif length == 127:
        length = struct.unpack("!Q", await reader.readexactly(8))[0]
    mask_key = await reader.readexactly(4) if masked else b""
    payload = bytearray(await reader.readexactly(length))
    if masked:
        for i in range(length):
            payload[i] ^= mask_key[i % 4]
    return opcode, bytes(payload)


class OtherlifeSyncServer:
    def __init__(self, timeout_sec: float = 15.0):
        self.worlds: Dict[str, Dict[str, ClientSession]] = {}
        self.timeout_sec = timeout_sec

    async def send_json(self, session: ClientSession, data: dict) -> None:
        frame = encode_ws_frame(json.dumps(data, separators=(",", ":")).encode("utf-8"))
        session.writer.write(frame)
        await session.writer.drain()

    async def broadcast(self, world_id: str, sender_id: str, data: dict) -> None:
        peers = self.worlds.get(world_id, {})
        for uid, peer in list(peers.items()):
            if uid != sender_id:
                try:
                    await self.send_json(peer, data)
                except Exception:
                    pass

    async def remove_client(self, session: ClientSession) -> None:
        if not session.world_id or not session.user_id:
            return
        peers = self.worlds.get(session.world_id)
        if peers and session.user_id in peers:
            del peers[session.user_id]
            await self.broadcast(
                session.world_id,
                session.user_id,
                {
                    "protocol_version": 1,
                    "type": "peer_remove",
                    "world_id": session.world_id,
                    "session_id": session.session_id,
                    "otherlife_user_id": session.user_id,
                    "avatar_instance_id": session.avatar_instance_id,
                    "sequence": session.last_sequence + 1,
                    "timestamp_ms": int(time.time() * 1000),
                },
            )
            if not peers:
                del self.worlds[session.world_id]

    def validate_message(self, msg: dict, session: ClientSession) -> Optional[str]:
        if any(k in msg for k in FORBIDDEN_KEYS):
            return "forbidden_sl_asset_payload"
        if msg.get("protocol_version") != 1:
            return "unsupported_protocol_version"
        for req in ("world_id", "session_id", "otherlife_user_id", "avatar_instance_id", "sequence", "position", "rotation"):
            if req not in msg:
                return f"missing_{req}"
        seq = msg["sequence"]
        if not isinstance(seq, int) or seq <= session.last_sequence:
            return "invalid_or_out_of_order_sequence"
        pos = msg["position"]
        if not (isinstance(pos, list) and len(pos) == 3 and all(isinstance(v, (int, float)) and math.isfinite(v) and abs(v) <= 4096.0 for v in pos)):
            return "position_out_of_bounds"
        return None

    async def handle_client(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        session = ClientSession(reader=reader, writer=writer, last_seen=time.monotonic())
        try:
            raw_req = await reader.readuntil(b"\r\n\r\n")
            headers = {}
            for line in raw_req.decode("utf-8", errors="replace").split("\r\n")[1:]:
                if ":" in line:
                    k, v = line.split(":", 1)
                    headers[k.strip().lower()] = v.strip()
            ws_key = headers.get("sec-websocket-key")
            if not ws_key:
                writer.close()
                return
            accept = base64.b64encode(hashlib.sha1((ws_key + WS_MAGIC).encode("ascii")).digest()).decode("ascii")
            resp = (
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
            )
            writer.write(resp.encode("ascii"))
            await writer.drain()

            while True:
                opcode, payload = await asyncio.wait_for(read_ws_frame(reader), timeout=self.timeout_sec)
                if opcode == 0x8:  # Close
                    break
                if opcode == 0x9:  # Ping
                    writer.write(encode_ws_frame(payload, opcode=0xA))
                    await writer.drain()
                    continue
                if opcode != 0x1:
                    continue

                session.last_seen = time.monotonic()
                msg = json.loads(payload.decode("utf-8"))
                err = self.validate_message(msg, session)
                if err:
                    await self.send_json(session, {"protocol_version": 1, "type": "error", "error": err})
                    continue

                if not session.world_id:
                    session.world_id = str(msg["world_id"])
                    session.session_id = str(msg["session_id"])
                    session.user_id = str(msg["otherlife_user_id"])
                    session.avatar_instance_id = str(msg["avatar_instance_id"])
                    peers = self.worlds.setdefault(session.world_id, {})
                    # Send snapshot of already-present peers to the newly joined client
                    for uid, peer in list(peers.items()):
                        if uid != session.user_id and peer.last_pos is not None:
                            await self.send_json(
                                session,
                                {
                                    "protocol_version": 1,
                                    "type": "state_update",
                                    "world_id": peer.world_id,
                                    "session_id": peer.session_id,
                                    "otherlife_user_id": peer.user_id,
                                    "avatar_instance_id": peer.avatar_instance_id,
                                    "sequence": peer.last_sequence,
                                    "timestamp_ms": int(time.time() * 1000),
                                    "position": list(peer.last_pos),
                                    "rotation": [0.0, 0.0, 0.0, 1.0],
                                    "motion_state": "idle",
                                    "grounded": True,
                                },
                            )
                    peers[session.user_id] = session

                session.last_sequence = msg["sequence"]
                session.last_pos = tuple(float(x) for x in msg["position"])
                await self.broadcast(session.world_id, session.user_id, msg)

        except (asyncio.IncompleteReadError, asyncio.TimeoutError, ConnectionResetError):
            pass
        finally:
            await self.remove_client(session)
            try:
                writer.close()
                await writer.wait_closed()
            except Exception:
                pass


async def main(host: str = "127.0.0.1", port: int = 8765) -> None:
    srv = OtherlifeSyncServer()
    server = await asyncio.start_server(srv.handle_client, host, port)
    async with server:
        await server.serve_forever()


if __name__ == "__main__":
    asyncio.run(main())
