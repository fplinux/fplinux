# SPDX-License-Identifier: GPL-2.0-only
"""Exercise selection and assembly through the delivered archive's Python entry point."""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path
from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli.runtime import release_catalog, workflow
from fplinux_cli.runtime.operations import RunRequest, execute_operation

from tests import ROOT
from tests.fixtures.executables import install_python_script
from tests.fixtures.portable_archive import (
    portable_archive as portable_archive,  # noqa: PLC0414 -- pytest fixture export.
)
from tests.process import python_environment
from tests.windows_host_support import endpoint_session

if TYPE_CHECKING:
    from tests.fixtures.portable_archive import PortableArchive

_PEER = Path(__file__).with_name("fixtures") / "release-catalog/archive_peer.py"
_ENTRY = ROOT / "scripts/fplinux_cli/packaging/release-launcher/release_entry.py"
_RELEASE = {
    "release_id": "aaaaaaaaaaaa",
    "release_version": "1.0.0",
    "source_commit": None,
    "source_snapshot": "a" * 64,
}


def _digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_object(archive: Path, data: bytes) -> str:
    member = f"objects/{_digest(data)}"
    (archive / member).write_bytes(data)
    return member


@pytest.fixture
def archive(tmp_path: Path) -> Path:
    """Create two fixed model choices which share an image segment and host script."""
    archive = tmp_path / "Extracted release"
    (archive / "objects").mkdir(parents=True)
    (archive / "tools").mkdir()
    (archive / "tools/phone-helper").write_bytes(b"helper")
    suffix = _write_object(archive, b" shared")
    targets = {}
    for target, name, image in (("jade", "Jade Phone", b"Jade"), ("opal", "Opal Phone", b"Opal")):
        runtime = json.dumps({**_RELEASE, "target": target}).encode()
        contents = {
            "ramboot.bin": image + b" shared",
            "service/ramboot.bin": b"service " + image,
            "runtime-manifest.json": runtime,
            "tools/phone-helper": b"helper",
        }
        if target == "jade":
            contents.update(
                {
                    "card/boot.xz": b"Selected FAT partition",
                    "card/root.ext4.xz": b"Selected ext4 partition",
                    "card/board.tar": b"Selected board files",
                    "card/fit.itb": b"Selected FIT",
                    "card/layout.json": b"Selected card layout",
                    "card/default-apps": b"fplinux-notes\n",
                    "card/apk-state.tar": b"Selected APK state",
                    "card/apks/Packages.adb": b"Selected APK index",
                    "card/apks/fplinux-build.rsa.pub": b"Selected APK public key",
                }
            )
        records = {
            relative: {
                "size": len(data),
                "sha256": _digest(data),
                "mode": 493 if relative == "tools/phone-helper" else 420,
            }
            for relative, data in contents.items()
        }
        build = json.dumps({**_RELEASE, "target": target, "files": records}).encode()
        targets[target] = {
            "name": name,
            "files": {
                "ramboot.bin": [_write_object(archive, image), suffix],
                "service/ramboot.bin": [_write_object(archive, b"service " + image)],
                "runtime-manifest.json": [_write_object(archive, runtime)],
                "tools/phone-helper": ["tools/phone-helper"],
                "build-manifest.json": [_write_object(archive, build)],
                "SHA256SUMS": [_write_object(archive, b"original checksum list\n")],
                **{
                    relative: [_write_object(archive, data)]
                    for relative, data in contents.items()
                    if relative.startswith("card/")
                },
            },
            "executables": ["tools/phone-helper"],
        }
    stage0 = b"Jade microSD Stage0"
    runtime = json.dumps({**_RELEASE, "target": "jade", "profile": "microsd-uboot"}).encode()
    sd_contents = {"ramboot.bin": stage0, "runtime-manifest.json": runtime}
    sd_build = json.dumps(
        {
            "target": "jade",
            **_RELEASE,
            "profile": "microsd-uboot",
            "files": {
                name: {"size": len(contents), "sha256": _digest(contents), "mode": 420}
                for name, contents in sd_contents.items()
            },
        }
    ).encode()
    targets["jade"]["microsd"] = {
        "files": {
            "ramboot.bin": [_write_object(archive, stage0)],
            "runtime-manifest.json": [_write_object(archive, runtime)],
            "build-manifest.json": [_write_object(archive, sd_build)],
            "SHA256SUMS": [_write_object(archive, b"original SD checksums\n")],
        },
        "executables": [],
    }
    (archive / "targets.json").write_text(
        json.dumps({**_RELEASE, "targets": targets}), encoding="utf-8"
    )
    return archive


