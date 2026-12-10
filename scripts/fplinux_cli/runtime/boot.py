# SPDX-License-Identifier: GPL-2.0-only
"""Boot an admitted bundle or authenticate its existing USB session."""

from __future__ import annotations

import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from dataclasses import dataclass
from functools import partial
from pathlib import Path
from typing import TYPE_CHECKING, Any

from fplinux_cli.runtime.ssh import session as ssh_session
from fplinux_cli.runtime.ssh import transport as ssh_transport

from .bundle import (
    adapter_path,
    boots_system_card,
    fail,
    host_preflight,
    load_adapter,
    service_bundle,
)
from .connection import SessionResumedError, require_boot_features

if TYPE_CHECKING:
    from collections.abc import Callable, Iterator
    from types import FrameType
    from typing import Literal, TextIO

    from .bundle import ValidatedBundle
    from .events import RunLog

USB_RULES_FILE = Path("/etc/udev/rules.d/60-fplinux.rules")
BOOTROM_RESTART = "/usr/libexec/fplinux/restart-bootrom"
BOOT_ID = re.compile(r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}")


@dataclass(frozen=True)
class RestartSource:
    """Bind a warm reboot to its authenticated session and guest mode."""

    connection: tuple[Any, dict[str, Any]]
    mode: Literal["ram", "reader", "system-card"] = "ram"

    @property
    def command(self) -> str:
        """Use the helper mode matching the running system."""
        return BOOTROM_RESTART if self.mode == "ram" else f"{BOOTROM_RESTART} --{self.mode}"

    @property
    def description(self) -> str:
        """Name the source in preflight and restart errors."""
        return "running system card" if self.mode == "system-card" else "RAM session"


class _ReaderReturnedError(Exception):
    """A saved reader appeared before the cold RAM loader acquired BootROM."""

    def __init__(self, session: dict[str, Any]) -> None:
        super().__init__("The saved reader is available")
        self.session = session


def _boot_bundle(
    admitted: ValidatedBundle, *, features: int, boot_purpose: int
) -> ValidatedBundle:
    """Select the artifact for the explicit handoff without changing the admitted manifest."""
    if type(features) is not int or not 0 <= features <= 0xF:
        fail("Boot features must be a four-bit mask")
    if type(boot_purpose) is not int or boot_purpose not in (0, 1):
        fail("Boot purpose must select the user or reader image")
    if boots_system_card(admitted.runtime):
        if features or boot_purpose:
            fail("System-card bootstrap does not accept RAM features or reader purpose")
        return admitted
    if boot_purpose == 1:
        if features:
            fail("The service reader cannot enable user features")
        return service_bundle(admitted)
    service = admitted.runtime["service"]
    if service is not None and admitted.runtime["image"] == service["image"]:
        fail("The service image cannot be used for a user RAM boot")
    return admitted


def prepare_usb_access(bundle: Path) -> None:
    """Install the phone access rules without replacing existing local rules."""
    if USB_RULES_FILE.exists():
        return
    rules = bundle / "60-fplinux.rules"
    if not rules.is_file():
        fail("The phone USB access rules are missing")
    sudo = shutil.which("sudo")
    udevadm = shutil.which("udevadm")
    if sudo is None or udevadm is None:
        fail("sudo and udevadm are required for the initial phone USB access setup")
    for command in (
        [sudo, "install", "-m", "0644", str(rules), str(USB_RULES_FILE)],
        [sudo, udevadm, "control", "--reload-rules"],
    ):
        # Keep helper output out of the shell data stream without hiding sudo prompts.
        result = subprocess.run(command, check=False, stdout=2)
        if result.returncode:
            fail("Phone USB access setup was not completed; restart the launcher to try again")


