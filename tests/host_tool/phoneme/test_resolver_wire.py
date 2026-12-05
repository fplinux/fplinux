# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the DNS helper wire against fixed CBOR examples."""

from __future__ import annotations

import shlex
from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_resolver_wire(tmp_path: Path) -> None:
    flags = run_process(
        ["pkg-config", "--cflags", "--libs", "tinycbor"],
        name="resolve TinyCBOR dependency",
        timeout=10,
        check=True,
    )
    network = ROOT / "alpine/aports/fplinux-phoneme/port/network"
    executable = tmp_path / "resolver-wire"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{network}",
            str(ROOT / "tests/host_tool/phoneme/resolver-wire-test.c"),
            str(network / "resolver-wire.c"),
            *shlex.split(flags.stdout),
        ],
        name="compile DNS wire harness",
    )
    result = run_process([str(executable)], name="test DNS wire", timeout=10, check=True)
    assert result.stdout == "resolver-wire: passed\n"
    assert result.stderr == ""