def _launch(
    archive: Path,
    *argv: str,
    terminal: str = "",
    action_status: int = 23,
    connected: tuple[str, ...] = (),
    windows: bool = False,
) -> subprocess.CompletedProcess[str]:
    environment = python_environment()
    environment["PYTHONPATH"] += os.pathsep + str(ROOT)
    return subprocess.run(
        [sys.executable, "-B", str(_PEER), str(archive), *argv],
        cwd=archive.parent,
        env={
            **environment,
            "FPLINUX_DATA_DIR": "runtime data",
            "FPLINUX_TEST_ACTION_STATUS": str(action_status),
            "FPLINUX_TEST_CONNECTED": ",".join(connected),
            "FPLINUX_TEST_WINDOWS": "1" if windows else "",
        },
        input=terminal,
        capture_output=True,
        check=False,
        text=True,
        timeout=15,
    )


def _record(result: subprocess.CompletedProcess[str]) -> dict[str, Any]:
    marker = "RUNTIME ACTION "
    line = next(line for line in result.stdout.splitlines() if marker in line)
    action: dict[str, Any] = json.loads(line.partition(marker)[2])
    return action


@pytest.mark.parametrize(
    ("arguments", "status", "message"),
    [
        (("run", "--help"), 0, "--profile NAME"),
        (("run", "jade", "--boot", "microsd"), 2, "unrecognized arguments: --boot microsd"),
        (("console", "jade", "--boot", "microsd"), 2, "unrecognized arguments: --boot microsd"),
        (("verify", "jade", "--boot", "microsd"), 2, "unrecognized arguments: --boot microsd"),
        (("run", "jade", "--profile", "unknown"), 2, "invalid choice: 'unknown'"),
        (
            ("run", "opal", "--profile", "microsd-uboot"),
            2,
            "opal has no system microSD boot",
        ),
        (("verify", "--profile", "default"), 1, "No known live phone connection"),
        (("verify", "--profile", "microsd-uboot"), 1, "No known live phone connection"),
    ],
)
def test_release_entry_validates_profile_and_logs_selected_action(
    archive: Path,
    portable_archive: PortableArchive,
    arguments: tuple[str, ...],
    status: int,
    message: str,
) -> None:
    """Run the production wrapper and isolated entry with no connected phone."""
    entry = archive / "fplinux.py"
    shutil.copyfile(_ENTRY, entry)
    shutil.copyfile(
        ROOT / "scripts/fplinux_cli/packaging/release-launcher/run.sh", archive / "Run.sh"
    )
    shutil.copytree(portable_archive.root / "scripts", archive / "scripts")
    loader = archive / "runtime/lib/ld-musl-x86_64.so.1"
    loader.parent.mkdir(parents=True)
    install_python_script(
        ROOT / "tests/host_process/runtime/fixtures/archive-cli/archive_loader.py", loader
    )
    environment = portable_archive.environment()
    environment["FPLINUX_DATA_DIR"] = "runtime data"
    result = subprocess.run(
        ["sh", str(archive / "Run.sh"), *arguments],
        cwd=archive.parent,
        env=environment,
        capture_output=True,
        text=True,
        timeout=15,
        check=False,
    )

    assert result.returncode == status, (result.stdout, result.stderr)
    assert message in result.stdout + result.stderr
    assert "--boot" not in result.stdout
    logs = list((archive / "runtime data").rglob("runtime.log"))
    assert len(logs) == (1 if arguments[0] == "verify" and status == 1 else 0)
    assert not list(archive.rglob("__pycache__"))


def _session_root(archive: Path, target: str) -> Path:
    installation = _digest(str(archive.resolve()).encode())
    return (
        archive / "runtime data/runtime/archives" / installation / "targets" / target / "session"
    )


@pytest.mark.parametrize(
    ("connected", "message"),
    [((), "No known live phone connection"), (("usb-jade", "usb-opal"), "More than one live")],
    ids=["none", "ambiguous"],
)
def test_auto_verify_refuses_unavailable_or_ambiguous_connections_without_expanding_images(
    archive: Path, connected: tuple[str, ...], message: str
) -> None:
    for target in ("jade", "opal"):
        session = _session_root(archive, target)
        session.mkdir(parents=True)
        (session / f"{target}.json").write_text(
            json.dumps({"target": target, "usb_serial": f"usb-{target}"}), encoding="utf-8"
        )

    result = _launch(archive, "verify", connected=connected)

    assert result.returncode == 1
    assert message in result.stderr
    assert "RUNTIME ACTION" not in result.stdout
    assert not (archive / "runtime data/runtime/archive-bundles").exists()


