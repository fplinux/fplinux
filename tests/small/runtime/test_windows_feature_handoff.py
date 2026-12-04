# SPDX-License-Identifier: GPL-2.0-only
"""Check Windows boot's feature and purpose handoff before native USB loading."""

from __future__ import annotations

from pathlib import Path
from types import SimpleNamespace
from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli.runtime.ssh.material import session_block
from fplinux_cli.runtime.windows import boot

if TYPE_CHECKING:
    from collections.abc import Callable


class HandoffObservedError(Exception):
    """Stop at the adapter boundary before opening a USB device."""


@pytest.mark.parametrize(
    ("profile", "features", "purpose", "flags", "has_capsule"),
    [
        (None, 0, 0, b"\0\0\0\0", False),
        (None, 0, 0, b"\0\0\0\0", True),
        (None, 5, 0, b"\5\0\0\0", True),
        (None, 0, 1, b"\x10\0\0\0", False),
        ("microsd-uboot", 0, 0, b"\0\0\0\0", False),
    ],
)
# Pytest supplies the parametrized values and fixtures independently.
def test_windows_passes_session_features_and_expected_upload_word(  # noqa: PLR0913, PLR0917
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    profile: str | None,
    features: int,
    purpose: int,
    flags: bytes,
    *,
    has_capsule: bool,
) -> None:
    """Exercise orchestration through session and SC upload boundaries."""
    directory = tmp_path / "session"
    directory.mkdir()
    image = directory / "image.bin"
    capsule = tmp_path / "device-data.cpio"
    capsule.write_bytes(b"prepared")
    observed: dict[str, object] = {}

    class Host:
        def ps(self, _script: str) -> dict[str, object]:
            return {"devices": []}

        def secure_new(self, path: Path, *, directory: bool = False) -> None:
            del directory
            assert path.exists()

    class Adapter:
        def adapter_config(self, _value: object) -> dict[str, object]:
            return {}

        def prepare_uploads(
            self,
            _root: Path,
            _runtime: dict[str, Any],
            session: dict[str, Any],
            _directory: Path,
            *,
            device_data: Path | None,
            expected_flags: int,
        ) -> dict[str, Path]:
            observed["expected_flags"] = expected_flags
            observed["record"] = Path(session["image"]).read_bytes()
            observed["device_data"] = device_data
            raise HandoffObservedError

    def prepare_session(
        _host: object,
        _bundle: object,
        *,
        events: Callable[[str], None] | None,
        session_root: Path,
        prepared_data_sha256: str | None,
        features: int,
        boot_purpose: int,
    ) -> dict[str, str]:
        del events, session_root, prepared_data_sha256
        observed["session_inputs"] = (features, boot_purpose)
        image.write_bytes(
            session_block(
                bytes(32),
                bytes(64),
                bytes(68),
                bytes(256),
                features=features,
                boot_purpose=boot_purpose,
            )
        )
        return {"directory": str(directory), "image": str(image)}

    runtime = {
        "profile": profile,
        "usb": {"bootrom": {"vendor_id": 0x1782, "product_id": 0x4D00}},
        "adapter": {},
    }
    bundle: Any = SimpleNamespace(root=tmp_path, runtime=runtime, tools={}, adapter=Adapter())
    monkeypatch.setattr(boot, "WindowsHost", Host)
    monkeypatch.setattr(boot, "prepare_session", prepare_session)

    with pytest.raises(HandoffObservedError):
        boot.boot_archive(
            bundle,
            capsule if has_capsule else None,
            log=tmp_path / "logs" / "run.log",
            session_root=tmp_path / "sessions",
            features=features,
            boot_purpose=purpose,
        )
    assert observed["session_inputs"] == (features, purpose)
    assert observed["expected_flags"] == int.from_bytes(flags, "little")
    record = observed["record"]
    assert isinstance(record, bytes)
    assert record[8:12] == flags
    assert observed["device_data"] == (capsule if has_capsule else None)


@pytest.mark.parametrize(
    ("capsule", "digest", "message"),
    [
        ("missing", None, "capsule is missing"),
        ("symlink", None, "capsule is missing"),
        (None, "a" * 64, "cannot be verified without a capsule"),
    ],
)
def test_windows_rejects_invalid_or_missing_described_capsule_before_loading(
    tmp_path: Path, capsule: str | None, digest: str | None, message: str
) -> None:
    path = tmp_path / capsule if capsule is not None else None
    if capsule == "symlink":
        assert path is not None
        target = tmp_path / "data"
        target.write_bytes(b"data")
        path.symlink_to(target)
    bundle: Any = SimpleNamespace(root=tmp_path, runtime={"profile": None}, tools={})
    with pytest.raises(SystemExit, match=message):
        boot.boot_archive(
            bundle,
            path,
            log=tmp_path / "boot.log",
            session_root=tmp_path / "sessions",
            prepared_data_sha256=digest,
        )
