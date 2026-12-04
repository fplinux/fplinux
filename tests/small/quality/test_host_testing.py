# SPDX-License-Identifier: GPL-2.0-only
"""Tests for the disposable host pytest environment."""

import hashlib
import io
import tarfile
import zipfile
from pathlib import Path
from unittest import mock

from fplinux_cli.dependencies.inputs import DependencyInput
from fplinux_cli.quality import host_testing

from tests.process import run_process


def test_host_environment_imports_locked_packages_in_active_python(tmp_path: Path) -> None:
    """The active interpreter imports the locked files from its own pip-free venv."""
    cache = tmp_path / "cache"
    cache.mkdir()
    inputs = []
    for name in ("pytest", "iniconfig", "pluggy", "pygments"):
        archive = cache / f"{name}.whl"
        with zipfile.ZipFile(archive, "w") as wheel:
            wheel.writestr(f"{name}/__init__.py", f"marker = '{name}'\n")
        inputs.append(
            DependencyInput(
                key=f"source:{name}",
                url=f"https://example.test/{archive.name}",
                sha256=hashlib.sha256(archive.read_bytes()).hexdigest(),
                size=archive.stat().st_size,
                destination=archive.name,
                purpose="test fixture",
            )
        )
    archive = cache / "py3-packaging-1.apk"
    contents = b"marker = 'alpine packaging'\n"
    with tarfile.open(archive, "w:gz") as package:
        member = tarfile.TarInfo("usr/lib/python3.14/site-packages/packaging/__init__.py")
        member.size = len(contents)
        package.addfile(member, io.BytesIO(contents))
    inputs.append(
        DependencyInput(
            key="alpine:packaging",
            url=f"https://example.test/{archive.name}",
            sha256=hashlib.sha256(archive.read_bytes()).hexdigest(),
            size=archive.stat().st_size,
            destination=archive.name,
            purpose="test fixture",
        )
    )

    reporter = mock.MagicMock()
    with (
        mock.patch.object(host_testing, "environment_inputs", return_value=inputs),
        host_testing.host_pytest_environment(tmp_path, reporter, cache=cache) as (
            python,
            environment,
        ),
    ):
        result = run_process(
            [
                str(python),
                "-c",
                (
                    "import importlib.util, sysconfig; "
                    "import pytest, iniconfig, pluggy, pygments, packaging; "
                    "assert [m.marker for m in (pytest, iniconfig, pluggy, pygments, packaging)] "
                    "== ['pytest', 'iniconfig', 'pluggy', 'pygments', 'alpine packaging']; "
                    "assert importlib.util.find_spec('pip') is None; "
                    "print(sysconfig.get_path('purelib'))"
                ),
            ],
            name="host venv imports",
            timeout=10,
            env=environment,
            check=True,
        )
        library = Path(result.stdout.strip())
        assert library.is_relative_to(python.parent.parent)
        assert (library / "packaging/__init__.py").stat().st_mode & 0o444 == 0o444
        assert python.parent.parent.stat().st_mode & 0o777 == 0o755
