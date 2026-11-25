# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the phone helper with controlled operating-system boundaries."""

from __future__ import annotations

import fcntl
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path

RAM_MOUNT = "1 0 0:1 / / rw - tmpfs tmpfs rw\n"
CARD_MOUNT = "2 1 179:2 / /mnt/card ro - ext4 /dev/card-data ro\n"
SWAP_HEADER = "Filename Type Size Used Priority\n"
RAM_SWAP = "/dev/zram0 partition 65532 0 -2\n"
CARD_SWAP = "/mnt/card/swap file 65532 0 -3\n"


@pytest.fixture(scope="module")
def executable(tmp_path_factory: pytest.TempPathFactory) -> Iterator[Path]:
    """Link the installed command to a peer for reboot and filesystem boundaries."""
    with c_build_directory(tmp_path_factory, "restart-bootrom") as directory:
        command = directory / "restart-bootrom"
        compile_c(
            command,
            [
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(ROOT / "include/fplinux"),
                str(ROOT / "alpine/aports/fplinux-base/fplinux-restart-bootrom.c"),
                str(ROOT / "lib/fplinux-shared/fplinux-cli.c"),
                str(ROOT / "tests/host_tool/guest_runtime/restart-bootrom-peer.c"),
                "-Wl,--wrap=fopen,--wrap=open,--wrap=stat,--wrap=lstat,--wrap=geteuid",
                "-Wl,--wrap=sync,--wrap=nanosleep,--wrap=syscall",
            ],
            name="link the RAM restart helper and its host peer",
            check=True,
        )
        yield command


@pytest.fixture
def ram_session(tmp_path: Path) -> Path:
    """Model a normal RAM boot with only the project-managed zram swap active."""
    (tmp_path / "ram-boot").touch()
    (tmp_path / "mountinfo").write_text(RAM_MOUNT, encoding="ascii")
    (tmp_path / "swaps").write_text(SWAP_HEADER + RAM_SWAP, encoding="ascii")
    return tmp_path


@pytest.mark.parametrize("reader", [False, True], ids=["ordinary", "reader"])
def test_preflight_is_silent_and_restart_acknowledges_before_reset(
    executable: Path, ram_session: Path, *, reader: bool
) -> None:
    options = ["--reader"] if reader else []
    if reader:
        (ram_session / "preparation").write_text("1\n", encoding="ascii")
    checked = run_process(
        [str(executable), *options, "--check"],
        name="check a safe RAM boot",
        cwd=ram_session,
        timeout=5,
    )
    assert checked.returncode == 0
    assert checked.stdout == checked.stderr == ""

    restarted = run_process(
        [str(executable), *options],
        name="request a RAM-to-BootROM reset",
        cwd=ram_session,
        timeout=5,
    )
    assert restarted.returncode == 0
    assert restarted.stdout == "restart-requested\n"
    assert restarted.stderr == ""


@pytest.mark.parametrize(
    ("path", "contents", "diagnostic"),
    [
        pytest.param("ram-boot", None, "requires a supported RAM boot", id="card-boot"),
        pytest.param("preparation", "1\n", "unavailable in the RAM reader", id="reader"),
        pytest.param("unprivileged", "", "requires root", id="unprivileged"),
        pytest.param(
            "mountinfo", RAM_MOUNT + CARD_MOUNT, "unmount the microSD", id="aliased-mount"
        ),
        pytest.param("swaps", SWAP_HEADER + CARD_SWAP, "disable disk-backed swap", id="swapfile"),
        pytest.param("mountinfo", None, "cannot verify mounted filesystems", id="unknown-mounts"),
    ],
)
def test_preflight_and_restart_reject_unsafe_session_state(
    executable: Path, ram_session: Path, path: str, contents: str | None, diagnostic: str
) -> None:
    changed = ram_session / path
    if contents is None:
        changed.unlink()
    else:
        changed.write_text(contents, encoding="ascii")
    for options in (["--check"], []):
        result = run_process(
            [str(executable), *options],
            name="reject an unsafe RAM restart",
            cwd=ram_session,
            timeout=5,
        )
        assert result.returncode == 1
        assert result.stdout == ""
        assert diagnostic in result.stderr


@pytest.mark.parametrize(
    ("has_bootrom_capability", "diagnostic"),
    [
        pytest.param(True, "requires the RAM reader", id="ordinary-ram"),
        pytest.param(False, "requires a supported RAM boot", id="unsupported-boot"),
    ],
)
def test_reader_preflight_and_restart_require_a_supported_reader(
    executable: Path, ram_session: Path, diagnostic: str, *, has_bootrom_capability: bool
) -> None:
    if not has_bootrom_capability:
        (ram_session / "ram-boot").unlink()
        (ram_session / "preparation").write_text("1\n", encoding="ascii")
    for options in (["--check"], []):
        result = run_process(
            [str(executable), "--reader", *options],
            name="reject a mismatched reader restart",
            cwd=ram_session,
            timeout=5,
        )
        assert result.returncode == 1
        assert result.stdout == ""
        assert diagnostic in result.stderr


def test_restart_refuses_active_system_card_operation(executable: Path, ram_session: Path) -> None:
    with (ram_session / "card.lock").open("wb") as lock:
        fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        result = run_process(
            [str(executable)], name="reject an active card operation", cwd=ram_session, timeout=5
        )
    assert result.returncode == 1
    assert result.stdout == ""
    assert "other system card operations" in result.stderr


@pytest.mark.parametrize(
    ("path", "contents", "diagnostic"),
    [
        pytest.param("mountinfo-after", RAM_MOUNT + CARD_MOUNT, "unmount the microSD", id="mount"),
        pytest.param(
            "swaps-after", SWAP_HEADER + CARD_SWAP, "disable disk-backed swap", id="swap"
        ),
    ],
)
def test_reader_restart_rechecks_storage_after_acknowledgement(
    executable: Path, ram_session: Path, path: str, contents: str, diagnostic: str
) -> None:
    (ram_session / "preparation").write_text("1\n", encoding="ascii")
    (ram_session / path).write_text(contents, encoding="ascii")
    result = run_process(
        [str(executable), "--reader"],
        name="recheck storage before reset",
        cwd=ram_session,
        timeout=5,
    )
    assert result.returncode == 1
    assert result.stdout == "restart-requested\n"
    assert diagnostic in result.stderr
