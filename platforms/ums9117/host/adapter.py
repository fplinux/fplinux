# SPDX-License-Identifier: GPL-2.0-only
"""Fixed UMS9117 host translation for RAM and system microSD boot."""

from __future__ import annotations

import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager
from functools import partial
from pathlib import Path
from typing import TYPE_CHECKING, Any, NoReturn

from fplinux_cli.runtime.bundle import boots_system_card, load_module
from fplinux_cli.runtime.ssh import session as ssh_session
from fplinux_cli.runtime.ssh import transport as ssh_transport

if TYPE_CHECKING:
    from collections.abc import Callable, Collection, Iterator, Mapping
    from typing import TextIO

    from fplinux_cli.device_data.prepare import DeviceDataSpec, DeviceDataTools
    from fplinux_cli.runtime.events import RunLog
    from fplinux_cli.runtime.nand_backup import NandSource

BACKLIGHT_CHANNELS = "rgbw"
SESSION_ID = re.compile(r"[0-9a-f]{64}\Z")
DISPLAY_KEYS = frozenset({"spi_mode", "lcd_id", "backlight_channels", "backlight_level"})
FITTED_PARSER_MODULE = "platforms.ums9117.host.device_data.fitted"


def runtime_dependencies(groups: Collection[str], *, fitted: bool) -> dict[str, tuple[str, ...]]:
    """Declare platform-specific modules delivered for the selected preparation groups."""
    modules: list[str] = []
    if groups:
        modules.append("scripts/fplinux_cli/device_data/nv_volume.py")
        if fitted or {"lte-calibration", "modem-dsp", "mocord"} & set(groups):
            modules.extend(
                (
                    "scripts/fplinux_cli/device_data/lte_calibration.py",
                    "scripts/fplinux_cli/device_data/modem_dsp.py",
                    "scripts/fplinux_cli/device_data/mocord.py",
                )
            )
        platform_modules: list[str] = []
        if fitted or {"bluetooth", "fm-radio"} & set(groups):
            platform_modules.extend(("bluetooth_firmware", "cm4", "fitted", "fm_radio"))
        if "wcn-firmware" in groups:
            platform_modules.append("marlin2")
        if fitted or "wcn-firmware" in groups or {"bluetooth", "fm-radio"} & set(groups):
            platform_modules.append("running_nv")
        if platform_modules:
            modules.extend(
                (
                    "platforms/__init__.py",
                    "platforms/ums9117/__init__.py",
                    "platforms/ums9117/host/__init__.py",
                    "platforms/ums9117/host/device_data/__init__.py",
                )
            )
            modules.extend(
                f"platforms/ums9117/host/device_data/{module}.py" for module in platform_modules
            )
    return {
        "runtime": ("platforms/ums9117/build/linux.py",) if "audio-profile" in groups else (),
        "preparation": tuple(modules),
    }


def validate_runtime_reader(runtime: dict[str, Any]) -> None:
    """Only the NAND reader is supported by this platform."""
    from fplinux_cli.manifests.audio import AudioPolicyError  # noqa: PLC0415

    if runtime["emmc"] is not None:
        fail("this platform does not support the runtime eMMC reader")
    if runtime["nand"] is not None:
        try:
            validate_nand_ecc(runtime["nand"], name="runtime NAND")
        except ValueError as error:
            fail(str(error))
    descriptor = runtime["device_data"]
    if descriptor is not None and "audio-profile" in descriptor["groups"]:
        linux = load_module(
            Path(__file__).resolve().parents[1] / "build/linux.py",
            "fplinux_platform_audio_policy",
        )
        try:
            linux.audio_policy(descriptor["audio_policy"])
        except AudioPolicyError as error:
            fail(str(error))


def phone_data_source(  # noqa: PLR0913 -- selected source, runtime and lifetime inputs.
    spec: DeviceDataSpec,
    tools: DeviceDataTools,
    store: Path,
    *,
    data: Path | None,
    runtime: dict[str, Any],
    log: RunLog | None,
) -> NandSource:
    """Select this platform's physical NAND source."""
    from fplinux_cli.runtime.nand_backup import NandSource  # noqa: PLC0415

    return NandSource(spec, tools, store, data=data, runtime=runtime, log=log)


