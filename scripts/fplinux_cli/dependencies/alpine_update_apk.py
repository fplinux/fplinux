# SPDX-License-Identifier: GPL-2.0-only
"""Authenticated Alpine repository access and offline native APK solves."""

from __future__ import annotations

import io
import os
import re
import sys
import tarfile
import tempfile
from contextlib import contextmanager
from pathlib import Path
from typing import TYPE_CHECKING

from fplinux_cli import common
from fplinux_cli.dependencies.alpine_update import _fetch_source
from fplinux_cli.environment.definition import load_environment_lock
from fplinux_cli.environment.kern import install_kern, kern_box_name, kern_environment
from fplinux_cli.environment.runtime import environment_arguments
from fplinux_cli.manifests.source_catalog import resolve_source

if TYPE_CHECKING:
    from collections.abc import Iterator, Sequence
    from subprocess import CompletedProcess

    from fplinux_cli.reporting.run import Stage


_ARCHES = {"armv7", "x86_64", "x86"}
_REPOSITORIES = {"main", "community"}
_BRANCH = re.compile(r"v[0-9]+\.[0-9]+\Z")
_NAME = re.compile(r"[a-z0-9][a-z0-9+._-]*\Z")
_VERSION = re.compile(r"[0-9][a-zA-Z0-9+._~-]*\Z")


