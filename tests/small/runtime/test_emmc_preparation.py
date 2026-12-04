# SPDX-License-Identifier: GPL-2.0-only
"""Real source reuse and preparation with only the phone connection replaced."""

from __future__ import annotations

import hashlib
import json
import shutil
import subprocess
from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli.runtime import boot, emmc_files, phone_data
from fplinux_cli.runtime.bundle import ValidatedBundle
from fplinux_cli.runtime.events import RunLog

from tests import ROOT

if TYPE_CHECKING:
    from collections.abc import Callable
    from pathlib import Path


def test_first_emmc_preparation_reads_once_and_next_launch_reuses_originals(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """The actual publisher/cache reprepare saved files after a parser change, without USB."""
    shutil.copyfile(ROOT / "tests/fixtures/original-files/audio_parser.py", tmp_path / "parser.py")
    data = tmp_path / "runtime"
    store = tmp_path / "store"
    data.mkdir()
    store.mkdir()
    runtime: dict[str, Any] = {
        "target": "example",
        "identity": {"target": {"compatible": "test,phone"}},
        "host_tools": {},
        "adapter_dependencies": [],
        "nand": None,
        "emmc": {
            "raw_device": "/dev/mmcblk1",
            "files": [
                {
                    "name": "audio.conf",
                    "locations": [["system", "/etc/audio.conf"]],
                    "max_bytes": 64,
                }
            ],
            "acquisition_recipe": "a" * 64,
        },
        "device_data": {
            "parser": None,
            "originals_parser": "parser.py",
            "ecc_module": None,
            "groups": {"audio-profile": [{"source": "audio.bin", "destination": "audio.bin"}]},
            "required_groups": ["audio-profile"],
            "preparation_recipe": "b" * 64,
            "audio_policy": {
                "speaker_vibration": False,
                "speaker_from_headphones": False,
                "headfree_headphones_only": False,
                "outputs": [],
            },
        },
    }
    admitted = ValidatedBundle(tmp_path, runtime, "a" * 64, "b" * 64, None)
    reads: list[str] = []
    boots: list[Path | None] = []

    class Phone:
        """Only model clock, progress and the mount table of a RAM reader session."""

        def run_remote(
            self, _session: dict[str, Any], command: str, **_kwargs: object
        ) -> subprocess.CompletedProcess[str]:
            if command.startswith("fplinux-clock "):
                output = "system=1700000000 rtc=written\n"
            elif command.startswith("cat /proc/mounts"):
                output = (
                    "tmpfs / tmpfs rw 0 0\n\nFPLINUX_SWAPS\nFilename\tType\tSize\tUsed\tPriority\n"
                )
            else:
                assert command.startswith("/usr/libexec/fplinux/preparation ")
                output = ""
            return subprocess.CompletedProcess(command, 0, stdout=output, stderr="")

    phone = Phone()

    def start(
        _admitted: ValidatedBundle,
        _emit: Callable[[str], None],
        *,
        device_data: Path | None,
        **_kwargs: object,
    ) -> tuple[Phone, dict[str, Any]]:
        boots.append(device_data)
        return phone, {}

    def read(
        _transport: object, _session: object, device: str, _selections: object
    ) -> dict[str, bytes]:
        reads.append(device)
        return {"audio.conf": b"source settings"}

    monkeypatch.setattr(boot, "run_bundle", start)
    monkeypatch.setattr(boot, "reconnect_live_bundle", lambda *_args, **_kwargs: None)
    monkeypatch.setattr(emmc_files, "read_originals", read)
    monkeypatch.setattr(
        phone_data,
        "_phone_source",
        lambda admitted, spec, store, _data, log: emmc_files.EmmcSource(
            spec,
            phone_data._phone_data_tools(admitted),  # noqa: SLF001 -- use actual tool policy.
            store,
            log,
        ),
    )
    logs = tmp_path / "logs"
    logs.mkdir()
    log = RunLog(logs, protect=lambda _path: None)
    try:
        used_reader = phone_data.prepare_phone_data(
            admitted,
            data,
            log,
            lambda _stage: None,
            store=store,
            replace=False,
            loader_trace=False,
        )
        assert used_reader.reader_used
        assert reads == ["/dev/mmcblk1"]
        assert boots == [None]
        assert (
            store / "phone/groups/audio-profile/audio.bin"
        ).read_bytes() == b"encoded:source settings"
        assert not (data / "reader").exists()
        destination = store / "phone"
        receipt = destination / "receipt.json"
        initial_receipt = receipt.read_bytes()
        initial_inode = destination.stat().st_ino

        assert not phone_data.prepare_phone_data(
            admitted,
            data,
            log,
            lambda _stage: None,
            store=store,
            replace=False,
            loader_trace=False,
        ).reader_used
        assert destination.stat().st_ino == initial_inode
        assert receipt.read_bytes() == initial_receipt
        assert (destination / "groups/audio-profile/audio.bin").read_bytes() == (
            b"encoded:source settings"
        )

        shutil.copyfile(
            ROOT / "tests/small/runtime/fixtures/emmc-preparation/refreshed_audio_parser.py",
            tmp_path / "refreshed_parser.py",
        )
        runtime["device_data"]["originals_parser"] = "refreshed_parser.py"
        runtime["device_data"]["preparation_recipe"] = "c" * 64
        assert not phone_data.prepare_phone_data(
            admitted,
            data,
            log,
            lambda _stage: None,
            store=store,
            replace=False,
            loader_trace=False,
        ).reader_used
        assert (destination / "groups/audio-profile/audio.bin").read_bytes() == (
            b"refreshed:source settings"
        )
        refreshed_receipt = json.loads(receipt.read_bytes())
        previous_receipt = json.loads(initial_receipt)
        assert refreshed_receipt["preparation_recipe"] != previous_receipt["preparation_recipe"]
        assert refreshed_receipt["source"] == previous_receipt["source"]
        assert refreshed_receipt["groups"][0]["prepared"] == [
            {
                "source": "audio.bin",
                "destination": "audio.bin",
                "size": 25,
                "sha256": hashlib.sha256(b"refreshed:source settings").hexdigest(),
            }
        ]
        assert reads == ["/dev/mmcblk1"]
        assert len(boots) == 1
        assert (store / "originals/audio.conf").read_bytes() == b"source settings"
        assert not (data / "reader").exists()
    finally:
        log.close("success")


@pytest.mark.parametrize(
    ("failure", "advice"),
    [
        (
            (
                "fplinux: SSH remote command failed with exit status 1: "
                "eMMC file collection: source is not a block device"
            ),
            False,
        ),
        (
            (
                "fplinux: SSH remote command failed with exit status 1: "
                "eMMC file collection: source is not an MMC card"
            ),
            False,
        ),
        ("fplinux: SSH remote command failed with exit status 255: connection lost", False),
        (
            (
                "fplinux: SSH remote command failed with exit status 1: "
                "eMMC file collection: required original is missing: audio.conf"
            ),
            False,
        ),
        (130, False),
    ],
)
def test_unavailable_emmc_retains_failure_without_offering_nand_fallback(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    failure: str | int,
    *,
    advice: bool,
) -> None:
    data = tmp_path / "runtime"
    store = tmp_path / "store"
    reader = data / "reader"
    reader.mkdir(parents=True)
    store.mkdir()
    runtime: dict[str, Any] = {
        "target": "qin",
        "identity": {"target": {"compatible": "test,phone"}},
        "host_tools": {},
        "adapter_dependencies": [],
        "nand": None,
        "emmc": {
            "raw_device": "/dev/mmcblk1",
            "files": [
                {
                    "name": "audio.conf",
                    "locations": [["system", "/etc/audio.conf"]],
                    "max_bytes": 64,
                }
            ],
            "acquisition_recipe": "a" * 64,
        },
        "device_data": {
            "parser": None,
            "originals_parser": "parser.py",
            "ecc_module": None,
            "groups": {"audio-profile": [{"source": "audio.bin", "destination": "audio.bin"}]},
            "required_groups": ["audio-profile"],
            "preparation_recipe": "b" * 64,
            "audio_policy": {
                "speaker_vibration": False,
                "speaker_from_headphones": False,
                "headfree_headphones_only": False,
                "outputs": [],
            },
        },
    }
    admitted = ValidatedBundle(tmp_path, runtime, "a" * 64, "b" * 64, None)

    class Phone:
        def run_remote(
            self, _session: dict[str, Any], command: str, **_kwargs: object
        ) -> subprocess.CompletedProcess[str]:
            return subprocess.CompletedProcess(command, 0, stdout="", stderr="")

        def stream_remote(self, *_args: object, **_kwargs: object) -> None:
            raise SystemExit(failure)

    monkeypatch.setattr(phone_data, "_reader_connection", lambda *_args, **_kwargs: (Phone(), {}))
    monkeypatch.setattr(
        phone_data,
        "_phone_source",
        lambda admitted, spec, store, _data, log: emmc_files.EmmcSource(
            spec,
            phone_data._phone_data_tools(admitted),  # noqa: SLF001 -- use actual tool policy.
            store,
            log,
        ),
    )
    logs = tmp_path / "logs"
    logs.mkdir()
    log = RunLog(logs, protect=lambda _path: None)
    try:
        with pytest.raises(SystemExit) as stopped:
            phone_data.prepare_phone_data(
                admitted,
                data,
                log,
                lambda _stage: None,
                store=store,
                replace=False,
                loader_trace=False,
            )
    finally:
        log.close("failed")

    assert str(stopped.value).startswith(str(failure))
    assert ("run qin --without-phone-data" in str(stopped.value)) is advice
    assert reader.is_dir()
    assert list(store.iterdir()) == []
