#!/usr/bin/env python3
"""Capture and verify build-time Kodi executable/source provenance."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path


def run_git(source: Path, *args: str) -> bytes:
    return subprocess.run(["git", "-C", str(source), *args], check=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout


def source_snapshot(source: Path) -> dict:
    source = source.resolve(strict=True)
    head = run_git(source, "rev-parse", "HEAD").decode().strip()
    branch = run_git(source, "branch", "--show-current").decode().strip()
    tracked_diff = run_git(source, "diff", "--binary", "HEAD", "--")
    tracked_sha = hashlib.sha256(tracked_diff).hexdigest()
    untracked = run_git(source, "ls-files", "--others", "--exclude-standard", "-z")
    untracked_hash = hashlib.sha256()
    paths = sorted(p for p in untracked.split(b"\0") if p)
    for raw in paths:
        relative = raw.decode(errors="surrogateescape")
        path = source / relative
        untracked_hash.update(len(raw).to_bytes(8, "little"))
        untracked_hash.update(raw)
        if path.is_symlink():
            payload = os.readlink(path).encode(errors="surrogateescape")
            untracked_hash.update(b"L" + payload)
        elif path.is_file():
            untracked_hash.update(b"F")
            with path.open("rb") as stream:
                for block in iter(lambda: stream.read(1024 * 1024), b""):
                    untracked_hash.update(block)
        else:
            untracked_hash.update(b"?")
    untracked_sha = untracked_hash.hexdigest()
    dirty = hashlib.sha256()
    for value in (head.encode(), tracked_sha.encode(), untracked_sha.encode()):
        dirty.update(len(value).to_bytes(8, "little"))
        dirty.update(value)
    dvd_message = (source / "xbmc/cores/VideoPlayer/DVDMessage.cpp").read_text(errors="replace")
    recorder = (source / "xbmc/utils/FlightRecorder.cpp").read_text(errors="replace")
    barrier_instrumentation = (
        "FlightAvStartupReason::AUDIO_SYNC_BARRIER" in dvd_message and
        "FlightRecorderProfile::AV_STARTUP_QUALIFICATION" in dvd_message
    )
    profile_instrumentation = "AV_STARTUP_QUALIFICATION" in recorder
    return {
        "source_revision": head,
        "source_branch": branch,
        "tracked_diff_sha256": tracked_sha,
        "untracked_content_sha256": untracked_sha,
        "dirty_source_fingerprint": dirty.hexdigest(),
        "untracked_file_count": len(paths),
        "barrier_instrumentation_available": barrier_instrumentation,
        "av_profile_instrumentation_available": profile_instrumentation,
    }


def binary_identity(binary: Path) -> dict:
    binary = binary.resolve(strict=True)
    sha = hashlib.sha256()
    with binary.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            sha.update(block)
    build_id = ""
    try:
        output = subprocess.run(["readelf", "-n", str(binary)], check=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                text=True).stdout
        match = re.search(r"Build ID:\s*([0-9a-fA-F]+)", output)
        build_id = match.group(1).lower() if match else ""
    except (OSError, subprocess.CalledProcessError):
        pass
    return {"binary_path_at_build": str(binary), "binary_sha256": sha.hexdigest(),
            "elf_build_id": build_id}


def write_provenance(source: Path, binary: Path, output: Path, embedded_identity: str) -> dict:
    data = {"schema": 1, **source_snapshot(source), **binary_identity(binary),
            "embedded_build_identity": embedded_identity,
            "recorder_schema": 4}
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = output.with_suffix(output.suffix + ".partial")
    temporary.write_text(json.dumps(data, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    os.replace(temporary, output)
    return data


def verify_provenance(source: Path, binary: Path, sidecar: Path) -> tuple[dict, list[str]]:
    errors = []
    try:
        built = json.loads(sidecar.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        return {}, [f"BUILD_PROVENANCE_MISSING_OR_INVALID:{exc}"]
    current = {**source_snapshot(source), **binary_identity(binary)}
    if built.get("schema") != 1:
        errors.append("BUILD_PROVENANCE_SCHEMA")
    comparisons = {}
    for key in ("binary_sha256", "elf_build_id", "source_revision", "tracked_diff_sha256",
                "untracked_content_sha256", "dirty_source_fingerprint"):
        expected = built.get(key)
        observed = current.get(key)
        comparisons[key] = {"build_record": expected, "observed_now": observed}
        if not expected or expected != observed:
            errors.append(
                f"BUILD_SOURCE_MISMATCH:{key}:build_record={json.dumps(expected, sort_keys=True)}:"
                f"observed_now={json.dumps(observed, sort_keys=True)}")
    if not built.get("barrier_instrumentation_available"):
        errors.append("BARRIER_INSTRUMENTATION_UNAVAILABLE_IN_BUILD_SOURCE")
    if not built.get("av_profile_instrumentation_available"):
        errors.append("AV_PROFILE_INSTRUMENTATION_UNAVAILABLE_IN_BUILD_SOURCE")
    return {**built, "current_source": current, "comparisons": comparisons,
            "source_verified": not errors,
            "verification_errors": errors}, errors


def main() -> int:
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="command", required=True)
    write = sub.add_parser("write")
    write.add_argument("--source", type=Path, required=True)
    write.add_argument("--binary", type=Path, required=True)
    write.add_argument("--output", type=Path, required=True)
    write.add_argument("--embedded-build-identity", required=True)
    verify = sub.add_parser("verify")
    verify.add_argument("--source", type=Path, required=True)
    verify.add_argument("--binary", type=Path, required=True)
    verify.add_argument("--sidecar", type=Path, required=True)
    args = parser.parse_args()
    try:
        if args.command == "write":
            result = write_provenance(args.source, args.binary, args.output,
                                      args.embedded_build_identity)
            errors = []
        else:
            result, errors = verify_provenance(args.source, args.binary, args.sidecar)
        print(json.dumps(result, sort_keys=True))
        if errors:
            print("source_provenance=SOURCE_UNVERIFIED " + ",".join(errors), file=sys.stderr)
            return 1
        print("source_provenance=VERIFIED", file=sys.stderr)
        return 0
    except (OSError, subprocess.CalledProcessError, ValueError) as exc:
        print(f"source_provenance=SOURCE_UNVERIFIED error={exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