def validate_nand_ecc(nand: Mapping[str, Any], *, name: str) -> None:
    """Admit only the BCH page layouts supported by this platform's decoder."""
    if "ecc_format" not in nand:
        return
    if nand["ecc_format"] != "ums9117-bch12":
        raise ValueError(
            f"{name} ECC requires ums9117-bch12 with 1088- or 2176-byte UMS9117 pages"
        )
    if nand.get("interface", "spi") == "spi":
        return
    main_bytes = {1088: 1024, 2176: 2048}.get(nand["raw_page_bytes"])
    if main_bytes is None:
        raise ValueError(
            f"{name} ECC requires ums9117-bch12 with 1088- or 2176-byte UMS9117 pages"
        )
    if nand.get("page_main_bytes", 2048) != main_bytes:
        raise ValueError(f"{name} page_main_bytes disagrees with its ums9117-bch12 format")


def windows_nand_ecc_command(
    compiler: Path, source: Path, output: Path, package: Path
) -> list[str]:
    """Prepare the native BCH corrector and its Windows source and license notices."""
    command = [
        str(compiler),
        "-s",
        "-O2",
        "-g0",
        "-Wall",
        "-Wextra",
        "-std=c11",
        "-pedantic",
        "-fno-ident",
        "-Wl,--no-insert-timestamp",
        "-o",
        str(output),
        f"{output.stem}.c",
        "bch.c",
        "fplinux-cli.c",
        "-lws2_32",
    ]
    licenses = package / "licenses/windows-host"
    licenses.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source / "COPYING", licenses / f"{output.stem}-COPYING.txt")
    source_command = [*command]
    source_command[0] = compiler.name
    source_command[source_command.index("-o") + 1] = output.name
    (source / "BUILD-WINDOWS.txt").write_text(
        f"Build with the x86-64 LLVM-MinGW UCRT compiler:\n{shlex.join(source_command)}\n",
        encoding="utf-8",
    )
    return command


def fail(message: str) -> NoReturn:
    raise SystemExit(f"fplinux run: {message}")


class BootromDisconnectedError(Exception):
    """The enumerated BootROM node vanished before userspace opened it."""


def integer(
    table: dict[str, Any],
    key: str,
    *,
    bounds: tuple[int, int],
    allowed: set[int] | None = None,
) -> int:
    value = table.get(key)
    minimum, maximum = bounds
    if type(value) is not int or not minimum <= value <= maximum:
        fail(f"adapter {key} must be an integer in {minimum}..{maximum}")
    if allowed is not None and value not in allowed:
        fail(f"adapter {key} must be one of {', '.join(str(item) for item in sorted(allowed))}")
    return value


def text(table: dict[str, Any], key: str) -> str:
    value = table.get(key)
    if not isinstance(value, str) or not value:
        fail(f"adapter {key} must be a non-empty string")
    return value


def backlight_channels(table: dict[str, Any], key: str) -> str:
    """Return a non-empty, canonically ordered subset of RGBW channels."""
    value = text(table, key)
    canonical = "".join(channel for channel in BACKLIGHT_CHANNELS if channel in value)
    if value != canonical:
        fail(f"adapter {key} must be a canonical non-empty subset of {BACKLIGHT_CHANNELS}")
    return value


def prepared_session_token(value: object) -> str:
    """Return the exact session token that binds bridge completion to this run."""
    if not isinstance(value, dict):
        fail("RAM loader requires a prepared session")
    token = value.get("session_id")
    if not isinstance(token, str) or SESSION_ID.fullmatch(token) is None:
        fail("prepared session has an invalid session_id")
    return token


def runtime_target_display_name(runtime: dict[str, Any]) -> str:
    """Return the target name only for the exact UMS9117 platform contract."""
    identity = runtime.get("identity")
    if not isinstance(identity, dict):
        fail("runtime identity must be an object")
    platform = identity.get("platform")
    if not isinstance(platform, dict) or platform.get("name") != "ums9117":
        fail("runtime platform identity must name ums9117")
    target = identity.get("target")
    if not isinstance(target, dict):
        fail("runtime target identity must be an object")
    display_name = target.get("display_name")
    if not isinstance(display_name, str) or not display_name:
        fail("runtime target display_name must be a non-empty string")
    return display_name


