# SPDX-License-Identifier: GPL-2.0-only
"""Select and analyze userspace C sources."""

from __future__ import annotations

import asyncio
import os
import shlex
import signal
import subprocess
import sys
import tarfile
import tempfile
from contextlib import suppress
from pathlib import Path, PurePosixPath

from fplinux_cli.alpine import registration
from fplinux_cli.common import ROOT, display_text, fail
from fplinux_cli.quality import source_commands
from fplinux_cli.quality.scopes import is_project_c_source
from fplinux_cli.reporting.process import exit_status
from fplinux_cli.reporting.run import current_stage

APORT_ROOT = ("alpine", "aports")
PACKAGE_EMBEDDED_C_MARKER = "fplinux-check: package-embedded"
APORT_C_SUFFIXES = frozenset({".c"})
_PACKAGE_CONFIG_TIMEOUT = 30
_ANALYZER_TIMEOUT = 15 * 60
_QUALITY_INCLUDE = "/opt/quality/include"
_UI_RUNTIME_SOURCE = "lib/fplinux/fplinux-ui.c"
_UI_SCREEN_SOURCE = "lib/fplinux/screen/fplinux-ui-screen.c"
_LVGL_RUNTIME_SOURCES = frozenset(
    {
        _UI_RUNTIME_SOURCE,
        _UI_SCREEN_SOURCE,
        "lib/fplinux/fplinux-ui-file-picker.c",
        "lib/fplinux/fplinux-ui-frame.c",
        "lib/fplinux/fplinux-ui-image.c",
        "lib/fplinux/fplinux-ui-listview.c",
        "lib/fplinux/fplinux-ui-marquee.c",
        "lib/fplinux/fplinux-ui-menu.c",
        "lib/fplinux/fplinux-ui-style.c",
        "lib/fplinux/fplinux-ui-symbol-picker.c",
        "lib/fplinux/fplinux-ui-text.c",
        "lib/fplinux/fplinux-ui-view-settings.c",
        "lib/fplinux/fplinux-ui-program-settings.c",
        "lib/fplinux/screen/fplinux-ui-form.c",
    }
)


def package_c_is_embedded(path: Path) -> bool:
    """Return whether a package C file is compiled only inside an upstream tree."""
    with path.open(encoding="utf-8") as stream:
        return any(PACKAGE_EMBEDDED_C_MARKER in stream.readline() for _ in range(4))


def is_aport_source(path: Path, suffixes: frozenset[str]) -> bool:
    """Return whether a source belongs to any first-party Alpine aport."""
    relative = path.relative_to(ROOT)
    return relative.parts[:2] == APORT_ROOT and relative.suffix in suffixes


def is_shared_aport_source(path: Path, suffixes: frozenset[str]) -> bool:
    """Return whether a source is one canonical C/H file shared by aports."""
    relative = path.relative_to(ROOT)
    return (
        relative.as_posix() in registration.SHARED_APORT_SOURCE_PATHS
        and relative.suffix in suffixes
    )


def userspace_c_sources(files: list[Path], *, include_embedded: bool = False) -> list[str]:
    """Discover aport userspace C sources."""
    result: set[str] = set()
    for path in files:
        if (
            is_aport_source(path, APORT_C_SUFFIXES)
            or is_shared_aport_source(path, APORT_C_SUFFIXES)
        ) and (include_embedded or not package_c_is_embedded(path)):
            result.add(path.relative_to(ROOT).as_posix())

    if not result:
        fail("no userspace C sources were discovered")
    return sorted(result)


def project_c_format_sources(files: list[Path]) -> list[str]:
    """Discover formatted C/H outside the separately checked Linux tree."""
    sources = {
        path.relative_to(ROOT).as_posix()
        for path in files
        if is_project_c_source(path.relative_to(ROOT))
    }
    sources.update(userspace_c_sources(files, include_embedded=True))
    return sorted(sources)


