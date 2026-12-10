# SPDX-License-Identifier: GPL-2.0-only
"""Select an immutable runtime and pass it the checkout's state paths."""

from __future__ import annotations

import os
import subprocess
import sys
from typing import TYPE_CHECKING

from fplinux_cli.common import fail
from fplinux_cli.manifests import targets
from fplinux_cli.manifests.paths import normalize_profile
from fplinux_cli.runtime import bundle_session
from fplinux_cli.runtime.operations import RunRequest, session_selection_error

if TYPE_CHECKING:
    from pathlib import Path

    from fplinux_cli.artifacts.bundles import CurrentBundle


def _runnable_target_bundle(
    target: str,
    *,
    profile: str | None = None,
    build_type: str = "release",
) -> tuple[CurrentBundle, str | None]:
    """Resolve one runnable generation without rebuilding or changing its runtime."""
    selected_profile = normalize_profile(profile)
    if selected_profile is not None:
        target_config = targets.load_target(target, selected_profile, build_type=build_type)
        if not target_config["runtime"]["runnable"]:
            fail(f"profile is build-only and cannot be run: {target}/{selected_profile}")
    bundle, manifest = bundle_session.resolve_target_bundle(
        target, selected_profile, build_type=build_type
    )
    if selected_profile is not None:
        boot_artifacts = manifest.get("boot_artifacts")
        if not isinstance(boot_artifacts, dict) or boot_artifacts.get("runnable") is not True:
            fail(f"profile bundle is build-only and cannot be run: {target}/{selected_profile}")
    return bundle, selected_profile


def run_target(request: RunRequest, *, build_type: str = "release") -> None:
    """Replace the selector with the selected generation's isolated runtime."""
    if error := session_selection_error(request):
        fail(error)
    target = request.target
    if target is None:
        fail("Select a phone target")
    bundle, selected_profile = _runnable_target_bundle(
        target, profile=request.profile, build_type=build_type
    )
    arguments = bundle_session.bundle_runtime_command(
        bundle, "run", target=target, profile=selected_profile
    )
    if request.phone_data is not None:
        arguments.extend(["--phone-data", str(request.phone_data.resolve())])
    if request.loader_trace:
        arguments.append("--loader-trace")
    if request.warm_restart:
        arguments.append("--warm-restart")
    if request.allow_other_build:
        arguments.append("--allow-other-build")
    os.execv(sys.executable, arguments)


def prepare_target(
    target: str,
    *,
    profile: str | None = None,
    build_type: str = "release",
    replace: bool = False,
    phone_data: Path | None = None,
) -> None:
    """Run the selected bundle's complete reader and preparation workflow."""
    bundle, selected_profile = _runnable_target_bundle(
        target, profile=profile, build_type=build_type
    )
    arguments = bundle_session.bundle_runtime_command(
        bundle, "prepare", target=target, profile=selected_profile
    )
    if phone_data is not None:
        arguments.extend(["--phone-data", str(phone_data.resolve())])
    if replace:
        arguments.append("--replace")
    result = subprocess.run(arguments, stdin=subprocess.DEVNULL, check=False)
    if result.returncode:
        raise SystemExit(result.returncode)
