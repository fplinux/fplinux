#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compile translator metadata into an installed FPLinux language definition."""

from __future__ import annotations

import argparse
import re
from pathlib import Path

import cbor2

TEXT_FIELDS = ("name", "lang", "decimal", "date.long", "date.short")
FLAG_FIELDS = ("system", "input")
ARRAY_FIELDS = {
    "input.indicator": tuple(f"input.indicator.{mode}" for mode in ("sentence", "lower", "upper")),
    "weekday": tuple(f"weekday.{index}" for index in range(7)),
    "month": tuple(f"month.{index}" for index in range(1, 13)),
    "month.genitive": tuple(f"month.genitive.{index}" for index in range(1, 13)),
    "multitap": tuple(f"multitap.{index}" for index in range(10)),
}
SOURCE_FIELDS = frozenset((*TEXT_FIELDS, *FLAG_FIELDS)).union(*ARRAY_FIELDS.values())


def unescape(match: re.Match[str]) -> str:
    if match.group() != r"\\":
        msg = "expected a doubled backslash"
        raise ValueError(msg)
    return "\\"


def add_source_field(line: str, values: dict[str, str]) -> None:
    key, separator, value = line.partition("=")
    if not separator or not re.fullmatch(r"[a-zA-Z0-9._-]+", key):
        msg = "expected key=value"
        raise ValueError(msg)
    value = re.sub(r"\\.?", unescape, value)
    if re.search(r"[\x00-\x1f\x7f-\x9f]", value):
        msg = "language text contains a control character"
        raise ValueError(msg)
    if key not in SOURCE_FIELDS:
        return
    if key in values:
        msg = f"repeated field {key}"
        raise ValueError(msg)
    limit = 63
    if len(value.encode("utf-8")) > limit:
        msg = f"{key} exceeds {limit} bytes"
        raise ValueError(msg)
    values[key] = value


def read_source(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    with path.open(encoding="utf-8", newline="\n") as source:
        for number, raw in enumerate(source, 1):
            line = raw.removesuffix("\n")
            if not line or line.startswith("#"):
                continue
            try:
                add_source_field(line, values)
            except ValueError as error:
                msg = f"{path}:{number}: {error}"
                raise ValueError(msg) from error
    return values


def language_record(values: dict[str, str]) -> dict[str, str | bool | list[str]]:
    record: dict[str, str | bool | list[str]] = {
        key: values[key] for key in TEXT_FIELDS if key in values
    }
    for key in FLAG_FIELDS:
        value = values.get(key)
        if value is None:
            continue
        if value not in ("yes", "no", ""):
            msg = f"{key} must be yes or no"
            raise ValueError(msg)
        record[key] = value == "yes"
    for field, keys in ARRAY_FIELDS.items():
        if any(key in values for key in keys):
            record[field] = [values.get(key, "") for key in keys]
    return record


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="translator metadata")
    parser.add_argument("output", type=Path, help="installed CBOR definition")
    args = parser.parse_args()
    try:
        record = language_record(read_source(args.source))
        args.output.write_bytes(cbor2.dumps(record, canonical=True))
    except (OSError, ValueError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    main()