def test_auto_console_uses_the_exact_connected_binding_and_independent_log_override(
    archive: Path,
) -> None:
    shared_session = archive.parent / "current state/session"
    shared_session.mkdir(parents=True)
    for target in ("jade", "opal"):
        (shared_session / f"{target}.json").write_text(
            json.dumps({"target": target, "usb_serial": f"usb-{target}"}), encoding="utf-8"
        )

    result = _launch(
        archive,
        "console",
        "--exec",
        "id",
        "--data-root",
        "current state",
        "--log-root",
        "console log",
        connected=("usb-opal",),
    )

    assert result.returncode == 23, (result.stdout, result.stderr)
    action = _record(result)
    assert action["target"] == "opal"
    assert action["selected_usb"] == "usb-opal"
    assert action["exec_command"] == "id"
    assert action["data"] == str(shared_session.parent)
    assert action["logs"] == str(archive.parent / "console log")
    bundle = Path(action["bundle"])
    assert list(bundle.parent.iterdir()) == [bundle]


@pytest.mark.parametrize("command", ["verify", "console"])
def test_enrolled_card_selects_the_system_boot_artifacts_in_the_archive(
    archive: Path, command: str
) -> None:
    cid = "0123456789abcdef0123456789abcdef"
    console_action = ["--exec", "id"] if command == "console" else []

    unavailable = _launch(archive, command, "opal", "--card", cid, *console_action)
    assert unavailable.returncode == 2
    assert "opal has no system microSD boot in this archive" in unavailable.stderr
    assert not (archive / "runtime data/runtime/archive-bundles").exists()

    result = _launch(archive, command, "jade", "--card", cid, *console_action)
    assert result.returncode == 23, (result.stdout, result.stderr)
    action = _record(result)
    assert action["target"] == "jade"
    assert action["profile"] == "microsd-uboot"
    assert action["card_cid"] == cid
    assert action["verify_only"] == (command == "verify")
    assert action["exec_command"] == ("id" if command == "console" else None)
    assert (Path(action["bundle"]) / "ramboot.bin").read_bytes() == b"Jade microSD Stage0"


def _add_windows_recipe(archive: Path, target: str) -> str:
    """Add independently generated Windows metadata, including both shared and object members."""
    catalog_path = archive / "targets.json"
    catalog = json.loads(catalog_path.read_bytes())
    recipe = catalog["targets"][target]["files"]
    runtime = json.loads((archive / recipe["runtime-manifest.json"][0]).read_bytes())
    runtime["usb"] = {"linux_gadget": {"wait_seconds": 3}}
    build = json.loads((archive / recipe["build-manifest.json"][0]).read_bytes())
    contents = {
        "runtime-manifest.json": json.dumps(runtime).encode(),
        "common/windows/user.ps1": b"synthetic user script\n",
        "common/windows/acl.ps1": b"synthetic ACL script\n",
        "common/windows/devices.ps1": b"synthetic device script\n",
    }
    tools = {
        "ssh": "tools/openssh/ssh.exe",
        "keygen": "tools/openssh/ssh-keygen.exe",
        "keyscan": "tools/openssh/ssh-keyscan.exe",
        "driver": "tools/driver/wdi-simple.exe",
        "loader": "tools/spd_dump.exe",
    }
    native = {name: f"synthetic {role}\n".encode() for role, name in tools.items()}
    contents.update(native)
    contents["windows-host.json"] = json.dumps(
        {"host_tools": tools, "sha256": {name: _digest(data) for name, data in native.items()}}
    ).encode()
    for relative, data in contents.items():
        if relative.startswith(("common/windows/", "tools/openssh/")):
            output = archive / relative
            output.parent.mkdir(parents=True, exist_ok=True)
            output.write_bytes(data)
            recipe[relative] = [relative]
        else:
            recipe[relative] = [_write_object(archive, data)]
        build["files"][relative] = {"size": len(data), "sha256": _digest(data), "mode": 420}
    recipe["build-manifest.json"] = [_write_object(archive, json.dumps(build).encode())]
    catalog_path.write_text(json.dumps(catalog), encoding="utf-8")

    serial = _digest(bytes.fromhex("ab" * 32))[:32]
    directory = _session_root(archive, target) / serial
    binding = endpoint_session(directory)
    binding.update(
        target=target,
        usb_serial=serial,
        generation="cd" * 32,
        device_identity="ef" * 32,
        image=str(directory / "image.bin"),
    )
    (directory / "session.json").write_text(json.dumps(binding), encoding="utf-8")
    return serial


