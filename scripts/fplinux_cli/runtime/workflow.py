# SPDX-License-Identifier: GPL-2.0-only
"""Own launch diagnostics and the interactive SSH lifetime."""

from __future__ import annotations

import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import traceback
from contextlib import contextmanager
from functools import partial
from pathlib import Path
from typing import TYPE_CHECKING, Any, Literal

from fplinux_cli.common import replace_file_atomically, sha256_file

from . import boot
from . import phone_data as phone_data_runtime
from .bundle import admit_bundle, boots_system_card, fail, host_preflight
from .connection import ConnectionLostError, ReconnectFailure, ReconnectObservation
from .events import Progress, RunLog
from .operations import (
    CardRequest,
    NandRequest,
    PrepareRequest,
    RunRequest,
    session_selection_error,
)
from .state import exclusive_lock, private_directory

if TYPE_CHECKING:
    from collections.abc import Callable, Iterator
    from types import FrameType

    from fplinux_cli.device_data.inputs import FirmwareInput

    from .bundle import ValidatedBundle

    CardInspector = Callable[[tuple[Any, dict[str, Any]], RunLog], None]
    CardInstaller = Callable[
        [tuple[Any, dict[str, Any]], dict[str, tuple[FirmwareInput, ...]], RunLog], bool | None
    ]
    CardWriterFactory = Callable[[ValidatedBundle], CardInstaller]


class RemoteExit(SystemExit):
    """Preserve an SSH exit status without treating it as a host signal."""


@contextmanager
def cancellation_signals() -> Iterator[None]:
    """Let preparation and journal cleanup run before an external cancellation exits."""

    def cancel(signum: int, _frame: FrameType | None) -> None:
        if signum == signal.SIGINT:
            raise KeyboardInterrupt
        raise SystemExit(128 + signum)

    signals = [signal.SIGINT, signal.SIGTERM]
    if hasattr(signal, "SIGHUP"):
        signals.append(signal.SIGHUP)
    previous = {signum: signal.signal(signum, cancel) for signum in signals}
    try:
        yield
    finally:
        for signum, handler in previous.items():
            signal.signal(signum, handler)


def report_runtime_error(
    error: BaseException, log: RunLog | None, *, private_detail: bool = False
) -> tuple[str, int]:
    """Report one runtime failure and return its journal status and exit code."""
    if isinstance(error, KeyboardInterrupt) or (
        isinstance(error, SystemExit)
        and not isinstance(error, RemoteExit)
        and error.code in (129, 130, 143)
    ):
        if log is not None:
            log.message("Cancelled. Cancelling does not power the phone off.")
        code = error.code if isinstance(error, SystemExit) and isinstance(error.code, int) else 130
        return "interrupted", code
    if log is not None:
        traceback.print_exception(error, file=log.stream)
    if isinstance(error, ReconnectFailure):
        if log is not None and error.diagnostic:
            log.record(f"SSH reconnect probe stderr:\n{error.diagnostic}")
        messages = {
            ReconnectObservation.UNKNOWN: "The last connection state is unknown.",
            ReconnectObservation.USB_ABSENT: "At the last check, USB was absent.",
            ReconnectObservation.NETWORK_NOT_READY: (
                "USB was present, but the phone network was not ready."
            ),
            ReconnectObservation.SSH_NOT_AUTHENTICATED: (
                "The phone network was ready, but SSH was not authenticated."
            ),
        }
        message = (
            f"{messages[error.observation]} Keep USB and power connected; "
            "check the connection and retry."
        )
        if log is not None:
            log.message(message)
        else:
            print(message, file=sys.stderr, flush=True)
    if isinstance(error, subprocess.TimeoutExpired):
        detail = f"Computer connection setup timed out after {error.timeout:g} seconds."
    elif private_detail and log is not None:
        detail = (
            "Could not prepare or verify the selected runtime. See the private log for details."
        )
    elif isinstance(error, OSError) and error.filename is not None:
        detail = error.strerror or "A computer or connection operation failed."
    else:
        detail = str(error)
    for prefix in ("FPLinux: ", "fplinux: ", "fplinux run: ", "fplinux ssh: "):
        detail = detail.removeprefix(prefix)
    print(f"FPLinux: {detail}", file=sys.stderr, flush=True)
    code = error.code if isinstance(error, SystemExit) and isinstance(error.code, int) else 1
    return "failed", code


def announce_log(log: RunLog) -> None:
    """Show one copyable journal path without mixing it into command output."""
    message = f"Log: {log.path}"
    print(message, file=sys.stderr, flush=True)
    log.record(message)


