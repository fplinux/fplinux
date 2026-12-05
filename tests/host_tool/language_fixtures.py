# SPDX-License-Identifier: GPL-2.0-only
"""Build the shipped language records for native consumers."""

from __future__ import annotations

import sys
from typing import TYPE_CHECKING

from tests import ROOT
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path

LANGUAGE_SOURCES = ROOT / "alpine/aports/fplinux-language"


def build_language(source: Path, output: Path) -> None:
    run_process(
        [sys.executable, str(LANGUAGE_SOURCES / "build-language.py"), str(source), str(output)],
        name=f"compile language metadata {source.name}",
        timeout=10,
        check=True,
    )


def build_installed_languages(directory: Path) -> None:
    for code in ("bn", "en", "ru"):
        build_language(LANGUAGE_SOURCES / code, directory / code)
