# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic immutable generations shared by command lifecycle cases."""

from __future__ import annotations

import hashlib
from pathlib import Path

import pytest
from fplinux_cli.artifacts.bundles import (
    BUILD_MANIFEST_NAME,
    bundle_pointer,
    publish_current_bundle,
)
from fplinux_cli.artifacts.release_identity import ReleaseContext
from fplinux_cli.build.sources import source_lock_entry
from fplinux_cli.common import canonical_json_bytes
from fplinux_cli.environment.state import EnvironmentState, publish_environment_state
from fplinux_cli.workspace.capture import WorkspaceSnapshot

from tests.bundle_support import file_record


class CommandBundleContext:
    """Prepare complete test-owned generations and their signing input."""

    def __init__(self, root: Path) -> None:
        """Create a published generation and the signing input it claims."""
        self.root = root
        self.cache = self.root / ".data"
        self.output = self.cache / "out"
        self.target_config: dict[str, object] = {}
        self.release = {"image": "image/ramboot.bin"}
        self.lock: dict[str, object] = {}
        signing_key = self.cache / "apk-signing/fplinux-build.rsa.pub"
        signing_key.parent.mkdir(parents=True)
        signing_key.write_bytes(b"test public signing key\n")
        self.signing_key = hashlib.sha256(signing_key.read_bytes()).hexdigest()
        self.release_context = ReleaseContext(
            "012345abcdef", "1.0.0", "0" * 40, "012345abcdef" + "0" * 52
        )
        source = {
            "version": "1",
            "name": "archive.tar.gz",
            "url": "https://example.invalid/archive.tar.gz",
            "algorithm": "sha256",
            "checksum": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "bytes": 3,
        }
        declarations = canonical_json_bytes(
            {
                "sources": {
                    "mode": 0o644,
                    "records": {"example": source_lock_entry({"example": source}, "example")},
                },
                "assets": {"records": []},
            }
        )
        self.snapshot = WorkspaceSnapshot(
            (),
            "c" * 64,
            recipe_inputs=(("source_declarations", declarations),),
            release_context=self.release_context,
        )
        publish_environment_state(self.cache, EnvironmentState("e" * 64, "b" * 64, "a" * 64))
        self.bundle_path = self.create_generation("a" * 64)
        self.bundle = publish_current_bundle(self.output, "phone", self.bundle_path)

    def prepare_build_workspace(self, workspace: Path) -> Path:
        """Provide a staged lock and matching cached originals for build lifecycle tests."""
        fixture = Path(__file__).parents[1] / "fixtures/dependencies/checkout/alpine.lock.toml"
        alpine_lock = (
            fixture.read_text()
            .replace('"alpine_target"', '"example"')
            .replace("3" * 64, hashlib.sha256(b"abc").hexdigest())
        )
        (workspace / "alpine.lock.toml").write_text(alpine_lock)
        (workspace / "sources.lock.toml").write_text(
            '[example]\nversion = "1"\nname = "archive.tar.gz"\n'
            'url = "https://example.invalid/archive.tar.gz"\nalgorithm = "sha256"\n'
            'checksum = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"\n'
            "bytes = 3\n"
        )
        original = self.cache / "downloads/sources/example/archive.tar.gz"
        original.parent.mkdir(parents=True, exist_ok=True)
        original.write_bytes(b"abc")
        package = self.cache / "downloads/alpine/packages/runtime-1-r0.apk"
        package.parent.mkdir(parents=True, exist_ok=True)
        package.write_bytes(b"abc")
        return original

    def manifest(
        self,
        generation: str,
        path: Path,
        profile: str | None = None,
        *,
        runnable: bool = True,
        build_type: str = "release",
    ) -> dict[str, object]:
        """Describe one complete synthetic bundle independently of its resolver."""
        return {
            "release_id": "012345abcdef",
            "source_commit": "0" * 40,
            "release_version": "1.0.0",
            "source_snapshot": "012345abcdef" + "0" * 52,
            "workspace_digest": self.snapshot.recipe,
            "environment_recipe": "e" * 64,
            "environment_content": "a" * 64,
            "apk_signing_key": self.signing_key,
            "device_identity": "9" * 64,
            "rootfs_receipt": {"recipe": "f" * 64, "sha256": "0" * 64},
            "kernel_artifacts": {},
            "boot_artifacts": {"required": [], "runnable": runnable},
            "files": {
                source.relative_to(path).as_posix(): file_record(source)
                for source in path.rglob("*")
                if source.is_file() and source.name != BUILD_MANIFEST_NAME
            },
            "generation": generation,
            "kbuild_receipt": {"recipe": "1" * 64, "sha256": "3" * 64},
            "linux_recipe": "2" * 64,
            "profile": profile,
            "build_type": build_type,
            "target": "phone",
        }

    def create_generation(
        self,
        generation: str,
        image: bytes = b"ramboot\n",
        *,
        profile: str | None = None,
        runnable: bool = True,
        build_type: str = "release",
    ) -> Path:
        """Write one complete immutable generation without selecting it."""
        slot = self.output / "phone"
        if profile is not None:
            slot = slot / "profiles" / profile
        path = slot / "builds" / build_type / "bundles" / generation
        path.mkdir(parents=True)
        payload = path / self.release["image"]
        payload.parent.mkdir(parents=True)
        payload.write_bytes(image)
        payload.chmod(0o644)
        runtime = path / "fplinux.py"
        runtime.write_text("#!/usr/bin/env python3.14\n", encoding="utf-8")
        runtime.chmod(0o755)
        loader = path / "host/spd_dump"
        loader.parent.mkdir()
        loader.write_text("phone loader\n", encoding="utf-8")
        loader.chmod(0o755)
        (path / "runtime-manifest.json").write_bytes(canonical_json_bytes({"adapter": {}}))
        (path / BUILD_MANIFEST_NAME).write_bytes(
            canonical_json_bytes(
                self.manifest(generation, path, profile, runnable=runnable, build_type=build_type)
            )
        )
        return path

    def clear_current_bundle(self) -> None:
        """Leave complete generations present while making the current receipt miss."""
        bundle_pointer(self.output, "phone").unlink()


@pytest.fixture
def command_bundle(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> CommandBundleContext:
    """Supply one case's independently owned published bundle and mutable inputs."""
    monkeypatch.setenv("FPLINUX_DATA_DIR", str(tmp_path / ".data"))
    return CommandBundleContext(tmp_path)
