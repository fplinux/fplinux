# SPDX-License-Identifier: GPL-2.0-only
"""Authenticated capabilities and user/reader selection at the RAM handoff."""

from __future__ import annotations

import hashlib
import subprocess
from concurrent.futures import Future
from contextlib import nullcontext
from types import SimpleNamespace
from typing import TYPE_CHECKING, Any
from unittest import mock

import pytest
from fplinux_cli.device_data.cpio import create_device_data_initramfs
from fplinux_cli.runtime import boot, connection
from fplinux_cli.runtime.bundle import ValidatedBundle
from fplinux_cli.runtime.ssh import material, transport

if TYPE_CHECKING:
    from pathlib import Path


def _admitted(root: Path) -> ValidatedBundle:
    """Provide distinct user and reader payloads without claiming artifact admission."""
    runtime: dict[str, Any] = {
        "profile": None,
        "image": "user/ramboot.bin",
        "personalization": {"offset": 1024, "bytes": 512, "template_sha256": "1" * 64},
        "adapter": {},
        "service": {
            "image": "service/ramboot.bin",
            "personalization": {"offset": 2048, "bytes": 512, "template_sha256": "2" * 64},
            "regions": None,
            "device_identity": "3" * 64,
        },
    }
    return ValidatedBundle(root, runtime, "4" * 64, "5" * 64, None)


@pytest.mark.parametrize(
    ("features", "purpose", "output", "status", "accepted"),
    [
        (0, 0, " 00 00 00 00\n 00 00 00 00\n", 0, True),
        (0, 1, " 00 00 00 00\n 00 00 00 01\n", 0, True),
        (5, 0, " 00 00 00 05\n 00 00 00 00\n", 0, True),
        (0, 0, " 00 00 00 00\n 00 00 00 01\n", 0, False),
        (0, 1, " 00 00 00 00\n 00 00 00 00\n", 0, False),
        (5, 0, " 00 00 00 01\n 00 00 00 00\n", 0, False),
        (0, 1, " 00 00 00 01\n", 0, False),
        (0, 0, " 00 00 00\n 00 00 00 00\n", 0, False),
        (0, 0, " 00 00 00 00 00\n 00 00 00 00\n", 0, False),
        (0, 0, " 00 00 00 10\n 00 00 00 00\n", 0, False),
        (0, 0, " 00 00 00 00\n 00 00 00 02\n", 0, False),
        (0, 0, "", 1, False),
    ],
)
def test_authenticated_guest_features_and_purpose_are_exact(
    features: int, purpose: int, output: str, status: int, *, accepted: bool
) -> None:
    endpoint = SimpleNamespace(
        run_remote=mock.Mock(return_value=subprocess.CompletedProcess([], status, output, ""))
    )
    if accepted:
        connection.require_boot_features(
            (endpoint, {}), expected_features=features, expected_boot_purpose=purpose
        )
    else:
        with pytest.raises(SystemExit, match="boot features"):
            connection.require_boot_features(
                (endpoint, {}), expected_features=features, expected_boot_purpose=purpose
            )
    endpoint.run_remote.assert_called_once_with(
        {},
        "set -e\n"
        "od -An -tx1 /proc/device-tree/fplinux-session/fplinux,features\n"
        "od -An -tx1 /proc/device-tree/fplinux-session/fplinux,boot-purpose",
        capture_output=True,
        shared=True,
        timeout=10,
    )


def test_card_handoff_does_not_expect_ram_session_features() -> None:
    endpoint = SimpleNamespace(run_remote=mock.Mock())
    connection.require_boot_features(
        (endpoint, {}), expected_features=None, expected_boot_purpose=None
    )
    endpoint.run_remote.assert_not_called()


@pytest.mark.parametrize(
    ("features", "purpose", "guest"),
    [
        (0, 0, "00 00 00 00\n00 00 00 01\n"),
        (0, 1, "00 00 00 00\n00 00 00 00\n"),
        (5, 0, "00 00 00 01\n00 00 00 00\n"),
    ],
)
def test_mismatched_guest_features_do_not_publish_linux_session(
    features: int, purpose: int, guest: str
) -> None:
    candidate = {"wait_seconds": 20, "status": "ready"}
    reply = subprocess.CompletedProcess([], 0, guest, "")
    with (
        mock.patch.object(transport, "_wait_for_authenticated_endpoint", return_value=candidate),
        mock.patch.object(transport, "require_device_identity"),
        mock.patch.object(transport, "run_remote", return_value=reply),
        mock.patch.object(transport, "mark_current") as publish,
        pytest.raises(SystemExit, match="different boot features or purpose"),
    ):
        transport.wait_for_bound_session(
            candidate,
            expected_device_identity="0" * 64,
            expected_features=features,
            expected_boot_purpose=purpose,
        )
    publish.assert_not_called()