@contextmanager
def _watch_previous_connection(
    previous: tuple[Any, dict[str, Any]] | None,
    reader: tuple[Any, dict[str, Any]] | None = None,
) -> Iterator[tuple[Callable[[], None] | None, Callable[[], None]]]:
    """Observe the old USB device without delaying a native BootROM listener."""
    cancelled = threading.Event()
    if previous is None and reader is None:
        yield None, cancelled.set
        return

    def observe(connection: tuple[Any, dict[str, Any]]) -> bool:
        transport, session = connection
        while not cancelled.is_set():
            try:
                if transport.usb_present(session, cancelled=cancelled.is_set):
                    return True
            except subprocess.TimeoutExpired:
                continue
            cancelled.wait(0.25)
        return False

    with ThreadPoolExecutor(max_workers=2, thread_name_prefix="fplinux-usb") as executor:
        future = executor.submit(observe, previous) if previous is not None else None
        reader_future = executor.submit(observe, reader) if reader is not None else None

        def resume_if_present() -> None:
            if (
                reader is not None
                and reader_future is not None
                and reader_future.done()
                and reader_future.result()
            ):
                raise _ReaderReturnedError(reader[1])
            if previous is not None and future is not None and future.done() and future.result():
                raise SessionResumedError(previous[1])

        try:
            yield resume_if_present, cancelled.set
        finally:
            cancelled.set()


def run_bundle(  # noqa: PLR0913 -- boot inputs and their resource destinations are distinct.
    admitted: ValidatedBundle,
    emit: Callable[[str], None],
    *,
    device_data: Path | None = None,
    prepared_data_sha256: str | None = None,
    output: TextIO | None = None,
    session_root: Path,
    loader_trace: bool = False,
    log: Path,
    restart_from: RestartSource | None = None,
    features: int,
    boot_purpose: int,
) -> tuple[Any, dict[str, Any]]:
    """Select a returning Linux session or a positively detected fresh BootROM."""
    admitted = _boot_bundle(admitted, features=features, boot_purpose=boot_purpose)
    if boot_purpose == 1 and (device_data is not None or prepared_data_sha256 is not None):
        fail("The service reader cannot receive prepared device data")
    previous = (
        saved_bundle_connection(admitted, session_root=session_root)
        if restart_from is None
        else None
    )
    reader = None
    if boot_purpose == 0 and restart_from is None and not boots_system_card(admitted.runtime):
        reader_root = session_root.parent / "reader" / "session"
        if reader_root.exists():
            reader = saved_bundle_connection(service_bundle(admitted), session_root=reader_root)
    resumed: tuple[Any, dict[str, Any]] | None = None
    returned_reader: tuple[Any, dict[str, Any]] | None = None
    watcher = (
        _watch_previous_connection(previous, reader)
        if reader is not None
        else _watch_previous_connection(previous)
    )
    with watcher as (on_wait, stop_watching):

        def progress(stage: str) -> None:
            if stage in {"device-found", "ram-loader-start"}:
                stop_watching()
            emit(stage)

        try:
            connection = _run_new_bundle(
                admitted,
                progress,
                device_data=device_data,
                prepared_data_sha256=prepared_data_sha256,
                output=output,
                session_root=session_root,
                loader_trace=loader_trace,
                log=log,
                on_wait=on_wait,
                restart_from=restart_from,
                features=features,
                boot_purpose=boot_purpose,
            )
        except _ReaderReturnedError as found:
            if reader is None:
                raise
            returned_reader = reader[0], found.session
        except SessionResumedError as found:
            if previous is None:
                raise
            resumed = previous[0], found.session
        else:
            return connection
    if returned_reader is not None:
        reconnect_saved_connection(
            service_bundle(admitted),
            returned_reader,
            prepared_data_sha256=None,
            features=0,
            boot_purpose=1,
        )
        fail("A phone session in another mode is running; safely shut it down first")
    if resumed is None:
        fail("The previous phone session could not be resumed")
    connection = reconnect_saved_connection(
        admitted,
        resumed,
        prepared_data_sha256=prepared_data_sha256,
        features=features,
        boot_purpose=boot_purpose,
    )
    emit("session-resumed")
    return connection


def _read_boot_id(
    connection: tuple[Any, dict[str, Any]], *, restart_from: RestartSource | None = None
) -> str:
    transport, session = connection
    command = "cat /proc/sys/kernel/random/boot_id"
    if restart_from is not None:
        command = f"{restart_from.command} --check && {command}"
    result = transport.run_remote(session, command, capture_output=True, shared=True, timeout=10)
    boot_id = result.stdout.strip()
    matched_boot_id = None if result.returncode else BOOT_ID.fullmatch(boot_id)
    if matched_boot_id is None:
        detail = result.stderr.strip() or "the phone did not report a valid boot ID"
        subject = restart_from.description if restart_from is not None else "RAM session"
        fail(f"Cannot verify the {subject}: {detail}")
    return matched_boot_id.group()


