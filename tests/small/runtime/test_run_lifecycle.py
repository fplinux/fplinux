# SPDX-License-Identifier: GPL-2.0-only
"""Run-command generation selection and isolated bundled runtime invocation."""

from __future__ import annotations

import contextlib
import os
import subprocess
import sys
from pathlib import Path
from typing import TYPE_CHECKING
from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.artifacts.bundles import publish_current_bundle
from fplinux_cli.manifests import targets
from fplinux_cli.runtime import runner
from fplinux_cli.runtime.data_paths import checkout_runtime_root
from fplinux_cli.runtime.operations import RunRequest

from tests.small.command_fixtures import (
    command_bundle as command_bundle,  # noqa: PLC0414 -- pytest fixture export.
)

if TYPE_CHECKING:
    from typing import Literal

    from tests.small.command_fixtures import CommandBundleContext


class RunLifecycleTests:
    """Select one immutable generation before starting any external operation."""

    def test_run_refuses_an_unbuilt_type_before_starting_the_runtime(
        self, command_bundle: CommandBundleContext
    ) -> None:
        """A release bundle cannot satisfy an explicit debug run."""
        with (
            mock.patch.object(common, "ROOT", command_bundle.root),
            mock.patch.object(os, "execv") as execute,
            pytest.raises(SystemExit, match="build phone --build-type debug"),
        ):
            runner.run_target(RunRequest(target="phone"), build_type="debug")
        execute.assert_not_called()

    @pytest.mark.parametrize("loader_trace", [False, True], ids=["default", "loader-trace"])
    def test_run_executes_the_selected_generation_with_checkout_state_roots(
        self, command_bundle: CommandBundleContext, *, loader_trace: bool
    ) -> None:
        """Runtime code and payload come from the selected bundle, with shared local data."""
        with (
            mock.patch.object(common, "ROOT", command_bundle.root),
            mock.patch.object(os, "execv") as execute,
        ):
            runner.run_target(RunRequest(target="phone", loader_trace=loader_trace))
        expected = [
            sys.executable,
            "-I",
            str(command_bundle.bundle_path / "fplinux.py"),
            "run",
            "--bundle",
            str(command_bundle.bundle_path),
            "--data-root",
            str(checkout_runtime_root(command_bundle.cache, command_bundle.root, "phone")),
            "--log-root",
            str(command_bundle.cache / "logs/run/phone"),
        ]
        if loader_trace:
            expected.append("--loader-trace")
        execute.assert_called_once_with(sys.executable, expected)

    def test_run_forwards_other_build_warm_restart(
        self, command_bundle: CommandBundleContext
    ) -> None:
        """An explicit other-build restart keeps its flags on the selected generation."""
        with (
            mock.patch.object(common, "ROOT", command_bundle.root),
            mock.patch.object(os, "execv") as execute,
        ):
            runner.run_target(
                RunRequest(target="phone", warm_restart=True, allow_other_build=True)
            )
        arguments = execute.call_args.args[1]
        assert arguments[-2:] == ["--warm-restart", "--allow-other-build"]

    @pytest.mark.parametrize(
        ("source_build_type", "destination_build_type"),
        [("debug", "release"), ("release", "debug")],
    )
    def test_debug_and_release_runs_share_the_checkout_session_scope(
        self,
        command_bundle: CommandBundleContext,
        *,
        source_build_type: Literal["debug", "release"],
        destination_build_type: Literal["debug", "release"],
    ) -> None:
        """Either build type can replace the other because the session scope is target-only."""
        generations = {
            "debug": command_bundle.create_generation("b" * 64, build_type="debug"),
            "release": command_bundle.create_generation("c" * 64, build_type="release"),
        }
        for build_type, path in generations.items():
            publish_current_bundle(command_bundle.output, "phone", path, build_type=build_type)
        with (
            mock.patch.object(common, "ROOT", command_bundle.root),
            mock.patch.object(os, "execv") as execute,
        ):
            runner.run_target(
                RunRequest(target="phone", warm_restart=True, allow_other_build=True),
                build_type=destination_build_type,
            )
        arguments = execute.call_args.args[1]
        assert arguments[arguments.index("--bundle") + 1] == str(
            generations[destination_build_type]
        )
        assert arguments[arguments.index("--bundle") + 1] != str(generations[source_build_type])
        assert arguments[arguments.index("--data-root") + 1] == str(
            checkout_runtime_root(command_bundle.cache, command_bundle.root, "phone")
        )
        assert arguments[-2:] == ["--warm-restart", "--allow-other-build"]

    def test_phone_data_path_is_resolved_from_the_invoking_directory(
        self, command_bundle: CommandBundleContext
    ) -> None:
        """Run and explicit preparation retain the caller's selected phone store."""
        with (
            contextlib.chdir(command_bundle.root),
            mock.patch.object(common, "ROOT", command_bundle.root),
            mock.patch.object(os, "execv") as execute,
            mock.patch.object(
                subprocess, "run", return_value=subprocess.CompletedProcess([], 0)
            ) as child,
        ):
            runner.run_target(
                RunRequest(
                    target="phone",
                    phone_data=Path("selected-phone"),
                )
            )
            runner.prepare_target("phone", replace=True, phone_data=Path("selected-phone"))
        assert execute.call_args.args[1][-2:] == [
            "--phone-data",
            str(command_bundle.root / "selected-phone"),
        ]
        arguments = child.call_args.args[0]
        assert arguments[:4] == [
            sys.executable,
            "-I",
            str(command_bundle.bundle_path / "fplinux.py"),
            "prepare",
        ]
        assert arguments[-3:] == [
            "--phone-data",
            str(command_bundle.root / "selected-phone"),
            "--replace",
        ]
        assert child.call_args.kwargs == {"stdin": subprocess.DEVNULL, "check": False}

    def test_preparation_preserves_the_bundled_runtime_failure_status(
        self, command_bundle: CommandBundleContext
    ) -> None:
        """Reader failure cannot be reported as successful source preparation."""
        with (
            mock.patch.object(common, "ROOT", command_bundle.root),
            mock.patch.object(
                subprocess, "run", return_value=subprocess.CompletedProcess([], 130)
            ),
            pytest.raises(SystemExit) as error,
        ):
            runner.prepare_target("phone")
        assert error.value.code == 130

    def test_profile_run_uses_its_generation_and_profile_log_context(
        self, command_bundle: CommandBundleContext
    ) -> None:
        """A named profile keeps target data shared while selecting its own image and journal."""
        profile = "microsd-uboot"
        profile_path = command_bundle.create_generation("b" * 64, profile=profile)
        publish_current_bundle(command_bundle.output, "phone", profile_path, profile)
        with (
            mock.patch.object(common, "ROOT", command_bundle.root),
            mock.patch.object(
                targets, "load_target", return_value={"runtime": {"runnable": True}}
            ),
            mock.patch.object(os, "execv") as execute,
        ):
            runner.run_target(RunRequest(target="phone", profile=profile))
        arguments = execute.call_args.args[1]
        assert arguments[2] == str(profile_path / "fplinux.py")
        assert arguments[5] == str(profile_path)
        assert arguments[7] == str(
            checkout_runtime_root(command_bundle.cache, command_bundle.root, "phone")
        )
        assert arguments[9] == str(command_bundle.cache / "logs/run/phone/profiles/microsd-uboot")

    def test_stale_build_only_profile_bundle_remains_non_runnable(
        self, command_bundle: CommandBundleContext
    ) -> None:
        """Changing source policy cannot authorize an older build-only bundle."""
        profile = "microsd-uboot"
        path = command_bundle.create_generation("c" * 64, profile=profile, runnable=False)
        publish_current_bundle(command_bundle.output, "phone", path, profile)
        with (
            mock.patch.object(common, "ROOT", command_bundle.root),
            mock.patch.object(
                targets, "load_target", return_value={"runtime": {"runnable": True}}
            ),
            mock.patch.object(os, "execv") as execute,
            pytest.raises(SystemExit, match="profile bundle is build-only"),
        ):
            runner.run_target(RunRequest(target="phone", profile=profile))
        execute.assert_not_called()
