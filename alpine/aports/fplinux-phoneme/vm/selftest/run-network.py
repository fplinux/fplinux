#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise a packaged ARM MIDlet against independent loopback peers."""

from __future__ import annotations

import hashlib
import http.server
import os
import socketserver
import ssl
import subprocess
import sys
import threading
from contextlib import ExitStack
from pathlib import Path
from typing import TYPE_CHECKING, cast

if TYPE_CHECKING:
    import socket

PAYLOAD = bytes(range(256)) * 128


class HttpPeer(http.server.BaseHTTPRequestHandler):
    """Serve a fixed payload and independently hash uploads."""

    protocol_version = "HTTP/1.1"

    def log_message(self, _format: str, *_args: object) -> None:
        """Discard HTTP access logs during self-test."""

    def _respond(self, data: bytes) -> None:
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(data)

    def do_GET(self) -> None:
        """Serve the fixed test payload."""
        if self.path in ("/stalled-media", "/stalled-chunked-media"):
            self.send_response(200)
            self.send_header("Content-Type", "audio/x-wav")
            if self.path == "/stalled-media":
                self.send_header("Content-Length", "4")
            else:
                self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            if self.path == "/stalled-chunked-media":
                self.wfile.write(b"1\r\nX\r\n")
            self.wfile.flush()
            threading.Event().wait(10)
            return
        if self.path == "/unsupported-media":
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if self.path == "/large-media":
            self._respond(b"\0" * (2 * 1024 * 1024 + 1))
            return
        if self.path.startswith("/mime/"):
            content_type = {
                "/mime/wav": "audio/x-wav",
                "/mime/octet": "application/octet-stream; charset=binary",
                "/mime/lookalike": "application/octet-stream-other",
                "/mime/tone": "audio/x-tone-seq",
            }.get(self.path)
            if content_type is not None:
                self.send_response(200)
                self.send_header("Content-Type", content_type)
                self.send_header("Content-Length", "4")
                self.end_headers()
                self.wfile.write(b"RIFF")
                return
        if self.path != "/payload":
            self.send_error(404)
            return
        self._respond(PAYLOAD)

    def do_HEAD(self) -> None:
        """Serve the payload headers without a body."""
        self.do_GET()

    def do_POST(self) -> None:
        """Return the digest of the body received by the server."""
        if self.path != "/upload" or self.headers.get("X-Fixture") != "binary-post":
            self.send_error(400)
            return
        digest = hashlib.sha256()
        if self.headers.get("Transfer-Encoding") == "chunked":
            while size := int(self.rfile.readline(), 16):
                digest.update(self.rfile.read(size))
                if self.rfile.read(2) != b"\r\n":
                    self.send_error(400)
                    return
            self.rfile.readline()
        else:
            digest.update(self.rfile.read(int(self.headers["Content-Length"])))
        self._respond(digest.hexdigest().encode())


class EchoServer(socketserver.ThreadingTCPServer):
    """Provide the TLS configuration for an echo peer."""

    tls_context: ssl.SSLContext | None = None


class TcpPeer(socketserver.BaseRequestHandler):
    """Echo bytes received over a stream."""

    def handle(self) -> None:
        """Echo one TCP or TLS connection."""
        with self.request as connection:
            if context := cast("EchoServer", self.server).tls_context:
                try:
                    with context.wrap_socket(connection, server_side=True) as encrypted:
                        self._echo(encrypted)
                except ConnectionError, ssl.SSLError:
                    pass
            else:
                self._echo(connection)

    @staticmethod
    def _echo(connection: socket.socket) -> None:
        while data := connection.recv(4096):
            connection.sendall(data)


class UdpPeer(socketserver.BaseRequestHandler):
    """Echo single datagrams without combining requests."""

    def handle(self) -> None:
        """Return exactly the packet received from this sender."""
        data, endpoint = self.request
        endpoint.sendto(data, self.client_address)


def start(stack: ExitStack, server: socketserver.TCPServer) -> int:
    stack.enter_context(server)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    stack.callback(server.shutdown)
    return cast("tuple[str, int]", server.server_address)[1]