def request_bootrom_restart(
    source: RestartSource, usb_port: Path | str, previous_boot_id: str, emit: Callable[[str], None]
) -> None:
    """Wait for the detached restart helper's acknowledgement on the current phone."""
    transport, session = source.connection
    if transport.require_usb_port(session) != usb_port:
        fail("The running phone moved to another USB port before the restart")
    # Receive the helper's acknowledgement without holding its SSH session open.
    expected_boot_id = shlex.quote(previous_boot_id)
    command = (
        "set -eu\n"
        "boot_id=$(cat /proc/sys/kernel/random/boot_id)\n"
        f'if [ "$boot_id" != {expected_boot_id} ]; then\n'
        "    echo 'The phone boot changed before the restart' >&2\n"
        "    exit 1\n"
        "fi\n"
        "restart_dir=$(mktemp -d /run/fplinux-bootrom.XXXXXX)\n"
        'reply_pipe="$restart_dir/reply"\n'
        'errors="$restart_dir/errors"\n'
        """trap 'rm -f -- "${reply_pipe:?}" "${errors:?}"; rmdir -- "${restart_dir:?}"' EXIT\n"""
        'mkfifo "$reply_pipe"\n'
        f'nohup {source.command} </dev/null >"$reply_pipe" 2>"$errors" &\n'
        'if IFS= read -r reply <"$reply_pipe" && [ "$reply" = restart-requested ]; then\n'
        "    printf '%s\\n' \"$reply\"\n"
        "else\n"
        '    cat "$errors" >&2\n'
        '    [ -z "$reply" ] || printf \'%s\\n\' "$reply" >&2\n'
        "    exit 1\n"
        "fi"
    )
    timeout = 60 if source.mode == "system-card" else 15
    result = transport.run_remote(
        session, command, capture_output=True, shared=True, timeout=timeout
    )
    if result.returncode or result.stdout.strip() != "restart-requested":
        detail = result.stderr.strip() or "the phone did not acknowledge the request"
        fail(f"Cannot restart the {source.description}: {detail}")
    emit("restart-requested")


def verify_restarted_session(
    connection: tuple[Any, dict[str, Any]],
    previous_boot_id: str,
    *,
    output: TextIO | None = None,
) -> None:
    """Confirm that the authenticated connection belongs to a new Linux boot."""
    boot_id = _read_boot_id(connection)
    if boot_id == previous_boot_id:
        fail("The phone did not start a new Linux session")
    print(f"Previous boot ID: {previous_boot_id}", file=output)
    print(f"New boot ID: {boot_id}", file=output)


