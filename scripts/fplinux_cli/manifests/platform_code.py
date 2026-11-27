# SPDX-License-Identifier: GPL-2.0-only
"""Locate build code owned by a declared platform."""

from __future__ import annotations

import importlib.machinery
import importlib.util
import sys
from typing import TYPE_CHECKING

from fplinux_cli.common import fail
from fplinux_cli.manifests.values import TARGET_NAME, VALUE_NAME

if TYPE_CHECKING:
    from pathlib import Path
    from types import CodeType, ModuleType


def platform_module_path(root: Path, platform: str, component: str) -> Path:
    """Resolve one fixed component path below the platform's build directory."""
    if TARGET_NAME.fullmatch(platform) is None or VALUE_NAME.fullmatch(component) is None:
        fail(f"invalid platform component: {platform}/{component}")
    return root / "platforms" / platform / "build" / f"{component}.py"


class _PlatformSourceLoader(importlib.machinery.SourceFileLoader):
    """Compile the selected source bytes without consulting a Python bytecode cache."""

    def __init__(self, name: str, path: Path, source: bytes) -> None:
        super().__init__(name, str(path))
        self.source = source

    def get_code(self, fullname: str) -> CodeType:
        """Return code compiled from the selected checkout or captured source."""
        return self.source_to_code(self.source, self.get_filename(fullname))


def load_platform_module(path: Path, *, source: bytes | None = None) -> ModuleType:
    """Load a platform component from its checkout file or captured source bytes."""
    if source is None:
        if path.is_symlink() or not path.is_file():
            fail(f"platform component is missing or invalid: {path}")
        source = path.read_bytes()
    name = f"fplinux_platform_{path.parent.parent.name}_{path.stem}"
    loader = _PlatformSourceLoader(name, path, source)
    spec = importlib.util.spec_from_file_location(name, path, loader=loader)
    if spec is None or spec.loader is None:
        fail(f"platform component could not be loaded: {path}")
    module = importlib.util.module_from_spec(spec)
    previous = sys.modules.get(name)
    sys.modules[name] = module
    try:
        spec.loader.exec_module(module)
    except BaseException:
        if previous is None:
            del sys.modules[name]
        else:
            sys.modules[name] = previous
        raise
    return module
