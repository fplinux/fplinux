# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the production MRE socket broker with local peers."""

from __future__ import annotations

import socket
import ssl
import threading
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path

APORT = ROOT / "alpine/aports/fplinux-mre"


@pytest.fixture
def broker_executable(
    tmp_path_factory: pytest.TempPathFactory,
) -> Iterator[Path]:
    with c_build_directory(tmp_path_factory, "mre-socket-broker") as directory:
        executable = directory / "socket-broker"
        compile_c(
            executable,
            [
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{APORT}",
                f"-I{ROOT / 'lib/fplinux-shared'}",
                str(ROOT / "tests/host_tool/mre/socket-broker.c"),
                str(APORT / "brokers/socket-broker.c"),
                str(APORT / "brokers/socket-tls.c"),
                str(APORT / "brokers/network-interface.c"),
                str(APORT / "ipc/mre-socket.c"),
                "-lcares",
                "-lmbedtls",
                "-lmbedx509",
                "-lmbedcrypto",
                "-ltinycbor",
            ],
            name="compile production MRE socket broker",
        )
        yield executable


def test_bsd_stream_and_legacy_udp_preserve_io_boundaries(broker_executable: Path) -> None:
    run_process(
        [str(broker_executable)],
        name="MRE broker TCP, UDP and DNS",
        timeout=10,
        check=True,
    )


def test_broker_socket_options_roundtrip_through_metadata(broker_executable: Path) -> None:
    run_process(
        [str(broker_executable), "--options"],
        name="MRE broker socket option metadata",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    ("host", "trust", "success"),
    [("localhost", False, False), ("localhost", True, True), ("127.0.0.1", True, False)],
)
def test_tls_verifies_certificate_and_hostname(
    broker_executable: Path, tmp_path: Path, host: str, *, trust: bool, success: bool
) -> None:
    cert, key = tmp_path / "cert.pem", tmp_path / "key.pem"
    run_process(
        [
            "openssl",
            "req",
            "-x509",
            "-newkey",
            "rsa:2048",
            "-nodes",
            "-keyout",
            str(key),
            "-out",
            str(cert),
            "-days",
            "1",
            "-subj",
            "/CN=localhost",
            "-addext",
            "subjectAltName=DNS:localhost",
        ],
        name="generate local TLS certificate",
        timeout=10,
        check=True,
    )
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(8)
        received = bytearray()

        def serve() -> None:
            try:
                conn, _ = listener.accept()
                with conn:
                    conn.settimeout(8)
                    with context.wrap_socket(conn, server_side=True) as tls:
                        while chunk := tls.recv(1024):
                            received.extend(chunk)
            except ssl.SSLError:
                pass  # The client rejects an untrusted or mismatched certificate.

        thread = threading.Thread(target=serve, daemon=True)
        thread.start()
        run_process(
            [
                str(broker_executable),
                str(listener.getsockname()[1]),
                host,
                str(cert) if trust else "-",
                str(int(success)),
            ],
            name="MRE broker TLS loopback",
            timeout=10,
            check=True,
        )
        thread.join(timeout=8)
        assert not thread.is_alive()
        if success:
            assert received == b"accepted TLS data\0"
