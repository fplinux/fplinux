# SPDX-License-Identifier: GPL-2.0-only
"""Exercise platform module loading from checkout and captured source bytes."""

from __future__ import annotations

import py_compile
import sys
from types import ModuleType
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.manifests.platform_code import load_platform_module

if TYPE_CHECKING:
    from pathlib import Path


def test_captured_source_wins_over_checkout_and_cached_bytecode(tmp_path: Path) -> None:
    """A captured projection executes its own bytes even when checkout bytecode exists."""
    path = tmp_path / "demo" / "build" / "display.py"
    path.parent.mkdir(parents=True)
    path.write_bytes(b"value = 'checkout'\n")
    py_compile.compile(str(path), doraise=True)

    captured = load_platform_module(
        path,
        source=(
            b"from dataclasses import dataclass\n"
            b"@dataclass\n"
            b"class Panel:\n"
            b"    value: str = 'captured'\n"
        ),
    )
    checkout = load_platform_module(path)

    assert captured.Panel().value == "captured"
    assert captured.__file__ == str(path)
    assert checkout.value == "checkout"


def test_captured_source_does_not_require_a_checkout_file(tmp_path: Path) -> None:
    """An immutable capture remains usable when its original file has disappeared."""
    path = tmp_path / "demo" / "build" / "display.py"
    module = load_platform_module(path, source=b"value = 42\n")

    assert module.value == 42
    assert module.__file__ == str(path)


def test_failed_platform_import_restores_previous_module(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """A failed module execution does not replace an already loaded component."""
    path = tmp_path / "demo" / "build" / "display.py"
    previous = ModuleType("fplinux_platform_demo_display")
    monkeypatch.setitem(sys.modules, previous.__name__, previous)

    with pytest.raises(ValueError, match="bad platform"):
        load_platform_module(path, source=b"raise ValueError('bad platform')\n")

    assert sys.modules[previous.__name__] is previous
