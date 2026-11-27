# SPDX-License-Identifier: GPL-2.0-only
"""Exercise selected platform imports through release and checkout runtime boundaries."""

from __future__ import annotations

import hashlib
import importlib
import json
import os
import shutil
import subprocess
import sys
import zipfile
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.artifacts.release_identity import release_context_from_fields
from fplinux_cli.packaging.boot_components import BOOT_COMPONENTS
from fplinux_cli.packaging.universal import HostArchive
from fplinux_cli.runtime import boot, phone_data
from fplinux_cli.runtime.operations import (
    BundlePaths,
    CardRequest,
    PrepareRequest,
    execute_operation,
)

from tests import ROOT
from tests.bundle_support import file_record
from tests.fixtures.portable_archive import (
    portable_archive as portable_archive,  # noqa: PLC0414 -- pytest fixture export.
)
from tests.fixtures.portable_archive import refresh_archive

if TYPE_CHECKING:
    from pathlib import Path
    from typing import Any

    from tests.fixtures.portable_archive import PortableArchive

pytestmark = pytest.mark.skipif(
    os.name != "posix", reason="the portable fixture is a Linux bundle"
)

_PARSER = ROOT / "tests/host_process/runtime/fixtures/autonomous-archive/platform_parser.py"
_PLATFORM_MODULE = "platforms/ums9117/host/device_data/fm_radio.py"


def _select_platform_parser(bundle: Path, token: bytes) -> None:
    runtime = json.loads((bundle / "runtime-manifest.json").read_bytes())
    shutil.copyfile(_PARSER, bundle / runtime["device_data"]["parser"])
    with (bundle / _PLATFORM_MODULE).open("a", encoding="utf-8") as stream:
        stream.write(f"\nARCHIVE_TOKEN = {token!r}\n")
    refresh_archive(bundle, runtime)


def _universal_zip(bundle: Path, output: Path) -> None:
    runtime = json.loads((bundle / "runtime-manifest.json").read_bytes())
    image = runtime["image"]
    (bundle / BOOT_COMPONENTS).write_text(
        json.dumps({"image": image, "platform": "ums9117", "kernel": [0, 4], "root": [4, 4]}),
        encoding="utf-8",
    )
    names = {*runtime["sha256"], "runtime-manifest.json", BOOT_COMPONENTS}
    build_path = bundle / "build-manifest.json"
    build = json.loads(build_path.read_bytes())
    build["files"] = {name: file_record(bundle / name) for name in names}
    build.pop("generation")
    payload = (json.dumps(build, sort_keys=True, separators=(",", ":")) + "\n").encode()
    build["generation"] = hashlib.sha256(payload).hexdigest()
    build_path.write_text(json.dumps(build), encoding="utf-8")
    files = {name: (bundle / name).read_bytes() for name in names}
    files["build-manifest.json"] = build_path.read_bytes()
    files["SHA256SUMS"] = b"fixture checksums\n"
    executables = {name for name in names if (bundle / name).stat().st_mode & 0o111}
    release = release_context_from_fields(runtime)
    archive = HostArchive("linux", release)
    archive.add(runtime["target"], files, executables)
    archive.finish("fixture-sources")
    with zipfile.ZipFile(output, "w") as writer:
        for name, contents in archive.files.items():
            writer.writestr(name, contents)


def _use_saved_backup(portable_archive: PortableArchive, store: Path) -> None:
    store.mkdir()
    os.link(portable_archive.dump, store / "nand.bin")
    shutil.copyfile(
        portable_archive.dump.with_name(f"{portable_archive.dump.name}.json"),
        store / "nand.bin.json",
    )


def test_universal_zip_prepares_with_its_sealed_platform_package(
    portable_archive: PortableArchive, tmp_path: Path
) -> None:
    _select_platform_parser(portable_archive.root, b"sealed!")
    zip_path = tmp_path / "release.zip"
    _universal_zip(portable_archive.root, zip_path)
    extracted = tmp_path / "extracted"
    with zipfile.ZipFile(zip_path) as archive:
        archive.extractall(extracted)
    store = portable_archive.root.parent / "release-phone-store"
    _use_saved_backup(portable_archive, store)

    result = subprocess.run(
        [
            sys.executable,
            "-I",
            str(extracted / "fplinux.py"),
            "prepare",
            "--target",
            "nokia-ta1618",
            "--phone-data",
            str(store),
        ],
        cwd=tmp_path,
        env=portable_archive.environment(),
        capture_output=True,
        text=True,
        timeout=60,
        check=False,
    )

    assert result.returncode == 0, result.stdout + result.stderr
    assert (store / "phone/groups/audio-profile/audio.bin").read_bytes() == b"sealed!"