@pytest.mark.parametrize(
    ("purpose", "expected_image", "expected_identity"),
    [(0, "user/ramboot.bin", "5" * 64), (1, "service/ramboot.bin", "3" * 64)],
    ids=["empty-user", "reader"],
)
def test_empty_user_and_reader_select_distinct_payloads_before_loading(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    purpose: int,
    expected_image: str,
    expected_identity: str,
) -> None:
    admitted = _admitted(tmp_path)
    capsule = tmp_path / "device-data.cpio"
    contents = create_device_data_initramfs({})
    capsule.write_bytes(contents)
    loaded = (object(), {"status": "ready"})
    monkeypatch.setattr(boot, "saved_bundle_connection", mock.Mock(return_value=None))
    monkeypatch.setattr(
        boot, "_watch_previous_connection", lambda *_args: nullcontext((None, lambda: None))
    )
    loader = mock.Mock(return_value=loaded)
    monkeypatch.setattr(boot, "_run_new_bundle", loader)

    result = boot.run_bundle(
        admitted,
        lambda _stage: None,
        device_data=None if purpose else capsule,
        prepared_data_sha256=None if purpose else hashlib.sha256(contents).hexdigest(),
        session_root=tmp_path / "session",
        log=tmp_path / "boot.log",
        features=0,
        boot_purpose=purpose,
    )

    selected = loader.call_args.args[0]
    assert result == loaded
    assert selected.runtime["image"] == expected_image
    assert selected.device_identity == expected_identity
    assert loader.call_args.kwargs["features"] == 0
    assert loader.call_args.kwargs["boot_purpose"] == purpose
    assert admitted.runtime["image"] == "user/ramboot.bin"


def test_reader_rejects_user_capsule_before_loading(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    capsule = tmp_path / "device-data.cpio"
    contents = create_device_data_initramfs({})
    capsule.write_bytes(contents)
    loader = mock.Mock()
    monkeypatch.setattr(boot, "_run_new_bundle", loader)
    with pytest.raises(SystemExit, match="reader cannot receive prepared device data"):
        boot.run_bundle(
            _admitted(tmp_path),
            lambda _stage: None,
            device_data=capsule,
            prepared_data_sha256=hashlib.sha256(contents).hexdigest(),
            session_root=tmp_path / "session",
            log=tmp_path / "boot.log",
            features=0,
            boot_purpose=1,
        )
    loader.assert_not_called()


def test_returning_reader_is_authenticated_and_stops_empty_user_cold_boot(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    reader_root = tmp_path / "reader" / "session"
    reader_root.mkdir(parents=True)
    credentials = reader_root / "credentials"
    credentials.write_text("retained", encoding="ascii")
    capsule = tmp_path / "user.cpio"
    capsule_bytes = create_device_data_initramfs({})
    capsule.write_bytes(capsule_bytes)
    reader_session = {"session_id": "reader"}
    reader = (object(), reader_session)
    admitted = _admitted(tmp_path)
    ready: Future[bool] = Future()
    ready.set_result(True)
    executor = mock.MagicMock()
    executor.__enter__.return_value.submit.return_value = ready

    def saved(selected: ValidatedBundle, *, session_root: Path) -> object:
        if session_root == reader_root:
            assert selected.runtime["image"] == "service/ramboot.bin"
            return reader
        assert selected.runtime["image"] == "user/ramboot.bin"
        return None

    def waiting(*_args: object, on_wait: object, **_kwargs: object) -> object:
        assert callable(on_wait)
        on_wait()
        message = "the reader must interrupt the waiting loader"
        raise AssertionError(message)

    monkeypatch.setattr(boot, "saved_bundle_connection", saved)
    monkeypatch.setattr(boot, "_run_new_bundle", waiting)
    monkeypatch.setattr(boot, "ThreadPoolExecutor", mock.Mock(return_value=executor))
    with (
        mock.patch.object(boot, "reconnect_saved_connection") as reconnect,
        pytest.raises(SystemExit, match="safely shut it down first"),
    ):
        boot.run_bundle(
            admitted,
            lambda _stage: None,
            device_data=capsule,
            prepared_data_sha256=hashlib.sha256(capsule_bytes).hexdigest(),
            session_root=tmp_path / "session",
            log=tmp_path / "boot.log",
            features=0,
            boot_purpose=0,
        )
    selected, reconnected = reconnect.call_args.args
    assert selected.runtime["image"] == "service/ramboot.bin"
    assert selected.device_identity == "3" * 64
    assert reconnected == reader
    assert reconnect.call_args.kwargs == {
        "prepared_data_sha256": None,
        "features": 0,
        "boot_purpose": 1,
    }
    assert credentials.read_text(encoding="ascii") == "retained"


def test_removed_mode_is_not_accepted_by_session_or_capsule_builder() -> None:
    removed: dict[str, Any] = {"without_phone_data": True}
    with pytest.raises(TypeError, match="without_phone_data"):
        create_device_data_initramfs({}, **removed)
    with pytest.raises(TypeError, match="without_phone_data"):
        material.session_block(bytes(32), bytes(64), bytes(68), bytes(256), **removed)
