# SPDX-License-Identifier: GPL-2.0-only
"""Windows USB loader and boot lifecycle."""

from __future__ import annotations

import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from pathlib import Path
from threading import Event
from typing import TYPE_CHECKING, Any

from fplinux_cli.runtime.boot import verify_restarted_session
from fplinux_cli.runtime.bundle import boots_system_card
from fplinux_cli.runtime.ssh.material import session_flags

from .host import (
    BootromDriverRequiredError,
    UsbProbeCancelledError,
    WindowsHost,
    exact_usb_devices,
    fail,
)
from .session import prepare_session
from .transport import WindowsTransport

if TYPE_CHECKING:
    from collections.abc import Callable, Iterator

    from .bundle import WindowsBundle


@contextmanager
def _watch_bootrom_driver(
    host: WindowsHost,
    usb: dict[str, Any],
    *,
    on_usb_ready: Callable[[], None],
    on_wait: Callable[[], None] | None,
    location: str | None = None,
) -> Iterator[tuple[Callable[[], None], Callable[[], None]]]:
    """Observe missing drivers without blocking native USB acquisition or upload."""
    cancelled = Event()
    options = {"location": location} if location is not None else {}

    def observe() -> bool:
        while not cancelled.is_set():
            try:
                if host.bootrom_driver_missing(
                    usb["vendor_id"], usb["product_id"], cancelled=cancelled.is_set, **options
                ):
                    return True
            except UsbProbeCancelledError:
                return False
            except subprocess.TimeoutExpired:
                continue
            cancelled.wait(0.5)
        return False

    with ThreadPoolExecutor(max_workers=1, thread_name_prefix="fplinux-driver") as executor:
        probe = executor.submit(observe)

        def acquired() -> None:
            # Native acquisition owns the transfer; no later PnP result may interrupt it.
            cancelled.set()
            on_usb_ready()

        def waiting() -> None:
            if on_wait is not None:
                on_wait()
            if probe.done() and probe.result():
                raise BootromDriverRequiredError

        try:
            yield acquired, waiting
        finally:
            cancelled.set()


def _setup_bootrom_driver(
    host: WindowsHost,
    bundle: WindowsBundle,
    directory: Path,
    *,
    events: Callable[[str], None] | None,
    log: Path | None = None,
) -> None:
    """Install after native driver refusal, then await a fresh physical connection."""
    usb = bundle.runtime["usb"]["bootrom"]
    if (usb["vendor_id"], usb["product_id"]) != (0x1782, 0x4D00):
        fail("Automatic USB driver setup is unavailable for this BootROM USB ID")
    try:
        accepted = host.confirm_driver_install()
    except subprocess.TimeoutExpired:
        fail("USB driver consent timed out; disconnect the phone and restart Run.cmd")
    if not accepted:
        fail("USB driver setup was declined; disconnect the phone and restart Run.cmd")
    if events is not None:
        events("driver-setup")
    host.install_bootrom_driver(bundle.tools["driver"], directory, log=log)
    if events is not None:
        events("driver-reconnect")
    deadline = time.monotonic() + usb["wait_seconds"]
    while exact_usb_devices(host.ps("devices.ps1"), usb["vendor_id"], usb["product_id"]):
        if time.monotonic() >= deadline:
            fail("Disconnect the phone after USB driver setup, then restart Run.cmd")
        time.sleep(0.2)


def _bootrom_devices(host: WindowsHost, usb: dict[str, Any], *, location: str | None) -> list[str]:
    vendor, product = usb["vendor_id"], usb["product_id"]
    if location is None:
        return exact_usb_devices(host.ps("devices.ps1"), vendor, product)
    return exact_usb_devices(
        host.usb_locations(vendor, product), vendor, product, location=location
    )


