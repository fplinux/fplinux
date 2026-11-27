# SPDX-License-Identifier: GPL-2.0-only
"""Execute the extracted runtime entry and its parser against synthetic physical pages."""

import importlib.util
import pathlib
import runpy
import sys

root = pathlib.Path(sys.argv[1])
runpy.run_path(str(root / "fplinux.py"), run_name="bundle_test")

from fplinux_cli.device_data.formats import AudioProfileContext, PhysicalNand  # noqa: E402

spec = importlib.util.spec_from_file_location("bundle_parser", root / sys.argv[2])
assert spec is not None
assert spec.loader is not None
parser = importlib.util.module_from_spec(spec)
spec.loader.exec_module(parser)

scenario = sys.argv[3]
nand = PhysicalNand(pathlib.Path(sys.argv[4]).read_bytes(), int(sys.argv[5]))
audio = AudioProfileContext(
    machine_compatible=b"example,phone",
    speaker_vibration=False,
    speaker_from_headphones=False,
    headfree_headphones_only=scenario != "marlin2",
)
groups = parser.prepare_device_data(nand, audio=audio).groups
if scenario == "fitted":
    assert groups["bluetooth"].originals["ta1618-bt-config.bin"] == b"A" * 8
    assert groups["fm-radio"].originals["ta1618-nv419.bin"] == bytes(range(128))
elif scenario == "running-nv":
    assert groups["bluetooth"].prepared["uniwa-v1000-4g-bt-config.bin"] == b"current!"
elif scenario == "marlin2":
    radio = groups["wcn-firmware"].prepared
    assert radio["itel-neo-r60-plus-wcn.bin"] == b"R" * 592896
    assert radio["itel-neo-r60-plus-wcn-mac.bin"] == bytes.fromhex("021122334455")
    assert radio["itel-neo-r60-plus-wcn-calibration.bin"] == (
        b"\x02" + b"C" * 615 + b"\x02\x01" + b"K" * 3290
    )
else:
    raise AssertionError(f"unknown scenario: {scenario}")

for name, loaded in sys.modules.copy().items():
    if name in {"fplinux_cli", "platforms"} or name.startswith(("fplinux_cli.", "platforms.")):
        assert loaded.__file__ is not None
        assert pathlib.Path(loaded.__file__).is_relative_to(root)
