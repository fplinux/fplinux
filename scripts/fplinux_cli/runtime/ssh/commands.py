# SPDX-License-Identifier: GPL-2.0-only
"""OpenSSH command and configuration policy."""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import tempfile
import threading
from contextlib import suppress
from typing import TYPE_CHECKING, Any

from .errors import fail

if TYPE_CHECKING:
    from collections.abc import Callable
    from typing import IO, BinaryIO

SSH_PORT = 22
_REMOTE_PATH = re.compile(r"/(?:[A-Za-z0-9._-]+/)*[A-Za-z0-9._-]+")


def require_tool(name: str) -> str:
    path = shutil.which(name)
    if path is None:
        fail(f"required host tool is missing: {name}")
    return path


def ssh_policy_options(
    *,
    usb_serial: str,
    known_hosts: str,
    host_address: str,
    connect_timeout: int = 5,
) -> list[tuple[str, str]]:
    """Bind public-key authentication to one phone without ambient client routing."""
    return [
        ("BatchMode", "yes"),
        ("ServerAliveInterval", "5"),
        ("ServerAliveCountMax", "3"),
        ("IdentitiesOnly", "yes"),
        ("IdentityAgent", "none"),
        ("PasswordAuthentication", "no"),
        ("KbdInteractiveAuthentication", "no"),
        ("PreferredAuthentications", "publickey"),
        ("NumberOfPasswordPrompts", "0"),
        ("StrictHostKeyChecking", "yes"),
        ("UserKnownHostsFile", known_hosts),
        ("HostKeyAlias", f"fplinux-{usb_serial}"),
        ("CheckHostIP", "no"),
        ("ClearAllForwardings", "yes"),
        ("ForwardAgent", "no"),
        ("ForwardX11", "no"),
        ("Tunnel", "no"),
        ("PermitLocalCommand", "no"),
        ("ProxyCommand", "none"),
        ("ProxyJump", "none"),
        ("BindAddress", host_address),
        ("ConnectTimeout", str(connect_timeout)),
        ("ConnectionAttempts", "1"),
        ("LogLevel", "ERROR"),
    ]


def _ssh_option_values(
    session: dict[str, Any],
    *,
    connect_timeout: int = 5,
    global_known_hosts: str = "/dev/null",
) -> list[tuple[str, str]]:
    """Combine the phone policy with Unix identity and direct connection ownership."""
    return [
        ("ControlMaster", "no"),
        ("ControlPersist", "no"),
        ("ControlPath", "none"),
        ("IdentityFile", str(session["private_key"])),
        ("GlobalKnownHostsFile", global_known_hosts),
        *ssh_policy_options(
            usb_serial=session["usb_serial"],
            known_hosts=str(session["known_hosts"]),
            host_address=str(session["host_address"]),
            connect_timeout=connect_timeout,
        ),
    ]


def ssh_options(session: dict[str, Any], *, connect_timeout: int = 5) -> list[str]:
    """Quote session paths for OpenSSH's own option parser."""
    arguments = ["-F", "/dev/null"]
    for name, value in _ssh_option_values(session, connect_timeout=connect_timeout):
        rendered = value
        if name in {"IdentityFile", "UserKnownHostsFile"}:
            if session.get("card_access"):
                rendered = rendered.replace("%", "%%")
            rendered = ssh_config_value(rendered)
        arguments.extend(("-o", f"{name}={rendered}"))
    return arguments


def ssh_config_value(value: str) -> str:
    """Quote an OpenSSH configuration argument without allowing a new directive."""
    if any(character in value for character in ("\0", "\n", "\r")):
        fail("SSH configuration value is not a single line")
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def _ssh_config_directive(name: str, value: str) -> str:
    """Render one directive, preserving OpenSSH's hard-coded ``none`` sentinels."""
    literal_none = {"ControlPath", "IdentityAgent", "ProxyCommand", "ProxyJump"}
    rendered = "none" if name in literal_none and value == "none" else ssh_config_value(value)
    return f"    {name} {rendered}\n"


def ssh_config(session: dict[str, Any], *, global_known_hosts: str = "/dev/null") -> str:
    """Create a direct, session-scoped OpenSSH configuration for ``ssh -F``."""
    directives = [
        ("HostName", str(session["phone_address"])),
        ("User", "root"),
        ("Port", str(SSH_PORT)),
        *_ssh_option_values(session, global_known_hosts=global_known_hosts),
    ]
    return "".join(
        (
            "Host fplinux\n",
            *(_ssh_config_directive(name, value) for name, value in directives),
        )
    )


def ssh_argv(
    session: dict[str, Any],
    command: str | None = None,
    *,
    connect_timeout: int = 5,
) -> list[str]:
    argv = [
        require_tool("ssh"),
        *ssh_options(session, connect_timeout=connect_timeout),
        f"root@{session['phone_address']}",
    ]
    if command is not None:
        argv.append(command)
    return argv


_CARD_PROGRESS_STAGES = {
    b"card-sending",
    b"card-writing",
    b"card-verifying",
    b"card-selecting",
    b"card-syncing",
    b"card-pending",
    b"card-ready",
}
_CARD_PROGRESS_COUNTS = {b"card-sending", b"card-writing", b"card-verifying"}
_CARD_PROGRESS_LINE_BYTES = 256


