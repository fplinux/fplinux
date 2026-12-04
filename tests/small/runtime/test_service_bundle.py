# SPDX-License-Identifier: GPL-2.0-only
"""Service payload selection and manifest admission."""

from __future__ import annotations

import json
from copy import deepcopy
from pathlib import Path
from types import ModuleType
from typing import Any

import pytest
from fplinux_cli.runtime import boot
from fplinux_cli.runtime.bundle import (
    ValidatedBundle,
    load_runtime_manifest,
    service_bundle,
    validate_service,
)
from fplinux_cli.runtime.windows.bundle import WindowsBundle

from tests.fixtures.runtime_manifest import runtime_manifest


def service_descriptor() -> dict[str, object]:
    """Provide independently specified service payload metadata."""
    return {
        "image": "service/ramboot.bin",
        "personalization": {"offset": 1024, "bytes": 512, "template_sha256": "a" * 64},
        "regions": {
            "kernel": {"offset": 4096, "size": 8192, "load_address": 0x84000000},
            "initramfs": {"offset": 12288, "size": 2048, "load_address": 0x85000000},
        },
        "device_identity": "b" * 64,
        "rootfs_receipt": {"recipe": "c" * 64, "sha256": "d" * 64},
        "kbuild_receipt": {"recipe": "e" * 64, "sha256": "f" * 64},
    }


def test_service_bundle_selects_its_own_regions_and_identity() -> None:
    service = service_descriptor()
    user = {
        "image": "ramboot.bin",
        "personalization": {"offset": 512, "bytes": 512, "template_sha256": "0" * 64},
        "adapter": {"regions": {"user": {"offset": 0, "size": 1, "load_address": 1}}},
        "service": service,
    }
    before = deepcopy(user)
    admitted = ValidatedBundle(Path("/bundle"), user, "1" * 64, "2" * 64, None)

    reader = service_bundle(admitted)

    assert user == before
    assert reader.runtime["image"] == "service/ramboot.bin"
    assert reader.runtime["personalization"]["offset"] == 1024
    assert reader.runtime["adapter"]["regions"] == {
        "kernel": {"offset": 4096, "size": 8192, "load_address": 0x84000000},
        "initramfs": {"offset": 12288, "size": 2048, "load_address": 0x85000000},
    }
    assert reader.device_identity == "b" * 64
    assert admitted.device_identity == "2" * 64
    reader.runtime["adapter"]["regions"]["kernel"]["size"] = 1
    assert user == before


def test_service_descriptor_rejects_invalid_upload_extent() -> None:
    service = service_descriptor()
    regions = service["regions"]
    assert isinstance(regions, dict)
    regions["kernel"]["size"] = 0

    with pytest.raises(SystemExit, match="service kernel size"):
        validate_service(service)


def test_service_descriptor_rejects_the_user_payload_as_reader() -> None:
    service = service_descriptor()
    service["image"] = "ramboot.bin"

    with pytest.raises(SystemExit, match="service payload path"):
        validate_service(service)


def test_runtime_rejects_service_payload_missing_from_hashed_closure(tmp_path: Path) -> None:
    runtime = runtime_manifest()
    del runtime["sha256"]["service/ramboot.bin"]
    manifest = tmp_path / "runtime-manifest.json"
    manifest.write_text(json.dumps(runtime), encoding="utf-8")

    with pytest.raises(SystemExit, match="required runtime closure"):
        load_runtime_manifest(manifest)


def test_ram_runtime_rejects_missing_service_payload(tmp_path: Path) -> None:
    runtime = runtime_manifest()
    runtime["service"] = None
    manifest = tmp_path / "runtime-manifest.json"
    manifest.write_text(json.dumps(runtime), encoding="utf-8")

    with pytest.raises(SystemExit, match="RAM runtimes require a service image"):
        load_runtime_manifest(manifest)


