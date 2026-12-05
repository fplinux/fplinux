# SPDX-License-Identifier: GPL-2.0-only
"""Settings host checks with controlled UI, session, timer and language-store boundaries."""

from __future__ import annotations

import gettext
import os
import platform
import re
from pathlib import Path
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c, session_wire_sources
from tests.gettext_support import gettext_link_flags
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator


@pytest.fixture(scope="module")
def settings_app(tmp_path_factory: pytest.TempPathFactory) -> Iterator[Path]:
    """Link the whole application and multi-tap loader as separate objects."""
    aport = ROOT / "alpine/aports/fplinux-settings"
    with c_build_directory(tmp_path_factory, "settings-app") as directory:
        flags = [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-I",
            str(ROOT / "tests/host_tool/gui/settings/settings-boundary"),
            "-I",
            str(ROOT / "include"),
            "-I",
            str(ROOT / "include/fplinux"),
            "-I",
            str(aport),
        ]
        app_object = directory / "settings-app.o"
        compile_c(
            app_object,
            [*flags, "-Dmain=fplinux_settings_main", "-c", str(aport / "fplinux-settings.c")],
            name="compile whole Settings application",
        )
        executable = directory / "settings-app"
        json_flags = run_process(
            ["pkg-config", "--cflags", "--libs", "json-c"],
            name="resolve session protocol dependency",
            timeout=10,
            check=True,
        )
        compile_c(
            executable,
            [
                *flags,
                str(ROOT / "tests/host_tool/gui/settings/settings_app.c"),
                str(aport / "settings-core.c"),
                str(aport / "settings-ssh.c"),
                str(ROOT / "lib/fplinux-shared/fplinux-settings-values.c"),
                str(ROOT / "lib/fplinux-shared/fplinux-system-info.c"),
                str(ROOT / "lib/fplinux/fplinux-files-browse.c"),
                str(ROOT / "lib/fplinux/fplinux-multitap.c"),
                str(ROOT / "lib/fplinux/fplinux-ui-session.c"),
                *session_wire_sources(),
                str(ROOT / "lib/fplinux/fplinux-utf8.c"),
                str(ROOT / "lib/fplinux-shared/fplinux-cli.c"),
                str(ROOT / "lib/fplinux/fplinux-ui-profile.c"),
                str(app_object),
                "-Wl,--wrap=fopen",
                *json_flags.stdout.split(),
                "-ltinycbor",
                *gettext_link_flags(),
            ],
            name="link Settings application harness",
        )
        yield executable


@pytest.mark.parametrize(
    ("profile", "logo"),
    [
        (0, "mark-{theme}-32.png"),
        (1, "mark-{theme}-32.png"),
        (2, "lockup-{theme}-160.png"),
        (3, "lockup-{theme}-200.png"),
        (4, "lockup-{theme}-200.png"),
    ],
)
@pytest.mark.parametrize("theme", ["light", "dark"])
def test_settings_about_shows_runtime_identity_and_profile_logo_then_returns(
    settings_app: Path, profile: int, logo: str, theme: str
) -> None:
    """Whole-app callbacks use the public form/image API and native host facts."""
    result = run_process(
        [
            str(settings_app),
            "about",
            str(profile),
            theme,
            f"/usr/share/fplinux/brand/{logo.format(theme=theme)}",
        ],
        name=f"Settings About for profile {profile} and {theme} theme",
        timeout=10,
        check=True,
    )
    assert_about_runtime_facts(result.stdout, "about")
    assert result.stderr == ""


def assert_about_runtime_facts(output: str, scenario: str) -> None:
    """Compare displayed facts with independent host interfaces, without fixed versions."""
    lines = output.splitlines()
    assert lines[-1] == f"settings-app: {scenario} passed"
    facts = dict(line.split(": ", 1) for line in lines[:-1])
    system = platform.freedesktop_os_release()
    version = system.get("VERSION") or system.get("VERSION_ID")
    assert facts["System"] == system["NAME"] + (f" {version}" if version else "")
    if system.get("BUILD_ID"):
        assert facts["Build"] == system["BUILD_ID"]
    else:
        assert "Build" not in facts
    assert facts["Kernel"] == platform.release()
    alpine_release = Path("/etc/alpine-release")
    if alpine_release.exists():
        assert facts["Alpine Linux"] == alpine_release.read_text().splitlines()[0]
    else:
        assert "Alpine Linux" not in facts
    memory = re.fullmatch(
        r"([0-9]+\.[0-9]) / ([0-9]+\.[0-9])\N{NO-BREAK SPACE}MiB", facts["Free memory"]
    )
    assert memory is not None
    available, total = map(float, memory.groups())
    assert 0 <= available <= total
    total_line = next(
        line
        for line in Path("/proc/meminfo").read_text().splitlines()
        if line.startswith("MemTotal:")
    )
    total_kib = int(total_line.split()[1])
    assert total == float(f"{total_kib / 1024:.1f}")


