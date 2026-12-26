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

import asyncio
import subprocess
import sys
from server import OtherlifeSyncServer


async def main():
    srv = OtherlifeSyncServer(timeout_sec=10.0)
    server = await asyncio.start_server(srv.handle_client, "127.0.0.1", 0)
    port = server.sockets[0].getsockname()[1]
    server_task = asyncio.create_task(server.serve_forever())

    exe_path = sys.argv[1]
    try:
        proc = await asyncio.create_subprocess_exec(
            exe_path, str(port),
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.STDOUT,
        )
        out, _ = await asyncio.wait_for(proc.communicate(), timeout=15.0)
        print(out.decode("utf-8", errors="replace").strip())
        sys.exit(proc.returncode)
    finally:
        server.close()
        server_task.cancel()


if __name__ == "__main__":
    asyncio.run(main())