def test_service_selection_requires_its_own_upload_regions() -> None:
    service = service_descriptor()
    service["regions"] = None
    admitted = ValidatedBundle(
        Path("/bundle"),
        {"service": service, "adapter": {"regions": {"entry": {}}}},
        "1" * 64,
        "2" * 64,
        None,
    )
    with pytest.raises(SystemExit, match="missing its upload regions"):
        service_bundle(admitted)


def test_service_selection_does_not_fall_back_to_user_image() -> None:
    admitted = ValidatedBundle(Path("/bundle"), {"service": None}, "1" * 64, "2" * 64, None)

    with pytest.raises(SystemExit, match="no service RAM image"):
        service_bundle(admitted)


def test_windows_service_selection_uses_reader_identity_and_upload_layout() -> None:
    service = service_descriptor()
    runtime = {"service": service, "adapter": {"regions": {}}}
    calls: list[tuple[dict[str, object], Path]] = []

    class ServiceAdapter(ModuleType):
        """Capture the selected Windows reader payload."""

        def validate_windows_runtime(
            self, selected: dict[str, object], *, image: Path
        ) -> set[str]:
            """Record the runtime and its image at the adapter boundary."""
            calls.append((selected, image))
            return {"loader"}

    adapter = ServiceAdapter("service_test_adapter")
    windows = WindowsBundle(Path("/bundle"), runtime, {}, adapter, "1" * 64, "2" * 64)
    admitted = ValidatedBundle(Path("/bundle"), runtime, "1" * 64, "2" * 64, windows)

    reader = service_bundle(admitted)

    assert reader.windows is not None
    assert reader.windows.device_identity == "b" * 64
    assert reader.windows.runtime["adapter"]["regions"] == service["regions"]
    assert calls == [(reader.windows.runtime, Path("/bundle/service/ramboot.bin"))]
    assert windows.device_identity == "2" * 64


def test_reader_boot_passes_its_image_and_handoff_to_loader(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    runtime: dict[str, Any] = {
        "profile": None,
        "image": "ramboot.bin",
        "adapter": {"regions": {}},
        "personalization": {},
        "service": service_descriptor(),
    }
    admitted = ValidatedBundle(tmp_path, runtime, "1" * 64, "2" * 64, None)
    calls: list[tuple[ValidatedBundle, dict[str, object]]] = []
    connection = object(), {"session": "reader"}

    def load(
        selected: ValidatedBundle, _emit: object, **options: object
    ) -> tuple[object, dict[str, str]]:
        calls.append((selected, options))
        return connection

    monkeypatch.setattr(boot, "saved_bundle_connection", lambda *_a, **_kw: None)
    monkeypatch.setattr(boot, "_run_new_bundle", load)
    actual = boot.run_bundle(
        admitted,
        lambda _stage: None,
        device_data=None,
        prepared_data_sha256=None,
        session_root=tmp_path / "reader/session",
        log=tmp_path / "runtime.log",
        features=0,
        boot_purpose=1,
    )

    assert actual == connection
    selected, options = calls[0]
    assert selected.runtime["image"] == "service/ramboot.bin"
    assert selected.device_identity == "b" * 64
    assert options["features"] == 0
    assert options["boot_purpose"] == 1
    assert options["device_data"] is None
    assert options["prepared_data_sha256"] is None
    assert admitted.runtime["image"] == "ramboot.bin"


def test_reader_boot_rejects_user_features_before_starting_loader(tmp_path: Path) -> None:
    admitted = ValidatedBundle(
        tmp_path,
        {"profile": None, "image": "ramboot.bin", "service": service_descriptor()},
        "1" * 64,
        "2" * 64,
        None,
    )

    with pytest.raises(SystemExit, match="service reader cannot enable user features"):
        boot.run_bundle(
            admitted,
            lambda _stage: None,
            session_root=tmp_path / "reader/session",
            log=tmp_path / "runtime.log",
            features=1,
            boot_purpose=1,
        )