def test_settings_about_displays_build_id_separately_from_system_version(
    settings_app: Path, tmp_path: Path
) -> None:
    """The whole About form displays the stamped release ID through the file reader."""
    os_release = tmp_path / "os-release"
    os_release.write_text('NAME=FPLinux\nVERSION_ID=1.0.0\nBUILD_ID="012345abcdef"\n')
    environment = os.environ.copy()
    environment["FPLINUX_TEST_OS_RELEASE"] = str(os_release)
    result = run_process(
        [
            str(settings_app),
            "about",
            "0",
            "light",
            "/usr/share/fplinux/brand/mark-light-32.png",
        ],
        name="Settings About with a stamped build ID",
        timeout=10,
        env=environment,
        check=True,
    )
    facts = dict(line.split(": ", 1) for line in result.stdout.splitlines()[:-1])
    assert facts["System"] == "FPLinux 1.0.0"
    assert facts["Build"] == "012345abcdef"


def test_settings_about_keeps_runtime_facts_and_back_when_logo_is_missing(
    settings_app: Path,
) -> None:
    logo = "/usr/share/fplinux/brand/mark-light-32.png"
    result = run_process(
        [str(settings_app), "about-missing-logo", "0", "light", logo],
        name="Settings About without an installed logo",
        timeout=10,
        check=True,
    )
    assert_about_runtime_facts(result.stdout, "about-missing-logo")
    assert result.stderr.startswith(f"fplinux-settings: {logo}: ")


@pytest.mark.parametrize(
    ("model_bytes", "expected_model"),
    [
        (b"Example Phone 42\0", "Example Phone 42"),
        (None, None),
        (b"", None),
    ],
    ids=["present", "missing", "empty"],
)
def test_settings_about_shows_only_a_nonempty_device_tree_model(
    settings_app: Path,
    tmp_path: Path,
    model_bytes: bytes | None,
    expected_model: str | None,
) -> None:
    environment = os.environ.copy()
    environment.pop("FPLINUX_TEST_DEVICE_TREE_MODEL", None)
    scenario = "about-model" if expected_model else "about-model-absent"
    if model_bytes is not None:
        model_path = tmp_path / "device-tree-model"
        model_path.write_bytes(model_bytes)
        environment["FPLINUX_TEST_DEVICE_TREE_MODEL"] = str(model_path)
    result = run_process(
        [
            str(settings_app),
            scenario,
            "0",
            "light",
            "/usr/share/fplinux/brand/mark-light-32.png",
        ],
        name=f"Settings About with {expected_model or 'no device-tree model'}",
        timeout=10,
        env=environment,
        check=True,
    )
    facts = dict(line.split(": ", 1) for line in result.stdout.splitlines()[:-1])
    if expected_model:
        assert facts["Model"] == expected_model
    else:
        assert "Model" not in facts


def test_settings_russian_catalogue_translates_about_labels(tmp_path: Path) -> None:
    """The compiled installed catalogue supplies the About page's Russian labels."""
    catalogue = tmp_path / "ru.mo"
    run_process(
        [
            "msgfmt",
            "--check",
            "--output-file",
            str(catalogue),
            str(ROOT / "alpine/aports/fplinux-settings/ru.po"),
        ],
        name="compile Settings Russian catalogue",
        timeout=30,
        check=True,
    )
    with catalogue.open("rb") as file:
        russian = gettext.GNUTranslations(file)
    assert russian.gettext("About") == "О системе"  # noqa: RUF001 -- intentional Russian preposition.
    assert russian.gettext("System") == "Система"
    assert russian.gettext("Build") == "Сборка"
    assert russian.gettext("Model") == "Модель"
    assert russian.gettext("Kernel") == "Ядро"
    assert russian.gettext("Free memory") == "Свободная память"
    assert russian.gettext("%s / %s\N{NO-BREAK SPACE}MiB") == "%s / %s\N{NO-BREAK SPACE}МиБ"


