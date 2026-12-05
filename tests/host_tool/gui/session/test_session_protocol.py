# SPDX-License-Identifier: GPL-2.0-only
"""Host session packets and receive errors over real seqpacket sockets."""

from __future__ import annotations

import shlex
from pathlib import Path

from tests import ROOT
from tests.c_harness import compile_c, session_wire_sources
from tests.process import run_process


def run_harness(tmp_path: Path, source: str, *, wraps: tuple[str, ...] = ()) -> None:
    flags = run_process(
        ["pkg-config", "--cflags", "--libs", "tinycbor"],
        name="resolve session CBOR dependency",
        timeout=10,
        check=True,
    )
    executable = tmp_path / "session-protocol"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-I",
            str(ROOT / "include/fplinux"),
            str(Path(__file__).with_name(source)),
            str(ROOT / "lib/fplinux/fplinux-ui-session.c"),
            *session_wire_sources(),
            str(ROOT / "lib/fplinux/fplinux-utf8.c"),
            *(f"-Wl,--wrap={name}" for name in wraps),
            *shlex.split(flags.stdout),
        ],
        name=f"compile {source}",
    )
    run_process(
        [str(executable)],
        name=f"run {source}",
        timeout=20,
        check=True,
    )


def test_session_packets_and_descriptor_ownership(tmp_path: Path) -> None:
    """Literal packets, distinct languages and descriptor cleanup preserve the wire contract."""
    run_harness(tmp_path, "fplinux-session-protocol-test.c")


def test_session_receive_retries_eintr_and_reports_nonblocking_empty(tmp_path: Path) -> None:
    """One interrupted receive delivers the queued frame; an empty socket reports no packet."""
    run_harness(tmp_path, "fplinux-session-protocol-transport-test.c", wraps=("recvmsg",))


def test_session_dispatch_cbor_examples(tmp_path: Path) -> None:
    """Independent packets preserve current Session, Clock and descriptor values."""
    run_harness(tmp_path, "fplinux-session-cbor-dispatch-test.c")


def test_session_document_cbor_examples(tmp_path: Path) -> None:
    """Document and storage items retain bounded values and reject malformed items."""
    run_harness(tmp_path, "fplinux-session-documents-wire-test.c")


def test_clock_client_uses_typed_session_reply(tmp_path: Path) -> None:
    """The Clock client matches the serial and operation of a typed reply."""
    lvgl = tmp_path / "lvgl"
    lvgl.mkdir()
    (lvgl / "lvgl.h").write_bytes((ROOT / "tests/host_tool/gui/support/notes_lvgl.h").read_bytes())
    executable = tmp_path / "clock-client"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{tmp_path}",
            f"-I{ROOT / 'include'}",
            f"-I{ROOT / 'include/fplinux'}",
            f"-I{ROOT / 'alpine/aports/fplinux-clocks'}",
            str(Path(__file__).with_name("fplinux-clock-client-cbor-test.c")),
            str(ROOT / "alpine/aports/fplinux-clocks/clock-client.c"),
        ],
        name="compile typed Clock client harness",
    )
    run_process([str(executable)], name="run typed Clock client harness", timeout=20, check=True)