def _run_new_bundle(  # noqa: PLR0913 -- the waiting observer preserves the admitted boot inputs.
    admitted: ValidatedBundle,
    emit: Callable[[str], None],
    *,
    device_data: Path | None = None,
    prepared_data_sha256: str | None = None,
    output: TextIO | None = None,
    session_root: Path,
    loader_trace: bool = False,
    log: Path,
    on_wait: Callable[[], None] | None = None,
    restart_from: RestartSource | None = None,
    features: int,
    boot_purpose: int,
) -> tuple[Any, dict[str, Any]]:
    """Load RAM and keep keys only when the authenticated handoff succeeds."""
    host_preflight()
    bundle, runtime = admitted.root, admitted.runtime
    usb_port: Path | str | None = None
    previous_boot_id = None
    if restart_from is not None:
        transport, restart_session = restart_from.connection
        usb_port = transport.require_usb_port(restart_session)
        previous_boot_id = _read_boot_id(restart_from.connection, restart_from=restart_from)
        on_wait = partial(request_bootrom_restart, restart_from, usb_port, previous_boot_id, emit)
    if os.name == "nt":
        from fplinux_cli.runtime.windows.boot import boot_archive  # noqa: PLC0415

        if admitted.windows is None:
            fail("This bundle has no admitted Windows host tools")
        if usb_port is not None and not isinstance(usb_port, str):
            fail("Cannot identify the Windows USB location of the running phone")
        windows_options: dict[str, Any] = (
            {"bootrom_location": usb_port, "previous_boot_id": previous_boot_id}
            if usb_port is not None
            else {}
        )
        return boot_archive(
            admitted.windows,
            device_data,
            prepared_data_sha256=prepared_data_sha256,
            events=emit,
            log=log,
            session_root=session_root,
            loader_trace=loader_trace,
            on_wait=on_wait,
            features=features,
            boot_purpose=boot_purpose,
            **windows_options,
        )
    image = bundle / runtime["image"]
    adapter = load_adapter(bundle / adapter_path(runtime))
    adapter.validate_linux_runtime(runtime, image=image)
    if usb_port is not None and not isinstance(usb_port, Path):
        fail("Cannot identify the Linux USB port of the running phone")
    session = None
    previous_handlers: dict[signal.Signals, Any] = {}

    def stop_session(signum: int, _frame: FrameType | None) -> None:
        raise SystemExit(128 + signum)

    for signum in (signal.SIGHUP, signal.SIGINT, signal.SIGTERM):
        previous_handlers[signum] = signal.signal(signum, stop_session)
    try:
        session = ssh_session.prepare_session(
            image,
            runtime["personalization"],
            runtime["target"],
            runtime["usb"]["linux_gadget"],
            runtime_root=session_root,
            bundle_generation=admitted.generation,
            prepared_data_sha256=prepared_data_sha256,
            features=features,
            boot_purpose=boot_purpose,
        )
        if not USB_RULES_FILE.exists():
            emit("usb-access-setup")
            prepare_usb_access(bundle)
        platform_options: dict[str, Any] = {}
        if loader_trace:
            platform_options["loader_trace"] = True
        if on_wait is not None:
            platform_options["on_wait"] = on_wait
        if usb_port is not None:
            platform_options["bootrom_port"] = usb_port
        ready: dict[str, Any] = adapter.run(
            bundle,
            runtime,
            session,
            expected_device_identity=admitted.device_identity,
            events=emit,
            device_data=device_data,
            output=output,
            features=features,
            boot_purpose=boot_purpose,
            **platform_options,
        )
        if previous_boot_id is not None:
            verify_restarted_session((ssh_transport, ready), previous_boot_id, output=output)
    finally:
        original_error = sys.exception()
        try:
            if session is not None:
                ssh_session.finish_session(session)
        except OSError, SystemExit:
            if original_error is None:
                raise
        finally:
            for signum, handler in previous_handlers.items():
                signal.signal(signum, handler)
    emit("complete")
    return ssh_transport, ready


def saved_bundle_connection(
    admitted: ValidatedBundle,
    *,
    session_root: Path,
) -> tuple[Any, dict[str, Any]] | None:
    """Read retained credentials without mistaking temporary USB absence for power loss."""
    host_preflight()
    runtime = admitted.runtime
    if os.name == "nt":
        from fplinux_cli.runtime.windows.host import WindowsHost  # noqa: PLC0415
        from fplinux_cli.runtime.windows.transport import WindowsTransport  # noqa: PLC0415

        if admitted.windows is None:
            fail("This bundle has no admitted Windows host tools")
        transport: Any = WindowsTransport(
            WindowsHost(),
            admitted.windows.tools,
            wait_seconds=runtime["usb"]["linux_gadget"]["wait_seconds"],
        )
        session = transport.load_saved_session(runtime["target"], session_root=session_root)
    else:
        transport = ssh_transport
        session = ssh_session.load_saved_session(runtime["target"], runtime_root=session_root)
    return (transport, session) if session is not None else None


def reconnect_saved_connection(
    admitted: ValidatedBundle,
    connection: tuple[Any, dict[str, Any]],
    *,
    prepared_data_sha256: str | None = None,
    features: int,
    boot_purpose: int,
) -> tuple[Any, dict[str, Any]]:
    """Authenticate the original keys, RAM identity and selected build after a replug."""
    admitted = _boot_bundle(admitted, features=features, boot_purpose=boot_purpose)
    transport, session = connection
    if transport is ssh_transport:
        ssh_session.require_prepared_content(
            session,
            bundle_generation=admitted.generation,
            prepared_data_sha256=prepared_data_sha256,
        )
    elif session["generation"] != admitted.generation:
        fail("The running phone uses a different build")
    elif session["prepared_data_sha256"] != prepared_data_sha256:
        fail("The running phone uses different prepared phone data; shut it down first")
    session = transport.reacquire_bound_session(
        session, expected_device_identity=admitted.device_identity
    )
    if not boots_system_card(admitted.runtime):
        require_boot_features(
            (transport, session),
            expected_features=features,
            expected_boot_purpose=boot_purpose,
        )
    return transport, session


