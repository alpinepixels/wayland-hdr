#!/usr/bin/env python3
"""Fail-closed validation for supervised Kodi Vulkan flight archives."""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path


PROFILES = {"FULL", "CLOCK_CADENCE", "VULKAN_PRESENTATION", "SHUTDOWN_OWNERSHIP",
            "SLOT_ADMISSION", "OWNER_PROGRESS", "RENDERER_COMPARISON"}
COUNTERS = ("attempted", "recorded", "overwritten", "uncommitted", "write_failures", "dropped")
SHA256 = re.compile(r"^[0-9a-fA-F]{64}$")


def validate_summary(summary):
    errors = []
    if not isinstance(summary, dict):
        return ["analysis summary must be a JSON object"]
    if type(summary.get("schema")) is not int or summary["schema"] != 2:
        errors.append("analysis schema must be integer 2")
    if type(summary.get("recorder_schema")) is not int or summary["recorder_schema"] != 2:
        errors.append("recorder_schema must be integer 2")
    profile = summary.get("profile")
    if not isinstance(profile, str) or profile not in PROFILES:
        errors.append("profile is missing or unsupported")
    if summary.get("profile_valid") is not True:
        errors.append("profile_valid must be true")
    if summary.get("trace_complete") is not True:
        errors.append("trace_complete must be true")
    values = {}
    for key in COUNTERS:
        value = summary.get(key)
        if type(value) is not int or value < 0:
            errors.append(f"{key} must be a present non-negative integer")
        else:
            values[key] = value
    if len(values) == len(COUNTERS):
        for key in ("overwritten", "uncommitted", "write_failures", "dropped"):
            if values[key] != 0:
                errors.append(f"{key} is nonzero ({values[key]})")
        if values["attempted"] != values["recorded"]:
            errors.append("attempted and recorded counts differ")
        if values["uncommitted"] != values["dropped"]:
            errors.append("uncommitted and dropped counts disagree")
    if summary.get("row_count_matches_header") is not True:
        errors.append("row_count_matches_header must be true")
    if type(summary.get("event_count")) is not int or summary.get("event_count", 0) <= 0:
        errors.append("event_count must prove a non-empty current flight trace")
    return errors


def _member_text(archive, member):
    result = subprocess.run(["tar", "--zstd", "-xOf", str(archive), member],
                            check=True, capture_output=True, text=True)
    return result.stdout


def validate_archive(archive, expected_sha, expected_head):
    archive = Path(archive)
    errors = []
    if not SHA256.fullmatch(expected_sha or ""):
        return ["expected executable SHA-256 is required and must contain 64 hex digits"]
    if not re.fullmatch(r"[0-9a-fA-F]{40}", expected_head or ""):
        return ["expected source HEAD is required and must contain 40 hex digits"]
    if not archive.is_file():
        return [f"archive is missing: {archive}"]
    try:
        subprocess.run(["zstd", "-q", "-t", str(archive)], check=True, capture_output=True)
        listing = subprocess.run(["tar", "--zstd", "-tf", str(archive)], check=True,
                                 capture_output=True, text=True).stdout.splitlines()
    except (OSError, subprocess.CalledProcessError) as exc:
        return [f"archive compression or tar validation failed: {exc}"]

    def find(suffix):
        matches = [item for item in listing if item.endswith(suffix)]
        return matches[0] if len(matches) == 1 else None

    names = {
        "summary": find("/analysis-summary.txt"),
        "head": find("/source-head.txt"),
        "binary": find("/binary-sha256.txt"),
        "provenance": find("/source-tree-provenance.txt"),
        "diff": find("/source-diff.patch"),
        "status": find("/source-status.txt"),
        "trace": find("/kodi/vulkan-flight.jsonl"),
        "runtime": find("/kodi/runtime-selection-evidence.txt"),
        "log_status": find("/kodi/kodi-log-status.txt"),
        "kodi_log": find("/kodi/kodi.log"),
    }
    for name, member in names.items():
        if not member:
            errors.append(f"archive must contain exactly one required {name} member")
    if errors:
        return errors

    try:
        summary = json.loads(_member_text(archive, names["summary"]))
    except (json.JSONDecodeError, OSError, subprocess.CalledProcessError) as exc:
        return [f"analysis summary is invalid or unreadable: {exc}"]
    errors.extend(validate_summary(summary))

    try:
        trace_text = _member_text(archive, names["trace"])
        trace_lines = [line for line in trace_text.splitlines() if line.strip()]
        trace_header = json.loads(trace_lines[0]) if trace_lines else {}
        trace_events = [json.loads(line) for line in trace_lines[1:]]
        runtime_text = _member_text(archive, names["runtime"])
        log_status = _member_text(archive, names["log_status"])
        current_log = _member_text(archive, names["kodi_log"])
    except (json.JSONDecodeError, OSError, subprocess.CalledProcessError, IndexError) as exc:
        return errors + [f"current-run trace or startup evidence is invalid/unreadable: {exc}"]
    if trace_header.get("schema") not in (1, 2):
        errors.append("flight trace has no supported recorder header")
    if len(trace_events) != summary.get("event_count"):
        errors.append("flight trace event count does not match analyzer summary")
    if not any(event.get("component") in (10, 15) for event in trace_events):
        errors.append("flight trace contains no decoder or video-producer playback events")
    if not log_status.startswith("CURRENT_RUN "):
        errors.append("profile kodi.log is stale or missing and cannot prove this run")
    if "Starting Kodi (" not in runtime_text or "Starting Kodi (" not in current_log:
        errors.append("current-run Kodi startup marker is absent")
    if not re.search(r"RENDERER-SELECTION .*result=ACCEPTED", runtime_text):
        errors.append("accepted current-run renderer selection is absent")
    if not re.search(r"VIDEO-DECODE .*selected=", runtime_text):
        errors.append("current-run decoder selection is absent")
    if not re.search(r"GUI-OUTPUT .*result=ACCEPTED", runtime_text):
        errors.append("accepted current-run GUI output selection is absent")

    try:
        source_head = _member_text(archive, names["head"]).strip().lower()
        binary_text = _member_text(archive, names["binary"]).strip().split()
        provenance = _member_text(archive, names["provenance"])
    except (OSError, subprocess.CalledProcessError) as exc:
        return errors + [f"provenance members could not be read: {exc}"]
    if source_head != expected_head.lower():
        errors.append("archived source HEAD differs from the preflight HEAD")
    if not binary_text or not SHA256.fullmatch(binary_text[0]):
        errors.append("archived binary-sha256.txt lacks a valid executable hash")
    elif binary_text[0].lower() != expected_sha.lower():
        errors.append("archived executable SHA-256 differs from the independently supplied hash")
    if f"head={expected_head}" not in provenance and f"head={expected_head.lower()}" not in provenance.lower():
        errors.append("source-tree provenance does not identify the expected HEAD")
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("--expected-sha", required=True)
    parser.add_argument("--expected-head", required=True)
    args = parser.parse_args()
    errors = validate_archive(args.archive, args.expected_sha, args.expected_head)
    if errors:
        print("CAPTURE_NOT_QUALIFIED")
        for error in errors:
            print(f"- {error}")
        return 1
    print("CAPTURE_QUALIFIED: archive, integrity metadata, source HEAD and executable fingerprint match")
    return 0


if __name__ == "__main__":
    sys.exit(main())
