# SPDX-License-Identifier: GPL-2.0-only
"""Typed requests shared by the terminal entry points and the bundle runtime."""

from __future__ import annotations

import os
import re
import sys
from dataclasses import dataclass, replace
from typing import TYPE_CHECKING, Any, Literal

from fplinux_cli.common import fail

from .bundle import MICROSD_BOOT_PROFILE
from .card_access import CARD_CID

if TYPE_CHECKING:
    from collections.abc import Callable
    from pathlib import Path

    from .bundle import ValidatedBundle
    from .card import SdCard
    from .card_update import CardFeatureChange
    from .events import RunLog


@dataclass(frozen=True, kw_only=True)
class _PhoneInputs:
    """Inputs shared by workflows that can prepare the phone or start a loader."""

    phone_data: Path | None = None
    loader_trace: bool = False


@dataclass(frozen=True, kw_only=True)
class RunRequest(_PhoneInputs):
    """Start the selected model in RAM or from an existing system card."""

    target: str | None = None
    profile: str | None = None
    warm_restart: bool = False
    allow_other_build: bool = False


@dataclass(frozen=True, kw_only=True)
class FileTransfer:
    """Copy one regular file between a local path and an absolute phone path."""

    direction: Literal["upload", "pull"]
    local: Path
    remote: str


@dataclass(frozen=True, kw_only=True)
class LiveRequest:
    """Verify or use the selected authenticated live session."""

    target: str | None = None
    profile: str | None = None
    card_cid: str | None = None
    phone_data: Path | None = None
    verify_only: bool = False
    allow_other_build: bool = False
    shutdown: bool = False
    exec_command: str | None = None
    transfer: FileTransfer | None = None
    screenshot: Path | None = None


@dataclass(frozen=True, kw_only=True)
class PrepareRequest(_PhoneInputs):
    """Prepare persistent phone data from the selected source."""

    target: str | None = None
    replace: bool = False


@dataclass(frozen=True, kw_only=True)
class NandRequest:
    """Read the fitted NAND chip identity or a complete image."""

    action: Literal["identify", "backup"]
    target: str | None = None
    phone_data: Path | None = None
    output: Path | None = None


@dataclass(frozen=True, kw_only=True)
class CardRequest(_PhoneInputs):
    """Inspect or change a system card through the RAM reader."""

    target: str | None = None
    action: CardAction = "install"
    card_cid: str | None = None
    build_id: str | None = None
    warm_restart: bool = False


type CardAction = Literal["inspect", "install", "update", "rollback"]
type Operation = RunRequest | LiveRequest | PrepareRequest | NandRequest | CardRequest


@dataclass(frozen=True)
class BundlePaths:
    """The selected artifacts and the installation paths they use."""

    bundle: Path
    data: Path
    logs: Path
    connection: tuple[Any, dict[str, Any]] | None = None
    card_bundle: Path | None = None
    log: RunLog | None = None


@dataclass(frozen=True)
class SelectedConnection:
    """A saved binding and the expected build policy supplied by the checkout."""

    connection: tuple[Any, dict[str, Any]] | None
    data: Path
    logs: Path
    admitted: ValidatedBundle | None
    revalidate: Callable[[], None] | None = None


def file_transfer_available() -> bool:
    """Report whether the host supports console file transfer."""
    return os.name != "nt"


def session_selection_error(request: RunRequest | LiveRequest) -> str | None:
    """Validate the selection before a frontend acquires state or a USB session."""
    if isinstance(request, RunRequest) and request.allow_other_build and not request.warm_restart:
        return "--allow-other-build on run requires --warm-restart"
    if isinstance(request, RunRequest) and request.warm_restart:
        if sys.platform not in {"linux", "win32"}:
            return "--warm-restart requires a Linux or Windows host"
        if request.profile not in {None, "default"}:
            return "--warm-restart requires the existing RAM session and prepared phone data"
    if isinstance(request, LiveRequest) and (error := _console_action_error(request)):
        return error
    card_cid = request.card_cid if isinstance(request, LiveRequest) else None
    if (request.profile == MICROSD_BOOT_PROFILE or card_cid is not None) and (
        request.phone_data is not None
    ):
        return "system microSD boot uses the phone data already on the card"
    return _enrolled_card_selection_error(request)


def _console_action_error(request: LiveRequest) -> str | None:
    actions = int(request.shutdown) + sum(
        action is not None
        for action in (request.exec_command, request.transfer, request.screenshot)
    )
    if request.verify_only and (request.allow_other_build or actions):
        return "Verification requires a selected build and no remote action"
    if actions > 1:
        return "Select one console action"
    if request.shutdown and (request.allow_other_build or request.phone_data is not None):
        return "--shutdown cannot be combined with --allow-other-build or --phone-data"
    if request.allow_other_build and (
        request.profile is not None or request.phone_data is not None
    ):
        return "--allow-other-build cannot be combined with --profile or --phone-data"
    return None


