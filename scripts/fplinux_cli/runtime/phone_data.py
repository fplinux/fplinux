# SPDX-License-Identifier: GPL-2.0-only
"""Prepare personal phone data and own the read-only reader lifetime."""

from __future__ import annotations

import hashlib
import importlib.abc
import importlib.util
import json
import re
import shlex
import shutil
import subprocess
import sys
import threading
from contextlib import contextmanager, suppress
from dataclasses import dataclass
from typing import TYPE_CHECKING, Any, Protocol, cast

from fplinux_cli.common import replace_file_atomically

from . import boot
from .bundle import adapter_path, fail, load_adapter
from .connection import ReconnectFailure
from .state import private_directory

if TYPE_CHECKING:
    from collections.abc import Callable, Iterator
    from importlib.machinery import ModuleSpec
    from pathlib import Path
    from types import ModuleType

    from fplinux_cli.device_data.cache import SelectedPreparation
    from fplinux_cli.device_data.inputs import FirmwareInput
    from fplinux_cli.device_data.prepare import DeviceDataSpec, DeviceDataTools

    from .bundle import ValidatedBundle
    from .events import RunLog
    from .nand_stream import UnsupportedSpiNand


_platform_import_lock = threading.RLock()


class PhoneDataSource(Protocol):
    """Source-specific operations under one selected phone-store lock."""

    supports_unsupported: bool

    def current(self) -> bool:
        """Admit the saved source once for this operation."""
        ...

    def acquire(
        self,
        connection: tuple[Any, dict[str, Any]],
        progress: _PreparationProgress | None,
        identified: Callable[[str], None],
    ) -> bool:
        """Acquire a source and indicate whether the action must be repeated."""
        ...

    def verify(
        self,
        connection: tuple[Any, dict[str, Any]],
        identified: Callable[[str], None],
    ) -> None:
        """Validate a retained reader against an admitted source."""
        ...

    def selected(self) -> SelectedPreparation | None:
        """Admit prepared groups against the retained source."""
        ...

    def prepare(self) -> None:
        """Prepare and publish groups from the retained source."""
        ...


class _BundlePlatformFinder(importlib.abc.MetaPathFinder):
    """Resolve platform imports only from the admitted dependency inventory."""

    def __init__(self, admitted: ValidatedBundle) -> None:
        self.files: dict[str, tuple[Path, bool]] = {}
        for relative in admitted.runtime["adapter_dependencies"]:
            if not relative.startswith("platforms/") or not relative.endswith(".py"):
                continue
            path = admitted.root / relative
            parts = relative.removesuffix(".py").split("/")
            package = parts[-1] == "__init__"
            name = ".".join(parts[:-1] if package else parts)
            self.files[name] = (path, package)

    def find_spec(
        self, fullname: str, path: object = None, target: ModuleType | None = None
    ) -> ModuleSpec | None:
        del path, target
        if fullname != "platforms" and not fullname.startswith("platforms."):
            return None
        selected = self.files.get(fullname)
        if selected is None:
            fail(f"platform module is not in the selected bundle: {fullname}")
        source, package = selected
        return importlib.util.spec_from_file_location(
            fullname, source, submodule_search_locations=[str(source.parent)] if package else None
        )


@contextmanager
def _bundle_platform_imports(admitted: ValidatedBundle) -> Iterator[None]:
    """Use the selected sealed platform modules only while its parser is executing."""
    finder = _BundlePlatformFinder(admitted)
    with _platform_import_lock:
        previous = {
            name: module
            for name, module in sys.modules.items()
            if name == "platforms" or name.startswith("platforms.")
        }
        try:
            for name in previous:
                sys.modules.pop(name, None)
            sys.meta_path.insert(0, finder)
            yield
        finally:
            if finder in sys.meta_path:
                sys.meta_path.remove(finder)
            for name in tuple(sys.modules):
                if name == "platforms" or name.startswith("platforms."):
                    sys.modules.pop(name, None)
            sys.modules.update(previous)