@pytest.mark.parametrize("native_change", [None, "changed-shared-tool", "mixed-driver-object"])
def test_windows_auto_verify_admits_native_recipe_before_dispatch(
    archive: Path, native_change: str | None
) -> None:
    serial = _add_windows_recipe(archive, "opal")
    catalog_path = archive / "targets.json"
    catalog = json.loads(catalog_path.read_bytes())
    jade = catalog["targets"]["jade"]["files"]
    (archive / jade["ramboot.bin"][0]).unlink()
    if native_change == "changed-shared-tool":
        (archive / "tools/openssh/ssh.exe").write_bytes(b"another SSH\n")
    elif native_change == "mixed-driver-object":
        opal = catalog["targets"]["opal"]["files"]
        opal["tools/driver/wdi-simple.exe"] = [_write_object(archive, b"other native driver\n")]
        catalog_path.write_text(json.dumps(catalog), encoding="utf-8")

    result = _launch(archive, "verify", windows=True, connected=(serial,))

    bundles = archive / "runtime data/runtime/archive-bundles"
    if native_change is None:
        assert result.returncode == 23, (result.stdout, result.stderr)
        action = _record(result)
        assert action["target"] == "opal"
        assert action["selected_usb"] == serial
        assert action["verify_only"] is True
        assert list(bundles.iterdir()) == [Path(action["bundle"])]
    else:
        assert result.returncode == 1
        damaged = (
            "tools/openssh/ssh.exe"
            if native_change == "changed-shared-tool"
            else "tools/driver/wdi-simple.exe"
        )
        assert f"{damaged} SHA256 or size differs from the build manifest" in result.stderr
        assert "RUNTIME ACTION" not in result.stdout
        assert not bundles.exists()


def test_menu_selects_one_model_and_uses_its_exact_bundle_and_runtime_status(
    archive: Path,
) -> None:
    result = _launch(archive, terminal="unknown model\n2\n1\n")

    assert result.returncode == 23, (result.stdout, result.stderr)
    assert "1. Jade Phone (jade)" in result.stdout
    assert "2. Opal Phone (opal)" in result.stdout
    assert "Enter a model number or its target ID." in result.stdout
    assert "microSD" not in result.stdout
    action = _record(result)
    assert action["target"] == "opal"
    bundle = Path(action["bundle"])
    managed = archive / "runtime data"
    assert bundle.is_relative_to(managed)
    assert list(bundle.parent.iterdir()) == [bundle]
    assert (bundle / "ramboot.bin").read_bytes() == b"Opal shared"
    assert (bundle / "SHA256SUMS").read_bytes() == b"original checksum list\n"
    assert (bundle / "tools/phone-helper").stat().st_mode & 0o111 == 0o111
    data = Path(action["data"])
    assert data.is_relative_to(managed)
    assert data.name == "opal"
    assert action["logs"] == str(data / "logs")

    next_result = _launch(archive, "verify", "opal")

    assert next_result.returncode == 23, (next_result.stdout, next_result.stderr)
    next_action = _record(next_result)
    assert next_action["verify_only"] is True
    assert next_action["data"] == action["data"]
    assert next_action["bundle"] == action["bundle"]


def test_menu_and_command_select_same_ram_request(archive: Path) -> None:
    command = _launch(archive, "run", "opal")
    menu = _launch(archive, terminal="2\n1\n")

    assert command.returncode == menu.returncode == 23
    assert "Start in RAM without phone data" not in menu.stdout
    assert _record(menu) == _record(command)
    assert _record(command)["requested_profile"] is None


def test_explicit_console_uses_cwd_relative_runtime_overrides_without_reading_menu(
    archive: Path,
) -> None:
    result = _launch(
        archive,
        "console",
        "jade",
        "--exec=printf 'x --target opal y'",
        "--allow-other-build",
        "--data-root",
        "alternate state",
        "--log-root",
        "alternate logs",
    )

    assert result.returncode == 23, (result.stdout, result.stderr)
    assert "Phone model:" not in result.stdout
    action = _record(result)
    assert action["target"] == "jade"
    assert action["data"] == str(archive.parent / "alternate state")
    assert action["logs"] == str(archive.parent / "alternate logs")
    assert action["exec_command"] == "printf 'x --target opal y'"
    assert action["allow_other_build"] is True


