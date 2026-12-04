#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise bodyless HTTP responses against a local persistent peer."""

import os
import socketserver
import subprocess
import sys
import threading
from pathlib import Path
from typing import cast


class Peer(socketserver.StreamRequestHandler):
    """Keep the connection open so EOF cannot hide an incorrect body read."""

    def handle(self) -> None:
        """Return the selected response and hold the connection open."""
        request = self.rfile.readline().split()
        while self.rfile.readline() not in (b"\r\n", b""):
            pass
        responses = {
            (b"GET", b"/204"): b"HTTP/1.1 204 No Content\r\n",
            (b"GET", b"/304"): b"HTTP/1.1 304 Not Modified\r\nContent-Length: 5\r\n",
            (b"GET", b"/204-chunked"): (
                b"HTTP/1.1 204 No Content\r\nTransfer-Encoding: chunked\r\n"
            ),
            (b"GET", b"/304-chunked"): (
                b"HTTP/1.1 304 Not Modified\r\nTransfer-Encoding: chunked\r\n"
            ),
            (b"HEAD", b"/head"): b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n",
        }
        if len(request) < 2 or (request[0], request[1]) not in responses:
            return
        self.wfile.write(responses[request[0], request[1]] + b"Connection: close\r\n\r\n")
        self.wfile.flush()
        cast("Server", self.server).release.wait(35)


class Server(socketserver.ThreadingTCPServer):
    """Serve the fixture responses on loopback."""

    daemon_threads = True

    def __init__(self) -> None:
        """Create a server with an event to release its peers."""
        self.release = threading.Event()
        super().__init__(("127.0.0.1", 0), Peer)


def main(jar: Path) -> None:
    with Server() as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            descriptor = jar.with_suffix(".jad")
            descriptor.write_text(
                "MIDlet-Name: Empty HTTP responses\n"
                "MIDlet-Version: 1.0\n"
                "MIDlet-Vendor: FPLinux\n"
                f"MIDlet-Jar-URL: {jar.name}\n"
                f"MIDlet-Jar-Size: {jar.stat().st_size}\n"
                f"Test-Port: {server.server_address[1]}\n",
                encoding="utf-8",
            )
            for mode in ("", "1"):
                result = subprocess.run(
                    [
                        os.environ["FPLINUX_PM_QEMU_ARM"],
                        "-L",
                        os.environ["FPLINUX_PM_SYSROOT"],
                        os.environ["FPLINUX_PM_HEADLESS"],
                        "--timeout-ms",
                        "30000",
                        descriptor,
                    ],
                    env={**os.environ, "FPLINUX_PHONEME_JIT": mode},
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                    timeout=40,
                    check=False,
                )
                print(result.stdout, end="")
                if result.returncode or "PM-HTTP-EMPTY pass" not in result.stdout.splitlines():
                    raise SystemExit(f"phoneME bodyless HTTP fixture failed, JIT={mode!r}")
        finally:
            server.release.set()
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())