def device_data_spec(bundle: Path, runtime: dict[str, Any]) -> DeviceDataSpec | None:
    descriptor = runtime["device_data"]
    if descriptor is None:
        return None
    from fplinux_cli.device_data.formats import AudioProfileContext  # noqa: PLC0415
    from fplinux_cli.device_data.prepare import DeviceDataSpec  # noqa: PLC0415

    parser = descriptor["parser"]
    originals_parser = descriptor["originals_parser"]
    ecc = descriptor["ecc_module"]
    return DeviceDataSpec(
        target=runtime["target"],
        parser=bundle / parser if parser is not None else None,
        originals_parser=bundle / originals_parser if originals_parser is not None else None,
        groups=descriptor["groups"],
        required_groups=tuple(descriptor["required_groups"]),
        audio=AudioProfileContext(
            runtime["identity"]["target"]["compatible"].encode(),
            **{
                **descriptor["audio_policy"],
                "outputs": tuple(descriptor["audio_policy"]["outputs"]),
            },
        ),
        preparation_recipe=descriptor["preparation_recipe"],
        nand=runtime["nand"],
        emmc=runtime["emmc"],
        ecc_module=bundle / ecc if ecc is not None else None,
    )


def _phone_data_tools(admitted: ValidatedBundle) -> DeviceDataTools:
    """Resolve delivered tools for the same preparation and reconnect decisions."""
    from fplinux_cli.device_data.prepare import DeviceDataTools  # noqa: PLC0415

    tool = admitted.runtime["host_tools"].get("nand_ecc")
    return DeviceDataTools(
        nand_ecc=admitted.root / tool if tool is not None else None,
        protect_private=private_directory,
    )


def _phone_source(
    admitted: ValidatedBundle,
    spec: DeviceDataSpec,
    store: Path,
    data: Path | None,
    log: RunLog | None,
) -> PhoneDataSource:
    """Ask the selected platform adapter for its source-specific operations."""
    adapter = load_adapter(admitted.root / adapter_path(admitted.runtime))
    return cast(
        "PhoneDataSource",
        adapter.phone_data_source(
            spec, _phone_data_tools(admitted), store, data=data, runtime=admitted.runtime, log=log
        ),
    )


def _current_selection(
    admitted: ValidatedBundle, spec: DeviceDataSpec, store: Path
) -> SelectedPreparation | None:
    source = _phone_source(admitted, spec, store, None, None)
    return source.selected() if source.current() else None


def selected_phone_data(
    admitted: ValidatedBundle, spec: DeviceDataSpec, store: Path, *, log: RunLog | None = None
) -> dict[str, tuple[FirmwareInput, ...]]:
    """Use only groups admitted against their current source and preparation receipt."""
    selected = _current_selection(admitted, spec, store)
    if selected is None:
        if not spec.required_declarations:
            return {}
        fail("The selected phone data has no current preparation receipt")
    if log is not None:
        for name, reason in sorted(selected.unavailable.items()):
            log.message(f"Phone data {name} unavailable: {reason}")
    return selected.groups


def current_phone_data(
    admitted: ValidatedBundle, spec: DeviceDataSpec, store: Path
) -> dict[str, tuple[FirmwareInput, ...]] | None:
    """Return admitted groups once, or None when the source or receipt is not current."""
    selected = _current_selection(admitted, spec, store)
    return None if selected is None else selected.groups


def feature_mask(runtime: dict[str, Any], selected: dict[str, tuple[FirmwareInput, ...]]) -> int:
    """Derive early hardware gates from declared groups and admitted firmware."""
    descriptor = runtime["device_data"]
    if descriptor is None:
        return 0xF
    declared = descriptor["groups"]

    def available(group: str) -> bool:
        return group not in declared or group in selected

    audio = available("audio-profile")
    radio_controller = (
        ("bluetooth" in selected or "wcn-firmware" in selected)
        and available("bluetooth")
        and available("wcn-firmware")
    )
    radio_features = descriptor["marlin2_features"]
    if radio_features is None:
        bluetooth = radio_controller and "wcn-firmware" not in declared
        fm = audio and bluetooth and "fm-radio" in selected
        wifi = False
    else:
        bluetooth = radio_controller and bool(radio_features & 2)
        fm = audio and radio_controller and bool(radio_features & 4)
        wifi = "wcn-firmware" in selected and bool(radio_features & 8)
    return int(audio) | (int(bluetooth) << 1) | (int(fm) << 2) | (int(wifi) << 3)