@pytest.mark.parametrize(("direction", "choice"), [("upload", "7"), ("pull", "8")])
@pytest.mark.parametrize(
    "menu_profile",
    [
        pytest.param(("opal", "2", "", None), id="ram-only-model"),
        pytest.param(("jade", "1", "1\n", None), id="ram-on-card-capable-model"),
        pytest.param(("jade", "1", "2\n", "microsd-uboot"), id="microsd-system"),
    ],
)
def test_archive_menu_and_explicit_console_route_the_same_file_transfer(
    archive: Path,
    direction: str,
    choice: str,
    menu_profile: tuple[str, str, str, str | None],
) -> None:
    target, selection, system, profile = menu_profile
    local = "Папка & file.bin"
    remote = "/phone/file.bin"
    operands = [local, remote] if direction == "upload" else [remote, local]

    profile_args = ["--profile", profile] if profile is not None else []
    explicit = _launch(archive, "console", target, *profile_args, f"--{direction}", *operands)
    menu = _launch(archive, terminal=f"{selection}\n{choice}\n{system}{local}\n{remote}\n")

    assert explicit.returncode == menu.returncode == 23
    action = _record(menu)
    assert action == _record(explicit)
    assert action["target"] == target
    assert action["profile"] == profile
    assert action["transfer"] == {"direction": direction, "local": local, "remote": remote}


def test_cached_bundle_rejects_changed_shared_host_file(archive: Path) -> None:
    assert _launch(archive, "run", "jade").returncode == 23
    (archive / "tools/phone-helper").write_bytes(b"changed extracted helper")

    result = _launch(archive, "run", "jade")

    assert result.returncode != 23
    assert "Could not prepare or verify the selected runtime" in result.stderr
    assert "RUNTIME ACTION" not in result.stdout


def test_supported_model_menu_does_not_authorize_card_write_without_tty(archive: Path) -> None:
    result = _launch(archive, terminal="1\n2\n")

    assert result.returncode == 1, (result.stdout, result.stderr)
    assert (
        "  1. Start from microSD\n"
        "  2. Install on microSD\n"
        "  3. Update microSD\n"
        "  4. Start in RAM\n"
        "  5. Recover microSD after a failed update\n"
        "  6. Shut down the running microSD system\n"
    ) in result.stdout
    assert "interactive confirmation" in result.stderr
    assert "RUNTIME ACTION" not in result.stdout


def test_card_inspection_materializes_service_image_without_card_assets(archive: Path) -> None:
    catalog = json.loads((archive / "targets.json").read_bytes())
    card_object = catalog["targets"]["jade"]["files"]["card/boot.xz"][0]
    (archive / card_object).unlink()

    result = _launch(archive, "card", "inspect", "jade")

    assert result.returncode == 23, (result.stdout, result.stderr)
    bundle = Path(_record(result)["bundle"])
    assert (bundle / "service/ramboot.bin").read_bytes() == b"service Jade"
    assert not (bundle / "card").exists()


def test_catalog_rejects_missing_service_image_before_opening_menu(archive: Path) -> None:
    path = archive / "targets.json"
    catalog = json.loads(path.read_bytes())
    del catalog["targets"]["jade"]["files"]["service/ramboot.bin"]
    path.write_text(json.dumps(catalog), encoding="utf-8")

    result = _launch(archive, terminal="0\n")

    assert result.returncode == 1
    assert "no service RAM image: jade" in result.stderr
    assert "Select your phone model" not in result.stdout


def test_card_inspection_rejects_changed_service_payload(archive: Path) -> None:
    catalog = json.loads((archive / "targets.json").read_bytes())
    image = catalog["targets"]["jade"]["files"]["service/ramboot.bin"][0]
    (archive / image).write_bytes(b"different service")

    result = _launch(archive, "card", "inspect", "jade")

    assert result.returncode == 1
    assert "Could not prepare or verify the selected runtime" in result.stderr
    assert "RUNTIME ACTION" not in result.stdout


