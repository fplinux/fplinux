# SPDX-License-Identifier: GPL-2.0-only
"""Console selection of an existing authenticated bundled session."""

from __future__ import annotations

import json
from pathlib import Path
from typing import TYPE_CHECKING
from unittest import mock

import fplinux_cli.cli.runtime as runtime_commands
import pytest
from fplinux_cli import common
from fplinux_cli.runtime import bundle_session
from fplinux_cli.runtime import live as live_runtime
from fplinux_cli.runtime.data_paths import checkout_runtime_root
from fplinux_cli.runtime.ssh import transport as ssh_transport

from tests.small.command_fixtures import (
    command_bundle as command_bundle,  # noqa: PLC0414 -- pytest fixture export.
)
from tests.ssh_transport_support import create_ready_session

if TYPE_CHECKING:
    from tests.small.command_fixtures import CommandBundleContext


def save_connection(root: Path, *, target: str = "phone") -> None:
    session = create_ready_session(root, target=target)
    current = root / "current" / f"{target}.json"
    current.parent.mkdir(mode=0o700)
    current.write_text(json.dumps(session), encoding="utf-8")
    current.chmod(0o600)


class ConsoleLifecycleTests:
    """Preserve remote actions while letting the selected runtime own authentication."""

    @pytest.mark.parametrize("target", [None, "phone"], ids=["discover", "explicit"])
    def test_console_selects_only_this_installations_live_session(
        self, command_bundle: CommandBundleContext, target: str | None
    ) -> None:
        """Discovery is installation-scoped and an explicit target excludes other phones."""
        scope = checkout_runtime_root(command_bundle.cache, command_bundle.root)
        save_connection(scope / "phone/session", target="phone")
        other = checkout_runtime_root(command_bundle.cache, command_bundle.root / "other-checkout")
        save_connection(other / "other/session", target="other")
        if target is not None:
            save_connection(scope / "other/session", target="other")
        with (
            mock.patch.object(common, "ROOT", command_bundle.root),
            mock.patch.object(ssh_transport, "usb_present", return_value=True),
            mock.patch.object(live_runtime, "console_connection", return_value=0) as live,
        ):
            runtime_commands.console_target(
                target,
                exec_command="id",
                upload=None,
                pull=None,
                allow_other_build=True,
            )

        assert live.call_args.args[0][1]["target"] == "phone"

    @pytest.mark.parametrize(
        ("exec_command", "upload", "pull"),
        [
            (None, None, None),
            ("id", None, None),
            (
                None,
                ["local.bin", "/phone/remote.bin"],
                None,
            ),
            (
                None,
                None,
                ["/phone/remote.bin", "local.bin"],
            ),
        ],
        ids=["shell", "exec", "upload", "pull"],
    )
    def test_console_routes_actions_to_the_selected_runtime_without_booting(
        self,
        command_bundle: CommandBundleContext,
        exec_command: str | None,
        upload: list[str] | None,
        pull: list[str] | None,
    ) -> None:
        """Diagnostic actions use the selected live phone without resolving a build."""
        profile = "microsd-uboot"
        session_root = checkout_runtime_root(command_bundle.cache, command_bundle.root, "phone")
        save_connection(session_root / "session")
        with (
            mock.patch.object(common, "ROOT", command_bundle.root),
            mock.patch.object(ssh_transport, "usb_present", return_value=True),
            mock.patch.object(live_runtime, "console_connection", return_value=0) as live,
            mock.patch.object(runtime_commands, "admit_bundle", side_effect=AssertionError),
            mock.patch.object(
                bundle_session,
                "resolve_target_bundle",
                side_effect=AssertionError,
            ),
        ):
            runtime_commands.console_target(
                "phone",
                profile=profile,
                exec_command=exec_command,
                upload=upload,
                pull=pull,
                allow_other_build=True,
            )
        connection, data, logs = live.call_args.args
        assert connection[1]["target"] == "phone"
        assert data == session_root
        assert logs == command_bundle.cache / "logs/run/phone/profiles/microsd-uboot"
        options = live.call_args.kwargs
        assert options["exec_command"] == exec_command
        if upload is not None or pull is not None:
            transfer = options["transfer"]
            assert transfer.direction == ("upload" if upload is not None else "pull")
            assert transfer.local == Path("local.bin")
            assert transfer.remote == "/phone/remote.bin"
        else:
            assert options["transfer"] is None
        assert options["admitted"] is None
        assert options["revalidate"] is None

    def test_console_preserves_remote_failure_status(
        self, command_bundle: CommandBundleContext
    ) -> None:
        """A remote command failure remains the public console's exit status."""
        session_root = checkout_runtime_root(command_bundle.cache, command_bundle.root, "phone")
        save_connection(session_root / "session")
        with (
            mock.patch.object(common, "ROOT", command_bundle.root),
            mock.patch.object(ssh_transport, "usb_present", return_value=True),
            mock.patch.object(live_runtime, "console_connection", return_value=7),
            pytest.raises(SystemExit) as error,
        ):
            runtime_commands.console_target(
                "phone",
                exec_command="false",
                upload=None,
                pull=None,
                allow_other_build=True,
            )
        assert error.value.code == 7
