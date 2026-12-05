# SPDX-License-Identifier: GPL-2.0-only
"""Host component tests for language definitions and the shared reader."""

from __future__ import annotations

import sys
from typing import TYPE_CHECKING

import cbor2
import pytest

from tests import ROOT
from tests.c_harness import compile_c
from tests.gettext_support import gettext_link_flags
from tests.host_tool.language_fixtures import LANGUAGE_SOURCES, build_language
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


C_LANGUAGE = ROOT / "lib/fplinux/fplinux-language.c"
C_UTF8 = ROOT / "lib/fplinux/fplinux-utf8.c"
C_FLAGS = ["-std=c11", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'include/fplinux'}"]


@pytest.fixture(scope="module")
def language_reader(tmp_path_factory: pytest.TempPathFactory) -> Path:
    executable = tmp_path_factory.mktemp("language-reader") / "language-reader"
    compile_c(
        executable,
        [
            *C_FLAGS,
            str(ROOT / "tests/host_tool/gui/system/fplinux-language.c"),
            str(C_LANGUAGE),
            str(C_UTF8),
            "-ltinycbor",
        ],
        name="compile language reader harness",
    )
    return executable


def test_language_reader_loads_installed_and_input_only_languages(
    language_reader: Path, installed_languages: Path, tmp_path: Path
) -> None:
    source = tmp_path / "metadata"
    source.write_text(
        "# A comment\n"
        "\n"
        "name=Back\\\\slash=x\n"
        "future.key=ignored\n"
        "input=yes\n"
        "input.indicator.sentence=Ab\n"
        "input.indicator.lower=ab\n"
        "input.indicator.upper=AB\n"
        "multitap.0= 0\n"
        "multitap.2=ß€😀2\n"
        "#multitap.3=commented out\n"
        "weekday.7=out of range\n"
        "month.01=leading zero\n",
        encoding="utf-8",
    )
    build_language(source, tmp_path / "xx")
    records = tmp_path / "list"
    records.mkdir()
    for code, name in [("ru", "Ru"), ("en", "En"), ("kab", "Kab"), ("EN", "Invalid code")]:
        (records / code).write_bytes(cbor2.dumps({"name": name}))
    (records / "toolong").write_bytes(cbor2.dumps({"name": "Invalid code"}))
    (records / "zz").write_bytes(cbor2.dumps({"input": True}))
    (records / "de").mkdir()
    result = run_process(
        [str(language_reader), str(installed_languages), str(tmp_path), str(records)],
        name="read installed and input-only languages and verify code listing",
        timeout=10,
        check=True,
    )
    assert result.stdout == "fplinux-language: OK\n"


SYSTEM = {
    "name": "Testish",
    "system": True,
    "lang": "tt_TT.UTF-8",
    "decimal": ",",
    "date.long": "{weekday} {day} {month.genitive}",
    "date.short": "{dd}-{mm}-{yyyy}",
    "weekday": ["Weekday"] * 7,
    "month": ["Month"] * 12,
    "month.genitive": ["Month in genitive"] * 12,
}


@pytest.mark.parametrize(
    "record",
    [
        pytest.param(b"name=Legacy\n", id="old-text"),
        pytest.param(b"\xa2\x64name\x61A\x64name\x61B", id="duplicate-key"),
        pytest.param(b"\xbf\x64name\x61A\xff", id="indefinite-map"),
        pytest.param(b"\xa1\x64name\x61A\x00", id="trailing-bytes"),
        pytest.param(b"\xa1\x64name\x61", id="truncated"),
        pytest.param(b"\xa1\x64name\x61\xff", id="invalid-utf8"),
        pytest.param(b"\xa1\x64name\x61\x00", id="embedded-nul"),
        pytest.param(b"\xa1\x64name\x7f\x61A\xff", id="indefinite-text"),
        pytest.param(b"\x00" * 4097, id="oversized-record"),
        pytest.param(cbor2.dumps(["Test"]), id="not-a-map"),
        pytest.param(cbor2.dumps({"input": False}), id="missing-name"),
        pytest.param(cbor2.dumps({"name": ""}), id="empty-name"),
        pytest.param(cbor2.dumps({"name": "é" * 32}), id="oversized-text-in-bytes"),
        pytest.param(cbor2.dumps({"name": "A\u0085B"}), id="control-character"),
        pytest.param(cbor2.dumps({"name": b"Name"}), id="byte-string"),
        pytest.param(cbor2.dumps({"name": "A", "other": True}), id="unknown-field"),
        pytest.param(cbor2.dumps({"name": "A", "input": "yes"}), id="untyped-flag"),
        pytest.param(cbor2.dumps({"name": "A", "input": True}), id="missing-indicators"),
        pytest.param(
            cbor2.dumps({"name": "A", "input.indicator": ["Abc", "abc"]}), id="short-array"
        ),
        pytest.param(cbor2.dumps({"name": "A", "decimal": ";"}), id="invalid-decimal"),
    ],
)
def test_language_reader_rejects_malformed_installed_records(
    language_reader: Path, tmp_path: Path, record: bytes
) -> None:
    (tmp_path / "zz").write_bytes(record)
    run_process(
        [str(language_reader), "invalid", str(tmp_path)],
        name="reject malformed language record and clear the result",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    ("field", "value"),
    [
        ("month", ["Month"] * 11),
        ("weekday", ["Weekday"] * 6 + [""]),
        ("decimal", ""),
        ("lang", ""),
        ("lang", "tt TT"),
        ("date.long", "{year}"),
        ("date.short", "{dd}}"),
        ("date.short", "{dd"),
    ],
)
def test_language_reader_rejects_invalid_system_formats(
    language_reader: Path, tmp_path: Path, field: str, value: object
) -> None:
    (tmp_path / "zz").write_bytes(cbor2.dumps({**SYSTEM, field: value}))
    run_process(
        [str(language_reader), "invalid", str(tmp_path)],
        name=f"reject invalid system language format {field}",
        timeout=10,
        check=True,
    )