def pkg_config_cflags(package: str) -> list[str]:
    """Resolve the installed header flags for one declared C dependency."""
    result = source_commands.capture(
        ["pkg-config", "--cflags", package],
        timeout=_PACKAGE_CONFIG_TIMEOUT,
    )
    if result.returncode:
        fail(result.stderr.strip() or f"pkg-config could not resolve {package}")
    return shlex.split(result.stdout)


def userspace_c_include_flags(source: str) -> list[str]:
    """Return compile flags needed by one source's headers."""
    path = PurePosixPath(source)
    flags = ["-I", "include"]
    aport = path.parts[2] if path.parts[:2] == APORT_ROOT and len(path.parts) >= 3 else None
    if aport == "fplinux-mre":
        flags.extend(("-I", "alpine/aports/fplinux-mre"))
    uses_ui = aport is not None and (
        aport == "fplinux-ui"
        or "fplinux-ui-dev" in registration.LOCAL_BUILD_DEPENDENCIES.get(aport, ())
    )
    if (
        uses_ui
        or source in _LVGL_RUNTIME_SOURCES
        or source in registration.CLOCK_FACE_SOURCES
        or path.parts[:2] == ("lib", "fplinux-runtime-media")
    ):
        flags.extend(
            (
                "-isystem",
                _QUALITY_INCLUDE,
                f'-DLV_CONF_PATH="{ROOT / "alpine/aports/fplinux-lvgl/lv_conf.h"}"',
            )
        )
    if source == _UI_RUNTIME_SOURCE:
        flags.extend(("-I", "alpine/aports/fplinux-ui"))
        flags.extend(pkg_config_cflags("wayland-client"))
        flags.extend(pkg_config_cflags("xkbcommon"))
    if source == "lib/fplinux/fplinux-ui-session.c":
        flags.extend(pkg_config_cflags("json-c"))
    if path.parts[:2] == ("lib", "fplinux-media"):
        flags.extend(pkg_config_cflags("libavcodec-fplinux-amr"))
    if path.parts[:2] in {
        ("lib", "fplinux-media"),
        ("lib", "fplinux-midi"),
        ("lib", "fplinux-runtime-media"),
    }:
        flags.extend(("-I", "include/fplinux", "-isystem", _QUALITY_INCLUDE))
    if source == "alpine/aports/fplinux-session/fplinux-shell.c":
        flags.extend(
            ("-isystem", _QUALITY_INCLUDE, "-isystem", f"{_QUALITY_INCLUDE}/libweston-16")
        )
        flags.extend(pkg_config_cflags("pixman-1"))
        flags.extend(pkg_config_cflags("wayland-server"))
        flags.extend(pkg_config_cflags("xkbcommon"))
        flags.extend(pkg_config_cflags("libinput"))
    if (
        path.parts[:3] == (*APORT_ROOT, "fplinux-bluetooth")
        or source in registration.BLUEZ_ADAPTER_SOURCES
        or source in registration.BLUETOOTH_OPP_SOURCES
        or source
        in {
            "alpine/aports/fplinux-session/session-bluealsa.c",
            "alpine/aports/fplinux-session/session-wifi-station.c",
        }
    ):
        flags.extend(pkg_config_cflags("dbus-1"))
    shared = registration.SHARED_APORT_SOURCES.get(path.parent.name, ())
    uses_gpu = (
        source in registration.GPU_OUTPUT_SOURCES
        or source == "lib/fplinux-shared/fplinux-gpu-frame.c"
        or "include/fplinux/fplinux-gpu.h" in shared
    )
    if uses_gpu:
        flags.extend(("-isystem", _QUALITY_INCLUDE))
    if (
        source in registration.DRM_SESSION_SOURCES
        or uses_gpu
        or ("include/fplinux/fplinux-drm-session.h" in shared)
    ):
        flags.extend(pkg_config_cflags("libdrm"))
    if (
        len(path.parts) >= 3
        and path.parts[:2] == APORT_ROOT
        and path.parts[2] in registration.SHARED_APORT_SOURCES
    ):
        directories = sorted(
            {
                str(PurePosixPath(shared).parent)
                for shared in registration.SHARED_APORT_SOURCES[path.parts[2]]
            }
        )
        flags.extend(flag for directory in directories for flag in ("-I", directory))
    elif path.parts[:2] in (("lib", "fplinux"), ("lib", "fplinux-shared")):
        flags.extend(("-I", "include/fplinux"))
    return flags