def interactive_shell(
    connection: tuple[Any, dict[str, Any]],
    log: RunLog,
    *,
    reconnect: Callable[[tuple[Any, dict[str, Any]]], tuple[Any, dict[str, Any]]],
) -> None:
    """Reauthenticate interrupted interactive SSH without replaying remote commands."""
    while True:
        transport, session = connection
        log.message("Opening SSH. Type exit or press Ctrl+D to close the terminal.")
        try:
            status = transport.run_shell(session)
        except ConnectionLostError:
            log.message("SSH was connected before the connection was lost.")
            log.event("connection-lost", invitation="")
            with log.capture():
                connection = reconnect(connection)
            log.event("session-resumed", invitation="")
            continue
        if status:
            raise RemoteExit(status)
        log.message("SSH terminal closed. Open the same launcher to connect again.")
        return


def _run_phone(  # noqa: PLR0913 -- progress and card operations have independent lifetimes.
    request: RunRequest | PrepareRequest | CardRequest,
    admitted: ValidatedBundle,
    data: Path,
    log: RunLog,
    emit: Callable[[str], None],
    *,
    inspect_card: CardInspector | None = None,
    install_card: CardInstaller | None = None,
) -> Literal["completed", "repeat-required", "awaiting-first-boot"]:
    bundle, runtime = admitted.root, admitted.runtime
    system_card = boots_system_card(runtime)
    spec = phone_data_runtime.device_data_spec(bundle, runtime)
    selected = None
    card_action = isinstance(request, CardRequest)
    prepare_only = isinstance(request, PrepareRequest)
    warm_restart = isinstance(request, RunRequest) and request.warm_restart
    other_build_restart = (
        isinstance(request, RunRequest) and request.warm_restart and request.allow_other_build
    )
    restart_card_cid = (
        request.card_cid if isinstance(request, CardRequest) and request.warm_restart else None
    )
    restart_supported = (
        sys.platform in {"linux", "win32"}
        and runtime.get("profile") is None
        and "warm-fdl1" in runtime.get("assets", {})
    )
    if warm_restart and not restart_supported:
        fail("--warm-restart requires a supported RAM build on a Linux or Windows host")
    if restart_card_cid is not None and not restart_supported:
        fail("Warm system-card restart requires a supported RAM reader build")
    auto_restart_reader = (
        restart_supported
        and spec is not None
        and spec.nand is not None
        and not (warm_restart or prepare_only or card_action)
    )

    def reader_progress(stage: str) -> None:
        if stage != "complete":
            emit("reader-ready" if stage == "ssh-ready" else stage)

    firmware = {}
    card_needs_data = isinstance(request, CardRequest) and request.action in {"install", "update"}
    needs_data = not system_card and (not card_action or card_needs_data)
    if spec is not None and needs_data:
        from fplinux_cli.device_data.store import locked_phone_store  # noqa: PLC0415

        with locked_phone_store(runtime["target"], root=request.phone_data) as store:
            prepare = not warm_restart
            if prepare:
                reader_restart = None
                if restart_card_cid is not None:
                    from .live import system_card_restart  # noqa: PLC0415 -- card action only.

                    with log.capture():
                        reader_restart = system_card_restart(admitted, restart_card_cid)
                result = phone_data_runtime.prepare_phone_data(
                    admitted,
                    data,
                    log,
                    reader_progress if auto_restart_reader else emit,
                    store=store,
                    replace=isinstance(request, PrepareRequest) and request.replace,
                    loader_trace=request.loader_trace,
                    retain_reader=card_action,
                    defer_reader_finish=auto_restart_reader,
                    restart_from=reader_restart,
                    operation=(
                        f"card {request.action}"
                        if isinstance(request, CardRequest) and card_needs_data
                        else "ram"
                        if isinstance(request, RunRequest)
                        else None
                    ),
                )
                if (
                    result.fresh_read
                    and result.reader_used
                    and (card_action or auto_restart_reader)
                ):
                    with log.capture():
                        reader_connection = boot.reconnect_live_bundle(
                            admitted,
                            session_root=data / "reader/session",
                            prepared_data_sha256=None,
                            required=True,
                            features=0,
                            boot_purpose=1,
                        )
                    if reader_connection is None:
                        fail("The phone left its RAM preparation session")
                    phone_data_runtime.finish_reader(reader_connection, data, log, progress=None)
                if prepare_only:
                    return "completed"
                if result.fresh_read:
                    return "repeat-required"
                if result.unsupported:
                    prepared = {}
                elif result.selected is None:
                    fail("The prepared phone data did not satisfy its receipt")
                else:
                    prepared = result.selected
            else:
                prepared = phone_data_runtime.selected_phone_data(admitted, spec, store, log=log)
            if card_action:
                firmware = prepared
            else:
                selected = prepared
    elif prepare_only:
        fail("This bundle boots directly and does not require phone-data preparation")
    if not system_card and (not card_action or card_needs_data):
        mask = phone_data_runtime.feature_mask(
            runtime, firmware if card_action else selected or {}
        )
        log.message(phone_data_runtime.describe_features(mask))
    if isinstance(request, CardRequest):
        if not card_needs_data or spec is None:
            restart_from = None
            if restart_card_cid is not None:
                from .live import system_card_restart  # noqa: PLC0415

                with log.capture():
                    restart_from = system_card_restart(admitted, restart_card_cid)
            phone_data_runtime._reader_connection(  # noqa: SLF001 -- shared reader boot boundary.
                admitted,
                data,
                log,
                emit,
                loader_trace=request.loader_trace,
                restart_from=restart_from,
                inspection=request.action == "inspect",
            )
        with log.capture():
            reader_connection = boot.reconnect_live_bundle(
                admitted,
                session_root=data / "reader/session",
                prepared_data_sha256=None,
                required=True,
                features=0,
                boot_purpose=1,
            )
        if reader_connection is None:
            fail("The phone left its RAM preparation session")
        if inspect_card is not None:
            inspect_card(reader_connection, log)
        elif install_card is not None:
            card_result = install_card(reader_connection, firmware, log)
            awaiting_first_boot = request.action == "update" and card_result is True
            phone_data_runtime.finish_reader(
                reader_connection,
                data,
                log,
                progress=None,
                restart=False,
                card_pending=awaiting_first_boot,
            )
            if awaiting_first_boot:
                log.message("The selected system awaits its first confirmed boot.")
                return "awaiting-first-boot"
            if request.action == "update":
                return "completed"
            log.message("System card verified. Power off the phone before starting from the card.")
        return "completed"
    restart_from = None
    if not warm_restart and not system_card and (data / "reader").exists():
        with log.capture():
            reader_connection = boot.reconnect_live_bundle(
                admitted,
                session_root=data / "reader/session",
                prepared_data_sha256=None,
                features=0,
                boot_purpose=1,
            )
        if reader_connection is not None:
            with phone_data_runtime.preparation_progress(reader_connection, log) as progress:
                if not auto_restart_reader:
                    phone_data_runtime.finish_reader(
                        reader_connection, data, log, progress=progress, repeat_action=False
                    )
                else:
                    phone_data_runtime.require_reader_storage_released(
                        reader_connection, data, log
                    )
            if auto_restart_reader:
                restart_from = boot.RestartSource(reader_connection, mode="reader")
    if system_card:
        contents = None
        mask = 0
    else:
        contents = phone_data_runtime.selected_capsule(selected)
    identity = phone_data_runtime.content_identity(contents)
    connection = None
    if restart_from is None:
        if other_build_restart:
            from .live import (  # noqa: PLC0415 -- same-scope build replacement.
                select_other_build_restart_source,
            )

            log.message("Checking the live RAM session from another build...")
            restart_from = select_other_build_restart_source(
                admitted,
                session_root=data / "session",
                prepared_data_sha256=identity,
                features=mask,
            )
        else:
            log.message("Checking the saved phone connection...")
            with log.capture():
                connection = boot.reconnect_live_bundle(
                    admitted,
                    session_root=data / "session",
                    prepared_data_sha256=identity,
                    required=warm_restart,
                    features=mask,
                    boot_purpose=0,
                )
            if warm_restart and connection is not None:
                restart_from = boot.RestartSource(connection)
    if restart_from is not None or connection is None:
        from_reader = restart_from is not None and restart_from.mode == "reader"
        if from_reader:
            log.message("Phone data is ready. Keep USB connected while FPLinux restarts.")
        elif other_build_restart:
            log.message("Restarting the live RAM session into the selected build...")
        elif warm_restart:
            log.message("Restarting FPLinux in RAM...")
        else:
            log.message(
                "Starting FPLinux from microSD..." if system_card else "Starting FPLinux..."
            )

        def restart_progress(stage: str) -> None:
            emit("waiting-for-restart" if stage == "waiting-for-device" else stage)

        with tempfile.TemporaryDirectory(prefix=".boot-", dir=data) as temporary:
            staging = private_directory(Path(temporary))
            capsule = None
            if contents is not None:
                capsule = staging / "device-data.cpio"
                replace_file_atomically(capsule, contents, 0o600)
            connection = boot.boot_connection(
                admitted,
                data / "session",
                log,
                restart_progress if from_reader else emit,
                capsule=capsule,
                prepared_data_sha256=identity,
                loader_trace=request.loader_trace,
                restart_from=restart_from,
                features=mask,
                boot_purpose=0,
            )
        if from_reader:
            shutil.rmtree(data / "reader")
    else:
        log.message("Connecting to the running phone...")
    if not os.isatty(0):
        log.message("No interactive terminal is attached; the loader is complete.")
    else:
        interactive_shell(
            connection,
            log,
            reconnect=partial(
                boot.reconnect_saved_connection,
                admitted,
                prepared_data_sha256=identity,
                features=mask,
                boot_purpose=0,
            ),
        )
    return "completed"