def adapter_config(value: object) -> dict[str, Any]:
    """Validate adapter data; without the display settings the loader runs headless."""
    keys = {
        "brightness",
        "rotation",
        "exec_distance",
        "session_name",
        "handoff_wait_seconds",
        "usb_release_wait_seconds",
        "boot_instructions",
    }
    if not isinstance(value, dict) or set(value) not in (keys, keys | DISPLAY_KEYS):
        fail(
            f"adapter data must contain exactly: {', '.join(sorted(keys))}; "
            f"plus either all or none of: {', '.join(sorted(DISPLAY_KEYS))}"
        )
    display: dict[str, Any] = {}
    if DISPLAY_KEYS.issubset(value):
        display = {
            "spi_mode": integer(value, "spi_mode", bounds=(0, 3)),
            "lcd_id": integer(value, "lcd_id", bounds=(0, 0xFFFFFFFF)),
            "backlight_channels": backlight_channels(value, "backlight_channels"),
            "backlight_level": integer(value, "backlight_level", bounds=(0, 0x3F)),
        }
    return {
        "brightness": integer(value, "brightness", bounds=(0, 100)),
        "rotation": integer(
            value,
            "rotation",
            bounds=(0, 270),
            allowed={0, 90, 180, 270},
        ),
        **display,
        "exec_distance": integer(value, "exec_distance", bounds=(0, 0xFFFF)),
        "session_name": text(value, "session_name"),
        "handoff_wait_seconds": integer(
            value,
            "handoff_wait_seconds",
            bounds=(1, 3600),
        ),
        "usb_release_wait_seconds": integer(
            value,
            "usb_release_wait_seconds",
            bounds=(1, 300),
        ),
        "boot_instructions": text(value, "boot_instructions"),
    }


def validate_windows_runtime(runtime: dict[str, Any], *, image: Path) -> set[str]:
    """Admit the wrapped payload and the loader and bridge required by its handoff."""
    runtime_target_display_name(runtime)
    adapter_config(runtime["adapter"])
    with image.open("rb") as stream:
        if stream.read(4) != b"DHTB":
            fail("The RAM payload does not have its required header")
    return {"loader", "bridge"}


def validate_linux_runtime(runtime: dict[str, Any], *, image: Path) -> None:
    """Require the wrapped payload before preparing a Linux host session."""
    del runtime
    with image.open("rb") as stream:
        if stream.read(4) != b"DHTB":
            fail("RAM payload does not have a DHTB header")


def loader_arguments(  # noqa: PLR0913 -- loader images, addresses and wait policy are distinct inputs.
    loader: Path,
    fdl1: Path,
    image: Path,
    addresses: dict[str, int],
    exec_distance: int,
    *,
    wait_seconds: int,
) -> list[str]:
    """Build the RAM-only loader command for one target."""
    arguments = [str(loader), "--wait", str(wait_seconds)]
    if exec_distance:
        arguments.extend(["t117_exec_dist", f"0x{exec_distance:x}"])
    arguments.extend(
        [
            "fdl",
            str(fdl1),
            f"0x{addresses['fdl1']:x}",
            "fdl",
            str(image),
            f"0x{addresses['payload']:x}",
        ]
    )
    return arguments


def backlight_argument(config: dict[str, Any]) -> str:
    """Return the validated libc_server backlight setting."""
    return f"{config['backlight_channels']}=0x{config['backlight_level']:x}"


def is_headless(config: dict[str, Any]) -> bool:
    """Report whether the validated adapter data omits the loader display settings."""
    return "lcd_id" not in config


def fpdoom_options(config: dict[str, Any]) -> list[str]:
    """Return the bootstrap options that select the display or headless mode."""
    if is_headless(config):
        return ["--headless"]
    return [
        "--bright",
        str(config["brightness"]),
        "--rotate",
        str(config["rotation"]),
        "--spi_mode",
        str(config["spi_mode"]),
        "--lcd",
        f"0x{config['lcd_id']:x}",
        "--bl_extra",
        backlight_argument(config),
    ]