def generate_ui_protocol_header(output: Path) -> None:
    """Generate the public xdg-shell client header used by the UI aport."""
    result = source_commands.capture(
        ["pkg-config", "--variable=pkgdatadir", "wayland-protocols"],
        timeout=_PACKAGE_CONFIG_TIMEOUT,
    )
    if result.returncode or not result.stdout.strip():
        fail(result.stderr.strip() or "pkg-config could not resolve wayland-protocols")
    protocol = Path(result.stdout.strip()) / "stable/xdg-shell/xdg-shell.xml"
    source_commands.run(["wayland-scanner", "client-header", str(protocol), str(output)])


async def _analyze_one(command: list[str]) -> int | None:
    """Analyze one source with its own deadline and process group."""
    creation = asyncio.create_task(
        asyncio.create_subprocess_exec(
            *command,
            cwd=ROOT,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.PIPE,
            start_new_session=True,
        )
    )
    cancelled = False
    try:
        process = await asyncio.shield(creation)
    except asyncio.CancelledError:
        process = await creation
        cancelled = True
    communication = asyncio.create_task(process.communicate())
    timed_out = False
    try:
        if cancelled:
            raise asyncio.CancelledError
        try:
            async with asyncio.timeout(_ANALYZER_TIMEOUT):
                await asyncio.shield(communication)
        except TimeoutError:
            timed_out = True
    finally:
        if not communication.done():
            with suppress(ProcessLookupError):
                os.killpg(process.pid, signal.SIGKILL)
        stdout, stderr = await communication
        _report_analyzer_output(command, stdout, stderr)
        if timed_out and (stage := current_stage()) is not None:
            stage.write(f"fplinux: {_timeout_message(command)}\n".encode())
    return None if timed_out else process.returncode


async def _analyze_commands(
    commands: list[list[str]], failures: list[tuple[int, int | None]], jobs: int
) -> None:
    remaining = iter(enumerate(commands))

    async def worker() -> None:
        for index, command in remaining:
            if failures:
                break
            returncode = await _analyze_one(command)
            if returncode != 0:
                failures.append((index, returncode))

    workers = [asyncio.create_task(worker()) for _ in range(jobs)]
    try:
        await asyncio.gather(*workers)
    finally:
        for task in workers:
            if not task.done() and not task.cancelling():
                task.cancel()
        await asyncio.gather(*workers, return_exceptions=True)


def _report_analyzer_output(command: list[str], stdout: bytes, stderr: bytes) -> None:
    stage = current_stage()
    display = shlex.join([display_text(argument) for argument in command])
    for data, stream in (
        (f"+ {display}\n".encode(), sys.stdout),
        (stdout, sys.stdout),
        (stderr, sys.stderr),
    ):
        if stage is not None:
            stage.write(data)
        if stage is None or stage.reporter.verbose or stage.passthrough:
            buffer = getattr(stream, "buffer", None)
            if buffer is None:
                stream.write(data.decode(errors="replace"))
                stream.flush()
            else:
                buffer.write(data)
                buffer.flush()


def _timeout_message(command: list[str]) -> str:
    display = shlex.join([display_text(argument) for argument in command])
    return f"command timed out after {_ANALYZER_TIMEOUT:g}s: {display}"


def _run_analyzers(commands: list[list[str]], jobs: int) -> None:
    """Run bounded analyzers and select failures in source order."""
    failures: list[tuple[int, int | None]] = []
    stage = current_stage()
    asyncio.run(_analyze_commands(commands, failures, jobs))
    if failures:
        index, returncode = min(failures, key=lambda failure: failure[0])
        command = commands[index]
        if stage is None:
            for other_index, other_returncode in failures:
                if other_returncode is None and other_index != index:
                    print(f"fplinux: {_timeout_message(commands[other_index])}", file=sys.stderr)
        if returncode is None:
            if stage is None:
                fail(_timeout_message(command))
            raise subprocess.TimeoutExpired(command, _ANALYZER_TIMEOUT)
        if stage is not None:
            raise SystemExit(exit_status(returncode))
        raise subprocess.CalledProcessError(returncode, command)


