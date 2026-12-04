# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the BlueALSA pre-start hook with a fake external D-Bus endpoint."""

from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
from pathlib import Path

from tests import ROOT
from tests.host_process.rootfs.test_guest_services import install_guest_features

SERVICE = ROOT / "alpine/aports/fplinux-bluealsa/bluealsa.initd"
ENDPOINT = ROOT / "tests/host_process/rootfs/fixtures/bluealsa-service/dbus-reload-endpoint.sh"


class BluealsaServiceHookTests:
    """Observe hook results; the fake does not establish real bus or daemon behavior."""

    def run_hook(
        self, directory: Path, *, reject_reload: bool
    ) -> subprocess.CompletedProcess[str]:
        """Source the complete init script and replace only the external sender."""
        install_guest_features(directory, b"\0\0\0\3", b"\0\0\0\0")
        service = directory / "etc/init.d/bluealsa"
        service.parent.mkdir(parents=True)
        shutil.copyfile(SERVICE, service)
        shutil.copyfile(ENDPOINT, directory / "bin/dbus-send")
        (directory / "bin/dbus-send").chmod(0o755)
        environment = os.environ | {
            "PATH": "/bin",
            "FPLINUX_TEST_RELOAD_ACCEPTED": "/reload-accepted",
            "FPLINUX_TEST_RELOAD_FAILURE": "1" if reject_reload else "0",
        }
        return subprocess.run(
            [
                "/bin/busybox",
                "chroot",
                str(directory),
                "/bin/sh",
                "-c",
                ". /etc/init.d/bluealsa; start_pre",
            ],
            env=environment,
            capture_output=True,
            text=True,
            timeout=10,
            check=False,
        )

    def test_pre_start_requests_reload_config_on_the_system_bus(self) -> None:
        """The hook sends a synchronous ReloadConfig to the system bus."""
        with tempfile.TemporaryDirectory() as directory:
            temporary = Path(directory)

            result = self.run_hook(temporary, reject_reload=False)

            assert (result.returncode) == (0), result.stderr
            assert (temporary / "reload-accepted").read_text() == "ReloadConfig\n"
            assert (result.stdout) == ("")

    def test_reload_rejection_is_returned_to_the_caller(self) -> None:
        """A rejected reload must stay visible instead of being swallowed."""
        with tempfile.TemporaryDirectory() as directory:
            temporary = Path(directory)

            result = self.run_hook(temporary, reject_reload=True)

            assert (result.returncode) == (42)
            assert ("policy reload rejected") in (result.stderr)
            assert not (temporary / "reload-accepted").exists()
