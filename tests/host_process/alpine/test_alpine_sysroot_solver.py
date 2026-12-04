# SPDX-License-Identifier: GPL-2.0-only
"""Exercise sysroot package replacement with native apk and isolated signed APKs."""

from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
from contextlib import nullcontext
from pathlib import Path

import pytest
from fplinux_cli.alpine import aports, packages, registration
from fplinux_cli.alpine.packages import alpine_sysroot_command, write_apk_index

from tests.apk_support import ApkIdentity, signed_apk, signed_apk_tree


@pytest.mark.skipif(
    not (shutil.which("apk") and shutil.which("openssl")),
    reason="native apk and openssl are required for signed APK process tests",
)
class AlpineSysrootSolverTests:
    """Observe native solver transactions; this does not test a build or a phone."""

    def test_replacement_releases_old_file_pin_and_preserves_unrelated_pin(self) -> None:
        """A local versioned provider replaces a pinned package without losing other intent."""
        with tempfile.TemporaryDirectory() as directory:
            temporary = Path(directory)
            sysroot = temporary / "sysroot"
            # No scripts use these paths. Presence markers avoid mount probes,
            # and a native APK cache permits local packages on a temporary root.
            (sysroot / "proc/self").mkdir(parents=True)
            (sysroot / "dev").mkdir()
            (sysroot / "dev/null").touch()
            (sysroot / "etc/apk/cache").mkdir(parents=True)
            keys = temporary / "keys"
            keys.mkdir()
            private_key = temporary / "test.rsa"
            subprocess.run(
                ["openssl", "genrsa", "-out", str(private_key), "2048"],
                capture_output=True,
                check=True,
                timeout=10,
            )
            subprocess.run(
                [
                    "openssl",
                    "rsa",
                    "-in",
                    str(private_key),
                    "-pubout",
                    "-out",
                    str(keys / "sysroot-test.rsa.pub"),
                ],
                capture_output=True,
                check=True,
                timeout=10,
            )
            arch = subprocess.run(
                ["apk", "--print-arch"],
                capture_output=True,
                text=True,
                check=True,
                timeout=10,
            ).stdout.strip()
            old = signed_apk(
                temporary,
                "stock-library",
                {"usr/include/library.h": b"stock header\n", "usr/share/stock.txt": b"stock\n"},
                arch=arch,
                private_key=private_key,
            )
            unrelated = signed_apk(
                temporary,
                "unrelated-library",
                {"usr/share/unrelated.txt": b"unrelated payload\n"},
                arch=arch,
                private_key=private_key,
            )
            replacement = signed_apk(
                temporary,
                "project-library",
                {"usr/include/library.h": b"project header\n"},
                arch=arch,
                private_key=private_key,
                replacement="stock-library",
            )
            lock = {"arch": arch}
            prepared = subprocess.run(
                alpine_sysroot_command(lock, [old, unrelated], sysroot, keys),
                capture_output=True,
                text=True,
                check=False,
                timeout=10,
            )
            assert (prepared.returncode) == (0), prepared.stdout + prepared.stderr
            world_before = (sysroot / "etc/apk/world").read_text().splitlines()
            old_pin = next(entry for entry in world_before if entry.startswith("stock-library><"))
            unrelated_pin = next(
                entry for entry in world_before if entry.startswith("unrelated-library><")
            )
            assert ((sysroot / "usr/include/library.h").read_bytes()) == (b"stock header\n")

            replaced = subprocess.run(
                alpine_sysroot_command(lock, [replacement], sysroot, keys),
                capture_output=True,
                text=True,
                check=False,
                timeout=10,
            )
            assert (replaced.returncode) == (0), replaced.stdout + replaced.stderr
            assert ((sysroot / "usr/include/library.h").read_bytes()) == (b"project header\n")
            assert not ((sysroot / "usr/share/stock.txt").exists())
            assert ((sysroot / "usr/share/unrelated.txt").read_bytes()) == (b"unrelated payload\n")
            world_after = (sysroot / "etc/apk/world").read_text().splitlines()
            assert (unrelated_pin) in (world_after)
            assert (old_pin) not in (world_after)
            assert any(entry.startswith("project-library><") for entry in world_after)
            installed = subprocess.run(
                ["apk", "--root", str(sysroot), "--no-network", "info"],
                capture_output=True,
                text=True,
                check=True,
                timeout=10,
            )
            assert (set(installed.stdout.splitlines())) == (
                {"project-library", "unrelated-library"}
            )

    def test_transitive_available_packages_do_not_install_unrelated_daemon(
        self, tmp_path: Path
    ) -> None:
        """The signed repository supplies dependencies without becoming the install world."""
        sysroot = tmp_path / "sysroot"
        (sysroot / "proc/self").mkdir(parents=True)
        (sysroot / "dev").mkdir()
        (sysroot / "dev/null").touch()
        (sysroot / "etc/apk/cache").mkdir(parents=True)
        keys = tmp_path / "keys"
        keys.mkdir()
        private_key = tmp_path / "sysroot-test.rsa"
        subprocess.run(
            ["openssl", "genrsa", "-out", str(private_key), "2048"],
            capture_output=True,
            check=True,
            timeout=10,
        )
        subprocess.run(
            [
                "openssl",
                "rsa",
                "-in",
                str(private_key),
                "-pubout",
                "-out",
                str(keys / "sysroot-test.rsa.pub"),
            ],
            capture_output=True,
            check=True,
            timeout=10,
        )
        arch = subprocess.run(
            ["apk", "--print-arch"], capture_output=True, text=True, check=True, timeout=10
        ).stdout.strip()
        lock = {"arch": arch}
        stocks = [
            signed_apk(
                tmp_path,
                name,
                {f"usr/share/{name}": name.encode()},
                arch=arch,
                private_key=private_key,
            )
            for name in ("stock-dev", "stock-library", "stock-helper", "unrelated")
        ]
        prepared = subprocess.run(
            alpine_sysroot_command(lock, stocks, sysroot, keys),
            capture_output=True,
            text=True,
            check=False,
            timeout=10,
        )
        assert prepared.returncode == 0, prepared.stdout + prepared.stderr
        world_before = (sysroot / "etc/apk/world").read_text().splitlines()
        unrelated_pin = next(entry for entry in world_before if entry.startswith("unrelated><"))

        identities = (
            ApkIdentity(
                "project-dev",
                arch,
                depends=("project-libs=1.0-r0",),
                provides=("stock-dev=1.0-r0",),
                replaces=("stock-dev",),
            ),
            ApkIdentity(
                "project-libs",
                arch,
                depends=("project-helper=1.0-r0",),
                provides=("stock-library=1.0-r0",),
                replaces=("stock-library",),
            ),
            ApkIdentity(
                "project-helper",
                arch,
                provides=("stock-helper=1.0-r0",),
                replaces=("stock-helper",),
            ),
            ApkIdentity(
                "project-daemon",
                arch,
                depends=("missing-daemon-dependency",),
                provides=("unrelated=1.0-r0",),
                replaces=("unrelated",),
            ),
        )
        repository = tmp_path / "repository"
        repository.mkdir()
        available = {}
        for identity in identities:
            payload = tmp_path / identity.name
            payload.mkdir()
            (payload / identity.name).write_bytes(b"fixture\n")
            package = signed_apk_tree(tmp_path, identity, payload, private_key=private_key)
            available[identity.name] = package
            shutil.copyfile(package, repository / f"{identity.name}.apk")
        index = repository / "Packages.adb"
        write_apk_index(available, index, keys=keys, signing_key=private_key)

        installed = subprocess.run(
            alpine_sysroot_command(
                lock,
                [available["project-dev"]],
                sysroot,
                keys,
                available=available,
                repository=index,
            ),
            capture_output=True,
            text=True,
            check=False,
            timeout=10,
        )
        assert installed.returncode == 0, installed.stdout + installed.stderr
        world_after = (sysroot / "etc/apk/world").read_text().splitlines()
        assert unrelated_pin in world_after
        assert not any(entry in world_after for entry in world_before if entry != unrelated_pin)
        assert any(entry.startswith("project-dev><") for entry in world_after)
        assert not any(entry.startswith("project-daemon") for entry in world_after)
        result = subprocess.run(
            ["apk", "--root", str(sysroot), "--no-network", "info"],
            capture_output=True,
            text=True,
            check=True,
            timeout=10,
        )
        assert set(result.stdout.splitlines()) == {
            "project-dev",
            "project-libs",
            "project-helper",
            "unrelated",
        }
        untrusted_root = tmp_path / "untrusted-root"
        (untrusted_root / "proc/self").mkdir(parents=True)
        (untrusted_root / "dev").mkdir()
        (untrusted_root / "dev/null").touch()
        (untrusted_root / "etc/apk/cache").mkdir(parents=True)
        untrusted_keys = tmp_path / "untrusted-keys"
        untrusted_keys.mkdir()
        rejected = subprocess.run(
            alpine_sysroot_command(
                lock,
                [available["project-dev"]],
                untrusted_root,
                untrusted_keys,
                available=available,
                repository=index,
            ),
            capture_output=True,
            text=True,
            check=False,
            timeout=10,
        )
        assert rejected.returncode != 0
        assert "UNTRUSTED" in (rejected.stdout + rejected.stderr).upper()
        assert not (untrusted_root / "project-dev").exists()

    def test_cached_aports_supply_the_same_solver_dependencies(
        self, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """Real cache receipts and apk installs are reused across fresh build sysroots."""
        private_key = tmp_path / "sysroot-test.rsa"
        public_key = tmp_path / "sysroot-test.rsa.pub"
        subprocess.run(
            ["openssl", "genrsa", "-out", str(private_key), "2048"],
            capture_output=True,
            check=True,
            timeout=10,
        )
        subprocess.run(
            ["openssl", "rsa", "-in", str(private_key), "-pubout", "-out", str(public_key)],
            capture_output=True,
            check=True,
            timeout=10,
        )
        arch = subprocess.run(
            ["apk", "--print-arch"], capture_output=True, text=True, check=True, timeout=10
        ).stdout.strip()
        identities = {
            "fixture-helper": (ApkIdentity("fixture-helper", arch),),
            "fixture-project": (
                ApkIdentity("fixture-project", arch, depends=("missing-daemon",)),
                ApkIdentity("fixture-project-libs", arch, depends=("fixture-helper=1.0-r0",)),
                ApkIdentity("fixture-project-dev", arch, depends=("fixture-project-libs=1.0-r0",)),
            ),
            "fixture-consumer": (ApkIdentity("fixture-consumer", arch),),
        }
        source_packages = tmp_path / "sources"
        source_packages.mkdir()
        for output in identities.values():
            for identity in output:
                payload = tmp_path / identity.name
                payload.mkdir()
                (payload / identity.name).write_bytes(identity.name.encode())
                signed_apk_tree(source_packages, identity, payload, private_key=private_key)

        monkeypatch.setattr(
            registration,
            "LOCAL_BUILD_DEPENDENCIES",
            {
                "fixture-consumer": ("fixture-project-dev",),
                "fixture-project": (registration.AvailableAport("fixture-helper"),),
            },
        )
        monkeypatch.setattr(
            registration,
            "SUBPACKAGE_APORTS",
            {
                "fixture-project-dev": "fixture-project",
                "fixture-project-libs": "fixture-project",
            },
        )
        cache = tmp_path / "cache"
        monkeypatch.setattr(aports, "CACHE", cache)
        monkeypatch.setattr(packages, "CACHE", cache)
        monkeypatch.setattr(os, "geteuid", lambda: 0)
        monkeypatch.setattr(aports, "_chown_tree", lambda *_args: None)
        monkeypatch.setattr(aports, "_alpine_source_cache", lambda: nullcontext(tmp_path))
        monkeypatch.setattr(aports, "alpine_package_recipe", lambda *_args: "a" * 64)
        monkeypatch.setattr(packages, "alpine_package_recipe", lambda *_args: "a" * 64)

        def materialize(name: str, _root: Path, destination: Path) -> Path:
            destination.mkdir()
            (destination / "APKBUILD").write_text(f"pkgname={name}\n")
            return destination

        def list_packages(_command: list[str], *, cwd: Path, environment: dict[str, str]) -> str:
            del environment
            return "\n".join(f"{item.name}-1.0-r0.apk" for item in identities[cwd.name])

        builds = []

        def build(_command: list[str], *, cwd: Path, environment: dict[str, str]) -> None:
            if _command[0] == "apkbuild-lint":
                return
            builds.append(cwd.name)
            for identity in identities[cwd.name]:
                filename = f"{identity.name}-1.0-r0.apk"
                shutil.copyfile(
                    source_packages / filename, Path(environment["REPODEST"]) / filename
                )

        monkeypatch.setattr(aports, "materialize_aport_sources", materialize)
        monkeypatch.setattr(aports, "_builder_output", list_packages)
        monkeypatch.setattr(aports, "_run_as_builder", build)

        for attempt in range(2):
            work = tmp_path / f"work-{attempt}"
            work.mkdir()
            sysroot = work / "sysroot"
            (sysroot / "proc/self").mkdir(parents=True)
            (sysroot / "dev").mkdir()
            (sysroot / "dev/null").touch()
            (sysroot / "etc/apk/cache").mkdir(parents=True)
            outputs, _, _ = aports._build_fplinux_apks(  # noqa: SLF001 -- production build path.
                {"arch": arch, "triplet": f"{arch}-alpine-linux-musl"},
                sysroot=sysroot,
                work=work,
                jobs=1,
                private_key=private_key,
                public_key=public_key,
                build_packages=("fixture-consumer",),
            )
            assert "fixture-project" in outputs
            installed = subprocess.run(
                ["apk", "--root", str(sysroot), "--no-network", "info"],
                capture_output=True,
                text=True,
                check=True,
                timeout=10,
            )
            assert set(installed.stdout.splitlines()) == {
                "fixture-project-dev",
                "fixture-project-libs",
                "fixture-helper",
            }
            if attempt == 0:
                assert set(builds) == {"fixture-helper", "fixture-project", "fixture-consumer"}
                builds.clear()
            else:
                assert not builds
