# SPDX-License-Identifier: GPL-2.0-only
"""MIDP connected-operation properties for the measured target compatibles."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_connected_operation_properties_only_on_measured_targets(
    tmp_path: Path,
) -> None:
    headers = {
        "kni.h": "",
        "jvmspi.h": "void JVMSPI_SetSystemProperty(const char *, const char *);\n",
        "midpInit.h": "int initializeConfig(void);\nvoid finalizeConfig(void);\n",
        "midpStorage.h": "int storageInitialize(char *, char *);\nvoid storageFinalize(void);\n",
        "midp_properties_port.h": (
            "char *getSystemProperty(const char *);\n"
            "void setSystemProperty(const char *, const char *);\n"
        ),
        "midpport_eventqueue.h": "",
        "lcdlf_export.h": "int lcdlf_ui_init(void);\nvoid lcdlf_ui_finalize(void);\n",
    }
    for name, contents in headers.items():
        (tmp_path / name).write_text(contents)
    port = ROOT / "alpine/aports/fplinux-phoneme/midp/port"
    executable = tmp_path / "connected-property"
    compile_c(
        executable,
        [
            "-std=gnu99",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wl,--wrap=fopen",
            f"-I{tmp_path}",
            f"-I{port}",
            str(port / "fplinux-pm-midp.c"),
            str(ROOT / "tests/host_tool/phoneme/bluetooth/connected_property_test.c"),
        ],
        name="compile MIDP property export",
    )
    result = run_process([str(executable)], name="connected operation property", timeout=10)
    assert result.stdout == "CONNECTED-PROPERTY pass\n"
