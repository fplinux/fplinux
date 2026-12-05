# SPDX-License-Identifier: GPL-2.0-only
"""MRE shared VFS and audio metadata."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.process import run_process

if TYPE_CHECKING:
    import pytest


def test_shared_metadata(tmp_path_factory: pytest.TempPathFactory) -> None:
    aport = ROOT / "alpine/aports/fplinux-mre"
    with c_build_directory(tmp_path_factory, "mre-shared-meta") as directory:
        executable = directory / "shared-meta"
        documents = directory / "documents"
        state = directory / "state"
        private = state / "private"
        documents.mkdir()
        private.mkdir(parents=True)
        compile_c(
            executable,
            [
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{aport}",
                str(ROOT / "tests/host_tool/mre/shared-meta.c"),
                str(aport / "ipc/mre-shared.c"),
                str(aport / "text-codec.c"),
                str(aport / "brokers/vfs-broker.c"),
                str(aport / "brokers/vfs-path.c"),
                "-ltinycbor",
            ],
            name="compile MRE shared metadata harness",
        )
        run_process(
            [str(executable), str(documents), str(private), str(state)],
            name="MRE shared metadata and VFS broker",
            timeout=10,
            check=True,
        )
