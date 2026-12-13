#!/usr/bin/env python3
"""Release labels for the WS Suite inhibit fork.

Tags look like v3.2.1-261010-inhibit (a SourceForge YYMMDD snapshot) or
v3.3.0-beta1-inhibit / v3.3.0-rc1-inhibit. The CMake project version stays
numeric; the tag is the GitHub release and package label.
"""

from __future__ import annotations

import argparse
import json
import re
import sys


LABEL_RE = re.compile(
    r"^(?P<numeric>\d+\.\d+\.\d+)-"
    r"(?P<stamp>(?P<date>\d{6})|(?P<kind>beta|rc)(?P<number>[1-9]\d*))"
    r"-inhibit$"
)
SHA_RE = re.compile(r"^[0-9a-f]{40}$")

# beta < rc < dated snapshot, then the numeric version. Dated snapshots of
# an older line stay behind a higher numeric beta.
CHANNEL_RANK = {"BETA": 0, "RC": 1, "DATED": 2}


def parse_label(label: str) -> dict[str, str]:
    text = label[1:] if label.startswith("v") else label
    match = LABEL_RE.fullmatch(text)
    if match is None:
        raise ValueError(
            "release label must be X.Y.Z-YYMMDD-inhibit, "
            "X.Y.Z-betaN-inhibit, or X.Y.Z-rcN-inhibit"
        )
    date = match.group("date")
    if date is not None:
        month = int(date[2:4])
        day = int(date[4:6])
        if not (1 <= month <= 12 and 1 <= day <= 31):
            raise ValueError(f"YYMMDD stamp is not a calendar date: {date}")
        channel = "DATED"
        stamp = date
    else:
        channel = match.group("kind").upper()
        stamp = match.group("stamp")
    return {
        "label": text,
        "tag": f"v{text}",
        "numeric": match.group("numeric"),
        "channel": channel,
        "stamp": stamp,
        "deb": f"ws-{text}-linux-amd64.deb",
        "exe": f"WS-{text}-win64.exe",
        "deb_artifact": f"ws-{text}-linux-amd64-deb",
        "exe_artifact": f"WS-{text}-win64-installer",
    }


def version_key(label: str) -> tuple[int, ...]:
    info = parse_label(label)
    major, minor, patch = (int(part) for part in info["numeric"].split("."))
    rank = CHANNEL_RANK[info["channel"]]
    if info["channel"] == "DATED":
        number = int(info["stamp"])
    elif info["channel"] == "BETA":
        number = int(info["stamp"].removeprefix("beta"))
    else:
        number = int(info["stamp"].removeprefix("rc"))
    return (major, minor, patch, rank, number)


def plan_release(label: str, existing_tags: list[str]) -> dict[str, object]:
    info = parse_label(label)
    current = version_key(info["label"])
    demote: list[str] = []
    highest = current
    for existing in existing_tags:
        if not existing.startswith("v"):
            continue
        try:
            key = version_key(existing)
        except ValueError:
            continue
        if existing == info["tag"]:
            continue
        if key > highest:
            highest = key
        if key < current:
            demote.append(existing)
    make_latest = current == highest
    return {
        "tag": info["tag"],
        "make_latest": make_latest,
        "prerelease": not make_latest,
        "demote": sorted(demote),
    }


def release_notes(info: dict[str, str], sha: str) -> str:
    if not SHA_RE.fullmatch(sha):
        raise ValueError("Commit SHA must be 40 lowercase hex characters")
    label = info["label"]
    numeric = info["numeric"]
    return f"""# WS {label}

Linux and Windows builds of the low-latency TX Inhibit fork of Uwe DG2YCB's WS Suite.

| Binary | Program |
|---|---|
| `ws` | WS |
| `eme65` | EME65 (CMake target `map65`) |
| `wsmap` | WS-MAP (CMake target `qmap`) |
| `ws_app_version` | Prints the CMake project version (`WS {numeric}`) |

The git tag is the package label. `ws_app_version -v` reports `WS {numeric}` from `project()` in `CMakeLists.txt`; it does not repeat the date, beta number, or `-inhibit` suffix.

GitHub lists this as the **Latest** release when it is the newest `*-inhibit` tag. Older inhibit builds stay downloadable and are marked pre-release. This build is still a test build of WS Suite plus TX Inhibit, not a general-availability release from SourceForge.

## Upstream

WS Suite sources are published by DG2YCB on [SourceForge](https://sourceforge.net/projects/wsjt-x-improved/). Official WSJT-X betas with the same inhibit work are in [wa1hco/wsjtx-inhibit](https://github.com/wa1hco/wsjtx-inhibit).

## Install

| File | Where |
|---|---|
| `{info['exe']}` | Windows 64-bit installer (`C:\\WS\\{label}`) |
| `{info['deb']}` | Ubuntu 24.04 amd64. `sudo apt install ./{info['deb']}` |

## Build

Commit: `{sha}`

GNU GPL v3. Not an official WS Suite or WSJT-X release.
"""


def _parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--label", required=True, help="Release label or v-prefixed tag")
    parser.add_argument("--github-output", action="store_true",
                        help="Write key=value lines for GITHUB_OUTPUT")
    parser.add_argument("--field", default="", help="Print one field and exit")
    parser.add_argument("--notes", action="store_true", help="Write release notes to stdout")
    parser.add_argument("--sha", default="", help="Full commit SHA for --notes")
    parser.add_argument("--plan-release", action="store_true",
                        help="Read existing release tags as JSON on stdin and write a publish plan")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = _parse_args(sys.argv[1:] if argv is None else argv)
    info = parse_label(args.label)
    if args.notes:
        sys.stdout.write(release_notes(info, args.sha))
        return 0
    if args.plan_release:
        existing = json.load(sys.stdin)
        if not isinstance(existing, list) or not all(isinstance(item, str) for item in existing):
            raise ValueError("Expected a JSON list of tag names")
        json.dump(plan_release(args.label, existing), sys.stdout)
        sys.stdout.write("\n")
        return 0
    if args.field:
        if args.field not in info:
            raise ValueError(f"Unknown field: {args.field}")
        print(info[args.field])
        return 0
    if args.github_output:
        for key, value in info.items():
            print(f"{key}={value}")
        return 0
    json.dump(info, sys.stdout)
    sys.stdout.write("\n")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, json.JSONDecodeError) as error:
        print(f"ws release identity error: {error}", file=sys.stderr)
        raise SystemExit(1)