def test_fixed_bundle_prepares_with_its_sealed_platform_package(
    portable_archive: PortableArchive,
) -> None:
    _select_platform_parser(portable_archive.root, b"sealed!")
    store = portable_archive.root.parent / "fixed-phone-store"
    _use_saved_backup(portable_archive, store)

    result = portable_archive.run_entrypoint("fplinux.py", "prepare", "--phone-data", str(store))

    assert result.returncode == 0, result.stdout + result.stderr
    assert (store / "phone/groups/audio-profile/audio.bin").read_bytes() == b"sealed!"


def test_checkout_card_prepares_from_selected_bundle_not_loaded_checkout_package(
    portable_archive: PortableArchive, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    checkout_module = importlib.import_module("platforms.ums9117.host.device_data.fm_radio")
    bundle = portable_archive.root
    _select_platform_parser(bundle, b"sealed!")
    second_bundle = tmp_path / "other-bundle"
    shutil.copytree(bundle, second_bundle)
    _select_platform_parser(second_bundle, b"second!")

    class Phone:
        def run_remote(
            self, _session: dict[str, Any], command: str, **_options: object
        ) -> subprocess.CompletedProcess[str]:
            if "/sys/block/mmcblk" in command:
                return subprocess.CompletedProcess(
                    command, 0, f"/dev/mmcblk0 {'a' * 32} 8192\n", ""
                )
            return subprocess.CompletedProcess(command, 0, "", "")

    connection: tuple[Phone, dict[str, Any]] = (Phone(), {})
    monkeypatch.setattr(phone_data, "_reader_connection", lambda *_args, **_kwargs: connection)
    monkeypatch.setattr(phone_data, "_verify_reader_backup", lambda *_args, **_kwargs: None)
    monkeypatch.setattr(boot, "reconnect_live_bundle", lambda *_args, **_kwargs: connection)
    original_path = sys.path.copy()
    original_finders = sys.meta_path.copy()
    for index, (selected, expected) in enumerate(
        ((bundle, b"sealed!"), (second_bundle, b"second!"))
    ):
        store = portable_archive.root.parent / f"checkout-phone-store-{index}"
        _use_saved_backup(portable_archive, store)
        request = CardRequest(action="inspect", phone_data=store)

        assert (
            execute_operation(
                request, BundlePaths(selected, tmp_path / f"state-{index}", tmp_path / "logs")
            )
            == 0
        )
        assert (store / "phone/groups/audio-profile/audio.bin").read_bytes() == expected
        assert importlib.import_module("platforms.ums9117.host.device_data.fm_radio") is (
            checkout_module
        )
        assert sys.path == original_path
        assert sys.meta_path == original_finders
    assert not hasattr(checkout_module, "ARCHIVE_TOKEN")


@pytest.mark.parametrize("failure", ["unlisted", "interrupt"])
def test_parser_failure_restores_imports_without_publishing_phone_data(
    portable_archive: PortableArchive,
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
    failure: str,
) -> None:
    checkout_module = importlib.import_module("platforms.ums9117.host.device_data.fm_radio")
    bundle = portable_archive.root
    _select_platform_parser(bundle, b"sealed!")
    runtime = json.loads((bundle / "runtime-manifest.json").read_bytes())
    parser = bundle / runtime["device_data"]["parser"]
    with parser.open("a", encoding="utf-8") as stream:
        if failure == "unlisted":
            unlisted = bundle / "platforms/ums9117/host/device_data/unlisted.py"
            unlisted.write_text("VALUE = 1\n", encoding="utf-8")
            stream.write("\nfrom platforms.ums9117.host.device_data import unlisted\n")
        else:
            stream.write("\nraise KeyboardInterrupt\n")
    refresh_archive(bundle, runtime)
    store = portable_archive.root.parent / "unlisted-phone-store"
    _use_saved_backup(portable_archive, store)
    original_path = sys.path.copy()
    original_finders = sys.meta_path.copy()

    status = execute_operation(
        PrepareRequest(phone_data=store),
        BundlePaths(bundle, tmp_path / "state", tmp_path / "logs"),
    )

    output = capsys.readouterr()
    if failure == "unlisted":
        assert status == 1
        assert "platform module is not in the selected bundle" in output.err
    else:
        assert status == 130
        assert "Cancelled." in output.out
    assert not (store / "phone").exists()
    assert (
        importlib.import_module("platforms.ums9117.host.device_data.fm_radio") is checkout_module
    )
    assert sys.path == original_path
    assert sys.meta_path == original_finders


def test_changed_platform_module_is_rejected_before_phone_data_is_opened(
    portable_archive: PortableArchive, tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    bundle = portable_archive.root
    _select_platform_parser(bundle, b"sealed!")
    with (bundle / _PLATFORM_MODULE).open("a", encoding="utf-8") as stream:
        stream.write("\nARCHIVE_TOKEN = b'changed'\n")
    store = tmp_path / "phone-store"

    status = execute_operation(
        PrepareRequest(phone_data=store),
        BundlePaths(bundle, tmp_path / "state", tmp_path / "logs"),
    )

    assert status == 1
    assert f"{_PLATFORM_MODULE} SHA256 mismatch" in capsys.readouterr().err
    assert not store.exists()