def loader_payload_sources(bundle: Path, *, device_data: Path | None = None) -> dict[str, Path]:
    """Select the admitted supplemental firmware served to the RAM bootstrap."""
    del bundle
    if device_data is None:
        return {}
    capsule = device_data
    if not capsule.is_file():
        fail(f"prepared device data is missing: {capsule}")
    return {"device-data.cpio": capsule}


@contextmanager
def payload_directory(bundle: Path, *, device_data: Path | None = None) -> Iterator[Path]:
    """Own the bridge's served files for one bootstrap handoff."""
    sources = loader_payload_sources(bundle, device_data=device_data)
    with tempfile.TemporaryDirectory(prefix="fplinux-payload-") as temporary:
        directory = Path(temporary)
        for name, source in sources.items():
            shutil.copyfile(source, directory / name)
        yield directory


def usb_device_path(vendor: int, product: int, *, port: Path | None = None) -> Path | None:
    """Return the usbfs node for the USB identity, optionally on one physical port."""
    vendor_files = (
        (port / "idVendor",)
        if port is not None
        else Path("/sys/bus/usb/devices").glob("*/idVendor")
    )
    for vendor_file in vendor_files:
        device = vendor_file.parent
        try:
            current_vendor = int(vendor_file.read_text(encoding="ascii"), 16)
            current_product = int((device / "idProduct").read_text(encoding="ascii"), 16)
            bus = int((device / "busnum").read_text(encoding="ascii"))
            number = int((device / "devnum").read_text(encoding="ascii"))
        except FileNotFoundError, PermissionError, ValueError:
            continue
        if (current_vendor, current_product) == (vendor, product):
            return Path(f"/dev/bus/usb/{bus:03d}/{number:03d}")
    return None


def require_usb_device_access(device: Path, identity: str) -> None:
    """Wait briefly for uaccess while preserving exact USB failure diagnostics."""
    deadline = time.monotonic() + 0.25
    while True:
        try:
            descriptor = os.open(device, os.O_RDWR | os.O_CLOEXEC)
        except FileNotFoundError:
            raise BootromDisconnectedError from None
        except PermissionError:
            if time.monotonic() >= deadline:
                fail(
                    f"BootROM USB {identity} is not readable and writable by the current user; "
                    "install the documented udev rule and reconnect the phone"
                )
            time.sleep(0.01)
        except OSError as error:
            detail = error.strerror or str(error)
            fail(f"BootROM USB {identity} cannot be opened: {detail}")
        else:
            os.close(descriptor)
            return


def stop(process: subprocess.Popen[Any] | None) -> None:
    if process is None or process.poll() is not None:
        return
    process.terminate()
    try:
        process.wait(timeout=3)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()


def wait_for_bootrom_disconnect(device: Path, wait_seconds: int) -> None:
    """Require the exact BootROM usbfs node to disappear after bridge acknowledgement."""
    deadline = time.monotonic() + wait_seconds
    while device.exists():
        if time.monotonic() >= deadline:
            fail("BootROM USB did not disconnect before the deadline")
        time.sleep(0.1)


def complete_linux_handoff(  # noqa: PLR0913 -- USB and SSH handoff inputs remain explicit.
    session: dict[str, Any],
    linux_usb: dict[str, int],
    *,
    expected_device_identity: str,
    events: Callable[[str], None] | None = None,
    usb_port: Path | None = None,
    expected_features: int | None = None,
    expected_boot_purpose: int | None = None,
) -> dict[str, Any]:
    """Return the verified USB-NCM SSH session after the bridge acknowledgement."""
    linux_id = f"{linux_usb['vendor_id']:04x}:{linux_usb['product_id']:04x}"
    print(
        "Bridge acknowledged the Linux transition; waiting up to "
        f"{linux_usb['wait_seconds']} seconds for Linux USB-NCM {linux_id}.",
        flush=True,
    )

    def linux_usb_observed() -> None:
        if events is not None:
            events("linux-usb")

    wait_for_session = ssh_transport.wait_for_bound_session
    if usb_port is not None:
        wait_for_session = partial(wait_for_session, usb_port=usb_port)
    ready = wait_for_session(
        session,
        expected_device_identity=expected_device_identity,
        on_linux_usb=linux_usb_observed,
        expected_features=expected_features,
        expected_boot_purpose=expected_boot_purpose,
    )
    if events is not None:
        events("ssh-ready")
    print("Private USB-NCM SSH session is ready.", flush=True)
    return ready