def boot_archive(  # noqa: PLR0913 -- native loading inputs have separate owners.
    bundle: WindowsBundle,
    device_data: Path | None,
    *,
    events: Callable[[str], None] | None = None,
    log: Path,
    session_root: Path,
    prepared_data_sha256: str | None = None,
    loader_trace: bool = False,
    on_wait: Callable[[], None] | None = None,
    bootrom_location: str | None = None,
    previous_boot_id: str | None = None,
    features: int = 0,
    boot_purpose: int = 0,
) -> tuple[WindowsTransport, dict[str, Any]]:
    """Boot the selected image with the native tools and return authenticated SSH."""
    if events is not None:
        events("host-preparation")
    root = bundle.root
    system_card = boots_system_card(bundle.runtime)
    flags = session_flags(features=features, boot_purpose=boot_purpose)
    if system_card and flags:
        fail("The system microSD requires a neutral session record")
    bridge_tool = bundle.tools.get("bridge")
    if bootrom_location is not None and (
        system_card
        or bridge_tool is None
        or on_wait is None
        or previous_boot_id is None
        or "warm-fdl1" not in bundle.runtime["assets"]
    ):
        fail("Warm restart requires a supported RAM session")
    if system_card:
        if device_data is not None:
            fail("The system microSD must use the phone data already on the card")
    elif boot_purpose == 1:
        if device_data is not None or prepared_data_sha256 is not None:
            fail("The service reader cannot receive prepared device data")
    elif device_data is None and prepared_data_sha256 is not None:
        fail("Prepared device data cannot be verified without a capsule")
    elif device_data is not None and (device_data.is_symlink() or not device_data.is_file()):
        fail("The prepared device data capsule is missing")
    host = WindowsHost()
    usb = bundle.runtime["usb"]["bootrom"]
    if _bootrom_devices(host, usb, location=bootrom_location):
        fail(
            "Disconnect the powered-off phone and restart Run.cmd; "
            "connect only after its invitation"
        )
    adapter = bundle.adapter
    config = adapter.adapter_config(bundle.runtime["adapter"])
    log.parent.mkdir(parents=True, exist_ok=True)
    session = prepare_session(
        host,
        bundle,
        events=events,
        session_root=session_root,
        prepared_data_sha256=prepared_data_sha256,
        features=features,
        boot_purpose=boot_purpose,
    )
    directory = Path(session["directory"])
    image = Path(session["image"])
    usb_options = ["--usb-location", bootrom_location] if bootrom_location is not None else []
    driver_options = {"location": bootrom_location} if bootrom_location is not None else {}
    ready = False
    try:
        loader_directory = directory
        if bridge_tool is None:
            loader_directory = directory / "uploads"
            loader_directory.mkdir()
            host.secure_new(loader_directory, directory=True)
            uploads = adapter.prepare_uploads(
                root,
                bundle.runtime,
                session,
                loader_directory,
                device_data=device_data,
                expected_flags=flags,
            )
            loader_arguments = adapter.loader_arguments(
                bundle.tools["loader"],
                uploads,
                config,
                bus=None,
                device=None,
                wait_seconds=usb["wait_seconds"],
                working_directory=loader_directory,
            )
        else:
            role = "warm-fdl1" if bootrom_location is not None else "fdl1"
            shutil.copyfile(root / bundle.runtime["assets"][role], directory / "fdl1.bin")
            loader_arguments = adapter.loader_arguments(
                bundle.tools["loader"],
                Path("fdl1.bin"),
                Path("image.bin"),
                bundle.runtime["addresses"],
                config["exec_distance"],
                wait_seconds=usb["wait_seconds"],
            )
            loader_arguments[1:1] = usb_options
        driver_installed = False
        restart_requested = False
        bootrom_instance = None

        def request_restart() -> None:
            nonlocal restart_requested
            if not restart_requested and on_wait is not None:
                on_wait()
                restart_requested = True

        def usb_ready() -> None:
            nonlocal bootrom_instance
            if bootrom_location is not None:
                if not restart_requested:
                    fail("BootROM appeared before the restart request was acknowledged")
                devices = _bootrom_devices(host, usb, location=bootrom_location)
                if len(devices) != 1:
                    fail("Cannot confirm BootROM on the physical USB port of the running phone")
                bootrom_instance = devices[0]
            if events is not None:
                events("device-found")
                if driver_installed:
                    events("driver-ready")
                events("ram-loader-start")

        boot_label = "microSD boot" if system_card else "console RAM boot"
        while True:
            print(
                f"{bundle.runtime['identity']['target']['display_name']} {boot_label}",
                flush=True,
            )
            if bootrom_location is None:
                print(config["boot_instructions"], flush=True)
            else:
                print(f"Restarting the phone into BootROM at {bootrom_location}.", flush=True)
            if events is not None:
                events("waiting-for-device")
            try:
                with _watch_bootrom_driver(
                    host,
                    usb,
                    on_usb_ready=usb_ready,
                    on_wait=request_restart if bootrom_location is not None else on_wait,
                    **driver_options,
                ) as (acquired, waiting):
                    host.run_tool(
                        [loader_arguments[0], "--verbose", "1", *loader_arguments[1:]]
                        if loader_trace
                        else loader_arguments,
                        timeout=300 + usb["wait_seconds"],
                        cwd=loader_directory,
                        log=log,
                        environment={"LIBUSB_DEBUG": "4"} if loader_trace else None,
                        on_usb_ready=acquired,
                        on_wait=waiting,
                    )
            except BootromDriverRequiredError:
                if bootrom_location is not None:
                    fail("WinUSB is unavailable after restart. Start the phone with the boot key.")
                if driver_installed:
                    fail("WinUSB is still unavailable after setup; disconnect and restart Run.cmd")
                _setup_bootrom_driver(host, bundle, directory, events=events, log=log)
                driver_installed = True
            else:
                break
        if events is not None:
            events("ram-loader-complete")
        image.unlink()
        if bridge_tool is None:
            shutil.rmtree(loader_directory)
        else:
            (directory / "fdl1.bin").unlink()
            payload = directory / "payload"
            payload.mkdir()
            host.secure_new(payload, directory=True)
            if not system_card:
                sources = adapter.loader_payload_sources(root, device_data=device_data)
                for name, source in sources.items():
                    destination = payload / name
                    shutil.copyfile(source, destination)
                    host.secure_new(destination)
            if events is not None:
                events("bootstrap-handoff")
            host.run_tool(
                [
                    str(bridge_tool),
                    "--wait",
                    str(config["handoff_wait_seconds"]),
                    "--fplinux-handoff",
                    session["session_id"],
                    *usb_options,
                    "--",
                    *adapter.fpdoom_options(config),
                    config["session_name"],
                ],
                timeout=config["handoff_wait_seconds"],
                cwd=payload,
                log=log,
                environment={"LIBUSB_DEBUG": "4"} if loader_trace else None,
            )
        if events is not None:
            events("linux-start")
        print("Waiting for the authenticated Linux connection...", flush=True)
        deadline = time.monotonic() + config["usb_release_wait_seconds"]
        while bootrom_devices := _bootrom_devices(host, usb, location=None):
            if bootrom_instance is not None and bootrom_instance.casefold() not in {
                device.casefold() for device in bootrom_devices
            }:
                break
            if time.monotonic() >= deadline:
                fail("The BootROM USB device did not release after the Linux transition")
            time.sleep(0.2)
        if events is not None:
            events("linux-transition")
        wait_seconds = bundle.runtime["usb"]["linux_gadget"]["wait_seconds"]
        transport = WindowsTransport(host, bundle.tools, wait_seconds=wait_seconds)
        transport.authenticate(
            session,
            expected_device_identity=bundle.device_identity,
            timeout=wait_seconds,
            events=events,
            usb_location=bootrom_location,
            expected_features=None if system_card else features,
            expected_boot_purpose=None if system_card else boot_purpose,
        )
        if previous_boot_id is not None:
            verify_restarted_session((transport, session), previous_boot_id)
        ready = True
        transport.retire_previous_sessions(session)
        if events is not None:
            events("ssh-ready")
        return transport, session
    finally:
        original_error = sys.exception()
        try:
            for temporary in (image, directory / "fdl1.bin"):
                temporary.unlink(missing_ok=True)
            for stage in (directory / "payload", directory / "uploads", directory / "driver"):
                if stage.exists():
                    shutil.rmtree(stage)
            if not ready:
                shutil.rmtree(directory)
        except OSError:
            if original_error is None:
                raise