def describe_features(mask: int) -> str:
    """Describe the phone-data feature gates without claiming fitted hardware."""
    names = ("audio", "Bluetooth", "FM", "Wi-Fi")
    enabled = [name for bit, name in enumerate(names) if mask & (1 << bit)]
    disabled = [name for bit, name in enumerate(names) if not mask & (1 << bit)]
    return (
        f"Phone-data gates: enabled {', '.join(enabled) or 'none'}; "
        f"disabled {', '.join(disabled) or 'none'}."
    )


def capsule_bytes(
    selected: dict[str, tuple[FirmwareInput, ...]],
) -> bytes:
    from fplinux_cli.device_data.cpio import create_device_data_initramfs  # noqa: PLC0415

    return create_device_data_initramfs(selected)


def content_identity(contents: bytes | None) -> str | None:
    return hashlib.sha256(contents).hexdigest() if contents is not None else None


def selected_capsule(
    selected: dict[str, tuple[FirmwareInput, ...]] | None,
) -> bytes | None:
    """Supply firmware only when a prepared selection is present."""
    if selected is not None:
        return capsule_bytes(selected)
    return None


def _reader_connection(  # noqa: PLR0913 -- distinct boot inputs and policies stay explicit.
    admitted: ValidatedBundle,
    data: Path,
    log: RunLog,
    emit: Callable[[str], None],
    *,
    loader_trace: bool,
    restart_from: boot.RestartSource | None = None,
    inspection: bool = False,
) -> tuple[Any, dict[str, Any]]:
    reader = private_directory(data / "reader")
    if restart_from is None:
        if inspection:
            with log.capture():
                saved = boot.saved_bundle_connection(admitted, session_root=reader / "session")
            if saved is not None:
                try:
                    with log.capture():
                        return boot.reconnect_saved_connection(
                            admitted, saved, prepared_data_sha256=None, features=0, boot_purpose=1
                        )
                except (OSError, subprocess.SubprocessError, SystemExit) as error:
                    if isinstance(error, SystemExit) and error.code in (129, 130, 143):
                        raise
                    if isinstance(error, ReconnectFailure) and error.diagnostic:
                        log.record(f"SSH reconnect probe stderr:\n{error.diagnostic}")
                    log.record(f"Saved reader reconnect failed: {error}")
                    fail(
                        "Cannot reconnect the saved reader. Keep USB and power connected; "
                        "retry inspection."
                    )
        with log.capture():
            connection = boot.reconnect_live_bundle(
                admitted,
                session_root=reader / "session",
                prepared_data_sha256=None,
                features=0,
                boot_purpose=1,
            )
        if connection is not None:
            log.message("Continuing the saved read-only preparation session...")
            return connection
        log.message("First run: keep the phone powered off and disconnected.")
    else:
        log.message("Restarting the system card into the RAM reader. Keep USB connected.")
    return boot.boot_connection(
        admitted,
        reader / "session",
        log,
        emit,
        capsule=None,
        prepared_data_sha256=None,
        loader_trace=loader_trace,
        restart_from=restart_from,
        features=0,
        boot_purpose=1,
    )


class _PreparationProgress:
    """Publish optional phone feedback without changing backup or preparation results."""

    def __init__(self, connection: tuple[Any, dict[str, Any]], log: RunLog) -> None:
        self.connection = connection
        self.log = log
        self.enabled = True

    def stage(self, stage: str) -> None:
        """Publish a preparation stage without inventing a completion estimate."""
        self._publish(["--stage", stage])

    def reading(self, completed: int, total: int) -> None:
        """Publish the same measured byte counts shown by the host's NAND progress."""
        self._publish(["--stage", "reading", "--completed", str(completed), "--total", str(total)])

    def _publish(self, options: list[str]) -> None:
        if not self.enabled:
            return
        transport, session = self.connection
        command = shlex.join(
            [
                "/usr/libexec/fplinux/preparation",
                *options,
                "/run/fplinux-preparation-status",
            ]
        )
        try:
            with self.log.capture():
                result = transport.run_remote(session, command, capture_output=True, shared=True)
        except (OSError, ValueError, SystemExit, subprocess.SubprocessError) as error:
            if isinstance(error, SystemExit) and error.code in (129, 130, 143):
                raise
            reason = str(error)
        else:
            if result.returncode == 0:
                return
            reason = result.stderr.strip() or f"exit {result.returncode}"
        self.enabled = False
        self.log.message(
            "Warning: phone preparation progress is unavailable; continuing on the computer."
        )
        self.log.record(f"Phone preparation progress: {reason}")


