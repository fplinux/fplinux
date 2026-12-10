# SPDX-License-Identifier: GPL-2.0-only
"""UMS9117 adapter loader behavior."""

from __future__ import annotations

import contextlib
import io
import json
import signal
import subprocess
import tempfile
from pathlib import Path
from unittest import mock

import pytest
from fplinux_cli.runtime.connection import SessionResumedError
from fplinux_cli.runtime.events import RunLog

from tests.small.runtime.adapter_fixtures import (
    ADAPTER,
    BridgeProcess,
    FakeClock,
    bridge_runtime,
    prepared_session,
    run_bridge,
)


class LoaderArgumentsTests:
    """Keep exec-distance selection entirely target-driven."""

    def test_nonzero_exec_distance_precedes_ram_loads(self) -> None:
        """Emit the optional setup command before both RAM FDL commands."""
        arguments = ADAPTER.loader_arguments(
            Path("loader"),
            Path("fdl1.bin"),
            Path("image.bin"),
            {"fdl1": 0x6200, "payload": 0x80100000},
            0x314D,
            wait_seconds=0,
        )
        assert (arguments) == (
            [
                "loader",
                "--wait",
                "0",
                "t117_exec_dist",
                "0x314d",
                "fdl",
                "fdl1.bin",
                "0x6200",
                "fdl",
                "image.bin",
                "0x80100000",
            ]
        )

    @pytest.mark.parametrize(("wait_seconds", "wait_argument"), [(0, "0"), (20, "20")])
    def test_zero_exec_distance_omits_setup_command(
        self, wait_seconds: int, wait_argument: str
    ) -> None:
        """Start directly with the RAM FDL load when the target requests zero."""
        arguments = ADAPTER.loader_arguments(
            Path("loader"),
            Path("fdl1.bin"),
            Path("image.bin"),
            {"fdl1": 0x6200, "payload": 0x80100000},
            0,
            wait_seconds=wait_seconds,
        )
        assert (arguments) == (
            [
                "loader",
                "--wait",
                wait_argument,
                "fdl",
                "fdl1.bin",
                "0x6200",
                "fdl",
                "image.bin",
                "0x80100000",
            ]
        )