def _enrolled_card_selection_error(request: RunRequest | LiveRequest) -> str | None:
    if not isinstance(request, LiveRequest):
        return None
    if request.card_cid is not None:
        if request.target is None:
            return "--card requires an explicit TARGET"
        if CARD_CID.fullmatch(request.card_cid) is None:
            return "--card must be a 32-digit lowercase SD card CID"
        if request.profile is not None and request.profile != MICROSD_BOOT_PROFILE:
            return "--card selects the microsd-uboot profile"
    if (
        request.shutdown
        and request.profile is not None
        and request.profile != MICROSD_BOOT_PROFILE
    ):
        return "--shutdown requires the microsd-uboot profile"
    return None


def card_selection_error(  # noqa: PLR0911 -- ordered validation errors identify the rejected option.
    action: CardAction,
    card_cid: str | None,
    build_id: str | None,
    *,
    may_confirm: bool,
    warm_restart: bool = False,
) -> str | None:
    """Require a terminal for writes and restrict enrolled-card restart to inspection."""
    if warm_restart:
        if action != "inspect" or card_cid is None:
            return "--warm-restart requires card inspect with an explicit --card CID"
        if sys.platform not in {"linux", "win32"}:
            return "--warm-restart requires a Linux or Windows host"
    if action == "rollback":
        if build_id is None or re.fullmatch(r"[a-f0-9]{12}", build_id) is None:
            return "card rollback requires --build-id with 12 lowercase hexadecimal digits"
    elif build_id is not None:
        return "--build-id is only valid for card rollback"
    if action == "inspect":
        if card_cid is not None and not warm_restart:
            return "card inspect takes a --card CID only with --warm-restart"
        if card_cid is not None and CARD_CID.fullmatch(card_cid) is None:
            return "--card must be a 32-digit lowercase SD card CID"
        return None
    if card_cid is not None:
        return "--card is only valid for card inspect with --warm-restart"
    return None if may_confirm else f"card {action} requires interactive confirmation"


def _absolute(path: Path | None) -> Path | None:
    return path.resolve() if path is not None else None


def execute_operation(
    request: Operation,
    paths: BundlePaths | SelectedConnection,
    *,
    confirm_card: Callable[[SdCard, int | None], bool] | None = None,
    confirm_feature_loss: Callable[[CardFeatureChange], bool] | None = None,
) -> int:
    """Execute an operation against artifacts or a live session selected by its frontend."""
    if isinstance(request, RunRequest | LiveRequest) and (
        error := session_selection_error(request)
    ):
        fail(error)
    if isinstance(request, LiveRequest):
        from . import live  # noqa: PLC0415 -- selected runtime action.

        if request.card_cid is not None:
            return live.console_card(request, paths)
        if isinstance(paths, SelectedConnection):
            if paths.connection is None:
                fail("No saved phone connection was selected")
            return live.console_connection(
                paths.connection,
                paths.data,
                paths.logs,
                admitted=paths.admitted,
                revalidate=paths.revalidate,
                phone_data=request.phone_data,
                exec_command=request.exec_command,
                transfer=request.transfer,
                screenshot=request.screenshot,
                verify_only=request.verify_only,
                shutdown=request.shutdown,
            )
        return live.console_bundle(
            paths.bundle,
            paths.data,
            paths.logs,
            phone_data=_absolute(request.phone_data),
            allow_other_build=request.allow_other_build,
            exec_command=request.exec_command,
            transfer=request.transfer,
            screenshot=request.screenshot,
            verify_only=request.verify_only,
            shutdown=request.shutdown,
            connection=paths.connection,
            log=paths.log,
        )
    if isinstance(paths, SelectedConnection):
        fail("This operation requires a selected runtime bundle")
    if isinstance(request, CardRequest):
        from .card import run_card  # noqa: PLC0415 -- selected runtime action.

        return run_card(
            replace(
                request,
                phone_data=_absolute(request.phone_data),
            ),
            paths.bundle,
            paths.data,
            paths.logs,
            card_bundle=paths.card_bundle,
            confirm=confirm_card,
            confirm_feature_loss=confirm_feature_loss,
            log=paths.log,
        )
    from .workflow import run_phone  # noqa: PLC0415 -- selected runtime action.

    if isinstance(request, NandRequest):
        request = replace(
            request,
            phone_data=_absolute(request.phone_data),
            output=_absolute(request.output),
        )
    else:
        request = replace(
            request,
            phone_data=_absolute(request.phone_data),
        )
    return run_phone(request, paths.bundle, paths.data, paths.logs, log=paths.log)