@contextmanager
def preparation_progress(
    connection: tuple[Any, dict[str, Any]] | None, log: RunLog, *, initial: str = "waiting"
) -> Iterator[_PreparationProgress | None]:
    """Retain reader access and the original failure when preparation is interrupted."""
    progress = _PreparationProgress(connection, log) if connection is not None else None
    try:
        if progress is not None:
            progress.stage(initial)
        yield progress
    except BaseException as error:
        if progress is not None:
            cancelled = isinstance(error, KeyboardInterrupt) or (
                isinstance(error, SystemExit) and error.code in (129, 130, 143)
            )
            # A failed notification must not replace the operation's original exception.
            with suppress(BaseException):
                progress.stage("cancelled" if cancelled else "error")
        raise


def run_nand(  # noqa: PLR0913 -- the admitted connection, action and selected data stay explicit.
    admitted: ValidatedBundle,
    data: Path,
    log: RunLog,
    emit: Callable[[str], None],
    *,
    action: str,
    output: Path | None,
    phone_data: Path | None,
) -> None:
    """Use an authenticated service reader for explicit NAND commands."""
    del phone_data
    runtime = admitted.runtime
    nand = runtime["nand"]
    if not isinstance(nand, dict) or not isinstance(nand.get("raw_device"), str):
        fail("This bundle does not declare a read-only NAND reader")
    connection = _reader_connection(admitted, data, log, emit, loader_trace=False)
    if action == "backup":
        if output is None:
            fail("NAND backup requires an output path")
        from .nand_backup import read_nand_backup  # noqa: PLC0415
        from .nand_stream import UnsupportedSpiNand  # noqa: PLC0415

        try:
            read_nand_backup(connection, runtime, data, log, output=output, diagnostic=True)
        except UnsupportedSpiNand as error:
            fail(f"Unsupported NAND {error.id_bytes}; no NAND pages were read")
        return
    from .nand_identify import read_identification_report  # noqa: PLC0415

    transport, session = connection
    with log.capture():
        report = read_identification_report(
            transport, session, nand["raw_device"], diagnostics=log.record
        )
    print(report, end="", flush=True)
    log.record(report.rstrip("\n"))


def require_reader_storage_released(
    connection: tuple[Any, dict[str, Any]], data: Path, log: RunLog
) -> None:
    """Keep reader access when inspection cannot establish that storage is idle."""
    transport, session = connection
    with log.capture():
        result = transport.run_remote(
            session,
            "cat /proc/mounts && printf '\\nFPLINUX_SWAPS\\n' && cat /proc/swaps",
            capture_output=True,
            shared=True,
        )
    if result.returncode:
        fail(f"Cannot check storage; reader access is retained in {data / 'reader'}")
    mounts, separator, swaps = result.stdout.partition("\nFPLINUX_SWAPS\n")
    if not separator or not mounts.strip() or not swaps.startswith("Filename"):
        fail(f"Storage inspection was incomplete; reader access is retained in {data / 'reader'}")
    persistent = []
    for line in mounts.splitlines():
        fields = line.split()
        if not fields or not fields[0].startswith("/dev/"):
            continue
        source = fields[0]
        ram_lower = (
            len(fields) >= 4
            and re.fullmatch(r"/dev/loop[0-9]+", source) is not None
            and fields[1] in {"/run/fplinux-root/lower", "/run/fplinux-root/board"}
            and fields[2] == "squashfs"
            and "ro" in fields[3].split(",")
            and "rw" not in fields[3].split(",")
        )
        if not source.startswith("/dev/ram") and not ram_lower:
            persistent.append(source)
    active_swaps = [
        fields[0]
        for line in swaps.splitlines()[1:]
        if (fields := line.split()) and re.fullmatch(r"/dev/zram[0-9]+", fields[0]) is None
    ]
    if persistent or active_swaps:
        fail(
            "Persistent storage is still mounted or used as swap. "
            "Release it before disconnecting; "
            f"reader access is retained in {data / 'reader'}"
        )