class LoaderExecutionTests:
    """The loader result, bridge exit status and BootROM release gate the Linux transition."""

    def test_warm_loader_uses_the_restarted_phones_port(
        self, tmp_path: Path, capsys: pytest.CaptureFixture[str]
    ) -> None:
        """Both USB tools get the fresh address on the selected phone's port."""
        port = tmp_path / "7-1.4"
        other_port = tmp_path / "7-1.5"
        for device, vendor, product, address in (
            (port, "0525", "a4a6", "11"),
            (other_port, "1782", "4d00", "12"),
        ):
            device.mkdir()
            for field, value in (
                ("idVendor", vendor),
                ("idProduct", product),
                ("busnum", "7"),
                ("devnum", address),
            ):
                (device / field).write_text(value, encoding="ascii")

        runtime = bridge_runtime()
        runtime["assets"]["warm-fdl1"] = "assets/fdl1-warm.bin"
        session = prepared_session()
        observations: list[str] = []
        clock = FakeClock()

        def wait_for_restart(seconds: float) -> None:
            clock.sleep(seconds)
            if clock.now >= 0.02:
                (port / "idVendor").write_text("1782", encoding="ascii")
                (port / "idProduct").write_text("4d00", encoding="ascii")
                (port / "devnum").write_text("16", encoding="ascii")

        transport = mock.Mock()
        with (
            mock.patch.object(ADAPTER.time, "sleep", side_effect=wait_for_restart),
            mock.patch.object(ADAPTER.time, "monotonic", clock.monotonic),
            mock.patch.object(ADAPTER, "require_usb_device_access") as open_bootrom,
            mock.patch.object(ADAPTER, "wait_for_bootrom_disconnect") as release,
            mock.patch.object(ADAPTER.shutil, "which", return_value="/usr/bin/stdbuf"),
            mock.patch.object(
                ADAPTER.subprocess, "run", return_value=subprocess.CompletedProcess([], 0)
            ) as loader,
            mock.patch.object(
                ADAPTER.subprocess, "Popen", return_value=BridgeProcess(0)
            ) as bridge,
            mock.patch.object(ADAPTER, "ssh_transport", transport),
            mock.patch.object(ADAPTER, "ssh_session", transport),
        ):
            ADAPTER.run(
                tmp_path,
                runtime,
                session,
                expected_device_identity="9" * 64,
                events=observations.append,
                bootrom_port=port,
                on_wait=lambda: observations.append("restart-request"),
            )

        assert observations[:3] == ["waiting-for-device", "restart-request", "device-found"]
        assert observations.count("restart-request") == 1
        assert "ram-loader-retry" not in observations
        open_bootrom.assert_called_once_with(Path("/dev/bus/usb/007/016"), "1782:4d00")
        assert loader.call_args.args[0] == [
            str(tmp_path / "host/spd_dump"),
            "--usb-bus",
            "007",
            "--usb-device",
            "016",
            "--wait",
            "0",
            "t117_exec_dist",
            "0x314d",
            "fdl",
            str(tmp_path / "assets/fdl1-warm.bin"),
            "0x6200",
            "fdl",
            session["image"],
            "0x80100000",
        ]
        assert bridge.call_args.args[0][3:8] == [
            str(tmp_path / "host/libc_server"),
            "--usb-bus",
            "007",
            "--usb-device",
            "016",
        ]
        release.assert_called_once_with(Path("/dev/bus/usb/007/016"), 10)
        assert transport.wait_for_bound_session.call_args.kwargs["usb_port"] == port
        assert "Hold the boot key" not in capsys.readouterr().out

    @pytest.mark.parametrize(
        ("loader_trace", "trace_arguments"),
        [(False, []), (True, ["--verbose", "1"])],
        ids=["default", "loader-trace"],
    )
    def test_transient_bootrom_node_reaches_loader_without_settle_delay(
        self, *, loader_trace: bool, trace_arguments: list[str]
    ) -> None:
        """Open a detected short-lived BootROM node before it disconnects."""
        with tempfile.TemporaryDirectory() as temporary:
            bundle = Path(temporary)
            bootrom = bundle / "bootrom-usbfs"
            bootrom.write_bytes(b"")
            transport_module = mock.Mock()
            runtime = bridge_runtime()
            runtime["assets"]["warm-fdl1"] = "assets/fdl1-warm.bin"

            def expire_on_long_sleep(seconds: float) -> None:
                if seconds >= 0.5:
                    bootrom.unlink(missing_ok=True)

            def run_loader(
                *_args: object, **_kwargs: object
            ) -> subprocess.CompletedProcess[bytes]:
                bootrom.unlink()
                return subprocess.CompletedProcess([], 0)

            with (
                contextlib.redirect_stdout(io.StringIO()),
                mock.patch.object(ADAPTER, "usb_device_path", return_value=bootrom),
                mock.patch.object(ADAPTER.time, "sleep", side_effect=expire_on_long_sleep),
                mock.patch.object(ADAPTER.subprocess, "run", side_effect=run_loader) as loader,
                mock.patch.object(
                    ADAPTER.subprocess,
                    "Popen",
                    return_value=BridgeProcess(0),
                ),
                mock.patch.object(ADAPTER.shutil, "which", return_value="/usr/bin/stdbuf"),
                mock.patch.object(ADAPTER, "ssh_transport", transport_module),
                mock.patch.object(ADAPTER, "ssh_session", transport_module),
            ):
                ADAPTER.run(
                    bundle,
                    runtime,
                    prepared_session(),
                    expected_device_identity="9" * 64,
                    loader_trace=loader_trace,
                    on_wait=lambda: pytest.fail("an enumerated BootROM must be selected first"),
                )

            assert loader.call_args.args[0] == [
                str(bundle / "host/spd_dump"),
                *trace_arguments,
                "--wait",
                "0",
                "t117_exec_dist",
                "0x314d",
                "fdl",
                str(bundle / "assets/fdl1.bin"),
                "0x6200",
                "fdl",
                prepared_session()["image"],
                "0x80100000",
            ]

        transport_module.remove_personalized_image.assert_called_once()

    def test_failed_cold_load_announces_retry_before_the_next_attempt(
        self, tmp_path: Path
    ) -> None:
        """Show and stage the reconnect request before selecting another BootROM."""
        bundle = tmp_path / "bundle"
        bundle.mkdir()
        devices = [bundle / "bootrom-1", bundle / "bootrom-2"]
        devices[0].write_bytes(b"")
        logs = tmp_path / "logs"
        logs.mkdir()
        visible = io.StringIO()
        log = RunLog(logs, protect=lambda _path: None, visible=visible)
        stages: list[str] = []
        reconnect_observations: list[tuple[str, str]] = []
        transport_module = mock.Mock()
        loader_runs = 0

        def run_loader(*_args: object, **_kwargs: object) -> subprocess.CompletedProcess[bytes]:
            nonlocal loader_runs
            devices[loader_runs].unlink()
            loader_runs += 1
            if loader_runs == 1:
                devices[1].write_bytes(b"")
            return subprocess.CompletedProcess([], 1 if loader_runs == 1 else 0)

        def select_bootrom(_vendor: int, _product: int) -> Path | None:
            if loader_runs == 1 and devices[1].exists() and not devices[0].exists():
                reconnect_observations.append(
                    (
                        json.loads((log.directory / "run.json").read_text())["runtime_stage"],
                        visible.getvalue(),
                    )
                )
            if devices[0].exists():
                return devices[0]
            if devices[1].exists():
                return devices[1]
            return None

        def emit(stage: str) -> None:
            stages.append(stage)
            log.event(stage, invitation="Hold the boot key and connect USB.")

        try:
            with (
                log.capture(),
                mock.patch.object(ADAPTER, "usb_device_path", side_effect=select_bootrom),
                mock.patch.object(ADAPTER.subprocess, "run", side_effect=run_loader),
                mock.patch.object(
                    ADAPTER.subprocess,
                    "Popen",
                    return_value=BridgeProcess(0),
                ),
                mock.patch.object(ADAPTER.shutil, "which", return_value="/usr/bin/stdbuf"),
                mock.patch.object(ADAPTER, "ssh_transport", transport_module),
                mock.patch.object(ADAPTER, "ssh_session", transport_module),
            ):
                ADAPTER.run(
                    bundle,
                    bridge_runtime(),
                    prepared_session(),
                    expected_device_identity="9" * 64,
                    events=emit,
                )
        finally:
            log.close("success")

        assert stages[:7] == [
            "waiting-for-device",
            "device-found",
            "ram-loader-start",
            "ram-loader-retry",
            "device-found",
            "ram-loader-start",
            "ram-loader-complete",
        ]
        assert stages.count("ram-loader-retry") == 1
        assert (len(reconnect_observations)) == (1)
        stage, visible_at_reconnect = reconnect_observations[0]
        assert (stage) == ("ram-loader-retry")
        assert "Loading the phone into RAM failed." in visible_at_reconnect
        assert "Disconnect USB to retry." in visible_at_reconnect
        assert "Hold the boot key and connect USB." in visible_at_reconnect
        assert "RAM loader attempt 1/3 exited with status 1" in log.path.read_text()
        assert (loader_runs) == (2)
        transport_module.remove_personalized_image.assert_called_once()

    def test_warm_loader_failure_does_not_offer_a_cold_retry(self, tmp_path: Path) -> None:
        """A failed warm load stops instead of asking for cold BootROM recovery."""
        port = tmp_path / "7-1.4"
        port.mkdir()
        for field, value in (
            ("idVendor", "1782"),
            ("idProduct", "4d00"),
            ("busnum", "7"),
            ("devnum", "16"),
        ):
            (port / field).write_text(value, encoding="ascii")
        runtime = bridge_runtime()
        runtime["assets"]["warm-fdl1"] = "assets/fdl1-warm.bin"
        observations: list[str] = []
        transport_module = mock.Mock()

        with (
            mock.patch.object(ADAPTER, "require_usb_device_access"),
            mock.patch.object(ADAPTER.shutil, "which", return_value="/usr/bin/stdbuf"),
            mock.patch.object(
                ADAPTER.subprocess, "run", return_value=subprocess.CompletedProcess([], 1)
            ) as loader,
            mock.patch.object(ADAPTER, "ssh_transport", transport_module),
            mock.patch.object(ADAPTER, "ssh_session", transport_module),
            pytest.raises(SystemExit, match="warm RAM loader failed with exit status 1"),
        ):
            ADAPTER.run(
                tmp_path,
                runtime,
                prepared_session(),
                expected_device_identity="9" * 64,
                events=observations.append,
                bootrom_port=port,
                on_wait=lambda: observations.append("restart-request"),
            )

        assert observations == [
            "waiting-for-device",
            "restart-request",
            "device-found",
            "ram-loader-start",
        ]
        loader.assert_called_once()
        transport_module.remove_personalized_image.assert_called_once()

    def test_wait_callback_can_resume_previous_session_before_opening_bootrom(self) -> None:
        """A reappeared Linux session cancels the prepared load before any USB transfer."""
        previous = {"session_id": "previous"}

        def resume_previous() -> None:
            raise SessionResumedError(previous)

        with tempfile.TemporaryDirectory() as temporary:
            transport_module = mock.Mock()
            with (
                contextlib.redirect_stdout(io.StringIO()),
                mock.patch.object(ADAPTER, "usb_device_path", return_value=None),
                mock.patch.object(ADAPTER, "require_usb_device_access") as open_bootrom,
                mock.patch.object(ADAPTER.subprocess, "run") as loader,
                mock.patch.object(ADAPTER.subprocess, "Popen") as bridge,
                mock.patch.object(ADAPTER.shutil, "which", return_value="/usr/bin/stdbuf"),
                mock.patch.object(ADAPTER, "ssh_transport", transport_module),
                mock.patch.object(ADAPTER, "ssh_session", transport_module),
                pytest.raises(SessionResumedError) as resumed,
            ):
                ADAPTER.run(
                    Path(temporary),
                    bridge_runtime(),
                    prepared_session(),
                    expected_device_identity="9" * 64,
                    on_wait=resume_previous,
                )

        assert resumed.value.session == previous
        open_bootrom.assert_not_called()
        loader.assert_not_called()
        bridge.assert_not_called()
        transport_module.remove_personalized_image.assert_called_once()

    def test_loader_stops_after_three_failed_fresh_devices(self) -> None:
        """Bound transient RAM loader retries to three physical attempts."""
        with tempfile.TemporaryDirectory() as temporary:
            bundle = Path(temporary)
            devices = [bundle / f"bootrom-{index}" for index in range(3)]
            devices[0].write_bytes(b"")
            transport_module = mock.Mock()
            loader_runs = 0

            def fail_loader(
                *_args: object, **_kwargs: object
            ) -> subprocess.CompletedProcess[bytes]:
                nonlocal loader_runs
                devices[loader_runs].unlink()
                loader_runs += 1
                if loader_runs < len(devices):
                    devices[loader_runs].write_bytes(b"")
                return subprocess.CompletedProcess([], 1)

            with (
                contextlib.redirect_stdout(io.StringIO()),
                mock.patch.object(ADAPTER, "usb_device_path", side_effect=devices),
                mock.patch.object(ADAPTER.subprocess, "run", side_effect=fail_loader),
                mock.patch.object(ADAPTER.subprocess, "Popen") as popen,
                mock.patch.object(ADAPTER.shutil, "which", return_value="/usr/bin/stdbuf"),
                mock.patch.object(ADAPTER, "ssh_transport", transport_module),
                mock.patch.object(ADAPTER, "ssh_session", transport_module),
                pytest.raises(SystemExit, match="failed after 3 attempts"),
            ):
                ADAPTER.run(
                    bundle,
                    bridge_runtime(),
                    prepared_session(),
                    expected_device_identity="9" * 64,
                )

        assert (loader_runs) == (3)
        popen.assert_not_called()
        transport_module.remove_personalized_image.assert_called_once()

    def test_discovery_race_does_not_consume_a_loader_attempt(self) -> None:
        """Wait for a fresh node when the first vanishes before usbfs access."""
        with tempfile.TemporaryDirectory() as temporary:
            bundle = Path(temporary)
            devices = [bundle / "bootrom-1", bundle / "bootrom-2"]
            devices[0].write_bytes(b"")
            transport_module = mock.Mock()
            access_calls = 0
            loader_runs = 0

            def access(device: Path, _identity: str) -> None:
                nonlocal access_calls
                access_calls += 1
                if device == devices[0]:
                    devices[0].unlink()
                    devices[1].write_bytes(b"")
                    raise ADAPTER.BootromDisconnectedError

            def run_loader(
                *_args: object, **_kwargs: object
            ) -> subprocess.CompletedProcess[bytes]:
                nonlocal loader_runs
                devices[1].unlink()
                loader_runs += 1
                return subprocess.CompletedProcess([], 0)

            with (
                contextlib.redirect_stdout(io.StringIO()),
                mock.patch.object(ADAPTER, "usb_device_path", side_effect=devices),
                mock.patch.object(
                    ADAPTER,
                    "require_usb_device_access",
                    side_effect=access,
                ),
                mock.patch.object(ADAPTER.subprocess, "run", side_effect=run_loader),
                mock.patch.object(
                    ADAPTER.subprocess,
                    "Popen",
                    return_value=BridgeProcess(0),
                ),
                mock.patch.object(ADAPTER.shutil, "which", return_value="/usr/bin/stdbuf"),
                mock.patch.object(ADAPTER, "ssh_transport", transport_module),
                mock.patch.object(ADAPTER, "ssh_session", transport_module),
            ):
                ADAPTER.run(
                    bundle,
                    bridge_runtime(),
                    prepared_session(),
                    expected_device_identity="9" * 64,
                )

        assert (access_calls) == (2)
        assert (loader_runs) == (1)
        transport_module.remove_personalized_image.assert_called_once()

    def test_retry_waits_for_the_old_usb_node_to_disappear(self) -> None:
        """Do not launch attempt two against the failed attempt's USB node."""
        with tempfile.TemporaryDirectory() as temporary:
            bundle = Path(temporary)
            bootrom = bundle / "bootrom"
            bootrom.write_bytes(b"")
            transport_module = mock.Mock()
            loader = mock.Mock(return_value=subprocess.CompletedProcess([], 1))
            clock = FakeClock()

            with (
                contextlib.redirect_stdout(io.StringIO()),
                mock.patch.object(ADAPTER, "usb_device_path", return_value=bootrom),
                mock.patch.object(ADAPTER.subprocess, "run", loader),
                mock.patch.object(ADAPTER.subprocess, "Popen") as popen,
                mock.patch.object(ADAPTER.shutil, "which", return_value="/usr/bin/stdbuf"),
                mock.patch.object(ADAPTER, "ssh_transport", transport_module),
                mock.patch.object(ADAPTER, "ssh_session", transport_module),
                mock.patch.object(ADAPTER.time, "monotonic", clock.monotonic),
                mock.patch.object(ADAPTER.time, "sleep", clock.sleep),
                pytest.raises(SystemExit, match="retry deadline"),
            ):
                ADAPTER.run(
                    bundle,
                    bridge_runtime(),
                    prepared_session(),
                    expected_device_identity="9" * 64,
                )

        loader.assert_called_once()
        popen.assert_not_called()
        transport_module.remove_personalized_image.assert_called_once()

    def test_loader_cancellation_is_not_retried(self) -> None:
        """Propagate cancellation and clean the prepared session exactly once."""
        with tempfile.TemporaryDirectory() as temporary:
            bundle = Path(temporary)
            bootrom = bundle / "bootrom"
            bootrom.write_bytes(b"")
            transport_module = mock.Mock()
            loader = mock.Mock(side_effect=SystemExit("cancelled"))

            with (
                contextlib.redirect_stdout(io.StringIO()),
                mock.patch.object(ADAPTER, "usb_device_path", return_value=bootrom),
                mock.patch.object(ADAPTER.subprocess, "run", loader),
                mock.patch.object(ADAPTER.subprocess, "Popen") as popen,
                mock.patch.object(ADAPTER.shutil, "which", return_value="/usr/bin/stdbuf"),
                mock.patch.object(ADAPTER, "ssh_transport", transport_module),
                mock.patch.object(ADAPTER, "ssh_session", transport_module),
                pytest.raises(SystemExit, match="cancelled"),
            ):
                ADAPTER.run(
                    bundle,
                    bridge_runtime(),
                    prepared_session(),
                    expected_device_identity="9" * 64,
                )

        loader.assert_called_once()
        popen.assert_not_called()
        transport_module.remove_personalized_image.assert_called_once()

    def test_bridge_preserves_signal_handlers_after_return(self) -> None:
        """The bridge returns with the caller's signal handlers still installed."""
        signals = (signal.SIGINT, signal.SIGTERM)
        before = {signum: signal.getsignal(signum) for signum in signals}
        try:
            run_bridge(BridgeProcess(0), bootrom_release_seconds=1.0)
            assert ({signum: signal.getsignal(signum) for signum in signals}) == (before)
        finally:
            for signum, handler in before.items():
                signal.signal(signum, handler)
