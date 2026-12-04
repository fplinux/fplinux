# SPDX-License-Identifier: GPL-2.0-only
"""Validate the target audio topology passed to its current consumers."""

from __future__ import annotations

from typing import Any


class AudioPolicyError(ValueError):
    """Reject an incomplete or non-boolean audio policy."""


AUDIO_POLICY_FIELDS = frozenset(
    {"speaker_vibration", "speaker_from_headphones", "headfree_headphones_only"}
)


def audio_policy_from_profile(value: object, *, require_outputs: bool = False) -> dict[str, Any]:
    """Normalize topology for complete and Linux-only target loading."""
    if value is None:
        value = {}
    if not isinstance(value, dict):
        message = "target audio-profile must be a table"
        raise AudioPolicyError(message)
    if require_outputs and "outputs" not in value:
        message = "target audio-profile must declare outputs"
        raise AudioPolicyError(message)
    return validate_audio_policy(
        {
            **{field: value.get(field, False) for field in AUDIO_POLICY_FIELDS},
            "outputs": value.get("outputs", []),
        },
        "target audio-profile",
        require_outputs=require_outputs,
    )


def validate_audio_policy(
    value: object, name: str = "audio policy", *, require_outputs: bool = False
) -> dict[str, Any]:
    """Require a complete topology and normalize the output list."""
    fields = AUDIO_POLICY_FIELDS | {"outputs"}
    if not isinstance(value, dict) or set(value) != fields:
        raise AudioPolicyError(f"{name} must contain exactly: {', '.join(sorted(fields))}")
    result: dict[str, Any] = {}
    for field in sorted(AUDIO_POLICY_FIELDS):
        choice = value[field]
        if not isinstance(choice, bool):
            raise AudioPolicyError(f"{name} {field} must be a boolean")
        result[field] = choice
    outputs = value["outputs"]
    if outputs not in (
        [],
        ["headphones"],
        ["speaker"],
        ["headphones", "speaker"],
        ["speaker", "headphones"],
    ):
        raise AudioPolicyError(f"{name} outputs must list unique supported audio outputs")
    outputs = sorted(outputs)
    if require_outputs and not outputs:
        raise AudioPolicyError(f"{name} outputs must not be empty")
    if result["speaker_vibration"] and "speaker" not in outputs:
        raise AudioPolicyError(f"{name} speaker_vibration requires speaker output")
    if (result["speaker_from_headphones"] or result["headfree_headphones_only"]) and outputs != [
        "headphones",
        "speaker",
    ]:
        raise AudioPolicyError(f"{name} selected topology requires both audio outputs")
    if result["speaker_from_headphones"] and (
        result["speaker_vibration"] or result["headfree_headphones_only"]
    ):
        raise AudioPolicyError(f"{name} headphone-fed speaker has incompatible topology")
    result["outputs"] = outputs
    return result