def finish_reader(  # noqa: PLR0913 -- reader state, logging and completion policies are distinct.
    connection: tuple[Any, dict[str, Any]],
    data: Path,
    log: RunLog,
    *,
    progress: _PreparationProgress | None,
    restart: bool = True,
    repeat_action: bool = True,
    card_pending: bool = False,
) -> None:
    """Complete a standalone preparation or card operation and drop its reader state."""
    require_reader_storage_released(connection, data, log)
    if not restart:
        (progress or _PreparationProgress(connection, log)).stage(
            "card-pending" if card_pending else "card-ready"
        )
    elif progress is not None:
        progress.stage("ready")
    shutil.rmtree(data / "reader")
    if restart:
        log.message("Disconnect USB. If the phone stays on, remove and reinsert its battery.")
        if repeat_action:
            log.message("Run the same launcher again with the phone powered off.")
        else:
            log.message("Continue when the loader asks you to connect the powered-off phone.")


@dataclass(frozen=True)
class PreparationResult:
    """Distinguish a fresh live acquisition from merely using the reader."""

    reader_used: bool
    fresh_read: bool = False
    unsupported: bool = False
    selected: dict[str, tuple[FirmwareInput, ...]] | None = None


def _unsupported_diagnosis(store: Path, runtime: dict[str, Any]) -> dict[str, Any] | None:
    """Read a diagnosis only for this store and the current acquisition recipe."""
    path = store / "unsupported-nand.json"
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except OSError, ValueError:
        return None
    if (
        not isinstance(value, dict)
        or set(value) != {"target", "recipe", "id", "features", "actions"}
        or value["target"] != runtime["target"]
        or value["recipe"] != runtime["nand"]["acquisition_recipe"]
        or not isinstance(value["id"], str)
        or re.fullmatch(r"[0-9a-f]{4}", value["id"]) is None
        or any(value["id"][index : index + 2] in {"00", "ff"} for index in (0, 2))
        or not isinstance(value["features"], list)
        or len(value["features"]) != 3
        or any(type(item) is not int or not 0 <= item <= 255 for item in value["features"])
        or not isinstance(value["actions"], list)
        or any(
            not isinstance(item, str) or item not in {"ram", "card install", "card update"}
            for item in value["actions"]
        )
    ):
        return None
    return value


def unsupported_acknowledged(store: Path, runtime: dict[str, Any], operation: str) -> bool:
    """Accept a diagnosis only after this exact operation has already refused it."""
    diagnosis = _unsupported_diagnosis(store, runtime)
    return diagnosis is not None and operation in diagnosis["actions"]


def _refuse_unsupported(  # noqa: PLR0913 -- diagnosis and operation state have distinct owners.
    store: Path,
    runtime: dict[str, Any],
    error: UnsupportedSpiNand,
    *,
    operation: str,
    previous: dict[str, Any] | None,
    log: RunLog,
) -> None:
    """Record only a typed complete diagnosis and require the same action again."""
    from .nand_report import unsupported_report  # noqa: PLC0415

    actions = (
        list(previous["actions"])
        if previous is not None and previous["id"] == error.id_bytes
        else []
    )
    if operation not in actions:
        actions.append(operation)
    diagnosis = {
        "target": runtime["target"],
        "recipe": runtime["nand"]["acquisition_recipe"],
        "id": error.id_bytes,
        "features": list(error.features),
        "actions": actions,
    }
    try:
        replace_file_atomically(
            store / "unsupported-nand.json",
            (json.dumps(diagnosis, sort_keys=True) + "\n").encode(),
            0o600,
        )
    except OSError:
        fail(
            f"Unsupported NAND {error.id_bytes}. NAND pages were not read; the microSD card "
            "was not changed. The diagnosis could not be saved; retry after checking storage."
        )
    report_path = store / f"nand-{runtime['target']}-{error.id_bytes}.txt"
    report_message = ""
    try:
        report = unsupported_report(
            error,
            operation=operation,
            target=runtime["target"],
            model=runtime["identity"]["target"]["display_name"],
            build=runtime["release_id"],
            reader=runtime["nand"]["acquisition_recipe"],
        )
        replace_file_atomically(report_path, report.encode("utf-8"), 0o600)
        report_message = (
            f"\nReport: {report_path}\n"
            "https://github.com/fplinux/fplinux/issues/new?template=phone-data.yml"
        )
    except OSError, ValueError:
        report_message = "\nThe report could not be saved."
    from .events import Progress  # noqa: PLC0415

    log.progress(
        Progress(operation.replace(" ", "-"), "repeat-required", "running", scope="action")
    )
    fail(
        f"Unsupported NAND {error.id_bytes}. NAND pages were not read; the microSD card "
        f"was not changed.{report_message}\nSafely finish the reader and repeat {operation}. "
        "Phone-data-dependent functions will be unavailable."
    )