def _operation_name(
    request: RunRequest | PrepareRequest | NandRequest | CardRequest, runtime: dict[str, Any]
) -> str:
    if isinstance(request, CardRequest):
        return f"card-{request.action}"
    if isinstance(request, NandRequest):
        return f"nand-{request.action}"
    if isinstance(request, PrepareRequest):
        return "prepare"
    return "card-boot" if boots_system_card(runtime) else "ram"


def record_optional_apks(admitted: ValidatedBundle, log: RunLog) -> None:
    """Record the admitted profile's optional APK directory only when its files match."""
    manifest_path = admitted.root / "build-manifest.json"
    if not manifest_path.is_file():
        return
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    files = manifest.get("files", {})
    packages = {
        name: record
        for name, record in files.items()
        if name.startswith("apks/") and name.endswith(".apk") and name.count("/") == 1
    }
    if not packages:
        return
    for name, record in packages.items():
        path = admitted.root / name
        if (
            path.is_symlink()
            or not path.is_file()
            or path.stat().st_size != record.get("size")
            or sha256_file(path) != record.get("sha256")
        ):
            return
    log.record(f"Optional APKs: {(admitted.root / 'apks').resolve()}")


def run_phone(  # noqa: PLR0913 -- card operations are separate from bundle and log paths.
    request: RunRequest | PrepareRequest | NandRequest | CardRequest,
    bundle: Path,
    data_root: Path,
    log_root: Path,
    *,
    inspect_card: CardInspector | None = None,
    install_card: CardInstaller | None = None,
    prepare_card: CardWriterFactory | None = None,
    log: RunLog | None = None,
) -> int:
    """Run the shared workflow with diagnostics and one state lock through SSH exit."""
    status = "failed"
    admission = False
    try:
        if isinstance(request, RunRequest) and (error := session_selection_error(request)):
            fail(error)
        data = private_directory(data_root)
        lock = exclusive_lock(
            data / ".launcher.lock",
            message="Another launcher is already open. Close it before starting this one.",
        )
        with lock, cancellation_signals():
            private_directory(log_root)
            if log is None:
                log = RunLog(
                    log_root,
                    protect=private_directory,
                    visible=sys.stderr,
                )
                announce_log(log)
            host_preflight()
            admission = True
            admitted = admit_bundle(bundle)
            admission = False
            record_optional_apks(admitted, log)
            runtime = admitted.runtime
            operation = _operation_name(request, runtime)
            log.operation = operation
            log.message(
                f"FPLinux — {runtime['identity']['target']['display_name']} — "
                f"{operation} — build {runtime['release_id']}"
            )
            log.progress(Progress(operation, "action", "started", scope="action"))
            if prepare_card is not None:
                admission = True
                install_card = prepare_card(admitted)
                admission = False
            current_log = log

            def emit(stage: str) -> None:
                invitation = (
                    "Waiting for the running phone to restart into BootROM..."
                    if (
                        (isinstance(request, RunRequest) and request.warm_restart)
                        or (
                            isinstance(request, CardRequest)
                            and request.warm_restart
                            and request.card_cid is not None
                        )
                    )
                    else runtime["adapter"]["boot_instructions"]
                )
                current_log.event(stage, invitation=invitation)

            if isinstance(request, NandRequest):
                phone_data_runtime.run_nand(
                    admitted,
                    data,
                    log,
                    emit,
                    action=request.action,
                    output=request.output,
                    phone_data=request.phone_data,
                )
                outcome = "completed"
            else:
                outcome = _run_phone(
                    request,
                    admitted,
                    data,
                    log,
                    emit,
                    inspect_card=inspect_card,
                    install_card=install_card,
                )
            if outcome == "completed":
                log.progress(Progress(operation, "action", "completed", scope="action"))
            else:
                log.progress(Progress(operation, outcome, "running", scope="action"))
            status = "success" if outcome == "completed" else "pending"
            return 0
    except (
        KeyboardInterrupt,
        OSError,
        ValueError,
        SystemExit,
        subprocess.TimeoutExpired,
    ) as error:
        status, code = report_runtime_error(error, log, private_detail=admission)
        return code
    finally:
        if log is not None:
            log.close(status)
