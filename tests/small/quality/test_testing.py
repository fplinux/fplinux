# SPDX-License-Identifier: GPL-2.0-only
"""Selected-test orchestration with a stubbed external Kern process boundary."""

from __future__ import annotations

import contextlib
import io
import json
import os
import shutil
import sys
import tempfile
import time
from dataclasses import replace
from pathlib import Path
from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.environment import runtime as environment_runtime
from fplinux_cli.environment.state import EnvironmentState, publish_environment_state
from fplinux_cli.quality import checks, host_testing, runtime, testing
from fplinux_cli.quality import receipts as check_receipts
from fplinux_cli.quality.receipts import (
    CheckReceiptRecipe,
    check_orchestration_recipe_digest,
    check_scope_receipt_recipe,
    publish_success_receipt,
    receipt_matches,
    receipt_path,
)
from fplinux_cli.reporting import run as output
from fplinux_cli.workspace import capture as workspace
from fplinux_cli.workspace import quality_inputs
from fplinux_cli.workspace import staging as workspace_staging

from tests import ROOT


class SelectedTestRunTests:
    """Only a complete ordinary test run can satisfy the later check gate."""

    def test_full_success_is_reused_by_check_until_a_source_changes(
        self, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """Share actual receipt publication and lookup across the two entry points."""
        cache = tmp_path / ".data"
        fixture = tmp_path / "tests/small/test_example.py"
        fixture.parent.mkdir(parents=True)
        fixture.write_text("# original input\n")
        monkeypatch.setenv("FPLINUX_DATA_DIR", str(cache))
        monkeypatch.setattr(common, "ROOT", tmp_path)
        monkeypatch.setattr(workspace_staging, "ROOT", tmp_path)
        monkeypatch.setattr(output, "ROOT", tmp_path)
        monkeypatch.setattr(checks, "ROOT", tmp_path)
        snapshot = workspace.workspace_snapshot([("tests/small/test_example.py", fixture)])
        monkeypatch.setattr(quality_inputs, "quality_workspace_snapshot", lambda **_: snapshot)
        monkeypatch.setattr(checks, "quality_workspace_snapshot", lambda **_: snapshot)
        monkeypatch.setattr(checks, "load_environment_lock", dict)
        monkeypatch.setattr(checks, "environment_recipe_digest", lambda _: "b" * 64)
        monkeypatch.setattr(checks, "check_orchestration_recipe_digest", lambda _: "e" * 64)
        monkeypatch.setattr(check_receipts, "check_orchestration_recipe_digest", lambda: "e" * 64)
        state = EnvironmentState("b" * 64, "c" * 64, "d" * 64)
        publish_environment_state(cache, state)
        environment = ("kern", cache / "environment/rootfs", state)
        monkeypatch.setattr(environment_runtime, "require_environment", lambda **_: environment)
        monkeypatch.setattr(checks, "require_environment", lambda **_: environment)
        with mock.patch.object(runtime, "run_quality_command") as workload:
            testing.run_tests([], workers=1)
            assert workload.call_count == 5
            checks.check(["tests"])
            assert workload.call_count == 5

            fixture.write_text("# changed input\n")
            snapshot = workspace.workspace_snapshot([("tests/small/test_example.py", fixture)])
            checks.check(["tests"])
            assert workload.call_count == 10

    @pytest.mark.parametrize("mode", ["failed", "tier", "sanitize", "history"])
    def test_incomplete_or_instrumented_run_does_not_publish_full_success(
        self, mode: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """A partial, failed or instrumented result cannot skip ordinary full tests."""
        cache = tmp_path / ".data"
        monkeypatch.setenv("FPLINUX_DATA_DIR", str(cache))
        monkeypatch.setattr(common, "ROOT", tmp_path)
        monkeypatch.setattr(output, "ROOT", tmp_path)
        monkeypatch.setattr(workspace_staging, "ROOT", tmp_path)
        fixture = tmp_path / "tests/small/test_example.py"
        fixture.parent.mkdir(parents=True)
        fixture.write_text("# captured input\n")
        snapshot = workspace.workspace_snapshot([("tests/small/test_example.py", fixture)])
        monkeypatch.setattr(quality_inputs, "quality_workspace_snapshot", lambda **_: snapshot)
        monkeypatch.setattr(check_receipts, "check_orchestration_recipe_digest", lambda: "e" * 64)
        state = EnvironmentState("b" * 64, "c" * 64, "d" * 64)
        monkeypatch.setattr(
            environment_runtime,
            "require_environment",
            lambda **_: ("kern", cache / "environment/rootfs", state),
        )
        failure = pytest.raises(SystemExit) if mode == "failed" else contextlib.nullcontext()
        with (
            mock.patch.object(
                runtime,
                "run_quality_command",
                side_effect=SystemExit(1) if mode == "failed" else None,
            ),
            failure,
        ):
            testing.run_tests(
                [],
                tier="small" if mode in ("tier", "history") else None,
                sanitize=mode == "sanitize",
                last_failed=mode == "history",
                workers=1,
            )
        assert not (cache / "check-results/tests/success.json").exists()

    @pytest.mark.parametrize(("cpus", "expected"), [(None, 1), (1, 1), (4, 2), (32, 8)])
    def test_default_workers_leave_cpu_capacity_and_cap_at_eight(
        self, cpus: int | None, expected: int, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """Leave a CPU reserve without preventing a sequential run on a small host."""
        monkeypatch.setattr(os, "process_cpu_count", lambda: cpus)
        assert testing.resolved_test_workers(None, failfast=False, sanitize=False) == expected
        assert testing.resolved_test_workers(None, failfast=True, sanitize=False) == 1
        assert testing.resolved_test_workers(None, failfast=False, sanitize=True) == 1

    def test_parallel_host_tools_receive_memory_and_capture_budget(self, tmp_path: Path) -> None:
        """Bound nested captures and give native workers enough temporary memory."""
        module = tmp_path / "workspace/tests/host_tool/test_example.py"
        module.parent.mkdir(parents=True)
        module.touch()
        reporter = output.RunReporter(
            "test", tmp_path / "logs", str(tmp_path / "logs"), verbose=False
        )
        with (
            mock.patch.object(runtime, "kern_environment", return_value={}),
            mock.patch.object(output.Stage, "run", autospec=True) as kern_process,
        ):
            testing.run_test_workload(
                reporter,
                tmp_path / "workspace",
                kern="kern",
                rootfs=Path("/environment/rootfs"),
                names=[],
                tier="host_tool",
                cache=tmp_path / ".data",
                workers=8,
            )
        command = kern_process.call_args.args[1]
        options = command[: command.index("--")]
        assert options[options.index("--memory") + 1] == "8192m"
        assert options[options.index("--tmpfs") + 1] == "/tmp:4g"  # noqa: S108
        assert "FPLINUX_SCREEN_CAPTURE_JOBS=1" in options

    @pytest.mark.parametrize(
        ("names", "tier", "workers", "mode", "scheduled"),
        [
            ([], None, 4, "", True),
            ([], "host_tool", 4, "", True),
            (["tests/host_tool/gui"], None, 4, "", True),
            (["tests/host_tool/gui/test_example.py"], None, 4, "", False),
            ([], "small", 4, "", False),
            ([], "host_tool", 1, "", False),
            ([], "host_tool", 4, "last_failed", False),
            ([], "host_tool", 4, "failed_first", False),
            ([], "host_tool", 1, "failfast", False),
            ([], "host_tool", 1, "sanitize", False),
        ],
    )
    def test_host_tool_scheduling_only_for_parallel_discovery(  # noqa: PLR0913
        self,
        tmp_path: Path,
        names: list[str],
        tier: str | None,
        workers: int,
        mode: str,
        *,
        scheduled: bool,
    ) -> None:
        """History and explicit test cases retain their existing ordering policy."""
        module = tmp_path / "tests/host_tool/gui/test_example.py"
        module.parent.mkdir(parents=True)
        module.touch()
        reporter = output.RunReporter(
            "test", tmp_path / "logs", str(tmp_path / "logs"), verbose=False
        )
        with mock.patch.object(runtime, "run_quality_command") as container:
            testing.run_test_workload(
                reporter,
                tmp_path,
                kern="kern",
                rootfs=Path("/environment/rootfs"),
                names=names,
                tier=tier,
                cache=tmp_path / ".data",
                workers=workers,
                last_failed=mode == "last_failed",
                failed_first=mode == "failed_first",
                failfast=mode == "failfast",
                sanitize=mode == "sanitize",
            )
        commands = [call.args[2] for call in container.call_args_list]
        scheduled_commands = [
            command
            for command in commands
            if "fplinux_cli.quality.host_tool_scheduling" in command
        ]
        assert len(scheduled_commands) == int(scheduled)
        for command in commands:
            assert ("--no-loadscope-reorder" in command) == (command in scheduled_commands)

    @pytest.mark.parametrize(
        ("names", "tier", "parallel"),
        [
            pytest.param([], "small", True, id="tier"),
            pytest.param(["tests/small"], None, False, id="directory"),
        ],
    )
    def test_small_worker_policy(
        self,
        tmp_path: Path,
        names: list[str],
        tier: str | None,
        *,
        parallel: bool,
    ) -> None:
        """Parallelize complete small discovery without changing explicit selections."""
        module = tmp_path / "tests/small/test_example.py"
        module.parent.mkdir(parents=True)
        module.touch()
        reporter = output.RunReporter(
            "test", tmp_path / "logs", str(tmp_path / "logs"), verbose=False
        )
        with mock.patch.object(runtime, "run_quality_command") as container:
            testing.run_test_workload(
                reporter,
                tmp_path,
                kern="kern",
                rootfs=Path("/environment/rootfs"),
                names=names,
                tier=tier,
                cache=tmp_path / ".data",
                workers=4,
            )
        [call] = container.call_args_list
        command = call.args[2]
        assert call.kwargs["test_workers"] == (4 if parallel else 1)
        if parallel:
            assert command[command.index("-n") + 1] == "4"
            assert command[command.index("--dist") + 1] == "loadfile"
        else:
            assert "-n" not in command

    @pytest.mark.parametrize(
        ("names", "tier", "workers", "mode", "parallel"),
        [
            ([], None, 4, "", True),
            ([], "host_process", 4, "", True),
            (["tests/host_process"], None, 4, "", False),
            ([], "host_process", 1, "", False),
            ([], "host_process", 4, "last_failed", False),
            ([], "host_process", 4, "failed_first", False),
            ([], "host_process", 1, "failfast", False),
            ([], "host_process", 1, "sanitize", False),
        ],
        ids=[
            "full",
            "tier",
            "directory",
            "one-worker",
            "last-failed",
            "failed-first",
            "failfast",
            "sanitize",
        ],
    )
    def test_host_process_partition_and_worker_policy(  # noqa: PLR0913 -- explicit test matrix.
        self,
        tmp_path: Path,
        names: list[str],
        tier: str | None,
        *,
        workers: int,
        mode: str,
        parallel: bool,
    ) -> None:
        """Only discovery parallelizes the container tests; host tests always run serially."""
        host_module = "tests/host_process/cache/test_prune_rootfs_ownership.py"
        module = tmp_path / host_module
        module.parent.mkdir(parents=True)
        module.touch()
        reporter = output.RunReporter(
            "test", tmp_path / "logs", str(tmp_path / "logs"), verbose=False
        )
        with (
            mock.patch.object(
                host_testing,
                "host_pytest_environment",
                return_value=contextlib.nullcontext((Path(sys.executable), {})),
            ),
            mock.patch.object(runtime, "run_quality_command") as container,
            mock.patch.object(output.Stage, "run") as host,
        ):
            testing.run_test_workload(
                reporter,
                tmp_path,
                kern="kern",
                rootfs=Path("/environment/rootfs"),
                names=names,
                tier=tier,
                cache=tmp_path / ".data",
                workers=workers,
                last_failed=mode == "last_failed",
                failed_first=mode == "failed_first",
                failfast=mode == "failfast",
                sanitize=mode == "sanitize",
            )

        [command] = [
            call.args[2]
            for call in container.call_args_list
            if "tests/host_process" in call.args[2]
        ]
        assert command[command.index("--ignore") + 1] == host_module
        if parallel:
            assert command[command.index("-n") + 1] == "4"
            assert command[command.index("--dist") + 1] == "loadfile"
        else:
            assert "-n" not in command
        host.assert_called_once()
        host_command = host.call_args.args[0]
        assert host_module in host_command
        assert "-n" not in host_command
        assert "--ignore" not in host_command

    @pytest.mark.parametrize(
        ("names", "tier"),
        [
            pytest.param([], "artifact", id="tier"),
            pytest.param(["tests/artifact"], None, id="directory"),
            pytest.param(["tests.artifact.test_example"], None, id="module"),
            pytest.param(["tests/artifact/test_example.py::test_example"], None, id="node"),
        ],
    )
    def test_artifact_selection_forms_allow_memory_for_images_and_tools(
        self, tmp_path: Path, names: list[str], tier: str | None
    ) -> None:
        """Each selection gives Kern room for image files, pytest and native image tools."""
        module = tmp_path / "workspace/tests/artifact/test_example.py"
        module.parent.mkdir(parents=True)
        module.touch()
        reporter = output.RunReporter(
            "test", tmp_path / "logs", str(tmp_path / "logs"), verbose=False
        )
        with (
            mock.patch.object(runtime, "kern_environment", return_value={}),
            # Kern resource arguments are the external boundary under this test.
            mock.patch.object(output.Stage, "run", autospec=True) as kern_process,
        ):
            testing.run_test_workload(
                reporter,
                tmp_path / "workspace",
                kern="kern",
                rootfs=Path("/environment/rootfs"),
                names=names,
                tier=tier,
                cache=tmp_path / ".data",
            )

        kern_process.assert_called_once()
        command = kern_process.call_args.args[1]
        container_arguments = command[: command.index("--")]
        assert container_arguments.count("--memory") == 1
        assert container_arguments[container_arguments.index("--memory") + 1] == "2048m"
        tmpfs = container_arguments[container_arguments.index("--tmpfs") + 1]
        assert tmpfs == "/tmp:1g"  # noqa: S108 -- container tmpfs.

    @pytest.mark.parametrize("tier", [None, "host_tool"])
    def test_host_tool_selections_and_discovery_share_time_for_native_builds(
        self, tier: str | None, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """More native selections share one declared budget instead of multiplying it."""
        monkeypatch.setattr(
            testing,
            "TEST_TIERS",
            {
                "small": 7,
                "host_process": 11,
                "host_tool": 19,
                "artifact": 13,
                "public_workflow": 5,
            },
        )
        workloads = testing.pytest_commands([], tier=tier)
        full = {label: timeout for label, _command, timeout in workloads}
        assert full["host_tool"] == 19
        if tier is None:
            assert {label: timeout for label, timeout in full.items() if label != "host_tool"} == {
                "small": 7,
                "host_process": 11,
                "artifact": 13,
                "public_workflow": 5,
            }
        for names in (
            ["tests.host_tool.gui.test_clocks_screens"],
            [
                "tests.host_tool.gui.test_apidemo_screens",
                "tests.host_tool.gui.test_terminal_screens",
                "tests.host_tool.gui.test_calculator_screens",
                "tests.host_tool.gui.test_clocks_screens",
                "tests.host_tool.gui.test_ui_client_frames",
            ],
        ):
            [(_label, _command, selected_timeout)] = testing.pytest_commands(names)
            assert selected_timeout == 19

    def test_directory_selection_uses_captured_workspace(
        self, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """A directory captured earlier remains selectable after its live path disappears."""
        captured = tmp_path / "captured"
        (captured / "tests/small/quality").mkdir(parents=True)
        live = tmp_path / "live"
        live.mkdir()
        monkeypatch.chdir(live)

        [(_label, command, _timeout)] = testing.pytest_commands(
            ["tests/small/quality"], workspace=captured
        )

        assert command[-1] == "tests/small/quality"

    def test_live_directory_missing_from_capture_is_not_selected(
        self, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """A newly created live directory cannot enter an immutable selected workload."""
        captured = tmp_path / "captured"
        captured.mkdir()
        live = tmp_path / "live"
        (live / "tests/small/quality").mkdir(parents=True)
        monkeypatch.chdir(live)

        with pytest.raises(SystemExit, match="test directory not found in captured workspace"):
            testing.pytest_commands(["tests/small/quality"], workspace=captured)

    def test_named_selection_counts_each_tiers_time_budget_once(
        self, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """Names spanning tiers get their combined budget; more names in a tier add nothing."""
        monkeypatch.setitem(testing.TEST_TIERS, "small", 7)
        monkeypatch.setitem(testing.TEST_TIERS, "host_process", 11)

        def selected_budget(*names: str) -> int:
            [(_label, _command, timeout)] = testing.pytest_commands(list(names))
            return timeout

        small = selected_budget("tests.small.environment.test_common.FirstCase")
        host_process = selected_budget("tests.host_process.test_process")
        assert small == 7
        assert host_process == 11
        assert (
            selected_budget(
                "tests.small.environment.test_common.FirstCase",
                "tests.small.environment.test_common.SecondCase",
                "tests.host_process.test_process",
            )
            == small + host_process
        )
        assert (
            selected_budget(
                "tests/small/test_example.py::ExampleTests::test_first",
                "tests/host_process/test_example.py::test_example[case]",
            )
            == 18
        )

    @pytest.mark.parametrize(
        ("status", "failure", "exit_code"),
        [
            ("success", None, 0),
            ("failed", SystemExit(1), 1),
            ("interrupted", KeyboardInterrupt(), 130),
        ],
    )
    def test_all_outcomes_preserve_check_receipts_and_release_workspace(
        self, status: str, failure: BaseException | None, exit_code: int
    ) -> None:
        """Success, failure and interruption preserve check evidence and release staged sources."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            cache = root / ".data"
            recipes = [
                CheckReceiptRecipe(scope, "a" * 64, "b" * 64, "c" * 64)
                for scope in ("python", "tests")
            ]
            for recipe in recipes:
                publish_success_receipt(cache, recipe)
            original = {
                receipt_path(cache, recipe): receipt_path(cache, recipe).read_bytes()
                for recipe in recipes
            }
            fixture = root / "tests/small/test_example.py"
            fixture.parent.mkdir(parents=True)
            fixture.write_text("# fixture\n")
            with mock.patch.object(common, "ROOT", root):
                snapshot = workspace.workspace_snapshot([("tests/small/test_example.py", fixture)])
            with (
                mock.patch.object(common, "ROOT", root),
                mock.patch.object(workspace_staging, "ROOT", root),
                mock.patch.object(output, "ROOT", root),
                mock.patch.object(
                    quality_inputs, "quality_workspace_snapshot", return_value=snapshot
                ),
                mock.patch.object(
                    environment_runtime,
                    "require_environment",
                    return_value=(
                        "kern",
                        root / ".data/environment/rootfs",
                        EnvironmentState("b" * 64, "c" * 64, "d" * 64),
                    ),
                ),
                # Kern itself is outside this unit boundary; selection has real process tests.
                mock.patch.object(
                    runtime,
                    "run_quality_command",
                    side_effect=failure,
                ) as container_workload,
                contextlib.redirect_stdout(io.StringIO()),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                if failure is not None:
                    with pytest.raises(SystemExit) as raised:
                        output.run_entrypoint(
                            lambda: testing.run_tests(["tests.small.test_example"])
                        )
                    assert (raised.value.code) == (exit_code)
                else:
                    output.run_entrypoint(lambda: testing.run_tests(["tests.small.test_example"]))
            container_workload.assert_called_once()
            assert {path: path.read_bytes() for path in original} == original
            assert set((cache / "check-results").rglob("*.json")) == set(original)
            assert (list((cache / "quality-workspaces").iterdir())) == ([])
            runs = list((cache / "logs/test").glob("*/run.json"))
            assert (len(runs)) == (1)
            assert (json.loads(runs[0].read_text())["status"]) == (status)

    def test_host_and_container_use_one_host_process_deadline(self, tmp_path: Path) -> None:
        """A host subprocess receives only the time left by the preceding container work."""
        module = tmp_path / "tests/host_process/cache/test_prune_rootfs_ownership.py"
        module.parent.mkdir(parents=True)
        module.touch()
        reporter = output.RunReporter(
            "test", tmp_path / "logs", str(tmp_path / "logs"), verbose=False
        )
        budgets: list[tuple[str, float | None]] = []
        elapsed = 0.0

        def container(
            _stage: output.Stage,
            _workspace: Path,
            _command: list[str],
            *,
            timeout: float,
            **_options: object,
        ) -> None:
            nonlocal elapsed
            budgets.append(("container", timeout))
            elapsed += 110.0

        def host(_command: list[str], *, timeout: float, **_kwargs: object) -> None:
            budgets.append(("host", timeout))

        with (
            mock.patch.dict(testing.TEST_TIERS, {"host_process": 300}),
            mock.patch.object(
                host_testing,
                "host_pytest_environment",
                return_value=contextlib.nullcontext((Path(sys.executable), {})),
            ),
            # The external subprocess boundaries consume a controlled amount of the clock.
            mock.patch.object(runtime, "run_quality_command", side_effect=container),
            mock.patch.object(output.Stage, "run", side_effect=host),
            mock.patch.object(time, "monotonic", side_effect=lambda: elapsed),
        ):
            testing.run_test_workload(
                reporter,
                tmp_path,
                kern="kern",
                rootfs=Path("/environment/rootfs"),
                names=[],
                tier="host_process",
                cache=tmp_path / ".data",
            )
        assert budgets == [("container", 300.0), ("host", 190.0)]

    def test_failing_host_tests_keep_earned_python_success_without_tests_success(
        self, tmp_path: Path
    ) -> None:
        """Host test failure preserves successful analyzers and the previous test receipt."""
        module = tmp_path / "workspace/tests/host_process/cache/test_prune_rootfs_ownership.py"
        module.parent.mkdir(parents=True)
        module.touch()
        cache = tmp_path / ".data"
        original = CheckReceiptRecipe("tests", "a" * 64, "b" * 64, "c" * 64)
        changed = replace(original, closure_digest="d" * 64)
        python = replace(changed, scope="python")
        publish_success_receipt(cache, original)
        reporter = output.RunReporter(
            "check", tmp_path / "logs", str(tmp_path / "logs"), verbose=False
        )
        with (
            mock.patch.object(
                host_testing,
                "host_pytest_environment",
                return_value=contextlib.nullcontext((Path(sys.executable), {})),
            ),
            # Source tools and Kern are external to receipt publication; only host pytest fails.
            mock.patch.object(checks, "run_quality_command"),
            mock.patch.object(runtime, "run_quality_command"),
            mock.patch.object(output.Stage, "run", side_effect=SystemExit(1)),
            pytest.raises(SystemExit) as raised,
        ):
            checks._run_missing_checks(  # noqa: SLF001 -- exercise the receipt publishing owner.
                reporter=reporter,
                cache=cache,
                missing=("python", "tests"),
                analyzer_cache={},
                workspace=tmp_path / "workspace",
                kern="kern",
                rootfs=Path("/environment/rootfs"),
                recipes={"python": python, "tests": changed},
                profile=None,
                build_type="release",
                jobs=1,
            )
        assert raised.value.code == 1
        assert receipt_matches(cache, original)
        assert not receipt_matches(cache, changed)
        assert receipt_matches(cache, python)

    @pytest.mark.parametrize(
        "implementation",
        [
            "scripts/fplinux_cli/quality/host_testing.py",
            "scripts/fplinux_cli/dependencies/inputs.py",
            "scripts/fplinux_cli/quality/scopes.py",
        ],
        ids=["host-environment", "dependency-declarations", "check-selection"],
    )
    def test_preparation_and_selection_edits_revoke_success_receipts(
        self, tmp_path: Path, implementation: str
    ) -> None:
        """Dependency preparation and check selection changes invalidate cached checks."""
        shutil.copytree(
            ROOT / "scripts/fplinux_cli",
            tmp_path / "scripts/fplinux_cli",
            ignore=shutil.ignore_patterns("__pycache__", "*.pyc"),
        )
        cache = tmp_path / ".data"
        with mock.patch.object(common, "ROOT", tmp_path):
            original = CheckReceiptRecipe(
                "tests", "a" * 64, check_orchestration_recipe_digest("b" * 64), "c" * 64
            )
            publish_success_receipt(cache, original)
            assert receipt_matches(cache, original)
            unrelated = tmp_path / "notes.txt"
            unrelated.write_text("unrelated local note\n")
            same = replace(
                original, orchestration_recipe=check_orchestration_recipe_digest("b" * 64)
            )
            assert receipt_matches(cache, same)
            source = tmp_path / implementation
            source.write_text(source.read_text() + "\n# changed check inputs\n")
            changed = replace(
                original, orchestration_recipe=check_orchestration_recipe_digest("b" * 64)
            )
            assert not receipt_matches(cache, changed)

    def test_host_python_change_revokes_tests_success_without_invalidating_analyzers(
        self, tmp_path: Path
    ) -> None:
        """Host runtime identity belongs to tests; Python and C analyzers use the environment."""

        def recipe(scope: str) -> CheckReceiptRecipe:
            return check_scope_receipt_recipe(
                scope,
                "a" * 64,
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
            )

        for scope in ("python", "tests", "c"):
            publish_success_receipt(tmp_path, recipe(scope))
            assert receipt_matches(tmp_path, recipe(scope))
        with mock.patch.object(sys, "version", "3.14.8 (a different host runtime)"):
            assert not receipt_matches(tmp_path, recipe("tests"))
            assert receipt_matches(tmp_path, recipe("python"))
            assert receipt_matches(tmp_path, recipe("c"))
        with mock.patch.object(sys.implementation, "cache_tag", "cpython-314-other"):
            assert not receipt_matches(tmp_path, recipe("tests"))
            assert receipt_matches(tmp_path, recipe("python"))
            assert receipt_matches(tmp_path, recipe("c"))