def _card_progress(line: bytes) -> tuple[str, int | None, int | None] | None:
    fields = line.split(b" ")
    if (
        len(fields) not in (2, 4)
        or fields[0] != b"FPLINUX_CARD_PROGRESS"
        or fields[1] not in _CARD_PROGRESS_STAGES
    ):
        return None
    stage = fields[1]
    if len(fields) == 2:
        return stage.decode("ascii"), None, None
    if stage not in _CARD_PROGRESS_COUNTS or not fields[2].isdigit() or not fields[3].isdigit():
        return None
    completed, total = int(fields[2]), int(fields[3])
    if not 0 <= completed <= total <= 0xFFFFFFFFFFFFFFFF or not total:
        return None
    return stage.decode("ascii"), completed, total


def _read_card_progress(
    source: IO[bytes],
    diagnostic: IO[bytes],
    progress: Callable[[str, int | None, int | None], None],
) -> None:
    """Drain stderr while retaining raw diagnostics and bounded protocol lines."""
    pending = bytearray()
    oversized = False
    while chunk := os.read(source.fileno(), 4096):
        diagnostic.write(chunk)
        parts = chunk.split(b"\n")
        for index, part in enumerate(parts):
            if not oversized:
                if len(pending) + len(part) > _CARD_PROGRESS_LINE_BYTES:
                    pending.clear()
                    oversized = True
                else:
                    pending.extend(part)
            if index == len(parts) - 1:
                continue
            if not oversized and (record := _card_progress(bytes(pending))) is not None:
                progress(*record)
            pending.clear()
            oversized = False


def run_with_input(
    argv: list[str],
    write: Callable[[IO[bytes]], None],
    *,
    creationflags: int = 0,
    progress: Callable[[str, int | None, int | None], None] | None = None,
) -> subprocess.CompletedProcess[str]:
    """Send input and collect diagnostics, optionally observing writer progress live."""
    with (
        tempfile.TemporaryFile() as stdout,
        tempfile.TemporaryFile() as stderr,
        subprocess.Popen(
            [argv[0], "-T", *argv[1:]],
            stdin=subprocess.PIPE,
            stdout=stdout,
            stderr=subprocess.PIPE if progress is not None else stderr,
            creationflags=creationflags,
        ) as process,
    ):
        reader: threading.Thread | None = None
        reader_errors: list[BaseException] = []
        try:
            if progress is not None:
                source = process.stderr
                if source is None:
                    fail("SSH error pipe is unavailable")
                callback = progress

                def read_progress() -> None:
                    try:
                        _read_card_progress(source, stderr, callback)
                    except BaseException as error:  # noqa: BLE001 -- propagate thread failures.
                        reader_errors.append(error)
                        with suppress(ProcessLookupError):
                            process.kill()

                thread = threading.Thread(target=read_progress)
                thread.start()
                reader = thread
            if process.stdin is None:
                fail("SSH input pipe is unavailable")
            try:
                with process.stdin:
                    write(process.stdin)
            except BrokenPipeError:
                # A reader that rejects the card can close the channel before taking input.
                pass
            status = process.wait()
        except BaseException:
            with suppress(ProcessLookupError):
                process.kill()
            raise
        finally:
            if reader is not None:
                reader.join()
            if process.stderr is not None:
                process.stderr.close()
        if reader_errors:
            raise reader_errors[0]
        stdout.seek(0)
        stderr.seek(0)
        return subprocess.CompletedProcess(
            argv,
            status,
            stdout.read().decode(errors="replace"),
            stderr.read().decode(errors="replace"),
        )


def remote_path(value: str, name: str) -> str:
    """Admit an absolute phone filename that is safe in the remote shell."""
    if len(value) > 200 or _REMOTE_PATH.fullmatch(value) is None:
        fail(f"{name} must be an absolute file path using only letters, digits, '.', '_', '-'")
    if any(component.strip(".") == "" for component in value.split("/")[1:]):
        fail(f"{name} must not contain dot-only path components")
    return value


def upload_space_check(directory: str, size: int) -> str:
    """Require space for the staged file and filesystem overhead."""
    free_kib = size // 1024 + 64
    return (
        f"[ -d '{directory}' ] && free=$(stat -f -c '%a %S' '{directory}') && "
        "set -- $free && "
        f'[ "$(($1 * $2 / 1024))" -ge {free_kib} ]'
    )


def upload_publication(temporary: str, destination: str, digest: str, size: int) -> str:
    """Verify a same-directory temporary file before replacing the destination."""
    return (
        f"got=$(sha256sum '{temporary}'); got=${{got%% *}}; "
        f"size=$(wc -c < '{temporary}'); "
        f'[ "$got" = \'{digest}\' ] && [ "$size" -eq {size} ] && '
        f"[ ! -d '{destination}' ] && [ ! -L '{destination}' ] && "
        f"mv -f '{temporary}' '{destination}'"
    )


def stream_stderr_detail(stream: BinaryIO) -> str:
    """Return a bounded diagnostic separate from binary transfer data."""
    stream.seek(0, os.SEEK_END)
    stream.seek(max(0, stream.tell() - 4096))
    return stream.read().decode("utf-8", errors="replace").strip()