def test_update_and_rollback_reject_removed_card_selectors(archive: Path) -> None:
    cid = "a" * 32
    previous = "123456789abc"
    update = _launch(archive, "card", "update", "jade", "--card", cid)
    warm = _launch(archive, "card", "update", "jade", "--card", cid, "--warm-restart")
    rollback = _launch(archive, "card", "rollback", "jade", "--card", cid, "--build-id", previous)
    assert update.returncode == warm.returncode == rollback.returncode == 2
    assert all("unrecognized arguments" in result.stderr for result in (update, warm, rollback))


def test_card_change_requires_explicit_consent_before_materializing(archive: Path) -> None:
    missing = _launch(archive, "card", "update", "jade")
    malformed = _launch(archive, "card", "rollback", "jade", "--build-id", "old")
    warm_without_cid = _launch(archive, "card", "update", "jade", "--warm-restart")

    assert missing.returncode == malformed.returncode == warm_without_cid.returncode == 2
    assert "card update requires interactive confirmation" in missing.stderr
    assert "12 lowercase hexadecimal digits" in malformed.stderr
    assert "unrecognized arguments: --warm-restart" in warm_without_cid.stderr
    assert not (archive / "runtime data").exists()


def test_scripted_menu_cannot_confirm_install(archive: Path) -> None:
    menu = _launch(archive, terminal="1\n2\nyes\n", action_status=0)
    assert menu.returncode == 1
    assert "interactive confirmation" in menu.stderr
    assert "RUNTIME ACTION" not in menu.stdout


def test_card_start_and_verify_select_stage0_and_leave_default_ram_workflow(archive: Path) -> None:
    menu = _launch(archive, terminal="1\n1\n")
    boot = _launch(archive, "run", "jade", "--profile", "microsd-uboot")
    console = _launch(archive, "console", "jade", "--profile", "microsd-uboot")
    verify = _launch(archive, "verify", "jade", "--profile", "microsd-uboot")
    ram = _launch(archive, "run", "jade")
    explicit_ram = _launch(archive, "run", "jade", "--profile", "default")

    for result in (menu, boot, console, verify, ram, explicit_ram):
        assert result.returncode == 23, (result.stdout, result.stderr)
    assert "Start from microSD" in menu.stdout
    action = _record(menu)
    assert action == _record(boot)
    assert action["profile"] == "microsd-uboot"
    assert _record(console)["bundle"] == action["bundle"]
    assert _record(verify)["bundle"] == action["bundle"]
    assert _record(verify)["verify_only"] is True
    bundle = Path(action["bundle"])
    assert (bundle / "ramboot.bin").read_bytes() == b"Jade microSD Stage0"
    assert not (bundle / "card").exists()
    assert _record(ram)["bundle"] != action["bundle"]
    assert _record(ram)["profile"] is None
    assert _record(explicit_ram)["bundle"] == _record(ram)["bundle"]
    assert _record(explicit_ram)["profile"] is None
    assert (Path(_record(ram)["bundle"]) / "ramboot.bin").read_bytes() == b"Jade shared"
    assert _record(ram)["data"] == action["data"]


def test_console_shutdown_selects_the_archive_system_card_and_rejects_ram_only_targets(
    archive: Path,
) -> None:
    unsupported = _launch(archive, "console", "opal", "--shutdown")
    assert unsupported.returncode == 2
    assert "opal has no system microSD boot" in unsupported.stderr
    assert not (archive / "runtime data").exists()

    shutdown = _launch(archive, "console", "jade", "--shutdown", action_status=0)
    menu = _launch(archive, terminal="1\n6\n\n", action_status=0)

    assert shutdown.returncode == 0, shutdown.stderr
    action = _record(shutdown)
    assert action["target"] == "jade"
    assert action["shutdown"] is True
    assert action["verify_only"] is False
    assert action["profile"] == "microsd-uboot"
    assert (Path(action["bundle"]) / "ramboot.bin").read_bytes() == b"Jade microSD Stage0"
    assert menu.returncode == shutdown.returncode, menu.stderr
    assert "Shut down the running microSD system" in menu.stdout
    assert "Press Enter to close the launcher." in menu.stdout
    assert "Press Enter" not in shutdown.stdout
    assert _record(menu) == action