@pytest.mark.parametrize(
    "scenario",
    [
        "errors",
        "date-save-success",
        "date-save-editing",
        "date-save-failed",
        "date-save-partial",
        "date-save-not-foreground",
        "date-close",
        "activation-navigation",
        "activation-date-draft",
        "activation-date-pending-success",
        "activation-date-pending-failed",
        "activation-date-pending-changed",
        "activation-choice-theme-success",
        "activation-choice-theme-failed",
        "activation-choice-locale-success",
        "activation-choice-locale-failed",
        "preview-failure",
        "cancel",
        "save",
        "input",
        "automatic-sleep",
        "theme-save-failed",
        "locale-save-failed",
        "theme-applied",
        "locale-applied",
        "theme-failed",
        "locale-failed",
        "brightness-retry-current",
        "sound-speaker",
        "sound-headphones",
        "save-failed-no-space",
        "save-failed-read-only",
        "save-failed-published",
        "theme-warning-cancel",
        "locale-warning-cancel",
        "theme-visibility-recovery",
        "locale-visibility-recovery",
    ],
)
def test_settings_callbacks_preserve_visible_values_and_setting_requests(
    settings_app: Path, scenario: str
) -> None:
    """Application callbacks produce labels, gauge state and session requests."""
    result = run_process(
        [str(settings_app), scenario], name=f"run Settings {scenario}", timeout=10, check=True
    )
    assert result.stdout == f"settings-app: {scenario} passed\n"


@pytest.mark.parametrize("finish", ["save", "cancel"])
def test_settings_background_discards_brightness_preview_before_resume(
    settings_app: Path, finish: str
) -> None:
    """A retained task returns to the stored gauge and cannot save a stale preview."""
    scenario = f"preview-background-{finish}"
    result = run_process(
        [str(settings_app), scenario], name=f"run Settings {scenario}", timeout=10, check=True
    )
    assert result.stdout == f"settings-app: {scenario} passed\n"
    assert result.stderr == ""


def test_settings_visibility_only_preserves_foreground_brightness_preview(
    settings_app: Path,
) -> None:
    """Temporary hiding changes visibility without ending the foreground edit."""
    result = run_process(
        [str(settings_app), "preview-hidden"],
        name="run Settings hidden foreground preview",
        timeout=10,
        check=True,
    )
    assert result.stdout == "settings-app: preview-hidden passed\n"
    assert result.stderr == ""


def test_settings_ssh_reports_listener_state_and_imports_a_public_key(
    settings_app: Path, tmp_path: Path
) -> None:
    files = tmp_path / "Files"
    files.mkdir()
    valid = files / "id_ed25519.pub"
    valid.write_bytes(
        b"ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA "
        + b"c" * 300
        + b"\r\n"
    )
    invalid = files / "two-lines.pub"
    invalid.write_bytes(valid.read_bytes() + valid.read_bytes())
    result = run_process(
        [str(settings_app), "ssh-access", str(valid), str(invalid)],
        name="Settings SSH listener and public-key import",
        timeout=10,
        env={**os.environ, "HOME": str(tmp_path)},
        check=True,
    )
    assert result.stdout == "settings-app: ssh-access passed\n"
    assert result.stderr == ""


def test_settings_ssh_submits_masked_password_field_and_discards_hidden_draft(
    settings_app: Path,
) -> None:
    result = run_process(
        [str(settings_app), "ssh-password"],
        name="Settings SSH password enrollment and task visibility",
        timeout=10,
        check=True,
    )
    assert result.stdout == "settings-app: ssh-password passed\n"
    assert result.stderr == ""


@pytest.mark.parametrize("setting", ["theme", "locale"])
@pytest.mark.parametrize("outcome", ["applied", "failed", "save-failed"])
def test_settings_pending_visual_choice_holds_back_until_reply_finishes(
    settings_app: Path, setting: str, outcome: str
) -> None:
    """Queued Back keys cannot depart a selector while its visual change is pending."""
    scenario = f"{setting}-pending-back-{outcome}"
    result = run_process(
        [str(settings_app), scenario], name=f"run Settings {scenario}", timeout=10, check=True
    )
    assert result.stdout == f"settings-app: {scenario} passed\n"
    if outcome == "applied":
        assert result.stderr == ""
    else:
        expected = rf"fplinux-settings: setting [1-9]\d* failed: {outcome}\n"
        assert re.fullmatch(expected, result.stderr)


@pytest.mark.parametrize("arguments", [["-h"], ["--help"], ["--unknown", "--help"]])
def test_settings_help_precedes_arguments_and_resource_access(
    settings_app: Path, arguments: list[str]
) -> None:
    result = run_process([str(settings_app), "cli", *arguments], name="Settings help", timeout=10)
    assert result.returncode == 0
    assert "Usage: fplinux-settings" in result.stdout
    assert result.stderr == ""


@pytest.mark.parametrize("argument", ["--unknown", "unexpected"])
def test_settings_rejects_arguments_before_resource_access(
    settings_app: Path, argument: str
) -> None:
    result = run_process(
        [str(settings_app), "cli", argument], name="Settings arguments", timeout=10
    )
    assert result.returncode == 2
    assert result.stdout == ""
    assert "fplinux-settings:" in result.stderr