def run(  # noqa: PLR0913 -- runtime, session, handoff, user data and output are distinct inputs.
    bundle: Path,
    runtime: dict[str, Any],
    session: dict[str, Any],
    *,
    expected_device_identity: str,
    events: Callable[[str], None] | None = None,
    device_data: Path | None = None,
    output: TextIO | None = None,
    loader_trace: bool = False,
    on_wait: Callable[[], None] | None = None,
    bootrom_port: Path | None = None,
    features: int = 0,
    boot_purpose: int = 0,
) -> dict[str, Any]:
    """Load the selected UMS9117 payload and authenticate its SSH session."""
    display_name = runtime_target_display_name(runtime)
    session_token = prepared_session_token(session)
    assets = runtime["assets"]
    if set(assets) not in ({"fdl1"}, {"fdl1", "warm-fdl1"}):
        fail("runtime assets do not match the UMS9117 platform contract")
    fdl1_asset = "fdl1"
    if bootrom_port is not None:
        fdl1_asset = "warm-fdl1"
        if fdl1_asset not in assets:
            fail("runtime is missing the warm FDL1")
        if on_wait is None:
            fail("warm boot requires a restart request")
    tools = runtime["host_tools"]
    if not {"loader", "bridge"}.issubset(tools) or set(tools) - {
        "loader",
        "bridge",
        "keyboard",
        "nand_ecc",
    }:
        fail("runtime host tools do not match the UMS9117 platform contract")
    config = adapter_config(runtime["adapter"])
    stdbuf = shutil.which("stdbuf")
    if stdbuf is None:
        fail("GNU stdbuf is required (install coreutils before starting the RAM loader)")

    image = Path(session["image"])
    fdl1 = bundle / assets[fdl1_asset]
    loader = bundle / tools["loader"]
    bridge = bundle / tools["bridge"]
    addresses = runtime["addresses"]
    bootrom_usb = runtime["usb"]["bootrom"]
    linux_usb = runtime["usb"]["linux_gadget"]

    loader_argv = loader_arguments(
        loader,
        fdl1,
        image,
        addresses,
        config["exec_distance"],
        wait_seconds=0,
    )
    if loader_trace:
        loader_argv[1:1] = ["--verbose", "1"]
    bootrom_id = f"{bootrom_usb['vendor_id']:04x}:{bootrom_usb['product_id']:04x}"
    boot_label = "microSD boot" if boots_system_card(runtime) else "console RAM boot"
    print(f"{display_name} {boot_label}")
    operations = ["RAM FDL1 load", "RAM payload load"]
    if config["exec_distance"]:
        operations.insert(0, "exec-distance setup")
    print(f"Operations: {', '.join(operations)}.")
    print("There are no flash, erase, partition, or NV commands.")
    if is_headless(config):
        print(
            "Headless target: the phone shows no boot screen or backlight; "
            "progress is reported here."
        )
    print()
    if bootrom_port is None:
        print(config["boot_instructions"])
    else:
        print(f"Restarting the phone into BootROM on USB port {bootrom_port.name}.")
    print(
        f"Waiting up to {bootrom_usb['wait_seconds']} seconds for BootROM USB {bootrom_id}...",
        flush=True,
    )
    deadline = time.monotonic() + bootrom_usb["wait_seconds"]
    if events is not None:
        events("waiting-for-device")
    max_loader_attempts = 3
    successful_bootrom_device: Path | None = None
    usb_options: list[str] = []
    select_bootrom = usb_device_path
    if bootrom_port is not None:
        select_bootrom = partial(select_bootrom, port=bootrom_port)
    try:
        if bootrom_port is not None and on_wait is not None:
            on_wait()
            on_wait = None
        for attempt in range(1, max_loader_attempts + 1):
            while True:
                bootrom_device = select_bootrom(
                    bootrom_usb["vendor_id"],
                    bootrom_usb["product_id"],
                )
                if bootrom_device is None:
                    if time.monotonic() >= deadline:
                        fail("BootROM USB was not detected")
                    if on_wait is not None:
                        on_wait()
                    time.sleep(0.01)
                    continue
                on_wait = None
                try:
                    require_usb_device_access(bootrom_device, bootrom_id)
                except BootromDisconnectedError:
                    if time.monotonic() >= deadline:
                        fail(
                            f"BootROM USB {bootrom_id} repeatedly disconnected "
                            "before it could be opened"
                        )
                    time.sleep(0.01)
                    continue
                break
            if events is not None:
                events("device-found")
                events("ram-loader-start")
            if bootrom_port is not None:
                usb_options = [
                    "--usb-bus",
                    bootrom_device.parent.name,
                    "--usb-device",
                    bootrom_device.name,
                ]
            result = subprocess.run(
                [loader_argv[0], *usb_options, *loader_argv[1:]],
                check=False,
                stdout=output,
                stderr=subprocess.STDOUT if output is not None else None,
            )
            if result.returncode == 0:
                successful_bootrom_device = bootrom_device
                if events is not None:
                    events("ram-loader-complete")
                break
            if bootrom_port is not None:
                fail(f"warm RAM loader failed with exit status {result.returncode}")
            if attempt == max_loader_attempts:
                fail(
                    f"RAM loader failed after {max_loader_attempts} attempts; "
                    f"last exit status {result.returncode}"
                )
            print(
                f"RAM loader attempt {attempt}/{max_loader_attempts} exited with "
                f"status {result.returncode}. Disconnect and power off the phone, "
                "then reconnect it in BootROM mode; waiting for a fresh USB device.",
                file=sys.stderr,
                flush=True,
            )
            if events is not None:
                events("ram-loader-retry")
            while bootrom_device.exists():
                if time.monotonic() >= deadline:
                    fail("BootROM USB did not disconnect before the retry deadline")
                time.sleep(0.01)
    finally:
        ssh_session.remove_personalized_image(session)
    if successful_bootrom_device is None:
        fail("RAM loader completed without a BootROM USB device")

    bridge_argv = [
        stdbuf,
        "-oL",
        "-eL",
        str(bridge),
        *usb_options,
    ]
    bridge_argv.extend(
        [
            "--wait",
            str(config["handoff_wait_seconds"]),
            "--fplinux-handoff",
            session_token,
            "--",
            *fpdoom_options(config),
            config["session_name"],
        ]
    )
    with payload_directory(bundle, device_data=device_data) as payload:
        bridge_process: subprocess.Popen[Any] | None = None
        try:
            if events is not None:
                events("bootstrap-handoff")
            bridge_process = subprocess.Popen(
                bridge_argv,
                cwd=payload,
                stdout=output,
                stderr=subprocess.STDOUT if output is not None else None,
                env={**os.environ, "LIBUSB_DEBUG": "4"} if loader_trace else None,
            )
            try:
                status = bridge_process.wait(timeout=config["handoff_wait_seconds"])
            except subprocess.TimeoutExpired:
                fail("bridge did not acknowledge the Linux transition before the deadline")
            if status:
                fail(f"bridge did not acknowledge the Linux transition (status {status})")
        finally:
            stop(bridge_process)

    if events is not None:
        events("linux-start")
    wait_for_bootrom_disconnect(
        successful_bootrom_device,
        config["usb_release_wait_seconds"],
    )
    if events is not None:
        events("linux-transition")
    return complete_linux_handoff(
        session,
        linux_usb,
        expected_device_identity=expected_device_identity,
        events=events,
        usb_port=bootrom_port,
        expected_features=None if boots_system_card(runtime) else features,
        expected_boot_purpose=None if boots_system_card(runtime) else boot_purpose,
    )