def reconnect_live_bundle(  # noqa: PLR0913 -- saved identity and boot policy are distinct inputs.
    admitted: ValidatedBundle,
    *,
    session_root: Path,
    prepared_data_sha256: str | None = None,
    required: bool = False,
    features: int,
    boot_purpose: int,
) -> tuple[Any, dict[str, Any]] | None:
    """Wait for a requested saved session; otherwise probe its current USB presence."""
    admitted = _boot_bundle(admitted, features=features, boot_purpose=boot_purpose)
    connection = saved_bundle_connection(admitted, session_root=session_root)
    if connection is None:
        if required:
            fail("No saved SSH session is available; start the powered-off phone first")
        return None
    transport, session = connection
    if not required and not transport.usb_present(session):
        return None
    return reconnect_saved_connection(
        admitted,
        connection,
        prepared_data_sha256=prepared_data_sha256,
        features=features,
        boot_purpose=boot_purpose,
    )


def other_build_restart_source(
    connection: tuple[Any, dict[str, Any]],
    *,
    prepared_data_sha256: str | None,
    features: int,
) -> RestartSource:
    """Authenticate a live RAM session saved by another build before replacing it."""
    transport, session = connection
    if session["prepared_data_sha256"] != prepared_data_sha256:
        fail(
            "the running phone uses different prepared phone data; "
            "shut it down before using this data"
        )
    session = transport.reacquire_bound_session(session, expected_device_identity=None)
    require_boot_features(
        (transport, session), expected_features=features, expected_boot_purpose=0
    )
    return RestartSource((transport, session))


CLOCK_STATUS = re.compile(r"system=(?P<system>[0-9]+) rtc=(?P<rtc>kept|written|failed)")


def boot_connection(  # noqa: PLR0913 -- loaded content and owned session/log roots stay explicit.
    admitted: ValidatedBundle,
    session_root: Path,
    log: RunLog,
    emit: Callable[[str], None],
    *,
    capsule: Path | None,
    prepared_data_sha256: str | None,
    loader_trace: bool,
    restart_from: RestartSource | None = None,
    features: int,
    boot_purpose: int,
) -> tuple[Any, dict[str, Any]]:
    resumed = False

    def progress(stage: str) -> None:
        nonlocal resumed
        if stage == "session-resumed":
            resumed = True
        emit(stage)

    with log.capture() as output:
        connection = run_bundle(
            admitted,
            progress,
            device_data=capsule,
            prepared_data_sha256=prepared_data_sha256,
            output=output,
            session_root=session_root,
            loader_trace=loader_trace,
            log=log.path,
            restart_from=restart_from,
            features=features,
            boot_purpose=boot_purpose,
        )
    if not resumed:
        sync_clock(connection, log)
    return connection


def sync_clock(connection: tuple[Any, dict[str, Any]], log: RunLog) -> None:
    """Set fresh RAM sessions from host UTC and report the phone's clock outcome."""
    transport, session = connection
    host_seconds = int(time.time())
    with log.capture():
        result = transport.run_remote(
            session, f"fplinux-clock {host_seconds}", capture_output=True, shared=True
        )
    status = CLOCK_STATUS.fullmatch(result.stdout.strip())
    detail = result.stderr.strip().splitlines()
    reason = detail[-1] if detail else f"unexpected clock status (exit {result.returncode})"
    if status is None:
        log.message(f"fplinux ssh: phone clock was not set: {reason}")
        return
    phone_time = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(int(status["system"])))
    if status["rtc"] == "failed":
        log.message(
            f"fplinux ssh: phone clock set to {phone_time}, but its RTC was not written: {reason}"
        )
        return
    log.message(f"Phone clock set to {phone_time} (RTC {status['rtc']}).")