def tls_context(work: Path) -> tuple[ssl.SSLContext, Path]:
    cert = work / "server.crt"
    key = work / "server.key"
    subprocess.run(
        [
            "openssl",
            "req",
            "-x509",
            "-newkey",
            "rsa:2048",
            "-nodes",
            "-subj",
            "/CN=network.test",
            "-days",
            "1",
            "-addext",
            "subjectAltName=IP:127.0.0.1,DNS:network.test",
            "-keyout",
            key,
            "-out",
            cert,
        ],
        capture_output=True,
        check=True,
    )
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(cert, key)
    return context, cert


def run_midlet(
    jar: Path,
    prefix: Path,
    settings: dict[str, str | int],
    *,
    test_case: str,
    expected: str,
) -> None:
    descriptor = jar.with_suffix(".jad")
    properties = [
        "MIDlet-Name: Network fixture",
        "MIDlet-Version: 1.0",
        "MIDlet-Vendor: FPLinux",
        f"MIDlet-Jar-URL: {jar.name}",
        f"MIDlet-Jar-Size: {jar.stat().st_size}",
        f"Test-Host: {settings['Host']}",
        f"Test-Case: {test_case}",
        *(f"Test-{name}: {value}" for name, value in settings.items() if name != "Host"),
    ]
    descriptor.write_text("\n".join(properties) + "\n", encoding="utf-8")
    for mode in ("", "1"):
        result = subprocess.run(
            [
                os.environ["FPLINUX_PM_QEMU_ARM"],
                "-L",
                prefix,
                os.environ["FPLINUX_PM_HEADLESS"],
                "--timeout-ms",
                "30000",
                descriptor,
            ],
            check=False,
            env={**os.environ, "FPLINUX_PHONEME_JIT": mode},
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=45,
        )
        print(result.stdout, end="")
        if result.returncode or expected not in result.stdout.splitlines():
            raise SystemExit(f"phoneME network fixture failed: {test_case}, JIT={mode!r}")


def main(jar: Path) -> None:
    work = jar.parent
    sysroot = Path(os.environ["FPLINUX_PM_SYSROOT"])
    context, cert = tls_context(work)
    trust_root = work / "network-trust"
    ca_file = trust_root / "etc/ssl/certs/ca-certificates.crt"
    ca_file.parent.mkdir(parents=True)
    ca_file.write_bytes(cert.read_bytes())
    (trust_root / "etc/hosts").write_text(
        "127.0.0.1 localhost network.test\n::1 localhost\n", encoding="ascii"
    )
    (trust_root / "lib").symlink_to(sysroot / "lib")
    (trust_root / "usr").symlink_to(sysroot / "usr")
    server_names: set[str | None] = set()
    context.set_servername_callback(lambda _connection, name, _context: server_names.add(name))
    with ExitStack() as stack:
        loopback = ("127.0.0.1", 0)
        http_server = http.server.ThreadingHTTPServer(loopback, HttpPeer)
        https_server = http.server.ThreadingHTTPServer(loopback, HttpPeer)
        https_server.socket = context.wrap_socket(https_server.socket, server_side=True)
        tcp = EchoServer(loopback, TcpPeer)
        tls = EchoServer(loopback, TcpPeer)
        tls.tls_context = context
        udp = socketserver.ThreadingUDPServer(loopback, UdpPeer)
        ports = {
            "HTTP": start(stack, http_server),
            "HTTPS": start(stack, https_server),
            "TCP": start(stack, tcp),
            "TLS": start(stack, tls),
            "UDP": start(stack, udp),
        }
        run_midlet(
            jar,
            trust_root,
            {"Host": "network.test", **ports},
            test_case="roundtrip",
            expected="PM-NETWORK pass",
        )
        if "network.test" not in server_names:
            message = "phoneME network fixture did not send SNI"
            raise SystemExit(message)
        run_midlet(
            jar,
            sysroot,
            {"Host": "127.0.0.1", **ports},
            test_case="unknown-ca",
            expected="PM-NETWORK tls reject certificate 8",
        )


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())