def run_userspace_analysis(output: Path, sources: list[str]) -> None:
    """Run Clang Static Analyzer for every discovered userspace C source."""
    if output.is_symlink() or (output.exists() and not output.is_dir()):
        fail(f"invalid scan-build output path: {output}")
    output.mkdir(parents=True, exist_ok=True)
    if _UI_RUNTIME_SOURCE in sources:
        generate_ui_protocol_header(output / "xdg-shell-client-protocol.h")
    indicator = "alpine/aports/fplinux-session/session-indicator-render.c"
    if indicator in sources:
        archives = list(Path("/opt/quality/src/ui-icons").iterdir())
        if len(archives) != 1:
            fail("system indicator requires the single declared icon archive")
        icon_sources = output / "indicator-icons"
        with tarfile.open(archives[0]) as archive:
            archive.extractall(icon_sources, filter="data")
        source_commands.run(
            [
                "python3",
                "alpine/aports/fplinux-icons/generate-icons.py",
                "--tabler",
                str(icon_sources / "package/icons"),
                "--masks-header",
                str(output / "fplinux-indicator-masks.h"),
            ],
            env=os.environ | {"NODE_PATH": "/opt/quality/node-tools/node_modules"},
        )
    activity = "lib/fplinux-shared/fplinux-activity.c"
    activity_consumers: tuple[tuple[str, str, tuple[str, ...]], ...] = (
        (activity, "fplinux-activity-masks.h", ()),
        (_UI_SCREEN_SOURCE, "fplinux-ui-activity.h", ("--lvgl",)),
    )
    for consumer, header, options in activity_consumers:
        if consumer not in sources:
            continue
        source_commands.run(
            [
                "python3",
                "scripts/fplinux_activity.py",
                "--tokens",
                "lib/fplinux/fplinux-ui-profile.json",
                "--output",
                str(output / header),
                *options,
            ]
        )
    common_flags = [
        "-std=c11",
        "-O2",
        "-g0",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-ident",
        "-c",
    ]
    commands: list[list[str]] = []
    # Two analyzers leave room for Clang and the rest of the 2 GiB source container.
    jobs = min(2, os.process_cpu_count() or 1)
    for index, source in enumerate(sources):
        flags = [*common_flags, *userspace_c_include_flags(source)]
        if source in {_UI_RUNTIME_SOURCE, _UI_SCREEN_SOURCE, activity, indicator}:
            flags.extend(("-I", str(output)))
        report_dir = output / "reports" / f"{index:02d}-{Path(source).stem}"
        report_dir.mkdir(parents=True, exist_ok=True)
        commands.append(
            [
                "scan-build",
                "--status-bugs",
                "--use-cc=clang",
                "-o",
                str(report_dir),
                "clang",
                *flags,
                source,
                "-o",
                str(output / f"{index:02d}-{Path(source).stem}.o"),
            ]
        )
    if commands:
        _run_analyzers(commands, jobs)


def check_userspace_c(sources: list[str]) -> None:
    """Select persistent check output when the container provides it."""
    persistent = os.environ.get("FPLINUX_SCAN_BUILD_DIR")
    if persistent is None and (log_root := os.environ.get("FPLINUX_LOG_ROOT")) is not None:
        persistent = str(Path(log_root) / "c-analysis")
    if persistent is not None:
        output = Path(persistent)
        if not output.is_absolute():
            fail("FPLINUX_SCAN_BUILD_DIR must be absolute")
        run_userspace_analysis(output, sources)
        return
    with tempfile.TemporaryDirectory(prefix="fplinux-scan-build-") as temporary:
        run_userspace_analysis(Path(temporary), sources)
