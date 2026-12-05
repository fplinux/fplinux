# SPDX-License-Identifier: GPL-2.0-only
"""Host component test for the shared C11 numeric-keypad multi-tap core."""

from __future__ import annotations

import shutil
from typing import TYPE_CHECKING

import cbor2
import pytest

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path

CORE = ROOT / "lib/fplinux/fplinux-multitap.c"
LANGUAGE = ROOT / "lib/fplinux/fplinux-language.c"
HARNESS = ROOT / "tests/host_tool/input/fplinux-multitap-core.c"
INCLUDE = ROOT / "include/fplinux"


@pytest.fixture
def languages(tmp_path: Path, installed_languages: Path) -> Path:
    """Install en and ru plus one valid and four excluded test languages."""
    for code in ("en", "ru"):
        shutil.copyfile(installed_languages / code, tmp_path / code)
    english = (installed_languages / "en").read_bytes()
    base = cbor2.loads(english)
    assert isinstance(base, dict)
    keys = base["multitap"]
    indicators = base["input.indicator"]
    files = {
        "xx": cbor2.dumps(
            {**base, "name": "Test", "multitap": [*keys[:2], "ß€😀2", "3ab", *keys[4:]]}
        ),
        "sy": cbor2.dumps({**base, "name": "System only", "input": False}),
        "ww": cbor2.dumps({**base, "input.indicator": [*indicators[:2], ""]}),
        "yy": english.replace(b"\x64ghi4", b"\x64g\xffi4"),
        "zz": cbor2.dumps({**base, "multitap": [*keys[:5], "jkl", *keys[6:]]}),
    }
    assert files["yy"] != english
    for code, contents in files.items():
        (tmp_path / code).write_bytes(contents)
    return tmp_path


class MultiTapCoreTests:
    """Exercise the portable state machine without target hardware."""

    @pytest.fixture(scope="class")
    @classmethod
    def executable(cls, tmp_path_factory: pytest.TempPathFactory) -> Iterator[Path]:
        """Link the host harness once for this test group."""
        with c_build_directory(tmp_path_factory, "multitap-core") as temporary:
            executable = temporary / "fplinux-multitap-core"
            compile_c(
                executable,
                [
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-I",
                    str(INCLUDE),
                    str(HARNESS),
                    str(CORE),
                    str(LANGUAGE),
                    str(ROOT / "lib/fplinux/fplinux-utf8.c"),
                    "-ltinycbor",
                ],
                name="compile multi-tap harness",
                check=True,
            )
            yield executable

    def test_c11_core_contract(self, executable: Path, languages: Path) -> None:
        """UTF-8 language maps, held digits and composition boundaries hold."""
        run_process(
            [str(executable), str(languages)],
            name="run multi-tap harness",
            timeout=10,
            check=True,
        )