def prepare_phone_data(  # noqa: PLR0913 -- preparation inputs and their state owners are distinct.
    admitted: ValidatedBundle,
    data: Path,
    log: RunLog,
    emit: Callable[[str], None],
    *,
    store: Path,
    replace: bool,
    loader_trace: bool,
    retain_reader: bool = False,
    defer_reader_finish: bool = False,
    restart_from: boot.RestartSource | None = None,
    operation: str | None = None,
) -> PreparationResult:
    """Refresh shared data and keep any reader needed for the next RAM boot."""
    from .nand_stream import UnsupportedSpiNand  # noqa: PLC0415

    bundle, runtime = admitted.root, admitted.runtime
    spec = device_data_spec(bundle, runtime)
    if spec is None:
        fail("This bundle does not require phone-data preparation")
    source = _phone_source(admitted, spec, store, data, log)
    connection = None
    current = source.current()
    diagnosis = _unsupported_diagnosis(store, runtime) if source.supports_unsupported else None

    def clear_changed_diagnosis(observed_id: str) -> None:
        nonlocal diagnosis
        if diagnosis is not None and observed_id != diagnosis["id"]:
            (store / "unsupported-nand.json").unlink()
            diagnosis = None

    if (
        not current
        and operation is not None
        and diagnosis is not None
        and operation not in diagnosis["actions"]
    ):
        _refuse_unsupported(
            store,
            runtime,
            UnsupportedSpiNand(diagnosis["id"], tuple(diagnosis["features"])),
            operation=operation,
            previous=diagnosis,
            log=log,
        )
    if not current and operation is not None and diagnosis is not None and not retain_reader:
        log.message(
            "Continuing without NAND-dependent phone data: sound and radio may be unavailable."
        )
        return PreparationResult(reader_used=False, unsupported=True)
    if not current:
        log.message("No compatible phone data source is available; reading the phone is required.")
    if not current or retain_reader:
        connection = _reader_connection(
            admitted, data, log, emit, loader_trace=loader_trace, restart_from=restart_from
        )
    elif (data / "reader").is_dir():
        with log.capture():
            connection = boot.reconnect_live_bundle(
                admitted,
                session_root=data / "reader/session",
                prepared_data_sha256=None,
                features=0,
                boot_purpose=1,
            )
    fresh_read = False
    with preparation_progress(connection, log) as progress:
        if connection is not None:
            try:
                if not current:
                    fresh_read = source.acquire(connection, progress, clear_changed_diagnosis)
                elif retain_reader:
                    source.verify(connection, clear_changed_diagnosis)
            except UnsupportedSpiNand as error:
                if operation is None:
                    fail(f"Unsupported NAND {error.id_bytes}; no NAND pages were read")
                if (
                    diagnosis is None
                    or diagnosis["id"] != error.id_bytes
                    or operation not in diagnosis["actions"]
                ):
                    _refuse_unsupported(
                        store, runtime, error, operation=operation, previous=diagnosis, log=log
                    )
                log.message(
                    "Continuing without NAND-dependent phone data: "
                    "sound and radio may be unavailable."
                )
                return PreparationResult(reader_used=True, unsupported=True)
        selected = source.selected()
        if replace or selected is None:
            log.message("Preparing your phone data from the saved source...")
            from .events import Progress  # noqa: PLC0415

            operation_name = log.operation
            log.progress(Progress(operation_name, "extracting", "running"))
            if progress is not None:
                progress.stage("extracting")
            with log.capture(), _bundle_platform_imports(admitted):
                source.prepare()
            selected = source.selected()
        else:
            log.message("Using your saved phone data.")
        if selected is None:
            fail("The prepared phone data did not satisfy its receipt")
        for name, reason in sorted(selected.unavailable.items()):
            log.message(f"Phone data {name} unavailable: {reason}")
        log.message("Phone data preparation is complete.")
        if connection is not None and not retain_reader and not defer_reader_finish:
            finish_reader(connection, data, log, progress=progress, repeat_action=fresh_read)
    return PreparationResult(
        reader_used=connection is not None, fresh_read=fresh_read, selected=selected.groups
    )