def test_programmatic_card_boot_preserves_trace_and_runtime_status(
    archive: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    def phone_workflow(
        request: RunRequest, bundle: Path, _data: Path, _logs: Path, **_options: object
    ) -> int:
        assert (bundle / "ramboot.bin").read_bytes() == b"Jade microSD Stage0"
        assert request.loader_trace is True
        return 29

    monkeypatch.setenv("FPLINUX_DATA_DIR", "runtime data")
    monkeypatch.setattr(workflow, "run_phone", phone_workflow)
    request = RunRequest(target="jade", profile="microsd-uboot", loader_trace=True)
    paths = release_catalog.archive_operation_paths(
        archive, release_catalog.load_catalog(archive), request
    )

    assert execute_operation(request, paths) == 29


def test_card_start_rejects_ram_build_recipe_for_the_same_phone(archive: Path) -> None:
    path = archive / "targets.json"
    catalog = json.loads(path.read_bytes())
    board = catalog["targets"]["jade"]
    board["microsd"] = {
        "files": {
            name: parts
            for name, parts in board["files"].items()
            if not name.startswith(("card/", "service/"))
        },
        "executables": board["executables"],
    }
    path.write_text(json.dumps(catalog), encoding="utf-8")

    result = _launch(archive, "run", "jade", "--profile", "microsd-uboot")

    assert result.returncode == 1
    assert "Could not prepare or verify the selected runtime" in result.stderr
    logs = list((archive / "runtime data").rglob("runtime.log"))
    assert len(logs) == 1
    assert "phone model jade and boot profile" in logs[0].read_text()


@pytest.mark.parametrize("member", ["card/boot.xz", "card/apk-state.tar"])
def test_incomplete_card_declaration_is_rejected_before_model_selection(
    archive: Path, member: str
) -> None:
    path = archive / "targets.json"
    catalog = json.loads(path.read_bytes())
    del catalog["targets"]["jade"]["files"][member]
    path.write_text(json.dumps(catalog), encoding="utf-8")

    result = _launch(archive, terminal="0\n")

    assert result.returncode == 1, (result.stdout, result.stderr)
    assert "incomplete card installation files: jade" in result.stderr
    assert "Select your phone model" not in result.stdout
    assert not (archive / "runtime data").exists()


@pytest.mark.parametrize(
    ("target", "profile", "message"),
    [
        ("opal", None, "declares card installation files without microSD boot: opal"),
        ("jade", "microsd", "installed card runtime includes installation files: jade"),
    ],
)
def test_card_files_in_the_wrong_recipe_are_rejected_before_model_selection(
    archive: Path, target: str, profile: str | None, message: str
) -> None:
    path = archive / "targets.json"
    catalog = json.loads(path.read_bytes())
    board = catalog["targets"][target]
    recipe = board if profile is None else board[profile]
    recipe["files"]["card/apks/extra.apk"] = [_write_object(archive, b"extra APK")]
    path.write_text(json.dumps(catalog), encoding="utf-8")

    result = _launch(archive, terminal="0\n")

    assert result.returncode == 1, (result.stdout, result.stderr)
    assert message in result.stderr
    assert "Select your phone model" not in result.stdout
    assert not (archive / "runtime data").exists()


def test_explicit_card_commands_require_a_supported_model_and_install_consent(
    archive: Path,
) -> None:
    missing = _launch(archive, "card", "install", "jade")
    unsupported = _launch(archive, "card", "inspect", "opal")

    assert missing.returncode == 2
    assert "requires interactive confirmation" in missing.stderr
    assert unsupported.returncode == 2
    assert "invalid choice" in unsupported.stderr
    assert not (archive / "runtime data").exists()

    inspected = _launch(archive, "card", "inspect", "jade")
    assert inspected.returncode == 23
    assert "SD card: 6 MiB" in inspected.stderr
    installed = _launch(archive, "card", "install", "jade", "--erase-card", "a" * 32)
    assert installed.returncode == 2
    assert "unrecognized arguments: --erase-card" in installed.stderr


def test_card_inspect_materializes_ram_without_the_system_card_objects(archive: Path) -> None:
    catalog = json.loads((archive / "targets.json").read_bytes())
    files = catalog["targets"]["jade"]["files"]
    for relative, parts in files.items():
        if relative.startswith("card/"):
            for part in parts:
                path = archive / part
                path.unlink()

    inspected = _launch(archive, "card", "inspect", "jade")

    assert inspected.returncode == 23, (inspected.stdout, inspected.stderr)
    assert "SD card: 6 MiB" in inspected.stderr
    action = _record(inspected)
    bundle = Path(action["bundle"])
    assert action["target"] == "jade"
    assert action["profile"] is None
    assert (bundle / "ramboot.bin").read_bytes() == b"Jade shared"
    manifest = (archive / files["build-manifest.json"][0]).read_bytes()
    assert (bundle / "build-manifest.json").read_bytes() == manifest
    assert not (bundle / "card").exists()


def test_prepare_passes_phone_data_options_to_the_selected_model(archive: Path) -> None:
    result = _launch(
        archive,
        "prepare",
        "--target",
        "opal",
        "--phone-data",
        "phone originals",
        "--replace",
        "--loader-trace",
    )

    assert result.returncode == 23, (result.stdout, result.stderr)
    action = _record(result)
    assert action["target"] == "opal"
    assert action["request_kind"] == "PrepareRequest"
    assert action["replace"] is True
    assert action["loader_trace"] is True
    assert action["phone_data"] == str(archive.parent / "phone originals")
    assert "from_dump" not in action
    assert "events" not in action


@pytest.mark.parametrize(
    ("arguments", "terminal", "status", "output"),
    [
        (("--help",), "", 0, "connect to its USB session"),
        (("run", "--help"), "", 0, "--profile NAME"),
        (("nand", "identify", "--help"), "", 0, "--target MODEL"),
        (("run", "other"), "", 2, "invalid choice: 'other'"),
        (("run", "jade", "--target", "opal"), "", 2, "unrecognized arguments: --target opal"),
        (("run", "jade", "--boot", "microsd"), "", 2, "unrecognized arguments: --boot microsd"),
        (("run", "jade", "--profile", "unknown"), "", 2, "invalid choice: 'unknown'"),
        (
            ("console", "jade", "--shutdown", "--profile", "default"),
            "",
            2,
            "--shutdown requires the microsd-uboot profile",
        ),
        (
            ("run", "opal", "--profile", "microsd-uboot"),
            "",
            2,
            "opal has no system microSD boot",
        ),
        (
            ("run", "jade", "--profile", "microsd-uboot", "--from-dump", "backup.bin"),
            "",
            2,
            "unrecognized arguments: --from-dump",
        ),
        (
            ("verify", "--profile", "microsd-uboot", "--phone-data", "another-phone"),
            "",
            2,
            "uses the phone data already on the card",
        ),
        (
            ("console", "--allow-other-build", "--phone-data", "another-phone"),
            "",
            2,
            "--allow-other-build cannot be combined",
        ),
        (("prepare",), "", 2, "--target"),
        ((), "0\n", 0, "0. Exit"),
        ((), "", 2, "No model selected"),
    ],
)
def test_help_invalid_model_and_cancel_leave_managed_data_untouched(
    archive: Path, arguments: tuple[str, ...], terminal: str, status: int, output: str
) -> None:
    result = _launch(archive, *arguments, terminal=terminal)

    assert result.returncode == status, (result.stdout, result.stderr)
    assert output in result.stdout + result.stderr
    assert "RUNTIME ACTION" not in result.stdout
    assert not (archive / "runtime data").exists()


def test_wrong_archive_bytes_fail_before_dispatch_and_restored_input_can_retry(
    archive: Path,
) -> None:
    broken_part = archive / "objects" / _digest(b" shared")
    broken_part.write_bytes(b" wrong!")

    result = _launch(archive, "run", "opal")

    assert result.returncode == 1, (result.stdout, result.stderr)
    assert "Could not prepare or verify the selected runtime" in result.stderr
    assert "SHA256" not in result.stderr
    logs = list((archive / "runtime data").rglob("runtime.log"))
    assert len(logs) == 1
    assert "ramboot.bin SHA256 or size differs from the build manifest" in logs[0].read_text()
    assert "RUNTIME ACTION" not in result.stdout
    assert not list((archive / "runtime data/runtime/archive-bundles").iterdir())

    broken_part.write_bytes(b" shared")
    retry = _launch(archive, "run", "opal")

    assert retry.returncode == 23, (retry.stdout, retry.stderr)
    assert (Path(_record(retry)["bundle"]) / "ramboot.bin").read_bytes() == b"Opal shared"


def test_windows_stream_name_is_rejected_before_materializing_archive_members(
    archive: Path,
) -> None:
    path = archive / "targets.json"
    catalog = json.loads(path.read_bytes())
    catalog["targets"]["opal"]["files"]["tools/phone-helper"] = ["tools/phone-helper:other"]
    path.write_text(json.dumps(catalog), encoding="utf-8")

    result = _launch(archive, "run", "opal")

    assert result.returncode == 1, (result.stdout, result.stderr)
    assert "must be a portable relative path: tools/phone-helper:other" in result.stderr
    assert not (archive / "runtime data").exists()
