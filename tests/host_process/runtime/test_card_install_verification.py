# SPDX-License-Identifier: GPL-2.0-only
"""Exercise installer checksum phases without accessing a card."""

from __future__ import annotations

import hashlib
import os
import shutil
import tarfile
from pathlib import Path
from typing import TYPE_CHECKING

import pytest

from tests.process import run_process

if TYPE_CHECKING:
    from subprocess import CompletedProcess

RUNTIME = Path(__file__).resolve().parents[3] / "scripts/fplinux_cli/runtime"
FIXTURES = Path(__file__).with_name("fixtures") / "card-install"


@pytest.mark.parametrize("damage", ["none", "board", "similar-name", "firmware", "firmware-mode"])
def test_installer_verifies_immutable_files_after_apk_changes(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, damage: str
) -> None:
    tools = tmp_path / "tools"
    tools.mkdir()
    (tools / "busybox").symlink_to(FIXTURES / "busybox")
    native_busybox = shutil.which("busybox")
    if native_busybox:
        monkeypatch.setenv("FPLINUX_TEST_BUSYBOX", native_busybox)
    else:
        monkeypatch.delenv("FPLINUX_TEST_BUSYBOX", raising=False)
    monkeypatch.setenv("PATH", f"{tools}{os.pathsep}{os.environ['PATH']}")
    mounted = tmp_path / "mount"
    root = mounted / "system/a/root"
    staging = tmp_path / "staging"
    work = tmp_path / "work"
    staging.mkdir()
    work.mkdir()
    files = {
        "./etc/apk/world": b"base-package\n",
        "lib/apk/db/installed": b"base database\n",
        "./etc/apk/world.backup": b"board backup\n",
        "./etc/board.conf": b"board configuration\n",
        "lib/firmware/device.bin": b"personal firmware\n",
    }
    for name, contents in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(contents)
    firmware = root / "lib/firmware/device.bin"
    firmware.chmod(0o600)
    with tarfile.open(staging / "personal.tar", "w", format=tarfile.USTAR_FORMAT) as archive:
        archive.add(firmware, arcname="lib/firmware/device.bin")
    (staging / "installed.sha256").write_text(
        "".join(
            f"{hashlib.sha256(data).hexdigest()}  system/a/root/{name}\n"
            for name, data in files.items()
        ),
        encoding="ascii",
    )

    def verify(phase: str) -> CompletedProcess[str]:
        return run_process(
            [
                "sh",
                str(FIXTURES / "verify-installed.sh"),
                str(RUNTIME / "card-install-verify.sh"),
                str(mounted),
                str(staging),
                str(work),
                phase,
            ],
            name="verify installed card files",
            timeout=5,
            check=False,
        )

    result = verify("full")
    assert result.returncode == 0, result.stdout + result.stderr
    (root / "etc/apk/world").write_bytes(b"base-package\nnew-app\n")
    (root / "lib/apk/db/installed").write_bytes(b"updated database\n")
    result = verify("full")
    assert result.returncode != 0, result.stdout + result.stderr
    if damage == "board":
        (root / "etc/board.conf").write_bytes(b"tampered board\n")
    elif damage == "similar-name":
        (root / "etc/apk/world.backup").write_bytes(b"tampered backup\n")
    elif damage == "firmware":
        firmware.write_bytes(b"tampered firmware\n")
    elif damage == "firmware-mode":
        firmware.chmod(0o644)
    result = verify("after-apk")
    assert (result.returncode == 0) is (damage == "none"), result.stdout + result.stderr
