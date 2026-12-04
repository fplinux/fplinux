# SPDX-License-Identifier: GPL-2.0-only
"""Observe the durable system selection and retained card files across operations."""

from __future__ import annotations

import hashlib
import shutil
import tempfile
from pathlib import Path
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.process import run_process

if TYPE_CHECKING:
    from subprocess import CompletedProcess

_WRITER = ROOT / "scripts/fplinux_cli/runtime/card-slots.sh"
_UPDATE = ROOT / "scripts/fplinux_cli/runtime/update-card.sh"
_BUSYBOX = ROOT / "tests/host_process/runtime/fixtures/card-slots/busybox.sh"
_TARGET = "nokia-ta1618"
_A = "134567abcdef"
_B = "389abac7246e"
_RECORD = {"a": 1024 * 1024, "b": 2 * 1024 * 1024}
_SECOND_RECORD = {"a": 1536 * 1024, "b": 2560 * 1024}
_FIT = {"a": 4 * 1024 * 1024, "b": 16 * 1024 * 1024}


def _write_pair(card: Path, slot: str, build: str) -> None:
    directory = card / "system" / slot
    etc = directory / "root" / "etc"
    etc.mkdir(parents=True)
    (etc / "os-release").write_text(f"NAME=FPLinux\nBUILD_ID={build}\n", encoding="ascii")
    (directory / "FPLINUX.ITB").write_bytes(f"FIT for {build}".encode())


def _run(
    card: Path, action: str, build: str | None = None, *extra: str, target: str = _TARGET
) -> CompletedProcess[str]:
    if action == "activate" and not extra:
        # The public update prepares a separate pair before activating it.
        for slot in ("a", "b"):
            pair = card / "system" / slot
            release = pair / "root/etc/os-release"
            if release.exists() and f"BUILD_ID={build}\n" in release.read_text():
                with tempfile.TemporaryDirectory(dir=card) as temporary:
                    candidate = Path(temporary) / "pair"
                    shutil.copytree(pair, candidate, symlinks=True)
                    return _run(card, action, build, str(candidate), target=target)
    return run_process(
        [
            "sh",
            str(_WRITER),
            str(card),
            str(card / "disk.img"),
            target,
            action,
            *([build] if build is not None else []),
            *extra,
        ],
        name=f"{action} a system card slot",
        timeout=10,
    )


def _raw_bytes(card: Path, offset: int, size: int) -> bytes:
    with (card / "disk.img").open("rb") as disk:
        disk.seek(offset)
        return disk.read(size)


def _write_raw(card: Path, offset: int, content: bytes) -> None:
    with (card / "disk.img").open("r+b") as disk:
        disk.seek(offset)
        disk.write(content)


def _boot_record(generation: int, fit: bytes) -> bytes:
    digest = hashlib.sha256(fit).hexdigest()
    header = f"FPLBOOT1 {generation:010d} {len(fit):08d} {digest}\n".encode("ascii")
    return header + hashlib.sha256(header).hexdigest().encode("ascii") + b"\n" + bytes(353)


def _record_at(card: Path, slot: str, *, secondary: bool = False) -> bytes:
    offsets = _SECOND_RECORD if secondary else _RECORD
    return _raw_bytes(card, offsets[slot], 512)


def _verify_slot(
    card: Path, slot: str, build: str, generation: int, *, secondary: bool = False
) -> None:
    fit = f"FIT for {build}".encode()
    assert _record_at(card, slot, secondary=secondary) == _boot_record(generation, fit)
    assert _raw_bytes(card, _FIT[slot], len(fit)) == fit


@pytest.fixture
def installed_card(tmp_path: Path) -> Path:
    with (tmp_path / "disk.img").open("wb") as disk:
        disk.truncate(32 * 1024 * 1024)
    _write_pair(tmp_path, "a", _A)
    result = _run(tmp_path, "initialize", _A)
    assert result.returncode == 0, result.stderr
    assert (tmp_path / "system/target").read_bytes() == b"nokia-ta1618\n"
    assert not (tmp_path / "system/active").exists()
    _verify_slot(tmp_path, "a", _A, 1)
    assert _record_at(tmp_path, "a", secondary=True) == bytes(512)
    assert _record_at(tmp_path, "b") == bytes(512)
    assert _record_at(tmp_path, "b", secondary=True) == bytes(512)
    return tmp_path


