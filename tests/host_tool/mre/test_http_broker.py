# SPDX-License-Identifier: GPL-2.0-only
"""Run the production HTTP broker against a controlled loopback peer."""

from __future__ import annotations

import os
import socket
import time
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path
    from subprocess import Popen

APORT = ROOT / "alpine/aports/fplinux-mre"


@pytest.fixture(scope="module")
def http_broker(tmp_path_factory: pytest.TempPathFactory) -> Iterator[Path]:
    with c_build_directory(tmp_path_factory, "mre-http-broker") as directory:
        executable = directory / "http-broker"
        compile_c(
            executable,
            [
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{APORT}",
                str(ROOT / "tests/host_tool/mre/http-broker.c"),
                str(APORT / "brokers/http-broker.c"),
                str(APORT / "brokers/network-interface.c"),
                "-lcurl",
            ],
            name="compile production MRE HTTP broker",
        )
        yield executable


@pytest.mark.parametrize(
    ("url_host", "request_host"),
    [
        ("127.0.0.1", "127.0.0.1"),
        ("local%EF%BD%88ost", "localhost"),  # U+FF48 is normalized by IDN.
    ],
)
def test_get_range_preserves_request_target_and_returns_final_headers_and_raw_content(
    http_broker: Path, url_host: str, request_host: str
) -> None:
    final_headers = (
        b"HTTP/1.1 206 Partial Content\r\n"
        b"Content-Range: bytes 3-6/10\r\n"
        b"Content-Encoding: gzip\r\n"
        b"Transfer-Encoding: chunked\r\n"
        b"Connection: close\r\n\r\n"
    )
    with socket.create_server(("127.0.0.1", 0)) as server:
        port = server.getsockname()[1]

        def reply(_process: Popen[str], deadline: float) -> None:
            server.settimeout(max(0, deadline - time.monotonic()))
            connection, _ = server.accept()
            with connection, connection.makefile("rb") as request:
                connection.settimeout(max(0, deadline - time.monotonic()))
                assert request.readline() == b"GET /a/../%2f?order=%7e HTTP/1.1\r\n"
                headers = []
                for line in iter(request.readline, b""):
                    if line == b"\r\n":
                        break
                    headers.append(line)
                assert b"Range: bytes=3-6\r\n" in headers
                assert f"Host: {request_host}:{port}\r\n".encode() in headers
                connection.sendall(
                    b"HTTP/1.1 103 Early Hints\r\nLink: </early>\r\n\r\n"
                    + final_headers
                    + b"4\r\ndata\r\n0\r\nX-Trailer: ignored\r\n\r\n"
                )

        result = run_process(
            [str(http_broker), f"http://{url_host}:{port}/a/../%2f?order=%7e"],
            name="MRE HTTP broker loopback Range request",
            timeout=10,
            env=os.environ | {"http_proxy": "http://127.0.0.1:1", "no_proxy": ""},
            while_running=reply,
            check=True,
        )

    assert result.stdout == ("1 0 206\n" + final_headers.decode().replace("\r\n", "\n") + "data")


def test_connection_refusal_reports_transport_error_without_http_status(http_broker: Path) -> None:
    with socket.socket() as unused_port:
        unused_port.bind(("127.0.0.1", 0))
        port = unused_port.getsockname()[1]
        result = run_process(
            [str(http_broker), f"http://127.0.0.1:{port}/"],
            name="MRE HTTP broker connection refusal",
            timeout=10,
            check=True,
        )

    assert result.stdout == "1 7 0\n"


def test_post_streams_upload_and_download_beyond_one_wire_segment(http_broker: Path) -> None:
    expected_response = b"FPLinux HTTP\n" * 4096
    with socket.create_server(("127.0.0.1", 0)) as server:
        port = server.getsockname()[1]

        def reply(_process: Popen[str], deadline: float) -> None:
            server.settimeout(max(0, deadline - time.monotonic()))
            connection, _ = server.accept()
            with connection, connection.makefile("rb") as request:
                connection.settimeout(max(0, deadline - time.monotonic()))
                assert request.readline() == b"POST /upload HTTP/1.1\r\n"
                headers = {}
                for line in iter(request.readline, b"\r\n"):
                    assert line
                    field, value = line.rstrip(b"\r\n").split(b":", 1)
                    headers[field.lower()] = value.strip()
                assert headers[b"content-length"] == b"34000"
                if headers.get(b"expect") == b"100-continue":
                    connection.sendall(b"HTTP/1.1 100 Continue\r\n\r\n")
                assert request.read(34000) == b"A" * 10000 + b"B" * 12000 + b"C" * 12000
                connection.sendall(
                    b"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: "
                    + str(len(expected_response)).encode()
                    + b"\r\n\r\n"
                    + expected_response
                )

        result = run_process(
            [str(http_broker), f"http://127.0.0.1:{port}/upload", "post"],
            name="MRE HTTP broker streamed POST",
            timeout=10,
            while_running=reply,
            check=True,
        )

    headers, body = result.stdout.split("\n\n", 1)
    assert headers.startswith("1 0 200\nHTTP/1.1 200 OK\n")
    assert body.encode() == expected_response


@pytest.mark.parametrize("status", [302, 303, 307, 308])
def test_streamed_post_returns_redirect_without_replaying_body(
    http_broker: Path, status: int
) -> None:
    with socket.create_server(("127.0.0.1", 0)) as server:
        port = server.getsockname()[1]

        def reply(_process: Popen[str], deadline: float) -> None:
            server.settimeout(max(0, deadline - time.monotonic()))
            connection, _ = server.accept()
            with connection, connection.makefile("rb") as request:
                connection.settimeout(max(0, deadline - time.monotonic()))
                assert request.readline() == b"POST /upload HTTP/1.1\r\n"
                headers = {}
                for line in iter(request.readline, b"\r\n"):
                    assert line
                    field, value = line.rstrip(b"\r\n").split(b":", 1)
                    headers[field.lower()] = value.strip()
                if headers.get(b"expect") == b"100-continue":
                    connection.sendall(b"HTTP/1.1 100 Continue\r\n\r\n")
                assert request.read(34000) == b"A" * 10000 + b"B" * 12000 + b"C" * 12000
                connection.sendall(
                    f"HTTP/1.1 {status} Redirect\r\n".encode()
                    + b"Location: http://127.0.0.1:1/target\r\n"
                    + b"Content-Length: 0\r\nConnection: close\r\n\r\n"
                )

        result = run_process(
            [str(http_broker), f"http://127.0.0.1:{port}/upload", "post-redirect"],
            name="MRE HTTP broker non-replayable POST redirect",
            timeout=10,
            while_running=reply,
            check=True,
        )
    assert result.stdout.startswith(f"1 0 {status}\n")
