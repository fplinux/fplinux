# SPDX-License-Identifier: GPL-2.0-only
"""Preview or publish a locally projected Alpine dependency update."""

from __future__ import annotations

import difflib
import sys
import tempfile
import urllib.request
from contextlib import contextmanager
from pathlib import Path
from typing import TYPE_CHECKING, Any, override
from urllib.parse import urlsplit

from fplinux_cli import common
from fplinux_cli.alpine.lock import load_alpine_lock
from fplinux_cli.data_paths import data_root
from fplinux_cli.environment.definition import load_environment_lock
from fplinux_cli.manifests.source_catalog import load_host_sources, resolve_source
from fplinux_cli.reporting.run import RunReporter
from fplinux_cli.workspace.capture import read_source_file

if TYPE_CHECKING:
    from collections.abc import Iterator, Mapping

    from fplinux_cli.workspace.capture import WorkspaceFile

_INPUTS = (
    "alpine.lock.toml",
    "environment.lock.toml",
    "sources.lock.toml",
    "linux-host.lock.toml",
)
_MAX_SOURCE_BYTES = 128 * 1024 * 1024


class _HttpsRedirect(urllib.request.HTTPRedirectHandler):
    @override
    def redirect_request(
        self, req: Any, fp: Any, code: int, msg: str, headers: Any, newurl: str
    ) -> urllib.request.Request | None:
        if urlsplit(newurl).scheme != "https":
            common.fail(f"source redirected away from HTTPS: {newurl}")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


@contextmanager
def _tomlkit(root: Path, cache: Path) -> Iterator[None]:
    source = resolve_source(root, "tomlkit")
    if source.algorithm != "sha256" or source.size is None:
        common.fail("tomlkit wheel requires a pinned SHA-256 and size")
    wheel = source.acquire(cache, offline=False)
    existing = {
        key: value
        for key, value in sys.modules.items()
        if key == "tomlkit" or key.startswith("tomlkit.")
    }
    for key in existing:
        del sys.modules[key]
    sys.path.insert(0, str(wheel))
    try:
        yield
    finally:
        sys.path.remove(str(wheel))
        for key in list(sys.modules):
            if key == "tomlkit" or key.startswith("tomlkit."):
                del sys.modules[key]
        sys.modules.update(existing)


def _capture(root: Path) -> dict[str, WorkspaceFile]:
    return {name: read_source_file(name, root / name) for name in _INPUTS}


def _materialize(root: Path, files: Mapping[str, WorkspaceFile]) -> None:
    for name, item in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(item.contents)
        path.chmod(item.mode)


def _fetch_source(url: str) -> bytes:
    if urlsplit(url).scheme != "https":
        common.fail(f"source URL must use HTTPS: {url}")
    request = urllib.request.Request(url, headers={"User-Agent": "FPLinux"})  # noqa: S310 -- HTTPS checked.
    opener = urllib.request.build_opener(_HttpsRedirect())
    with opener.open(request, timeout=60) as response:
        if urlsplit(response.geturl()).scheme != "https":
            common.fail(f"source redirected away from HTTPS: {url}")
        data: bytes = response.read(_MAX_SOURCE_BYTES + 1)
    if len(data) > _MAX_SOURCE_BYTES:
        common.fail(f"source exceeds download limit: {url}")
    return data


def _validate(root: Path) -> None:
    load_alpine_lock(root)
    load_environment_lock(root)
    load_host_sources(root, "linux-host.lock.toml")


def _unchanged(root: Path, captured: Mapping[str, WorkspaceFile]) -> None:
    for name, original in captured.items():
        if read_source_file(name, root / name) != original:
            common.fail(f"dependency input changed during Alpine update: {name}")


def _publish(
    root: Path, captured: Mapping[str, WorkspaceFile], changed: Mapping[str, bytes]
) -> None:
    _unchanged(root, captured)
    published: list[str] = []
    try:
        for name, data in changed.items():
            original = captured[name]
            if read_source_file(name, root / name) != original:
                common.fail(f"dependency input changed during Alpine update: {name}")
            common.replace_file_atomically(root / name, data, original.mode)
            published.append(name)
    except BaseException:
        for name in reversed(published):
            original = captured[name]
            try:
                current = read_source_file(name, root / name)
                if current.contents == changed[name] and current.mode == original.mode:
                    common.replace_file_atomically(root / name, original.contents, original.mode)
                else:
                    print(f"fplinux: cannot roll back changed file: {name}", file=sys.stderr)
            except (OSError, SystemExit) as error:
                print(f"fplinux: cannot roll back {name}: {error}", file=sys.stderr)
        raise


def update_alpine(*, apply: bool) -> None:
    """Resolve, validate and optionally publish a fresh local update."""
    root = common.ROOT
    cache = data_root(root)
    reporter = RunReporter.create(
        "dependencies", target=None, verbose=False, selected_data_root=cache
    )
    cache.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="alpine-update-", dir=cache) as temporary:
        scratch = Path(temporary)
        projection = scratch / "projection"
        with reporter.stage("alpine-inputs"):
            captured = _capture(root)
            _materialize(projection, captured)
        with reporter.stage("alpine-resolve"), _tomlkit(projection, cache):
            # The pinned wheel is not installed into the host environment.
            from fplinux_cli.dependencies.alpine_update_locks import project_apk_replacements  # noqa: PLC0415
            from fplinux_cli.dependencies.alpine_update_solver import resolve_apk_updates  # noqa: PLC0415
            from fplinux_cli.dependencies.alpine_update_sources import project_coupled_updates  # noqa: PLC0415

            try:
                replacements, origins = resolve_apk_updates(projection, cache, scratch, reporter)
                files = project_apk_replacements(projection, replacements)
                files = project_coupled_updates(
                    projection, replacements, origins, files, fetch=_fetch_source
                )
            except ValueError as error:
                common.fail(f"Alpine update: {error}")
        with reporter.stage("alpine-validate"):
            if set(files) - set(captured):
                common.fail("Alpine update attempted to change an unsupported file")
            changed = {
                name: data for name, data in files.items() if data != captured[name].contents
            }
            for name, data in changed.items():
                (projection / name).write_bytes(data)
            _validate(projection)
        if changed:
            for old_url, replacement in sorted(replacements.items()):
                print(f"{old_url} -> {replacement.url} ({replacement.version})")
            for name, data in changed.items():
                before = captured[name].contents.decode("utf-8").splitlines(keepends=True)
                after = data.decode("utf-8").splitlines(keepends=True)
                sys.stdout.writelines(
                    difflib.unified_diff(before, after, f"a/{name}", f"b/{name}")
                )
            print(
                "fplinux: warning: updated dependencies have not been project-tested",
                file=sys.stderr,
            )
            if apply:
                sys.stdout.flush()
                with reporter.stage("alpine-apply"):
                    _publish(root, captured, changed)
                print("Applied locally.")
            else:
                print("Preview only; no source files changed.")
        else:
            print("No Alpine dependency updates.")
    reporter.finish()