@pytest.fixture
def card_faults(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> pytest.MonkeyPatch:
    binaries = tmp_path / "bin"
    binaries.mkdir()
    wrapper = binaries / "busybox"
    shutil.copyfile(_BUSYBOX, wrapper)
    wrapper.chmod(0o755)
    monkeypatch.setenv("CARD_TEST_BUSYBOX", "/bin/busybox")
    monkeypatch.setenv("PATH", str(binaries), prepend=":")
    return monkeypatch


def test_ready_pair_survives_update_and_rollback(installed_card: Path) -> None:
    card = installed_card
    files = card / "data/home/fplinux"
    files.mkdir(parents=True)
    saved = files / "test-note"
    saved.write_bytes(b"same note across system changes\n")
    old_fit = card / "system/a/FPLINUX.ITB"
    old_bytes = old_fit.read_bytes()
    _write_pair(card, "b", _B)
    assert _run(card, "activate", _B).returncode == 1
    assert _record_at(card, "b") == bytes(512)
    assert _run(card, "confirm", _A, "a").returncode == 0
    assert _run(card, "activate", _B).returncode == 0
    _verify_slot(card, "a", _A, 1)
    _verify_slot(card, "b", _B, 2)
    assert _run(card, "activate", _B).returncode == 0
    _verify_slot(card, "b", _B, 2)
    assert _run(card, "activate", _A).returncode == 1
    assert _run(card, "confirm", _A, "a").returncode == 1
    assert _run(card, "confirm", _B, "a").returncode == 1
    assert _run(card, "rollback", _B).returncode == 1
    _verify_slot(card, "b", _B, 2)
    assert _run(card, "rollback", _A).returncode == 0
    assert _run(card, "rollback", _A).returncode == 0
    _verify_slot(card, "a", _A, 1)
    _verify_slot(card, "a", _A, 3, secondary=True)
    _verify_slot(card, "b", _B, 2)
    assert _run(card, "rollback", _B).returncode == 1
    assert _run(card, "activate", _B).returncode == 0
    assert _run(card, "confirm", _B, "b").returncode == 0
    assert _run(card, "rollback", _A).returncode == 1
    _verify_slot(card, "a", _A, 1)
    _verify_slot(card, "a", _A, 3, secondary=True)
    _verify_slot(card, "b", _B, 4)
    assert saved.read_bytes() == b"same note across system changes\n"
    assert old_fit.read_bytes() == old_bytes


def test_slot_status_requires_the_selected_intact_pair_and_reports_confirmation(
    installed_card: Path,
) -> None:
    card = installed_card
    before = _record_at(card, "a")
    pending = _run(card, "status", _A, "a")
    assert pending.returncode == 0, pending.stderr
    assert pending.stdout == "pending\n"
    assert _record_at(card, "a") == before
    assert not (card / "system/a/ready").exists()
    assert _run(card, "status", _A, "b").returncode == 1
    assert _run(card, "confirm", _A, "a").returncode == 0
    confirmed = _run(card, "status", _A, "a")
    assert confirmed.returncode == 0, confirmed.stderr
    assert confirmed.stdout == "confirmed\n"
    _write_raw(card, _FIT["a"], b"!")
    assert _run(card, "status", _A, "a").returncode == 1


def test_inspect_reports_selected_pair_without_changing_boot_records(installed_card: Path) -> None:
    """KEEP: read-only inspection observes a pending or confirmed pair without selection."""
    card = installed_card
    before = (card / "disk.img").read_bytes()
    pending = _run(card, "inspect")
    assert pending.returncode == 0, pending.stderr
    assert pending.stdout == f"Selected slot: a; build: {_A}; FIT: verified; ready: pending\n"
    assert (card / "disk.img").read_bytes() == before
    assert not (card / "system/a/ready").exists()
    assert _run(card, "confirm", _A, "a").returncode == 0
    before = (card / "disk.img").read_bytes()
    ready = (card / "system/a/ready").read_bytes()
    confirmed = _run(card, "inspect")
    assert confirmed.returncode == 0, confirmed.stderr
    assert confirmed.stdout == f"Selected slot: a; build: {_A}; FIT: verified; ready: confirmed\n"
    assert (card / "disk.img").read_bytes() == before
    assert (card / "system/a/ready").read_bytes() == ready
    mismatch = _run(card, "inspect", target="another-phone")
    assert mismatch.returncode == 1
    assert "belongs to another target" in mismatch.stderr
    assert (card / "disk.img").read_bytes() == before
    assert (card / "system/a/ready").read_bytes() == ready


@pytest.mark.parametrize(
    ("offset", "corruption"),
    [(0, b"?"), (94, b"g"), (511, b"z")],
    ids=["header", "checksum", "padding"],
)
def test_invalid_record_does_not_change_the_card(
    installed_card: Path, offset: int, corruption: bytes
) -> None:
    card = installed_card
    original = _record_at(card, "a")
    _write_raw(card, _RECORD["a"] + offset, corruption)
    result = _run(card, "confirm", _A, "a")
    assert result.returncode == 1
    assert "no intact boot record and FIT" in result.stderr
    assert _record_at(card, "a") == original[:offset] + corruption + original[offset + 1 :]
    assert not (card / "system/a/ready").exists()


def test_equal_valid_generations_are_ambiguous(installed_card: Path) -> None:
    card = installed_card
    _write_pair(card, "b", _B)
    fit = f"FIT for {_B}".encode()
    _write_raw(card, _FIT["b"], fit)
    _write_raw(card, _RECORD["b"], _boot_record(1, fit))
    result = _run(card, "confirm", _A, "a")
    assert result.returncode == 1
    assert "boot record generations are ambiguous" in result.stderr
    assert not (card / "system/a/ready").exists()
    _verify_slot(card, "a", _A, 1)
    _verify_slot(card, "b", _B, 1)


@pytest.mark.parametrize("identical", [True, False], ids=["identical", "conflicting"])
def test_equal_generations_for_one_slot_require_matching_copies(
    installed_card: Path, *, identical: bool
) -> None:
    card = installed_card
    fit = f"FIT for {_A}".encode() if identical else b"a different FIT"
    second_record = _boot_record(1, fit)
    _write_raw(card, _SECOND_RECORD["a"], second_record)

    result = _run(card, "confirm", _A, "a")

    assert _record_at(card, "a", secondary=True) == second_record
    ready = card / "system/a/ready"
    if identical:
        assert result.returncode == 0, result.stderr
        assert ready.is_file()
    else:
        assert result.returncode == 1
        assert "boot record copies disagree for slot a" in result.stderr
        assert not ready.exists()


def test_exhausted_generation_does_not_replace_the_inactive_slot(installed_card: Path) -> None:
    card = installed_card
    _write_raw(card, _RECORD["a"], _boot_record(4294967295, f"FIT for {_A}".encode()))
    assert _run(card, "confirm", _A, "a").returncode == 0
    _write_pair(card, "b", _B)
    result = _run(card, "activate", _B)
    assert result.returncode == 1
    assert "boot record generation is exhausted" in result.stderr
    _verify_slot(card, "a", _A, 4294967295)
    assert _record_at(card, "b") == bytes(512)
    assert _raw_bytes(card, _FIT["b"], 20) == bytes(20)


def test_wrong_target_and_incomplete_pair_fail_before_publication(installed_card: Path) -> None:
    card = installed_card
    assert _run(card, "confirm", _A, "a", target="nokia-110-4g").returncode == 1
    assert not (card / "system/a/ready").exists()
    assert _run(card, "confirm", _A, "a").returncode == 0
    _write_pair(card, "b", _B)
    other_fit = card / "system/b/FPLINUX.ITB"
    other_fit.unlink()
    other_fit.symlink_to("../a/FPLINUX.ITB")
    assert _run(card, "activate", _B).returncode == 1
    assert other_fit.is_symlink()
    _verify_slot(card, "a", _A, 1)
    assert _record_at(card, "b") == bytes(512)


def test_rollback_recovers_when_the_active_pair_fit_is_missing(installed_card: Path) -> None:
    card = installed_card
    assert _run(card, "confirm", _A, "a").returncode == 0
    _write_pair(card, "b", _B)
    assert _run(card, "activate", _B).returncode == 0
    (card / "system/b/FPLINUX.ITB").unlink()
    assert _run(card, "rollback", _A).returncode == 0
    _verify_slot(card, "a", _A, 3, secondary=True)
    _verify_slot(card, "b", _B, 2)


def test_corrupted_pending_fit_requires_explicit_recovery(installed_card: Path) -> None:
    card = installed_card
    assert _run(card, "confirm", _A, "a").returncode == 0
    _write_pair(card, "b", _B)
    assert _run(card, "activate", _B).returncode == 0
    _write_raw(card, _FIT["b"] + 7, b"!")
    assert _run(card, "confirm", _B, "b").returncode == 1
    assert _run(card, "rollback", _A).returncode == 0
    _verify_slot(card, "a", _A, 3, secondary=True)
    assert _record_at(card, "b") == _boot_record(2, f"FIT for {_B}".encode())
    assert _run(card, "activate", _B).returncode == 0
    _verify_slot(card, "b", _B, 4)


def test_corrupted_confirmed_fit_does_not_allow_rollback(installed_card: Path) -> None:
    card = installed_card
    assert _run(card, "confirm", _A, "a").returncode == 0
    _write_pair(card, "b", _B)
    assert _run(card, "activate", _B).returncode == 0
    assert _run(card, "confirm", _B, "b").returncode == 0
    _write_raw(card, _FIT["b"] + 7, b"!")
    before = _record_at(card, "a", secondary=True)

    result = _run(card, "rollback", _A)

    assert result.returncode == 1
    assert "already been confirmed" in result.stderr
    assert _record_at(card, "a", secondary=True) == before


@pytest.mark.parametrize("location", ["ext4", "raw"])
def test_rollback_rejects_a_confirmed_fit_whose_bytes_changed(
    installed_card: Path, location: str
) -> None:
    card = installed_card
    assert _run(card, "confirm", _A, "a").returncode == 0
    _write_pair(card, "b", _B)
    assert _run(card, "activate", _B).returncode == 0
    if location == "ext4":
        (card / "system/a/FPLINUX.ITB").write_bytes(b"different FIT")
    else:
        _write_raw(card, _FIT["a"], b"different FIT")
    result = _run(card, "rollback", _A)
    assert result.returncode == 1
    assert _record_at(card, "a") == _boot_record(1, f"FIT for {_A}".encode())
    _verify_slot(card, "b", _B, 2)


def test_torn_rollback_preserves_the_target_record_and_can_be_retried(
    installed_card: Path, card_faults: pytest.MonkeyPatch
) -> None:
    card = installed_card
    assert _run(card, "confirm", _A, "a").returncode == 0
    _write_pair(card, "b", _B)
    assert _run(card, "activate", _B).returncode == 0
    card_faults.setenv("CARD_TEST_FAILURE", "torn-record")

    result = _run(card, "rollback", _A)

    assert result.returncode == 1
    assert "Cannot write the system card boot record" in result.stderr
    _verify_slot(card, "a", _A, 1)
    _verify_slot(card, "b", _B, 2)

    card_faults.delenv("CARD_TEST_FAILURE")
    assert _run(card, "rollback", _A).returncode == 0
    _verify_slot(card, "a", _A, 1)
    _verify_slot(card, "a", _A, 3, secondary=True)


@pytest.mark.parametrize("valid_stale_copy", [True, False], ids=["valid-copy", "malformed-copy"])
def test_update_replaces_only_the_inactive_slot_after_checking_candidate_identity(
    installed_card: Path,
    *,
    valid_stale_copy: bool,
) -> None:
    card = installed_card
    previous = "0123456789ab"
    _write_pair(card, "b", previous)
    _write_pair(card, ".update/pair", _B)
    old = card / "system/a"
    original_world = old / "root/etc/apk/world"
    original_world.parent.mkdir()
    original_world.write_bytes(b"alpine-base\n")
    (old / "base-world").write_bytes(b"alpine-base\n")
    staging = card / "system/.update"
    candidate = staging / "pair"
    (candidate / "base-world").write_bytes(b"alpine-base\n")
    (candidate / "personal.manifest").write_bytes(b"features=0\n{}\n")
    (staging / "board.sha256").write_bytes(b"")
    fit_sha = hashlib.sha256(f"FIT for {_B}".encode()).hexdigest()
    board_sha = hashlib.sha256(b"").hexdigest()
    manifest_sha = hashlib.sha256(b"features=0\n{}\n").hexdigest()
    publish = [
        "sh",
        str(_UPDATE),
        "publish",
        str(card),
        str(card / "disk.img"),
        _TARGET,
        _B,
        fit_sha,
        board_sha,
        manifest_sha,
        "1.0.1",
    ]
    saved_fit = card / "system/b/FPLINUX.ITB"

    result = run_process(publish, name="refuse to reclaim a slot before confirmation", timeout=10)
    assert result.returncode == 1
    assert "Confirm that the active system boots" in result.stderr
    assert saved_fit.read_bytes() == b"FIT for 0123456789ab"
    assert _record_at(card, "b") == bytes(512)
    assert _run(card, "confirm", _A, "a").returncode == 0
    assert _run(card, "activate", previous).returncode == 0
    assert _run(card, "rollback", _A).returncode == 0
    stale = _boot_record(1, f"FIT for {previous}".encode())
    if not valid_stale_copy:
        stale = stale[:-1] + b"!"
    _write_raw(card, _SECOND_RECORD["b"], stale)

    release = candidate / "root/etc/os-release"
    release.write_bytes(b"VERSION_ID=1.0.1\nBUILD_ID=0123456789ab\n")
    result = run_process(publish, name="reject a mismatched replacement root", timeout=10)
    assert result.returncode == 1
    assert "prepared pair belongs to another build" in result.stderr
    assert saved_fit.read_bytes() == b"FIT for 0123456789ab"
    _verify_slot(card, "a", _A, 3, secondary=True)
    _verify_slot(card, "b", previous, 2)
    assert _record_at(card, "b", secondary=True) == stale

    new_release = f"VERSION_ID=1.0.1\nBUILD_ID={_B}\nFPLINUX_SYSTEM_CARD_PROFILE=microsd-uboot\n"
    release.write_text(new_release, encoding="ascii")
    result = run_process(publish, name="publish the prepared pair", timeout=10)
    assert result.returncode == 0, result.stderr
    _verify_slot(card, "a", _A, 3, secondary=True)
    _verify_slot(card, "b", _B, 4)
    assert _record_at(card, "b", secondary=True) == bytes(512)
    assert (card / "system/a/FPLINUX.ITB").read_bytes() == f"FIT for {_A}".encode()
    assert (card / "system/b/base-world").read_bytes() == b"alpine-base\n"
    assert (card / "system/b/root/etc/os-release").read_bytes() == new_release.encode("ascii")
    assert saved_fit.read_bytes() == f"FIT for {_B}".encode()
    assert not candidate.exists()

    shutil.rmtree(staging)
    result = run_process(publish, name="retry the already selected update", timeout=10)
    assert result.returncode == 0, result.stderr
    _verify_slot(card, "b", _B, 4)
    publish[-4] = "0" * 64
    result = run_process(publish, name="reject a different FIT for the selected build", timeout=10)
    assert result.returncode == 1
    assert "active build has a different personalized FIT" in result.stderr
    _verify_slot(card, "b", _B, 4)


@pytest.mark.parametrize(
    ("failure", "error"),
    [("sync", "Cannot flush the system card"), ("readback", "FIT failed readback verification")],
)
def test_failed_prepublication_step_preserves_the_active_pair_and_can_be_retried(
    installed_card: Path,
    card_faults: pytest.MonkeyPatch,
    failure: str,
    error: str,
) -> None:
    card = installed_card
    assert _run(card, "confirm", _A, "a").returncode == 0
    _write_pair(card, "b", _B)
    card_faults.setenv("CARD_TEST_FAILURE", failure)

    result = _run(card, "activate", _B)
    assert result.returncode == 1
    assert error in result.stderr
    _verify_slot(card, "a", _A, 1)
    assert _record_at(card, "b") == bytes(512)
    digest = hashlib.sha256(f"FIT for {_A}".encode()).hexdigest()
    assert (card / "system/a/ready").read_text() == f"{_A} {digest}\n"
    assert (card / "system/b/FPLINUX.ITB").read_bytes() == f"FIT for {_B}".encode()
    assert sorted(path.name for path in (card / "system").iterdir()) == [
        "a",
        "b",
        "target",
    ]
    card_faults.delenv("CARD_TEST_FAILURE")
    assert _run(card, "activate", _B).returncode == 0
    _verify_slot(card, "b", _B, 2)