def test_language_build_rejects_repeated_source_fields(tmp_path: Path) -> None:
    source = tmp_path / "source"
    output = tmp_path / "record"
    source.write_text("name=First\nname=Second\n", encoding="utf-8")
    result = run_process(
        [sys.executable, str(LANGUAGE_SOURCES / "build-language.py"), str(source), str(output)],
        name="compile translator input with a repeated name",
        timeout=10,
    )
    assert result.returncode == 1
    assert f"{source}:2: repeated field name" in result.stderr
    assert not output.exists()


def test_contextual_gettext_translates_and_keeps_plain_english_fallback(tmp_path: Path) -> None:
    """The shipped catalogue distinguishes meanings and falls back without a matching context."""
    executable = tmp_path / "gettext-context"
    catalogue = tmp_path / "ru/LC_MESSAGES/gettext-context.mo"
    catalogue.parent.mkdir(parents=True)
    run_process(
        [
            "msgfmt",
            "--check",
            "--output-file",
            str(catalogue),
            str(ROOT / "alpine/aports/fplinux-example-apidemo/ru.po"),
        ],
        name="compile catalogue with contextual translations",
        timeout=10,
        check=True,
    )
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{ROOT / 'include/fplinux'}",
            str(ROOT / "tests/host_tool/gui/system/gettext-context.c"),
            *gettext_link_flags(),
        ],
        name="compile contextual gettext consumer",
    )
    for locale, expected_lines in [
        ("ru_RU.UTF-8", ["Стереть", "Ясно", "Clear", "Стереть"]),
        ("en_US.UTF-8", ["Clear", "Clear", "Clear", "Clear"]),
    ]:
        result = run_process(
            [str(executable), str(tmp_path)],
            name=f"translate contextual words with {locale} fallback",
            env={"LC_ALL": locale},
            timeout=10,
            check=True,
        )
        assert result.stdout == "\n".join(expected_lines) + "\n"


@pytest.mark.parametrize(
    "package",
    ["fplinux-clocks", "fplinux-files", "fplinux-launcher", "fplinux-mre", "fplinux-settings"],
)
def test_refreshing_application_catalogue_preserves_complete_russian_messages(
    tmp_path: Path, package: str
) -> None:
    """The real gettext extraction/merge/compile workflow retains current translations."""
    aport = ROOT / "alpine/aports" / package
    template = tmp_path / "messages.pot"
    merged = tmp_path / "ru.po"
    run_process(
        [
            "xgettext",
            "--from-code=UTF-8",
            "--language=C",
            "--keyword=_",
            "--keyword=N_",
            "--keyword=NC_:1c,2",
            "--output",
            str(template),
            *(str(path) for path in sorted(aport.rglob("*.c"))),
        ],
        name=f"extract current {package} messages",
        timeout=10,
        check=True,
    )
    run_process(
        [
            "msgmerge",
            "--no-fuzzy-matching",
            "--output-file",
            str(merged),
            str(aport / "ru.po"),
            str(template),
        ],
        name=f"refresh {package} Russian messages in scratch",
        timeout=10,
        check=True,
    )
    result = run_process(
        [
            "msgfmt",
            "--check",
            "--statistics",
            "--output-file",
            str(tmp_path / "ru.mo"),
            str(merged),
        ],
        name=f"compile refreshed {package} Russian catalogue",
        env={"LC_ALL": "C"},
        timeout=10,
        check=True,
    )
    assert "untranslated" not in result.stderr, result.stderr
    assert "fuzzy" not in result.stderr, result.stderr