class ApkSandbox:
    """Own one private native-tool root and the indexes authenticated within it."""

    def __init__(self, root: Path, cache: Path, directory: Path, stage: Stage, kern: str) -> None:
        """Retain private runtime paths and its authenticated repository set."""
        self.root = root
        self.cache = cache
        self.directory = directory
        self.stage = stage
        self.kern = kern
        self.host_root = directory / "host-root"
        self.repositories: set[tuple[str, str, str]] = set()

    def _run(self, args: Sequence[str], *, arch: str | None = None) -> CompletedProcess[bytes]:
        command = [
            self.kern,
            "box",
            kern_box_name("apk-update"),
            *environment_arguments(self.host_root),
            "--read-only",
            "--uid-range",
            "--privileged",
            "--memory",
            "1g",
            "--network",
            "none",
            "--volume",
            f"{self.directory}:/data",
            "--quiet",
            "--",
            "apk",
            "--network=no",
            "--cache=no",
            *(
                []
                if arch is None
                else ["--arch", arch, "--keys-dir", f"/usr/share/apk/keys/{arch}"]
            ),
            *args,
        ]
        return self.stage.capture(
            command, cwd=self.root, env=kern_environment(cache=self.cache), timeout=120
        )

    @staticmethod
    def _check(result: CompletedProcess[bytes], operation: str) -> None:
        if result.returncode:
            detail = (result.stderr or result.stdout).decode(errors="replace").strip()
            raise ValueError(f"{operation} failed (exit {result.returncode}): {detail}")

    def _verify(self, path: str, arch: str, operation: str) -> None:
        result = self._run(["verify", path], arch=arch)
        self._check(result, operation)
        if result.stderr.strip() or result.stdout.strip() != f"{path}: OK".encode():
            detail = (result.stderr + result.stdout).decode(errors="replace").strip()
            raise ValueError(f"{operation} did not produce an unambiguous verification: {detail}")

    @staticmethod
    def _identity(branch: str, arch: str, repository: str) -> None:
        if (
            _BRANCH.fullmatch(branch) is None
            or arch not in _ARCHES
            or repository not in _REPOSITORIES
        ):
            raise ValueError(f"unsupported Alpine repository: {branch}/{repository}/{arch}")

    def index(self, branch: str, arch: str, repository: str) -> bytes:
        """Fetch and authenticate one index before exposing its contents."""
        self._identity(branch, arch, repository)
        identity = (branch, arch, repository)
        directory = self.directory / "repositories" / branch / repository / arch
        directory.mkdir(parents=True, exist_ok=True)
        archive = directory / "APKINDEX.tar.gz"
        self.repositories.discard(identity)
        url = f"https://dl-cdn.alpinelinux.org/alpine/{branch}/{repository}/{arch}/APKINDEX.tar.gz"
        archive.write_bytes(_fetch_source(url))
        index_path = f"/data/repositories/{branch}/{repository}/{arch}/APKINDEX.tar.gz"
        self._verify(index_path, arch, f"authentication of {url}")
        try:
            with tarfile.open(
                fileobj=io.BytesIO(archive.read_bytes()), mode="r:gz", ignore_zeros=True
            ) as bundle:
                matches = [member for member in bundle if member.name == "APKINDEX"]
                if len(matches) != 1 or not matches[0].isfile():
                    raise ValueError(f"authenticated index has no unique APKINDEX: {url}")
                source = bundle.extractfile(matches[0])
                if source is None:
                    raise ValueError(f"authenticated index cannot be read: {url}")
                data = source.read()
        except (OSError, tarfile.TarError) as error:
            raise ValueError(f"invalid authenticated index {url}: {error}") from error
        self.repositories.add(identity)
        return data

    def candidate(self, branch: str, arch: str, repository: str, name: str, version: str) -> Path:
        """Fetch the exact index member and check both signature and index checksum."""
        self._identity(branch, arch, repository)
        if (branch, arch, repository) not in self.repositories:
            msg = "candidate requires an authenticated index from this sandbox"
            raise ValueError(msg)
        if _NAME.fullmatch(name) is None or _VERSION.fullmatch(version) is None:
            raise ValueError(f"invalid Alpine package identity: {name}={version}")
        filename = f"{name}-{version}.apk"
        directory = self.directory / "repositories" / branch / repository / arch
        package = directory / filename
        url = f"https://dl-cdn.alpinelinux.org/alpine/{branch}/{repository}/{arch}/{filename}"
        package.write_bytes(_fetch_source(url))
        output = Path(tempfile.mkdtemp(prefix="fetch-", dir=self.directory))
        output_arg = f"/data/{output.name}"
        result = self._run(
            [
                "--repositories-file",
                "/dev/null",
                "--repository",
                f"/data/repositories/{branch}/{repository}",
                # apk 3's non-recursive fetch accepts names, not version constraints.
                # Require the exact version in the returned filename below.
                "fetch",
                "--output",
                output_arg,
                name,
            ],
            arch=arch,
        )
        self._check(result, f"index checksum check for {url}")
        fetched = output / filename
        if not fetched.is_file() or fetched.is_symlink() or len(list(output.iterdir())) != 1:
            raise ValueError(f"apk fetch did not return the exact indexed candidate: {url}")
        self._verify(f"{output_arg}/{filename}", arch, f"signature verification for {url}")
        return fetched

    def solves(self, arch: str, packages: Sequence[Path], *, base: bool) -> bool:
        """Ask apk to solve only the supplied files, with optional vendor base state."""
        if arch not in _ARCHES:
            raise ValueError(f"unsupported Alpine architecture: {arch}")
        if base and arch == "x86":
            msg = "no pinned x86 Alpine minirootfs is available for a base solve"
            raise ValueError(msg)
        directory = Path(tempfile.mkdtemp(prefix="solve-", dir=self.directory))
        solve_root = directory / "root"
        solve_root.mkdir()
        if base:
            source_id = "alpine_target" if arch == "armv7" else "alpine_environment"
            source = resolve_source(self.root, source_id)
            archive = source.acquire(self.cache, offline=False)
            self._extract(archive, solve_root)
            if source_id == "alpine_target":
                # Rootfs composition removes the minirootfs package manager and
                # its orphaned OpenSSL libraries before installing the selected
                # packages. Model the same base so the solve does not retain the
                # minirootfs libssl3 pin against a newer libcrypto3.
                result = self._run(
                    [
                        "--root",
                        f"/data/{directory.name}/root",
                        "--repositories-file",
                        "/dev/null",
                        "--no-scripts",
                        "--no-logfile",
                        "del",
                        "apk-tools",
                    ],
                    arch=arch,
                )
                self._check(result, "remove minirootfs package manager from solve base")
        else:
            (solve_root / "etc/apk").mkdir(parents=True)
            (solve_root / "etc/apk/world").touch()
            (solve_root / "lib/apk/db").mkdir(parents=True)
            (solve_root / "lib/apk/db/installed").touch()
        files = directory / "files"
        files.mkdir()
        for number, package in enumerate(packages):
            if package.is_symlink() or not package.is_file():
                raise ValueError(f"invalid APK input: {package}")
            destination = files / str(number)
            destination.mkdir()
            os.link(package, destination / package.name)
        paths = [
            f"/data/{directory.name}/files/{number}/{package.name}"
            for number, package in enumerate(packages)
        ]
        result = self._run(
            [
                "--root",
                f"/data/{directory.name}/root",
                "--repositories-file",
                "/dev/null",
                "add",
                "--simulate",
                "--no-scripts",
                "--force-non-repository",
                *paths,
            ],
            arch=arch,
        )
        output = result.stderr + result.stdout
        errors = [
            line for line in output.splitlines() if line.startswith((b"ERROR:", b"WARNING:"))
        ]
        if not result.returncode:
            if errors:
                detail = output.decode(errors="replace").strip()
                raise ValueError(f"offline apk solve produced errors or warnings: {detail}")
            return True
        if 0 < result.returncode < 126 and errors == [b"ERROR: unable to select packages:"]:
            return False
        self._check(result, "offline apk solve")
        msg = "unreachable"
        raise AssertionError(msg)

    def newer(self, arch: str, old: str, new: str) -> bool:
        """Compare versions with apk's native version ordering."""
        if (
            arch not in _ARCHES
            or _VERSION.fullmatch(old) is None
            or _VERSION.fullmatch(new) is None
        ):
            raise ValueError(f"invalid Alpine version comparison: {arch} {old} {new}")
        result = self._run(["version", "-t", old, new], arch=arch)
        self._check(result, "apk version comparison")
        comparison = result.stdout.strip()
        if comparison not in (b"<", b"=", b">"):
            raise ValueError(f"unexpected apk version comparison: {comparison!r}")
        return comparison == b"<"

    def _extract(self, archive: Path, destination: Path) -> None:
        env = kern_environment(cache=self.cache)
        env["PYTHONPATH"] = str(common.ROOT / "scripts")
        result = self.stage.capture(
            [
                "unshare",
                "--map-auto",
                "--map-root-user",
                "--",
                sys.executable,
                "-m",
                "fplinux_cli.environment.rootfs",
                str(archive),
                str(destination),
            ],
            cwd=self.root,
            env=env,
        )
        self._check(result, f"extract Alpine minirootfs {archive}")


@contextmanager
def apk_sandbox(root: Path, cache: Path, workspace: Path, stage: Stage) -> Iterator[ApkSandbox]:
    """Prepare disposable source-only roots, never changing the prepared environment."""
    kern = install_kern(load_environment_lock(root), cache=cache)
    directory = Path(tempfile.mkdtemp(prefix="apk-sandbox-", dir=workspace))
    sandbox = ApkSandbox(root, cache, directory, stage, kern)
    try:
        sandbox.host_root.mkdir()
        archive = resolve_source(root, "alpine_environment").acquire(cache, offline=False)
        sandbox._extract(archive, sandbox.host_root)  # noqa: SLF001 -- sandbox lifecycle owner.
        yield sandbox
    finally:
        result = stage.capture(
            ["unshare", "--map-auto", "--map-root-user", "--", "rm", "-rf", "--", str(directory)],
            cwd=root,
            env=kern_environment(cache=cache),
        )
        sandbox._check(result, f"clean up Alpine sandbox {directory}")  # noqa: SLF001
