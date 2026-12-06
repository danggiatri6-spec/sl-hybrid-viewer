#!/usr/bin/env python3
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
