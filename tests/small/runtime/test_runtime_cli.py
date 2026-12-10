# SPDX-License-Identifier: GPL-2.0-only
"""Dispatch fixed-bundle commands without entering a phone workflow."""

from __future__ import annotations

import sys
from typing import TYPE_CHECKING
from unittest import mock

import pytest
from fplinux_cli.runtime import cli, workflow
from fplinux_cli.runtime import live as live_runtime
from fplinux_cli.runtime.card_update import CardFeatureChange
from fplinux_cli.runtime.operations import (
    BundlePaths,
    CardRequest,
    RunRequest,
    execute_operation,
)

if TYPE_CHECKING:
    from pathlib import Path


def test_removed_ram_option_fails_before_runtime_dispatch(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    monkeypatch.setattr(sys, "argv", ["fplinux.py", "run", "--without-phone-data"])
    with mock.patch.object(workflow, "run_phone") as run, pytest.raises(SystemExit) as stopped:
        cli.main(bundle_root=tmp_path)
    assert stopped.value.code == 2
    assert "unrecognized arguments: --without-phone-data" in capsys.readouterr().err
    run.assert_not_called()


@pytest.mark.parametrize(
    "arguments",
    [
        ["run", "phone", "--events", "events.jsonl"],
        ["run", "phone", "--from-dump", "nand.bin"],
        ["card", "install", "phone", "--erase-card", "a" * 32],
        ["card", "update", "phone", "--card", "a" * 32],
        ["card", "update", "phone", "--warm-restart"],
    ],
)
def test_removed_runtime_options_are_rejected(arguments: list[str]) -> None:
    parser = cli.argument_parser(targets=["phone"], card_targets=["phone"])
    with pytest.raises(SystemExit) as stopped:
        parser.parse_args(arguments)
    assert stopped.value.code == 2


def test_card_install_confirmation_requires_terminal(monkeypatch: pytest.MonkeyPatch) -> None:
    from fplinux_cli.runtime.card import SdCard  # noqa: PLC0415

    monkeypatch.setattr(sys.stdin, "isatty", lambda: False)
    monkeypatch.setattr(
        "builtins.input", lambda _prompt: pytest.fail("must not read scripted yes")
    )
    assert not cli.confirm_card_action(SdCard("/dev/mmcblk0", 8_000_000), 0, action="install")


@pytest.mark.parametrize(("answer", "accepted"), [("yes", True), ("no", False), ("", False)])
def test_feature_loss_requires_its_own_explicit_confirmation(
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
    answer: str,
    *,
    accepted: bool,
) -> None:
    change = CardFeatureChange(
        active_slot="A",
        active_build_id="123456789abc",
        active_fit_sha256="b" * 64,
        active_manifest_sha256="c" * 64,
        candidate_manifest_sha256="d" * 64,
        previous_features=15,
        candidate_features=9,
        previous_groups=("audio-profile", "bluetooth", "fm-radio"),
        candidate_groups=("audio-profile",),
    )
    monkeypatch.setattr("builtins.input", lambda _prompt: answer)
    monkeypatch.setattr(sys.stdin, "isatty", lambda: True)
    assert cli.confirm_feature_loss(change) is accepted
    message = capsys.readouterr().err
    assert "Bluetooth, FM" in message
    assert "a" * 32 not in message
    assert "123456789abc" in message


def test_card_cid_does_not_supply_feature_loss_consent(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    from fplinux_cli.runtime import card  # noqa: PLC0415

    captured: list[object] = []

    def run(*_args: object, **options: object) -> int:
        captured.append(options["confirm_feature_loss"])
        return 0

    monkeypatch.setattr(card, "run_card", run)
    request = CardRequest(action="update")
    assert execute_operation(request, BundlePaths(tmp_path, tmp_path, tmp_path)) == 0
    assert captured == [None]


def test_warm_restart_rejects_nand_preparation_before_dispatch(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    """Restarting a running phone cannot fall back to a NAND preparation boot."""
    monkeypatch.setattr(
        sys,
        "argv",
        ["fplinux.py", "run", "--warm-restart", "--from-dump", "nand.bin"],
    )
    with (
        mock.patch.object(workflow, "run_phone") as run,
        pytest.raises(SystemExit) as stopped,
    ):
        cli.main(bundle_root=tmp_path)

    assert stopped.value.code == 2
    assert "unrecognized arguments: --from-dump" in capsys.readouterr().err
    run.assert_not_called()


def test_run_allows_other_build_only_with_warm_restart(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    """A live build replacement is a restart policy, not a general run selector."""
    parser = cli.argument_parser(bundle_root=tmp_path)
    options = parser.parse_args(["run", "--allow-other-build"])
    with pytest.raises(SystemExit) as stopped:
        cli.operation_request(parser, options)
    assert stopped.value.code == 2
    assert "--allow-other-build on run requires --warm-restart" in capsys.readouterr().err


def test_run_other_build_restart_preserves_both_options(tmp_path: Path) -> None:
    """The accepted pair reaches the typed request without changing other fields."""
    parser = cli.argument_parser(bundle_root=tmp_path)
    options = parser.parse_args(["run", "--warm-restart", "--allow-other-build"])
    assert cli.operation_request(parser, options) == RunRequest(
        warm_restart=True, allow_other_build=True
    )


def test_run_other_build_restart_rejects_the_system_card_profile(
    capsys: pytest.CaptureFixture[str],
) -> None:
    """The replacement policy remains limited to the existing RAM session."""
    parser = cli.argument_parser(targets=["phone"], card_targets=["phone"])
    options = parser.parse_args(
        [
            "run",
            "phone",
            "--profile",
            "microsd-uboot",
            "--warm-restart",
            "--allow-other-build",
        ]
    )
    with pytest.raises(SystemExit) as stopped:
        cli.operation_request(parser, options)
    assert stopped.value.code == 2
    assert "requires the existing RAM session" in capsys.readouterr().err


@pytest.mark.parametrize("allow_other_build", [False, True], ids=["strict", "diagnostic"])
def test_console_dispatches_to_saved_connection_without_starting_phone(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, *, allow_other_build: bool
) -> None:
    """The explicit console command preserves its selected remote action and exit status."""
    bundle = tmp_path / "bundle"
    data = tmp_path / "state"
    logs = tmp_path / "logs"
    monkeypatch.setattr(
        sys,
        "argv",
        [
            "fplinux.py",
            "console",
            "--data-root",
            str(data),
            "--log-root",
            str(logs),
            *(["--allow-other-build"] if allow_other_build else []),
            "--exec",
            "printf ready",
        ],
    )
    with (
        mock.patch.object(live_runtime, "console_bundle", return_value=7) as console,
        mock.patch.object(workflow, "run_phone", side_effect=AssertionError("fresh launch")),
        pytest.raises(SystemExit) as stopped,
    ):
        cli.main(bundle_root=bundle)

    assert stopped.value.code == 7
    console.assert_called_once_with(
        bundle,
        data,
        logs,
        allow_other_build=allow_other_build,
        exec_command="printf ready",
        transfer=None,
        screenshot=None,
        phone_data=None,
        verify_only=False,
        shutdown=False,
        connection=None,
        log=None,
    )


def test_console_rejects_phone_data_with_diagnostic_policy_before_dispatch(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    """An explicit phone-data selection cannot silently lose its build check."""
    monkeypatch.setattr(
        sys,
        "argv",
        ["fplinux.py", "console", "--allow-other-build", "--phone-data", "phone"],
    )
    with (
        mock.patch.object(live_runtime, "console_bundle") as console,
        pytest.raises(SystemExit) as stopped,
    ):
        cli.main(bundle_root=tmp_path)

    assert stopped.value.code == 2
    assert "--allow-other-build cannot be combined" in capsys.readouterr().err
    console.assert_not_called()


def test_verify_dispatches_only_to_strict_saved_connection(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """Verification uses the archive identity and reports the check's status."""
    data = tmp_path / "state"
    logs = tmp_path / "logs"
    monkeypatch.setattr(
        sys,
        "argv",
        ["fplinux.py", "verify", "--data-root", str(data), "--log-root", str(logs)],
    )
    with (
        mock.patch.object(live_runtime, "console_bundle", return_value=1) as console,
        mock.patch.object(workflow, "run_phone", side_effect=AssertionError("fresh launch")),
        pytest.raises(SystemExit) as stopped,
    ):
        cli.main(bundle_root=tmp_path)

    assert stopped.value.code == 1
    console.assert_called_once_with(
        tmp_path,
        data,
        logs,
        allow_other_build=False,
        exec_command=None,
        transfer=None,
        screenshot=None,
        phone_data=None,
        verify_only=True,
        shutdown=False,
        connection=None,
        log=None,
    )


def test_fixed_bundle_console_dispatches_shutdown_as_a_live_action(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    state = tmp_path / "state"
    logs = tmp_path / "logs"
    monkeypatch.setattr(
        sys,
        "argv",
        [
            "fplinux.py",
            "console",
            "--shutdown",
            "--data-root",
            str(state),
            "--log-root",
            str(logs),
        ],
    )
    with (
        mock.patch.object(live_runtime, "console_bundle", return_value=1) as console,
        mock.patch.object(workflow, "run_phone", side_effect=AssertionError("fresh launch")),
        pytest.raises(SystemExit) as stopped,
    ):
        cli.main(bundle_root=tmp_path)

    assert stopped.value.code == 1
    assert console.call_args.args == (tmp_path, state, logs)
    assert console.call_args.kwargs["shutdown"] is True
    assert console.call_args.kwargs["verify_only"] is False
