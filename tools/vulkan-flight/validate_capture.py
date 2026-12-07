#!/usr/bin/env python3
"""Fail-closed validation for supervised Kodi Vulkan flight archives."""
import argparse
import json
import re
import struct
import subprocess
import sys
from pathlib import Path

from qualification_contract import (AV_FAMILIES, AV_REQUIRED_WHEN_EXERCISED, VIDEO_FAMILIES,
                                    barrier_status, decoder_selection_present,
                                    renderer_selection_present)


PROFILES = {"FULL", "CLOCK_CADENCE", "VULKAN_PRESENTATION", "SHUTDOWN_OWNERSHIP",
            "SLOT_ADMISSION", "OWNER_PROGRESS", "RENDERER_COMPARISON", "GUI_NAVIGATION",
            "VIDEO_QUALIFICATION", "AV_STARTUP_QUALIFICATION", "GUI_CAUSALITY",
            "APPLICATION_LATENCY", "DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE"}
COUNTERS = ("attempted", "recorded", "overwritten", "uncommitted", "write_failures", "dropped")
SHA256 = re.compile(r"^[0-9a-fA-F]{64}$")


def validate_summary(summary):
    errors = []
    if not isinstance(summary, dict):
        return ["analysis summary must be a JSON object"]
    if type(summary.get("schema")) is not int or summary["schema"] != 2:
        errors.append("analysis schema must be integer 2")
    if type(summary.get("recorder_schema")) is not int or summary["recorder_schema"] not in (2, 3, 4):
        errors.append("recorder_schema must be integer 2, 3 or 4")
    if summary.get("recorder_schema") in (3, 4) and (type(summary.get("filtered")) is not int or
                                                      summary["filtered"] < 0):
        errors.append("filtered count must be a non-negative integer")
    profile = summary.get("profile")
    if not isinstance(profile, str) or profile not in PROFILES:
        errors.append("profile is missing or unsupported")
    if profile == "VIDEO_QUALIFICATION" and summary.get("recorder_schema") != 4:
        errors.append("VIDEO_QUALIFICATION requires recorder schema 4 counter semantics")
    if profile == "AV_STARTUP_QUALIFICATION" and summary.get("recorder_schema") != 4:
        errors.append("AV_STARTUP_QUALIFICATION requires recorder schema 4 counter semantics")
    diagnostic_only = summary.get("capture_mode") == "NON_QUALIFICATION_DIAGNOSTIC"
    if profile in ("VIDEO_QUALIFICATION", "AV_STARTUP_QUALIFICATION") and diagnostic_only:
        if summary.get("qualification_status") != "NOT_QUALIFIED_DIAGNOSTIC":
            errors.append("diagnostic-only capture must remain NOT_QUALIFIED_DIAGNOSTIC")
        if summary.get("diagnostic_status") != "VALID_DIAGNOSTIC_CAPTURE":
            errors.append("diagnostic-only capture is incomplete")
        for field in ("binary_path", "launched_binary_path", "binary_sha256", "elf_build_id",
                      "embedded_build_identity"):
            if not isinstance(summary.get(field), str) or not summary.get(field):
                errors.append(f"diagnostic summary lacks observed {field}")
        if summary.get("source_verified") is True and not summary.get("provenance_errors"):
            # Explicit diagnostic mode is still not a qualification claim; a valid
            # provenance record may be present, but the status must remain diagnostic.
            pass
    elif profile in ("VIDEO_QUALIFICATION", "AV_STARTUP_QUALIFICATION"):
        if summary.get("capture_mode") != "STRICT_QUALIFICATION":
            errors.append("qualification profile must declare strict or diagnostic-only mode")
        if summary.get("source_verified") is not True:
            errors.append("qualification executable/source provenance is SOURCE_UNVERIFIED")
        for field in ("binary_path", "binary_sha256", "elf_build_id", "embedded_build_identity",
                      "source_revision", "dirty_source_fingerprint"):
            if not isinstance(summary.get(field), str) or not summary.get(field):
                errors.append(f"qualification summary lacks {field}")
        if summary.get("embedded_build_identity_match") is not True:
            errors.append("embedded Kodi build identity does not match the launched executable")
        if summary.get("qualification_status") != "VALID_FOR_QUALIFICATION":
            errors.append("qualification summary does not report VALID_FOR_QUALIFICATION")
    elif profile in ("DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE"):
        if summary.get("capture_mode") != "PERFORMANCE_CAPTURE":
            errors.append("performance profile must declare PERFORMANCE_CAPTURE mode")
        if summary.get("performance_status") != "COMPLETE":
            errors.append("bounded performance aggregates are missing or incomplete")
        if (type(summary.get("performance_aggregate_rows")) is not int or
                summary.get("performance_aggregate_rows", 0) <= 0):
            errors.append("performance profile has no aggregate rows")
        if summary.get("source_verified") is not True:
            errors.append("performance executable/source provenance is SOURCE_UNVERIFIED")
        for field in ("binary_path", "binary_sha256", "elf_build_id", "embedded_build_identity",
                      "source_revision", "dirty_source_fingerprint"):
            if not isinstance(summary.get(field), str) or not summary.get(field):
                errors.append(f"performance summary lacks {field}")
        if summary.get("embedded_build_identity_match") is not True:
            errors.append("embedded Kodi build identity does not match the launched executable")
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
        if summary.get("recorder_schema") == 4:
            capacity = summary.get("capacity")
            selected = summary.get("selected")
            filtered = summary.get("filtered")
            occupancy = summary.get("highest_occupancy")
            if type(selected) is not int or selected < 0:
                errors.append("selected must be a present non-negative integer for schema 4")
            if type(filtered) is not int or filtered < 0:
                errors.append("filtered must be a present non-negative integer for schema 4")
            if type(occupancy) is not int or occupancy < 0:
                errors.append("highest_occupancy must be a present non-negative integer for schema 4")
            if type(capacity) is not int or capacity <= 0:
                errors.append("capacity must be positive for schema 4")
            elif type(occupancy) is int and occupancy > capacity:
                errors.append("highest_occupancy must be between zero and capacity")
            if type(occupancy) is int and type(selected) is int and occupancy > selected:
                errors.append("highest_occupancy cannot exceed selected events")
            if type(selected) is int and type(filtered) is int and values["attempted"] != selected + filtered:
                errors.append("attempted, selected and filtered counters do not reconcile")
            if type(selected) is int and selected != values["recorded"] + values["overwritten"] + values["dropped"]:
                errors.append("selected, recorded, overwritten and dropped counters do not reconcile")
        elif values["attempted"] != values["recorded"]:
            errors.append("attempted and recorded counts differ")
        if values["uncommitted"] != values["dropped"]:
            errors.append("uncommitted and dropped counts disagree")
    if summary.get("row_count_matches_header") is not True:
        errors.append("row_count_matches_header must be true")
    minimum_events = 0 if diagnostic_only else 1
    if type(summary.get("event_count")) is not int or summary.get("event_count", -1) < minimum_events:
        errors.append("event_count must prove a non-empty current flight trace")
    return errors


def _member_text(archive, member):
    result = subprocess.run(["tar", "--zstd", "-xOf", str(archive), member],
                            check=True, capture_output=True, text=True)
    return result.stdout


def _member_bytes(archive, member):
    result = subprocess.run(["tar", "--zstd", "-xOf", str(archive), member],
                            check=True, capture_output=True)
    return result.stdout


def validate_archive(archive, expected_sha, expected_head, capture_mode="strict"):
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
        "summary": find("/qualification-summary.json"),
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
    diagnostic_only = summary.get("capture_mode") == "NON_QUALIFICATION_DIAGNOSTIC"
    expected_mode = "diagnostic-only" if diagnostic_only else "strict"
    if capture_mode != expected_mode:
        errors.append(f"validator mode mismatch: requested={capture_mode} archive={expected_mode}")
    qualification_capture = summary.get("profile") in (
        "VIDEO_QUALIFICATION", "AV_STARTUP_QUALIFICATION",
        "DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE")
    if qualification_capture:
        names.update({
            "sidecar": find("/kodi/vulkan-flight.jsonl.flightbin"),
            "build_provenance": find("/build/binary-build-provenance.json"),
            "source_verification": find("/build/source-provenance-verification.json"),
            "integrity": find("/kodi/recorder-integrity.txt"),
            "capture_status": find("/capture-status.txt"),
        })
        for name in ("sidecar", "build_provenance", "source_verification", "integrity",
                     "capture_status"):
            if not names[name]:
                errors.append(f"archive must contain exactly one required {name} member")
        if errors:
            return errors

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
    if trace_header.get("schema") not in (1, 2, 3, 4):
        errors.append("flight trace has no supported recorder header")
    if len(trace_events) != summary.get("event_count"):
        errors.append("flight trace event count does not match analyzer summary")
    if (not diagnostic_only and summary.get("profile") not in
            ("DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE") and
            not any(event.get("component") in (10, 15) for event in trace_events)):
        errors.append("flight trace contains no decoder or video-producer playback events")
    if not diagnostic_only and summary.get("profile") == "VIDEO_QUALIFICATION":
        for family, predicate in VIDEO_FAMILIES.items():
            if not any(predicate(event) for event in trace_events):
                errors.append(f"VIDEO_QUALIFICATION trace lacks required family {family}")
    if not diagnostic_only and summary.get("profile") == "AV_STARTUP_QUALIFICATION":
        for family, predicate in VIDEO_FAMILIES.items():
            if not any(predicate(event) for event in trace_events):
                errors.append(f"AV_STARTUP_QUALIFICATION trace lacks required family {family}")
        for family, predicate in AV_FAMILIES.items():
            if family not in AV_REQUIRED_WHEN_EXERCISED and not any(
                    predicate(event) for event in trace_events):
                errors.append(f"AV_STARTUP_QUALIFICATION trace lacks required family {family}")
        barrier_events = [event for event in trace_events
                          if event.get("component") == 8 and event.get("reason") == 610]
        instrumentation_available = summary.get("barrier_instrumentation_available") is True
        observed_status = barrier_status(trace_events, instrumentation_available)
        if summary.get("barrier_status") != observed_status:
            errors.append("barrier_status disagrees with exact records and build capability")
        if observed_status == "SOURCE_UNVERIFIED":
            errors.append("barrier producer is not proven in the captured build source")
        elif observed_status == "EXERCISED" and not any(
                event.get("event") == 1 for event in barrier_events):
            errors.append("barrier record lacks the constructor/admission event")
    if summary.get("profile") == "GUI_NAVIGATION":
        navigation_observation = find("/kodi/gui-navigation-observation.txt")
        if not navigation_observation:
            errors.append("GUI_NAVIGATION archive lacks operator navigation observation")
        else:
            observation = _member_text(archive, navigation_observation)
            if "operator_performed_home_navigation=1" in observation:
                families = {
                    "GUI_ACTION_DISPATCH": (21, 12, 23),
                    "GUI_NAVIGATION_KEY_ACTION": (21, 12, 42),
                    "GUI_NAVIGATION_CONTENT": (21, 12, 43),
                    "GUI_NAVIGATION_COMPOSITION": (13, 12, 44),
                    "GUI_NAVIGATION_GPU_SUBMIT": (13, 3, 45),
                    "GUI_NAVIGATION_GPU_COMPLETE": (13, 4, 46),
                    "GUI_NAVIGATION_OUTPUT_SUBMIT": (5, 3, 47),
                    "GUI_NAVIGATION_OUTPUT_COMPLETE": (5, 4, 48),
                    "GUI_NAVIGATION_WSI_PRESENT": (6, None, 49),
                    "WAYLAND_PRESENTED_OR_DISCARDED": (6, None, 0),
                }
                for family, (component, event_id, reason) in families.items():
                    if not any(event.get("component") == component and
                               event.get("reason") == reason and
                               (event_id is None or event.get("event") == event_id) and
                               (family != "WAYLAND_PRESENTED_OR_DISCARDED" or
                                event.get("event") in (4, 5))
                               for event in trace_events):
                        errors.append(f"GUI_NAVIGATION trace lacks required family {family}")
            elif "operator_performed_home_navigation=0" not in observation:
                errors.append("GUI_NAVIGATION operator observation is missing or unknown")
    if not log_status.startswith("CURRENT_RUN "):
        errors.append("profile kodi.log is stale or missing and cannot prove this run")
    if "Starting Kodi (" not in runtime_text or "Starting Kodi (" not in current_log:
        errors.append("current-run Kodi startup marker is absent")
    if not renderer_selection_present(runtime_text, summary.get("requested_renderer") or "auto"):
        errors.append("accepted current-run renderer selection is absent")
    if not decoder_selection_present(runtime_text):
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
    if summary.get("profile") in ("VIDEO_QUALIFICATION", "AV_STARTUP_QUALIFICATION",
                                    "DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE"):
        try:
            build_provenance = json.loads(_member_text(archive, names["build_provenance"]))
            source_verification = json.loads(_member_text(archive, names["source_verification"]))
            capture_status = _member_text(archive, names["capture_status"])
            integrity = _member_text(archive, names["integrity"])
            sidecar = _member_bytes(archive, names["sidecar"])
            sidecar_header = struct.unpack("<8sIIQQQQQQQII", sidecar[:80])
        except (json.JSONDecodeError, OSError, subprocess.CalledProcessError,
                struct.error, TypeError) as exc:
            errors.append(f"build provenance or recorder sidecar is missing/invalid: {exc}")
        else:
            if diagnostic_only:
                if summary.get("source_verified") != source_verification.get("source_verified"):
                    errors.append("diagnostic summary source status differs from provenance verification")
                if build_provenance.get("provenance_available") is False and not \
                        summary.get("provenance_errors"):
                    errors.append("missing build provenance was not recorded as an explicit error")
                if summary.get("binary_sha256", "").lower() != expected_sha.lower():
                    errors.append("diagnostic executable SHA-256 differs from independently supplied hash")
                startup_identity = re.search(r"\bGit:([^\s)]+)", current_log)
                if not startup_identity or startup_identity.group(1) != \
                        summary.get("embedded_build_identity"):
                    errors.append("diagnostic runtime identity differs from the archived Kodi log")
            else:
                if source_verification.get("source_verified") is not True:
                    errors.append("build-time and captured source fingerprints do not match")
                for key in ("binary_sha256", "elf_build_id", "embedded_build_identity",
                            "source_revision", "dirty_source_fingerprint"):
                    if summary.get(key) != build_provenance.get(key):
                        errors.append(f"qualification summary and build provenance differ: {key}")
                if build_provenance.get("source_revision", "").lower() != expected_head.lower():
                    errors.append("build-time source HEAD differs from independently supplied HEAD")
                if source_verification.get("current_source", {}).get("dirty_source_fingerprint") != \
                        build_provenance.get("dirty_source_fingerprint"):
                    errors.append("current source fingerprint differs from the executable build input")
                if summary.get("binary_sha256", "").lower() != expected_sha.lower():
                    errors.append("qualification summary executable hash differs from expected hash")
            if summary.get("binary_path") != summary.get("launched_binary_path"):
                errors.append("recorded launched executable path is inconsistent")
            if summary.get("recorder_session") != sidecar_header[4]:
                errors.append("recorder session differs between summary and sidecar")
            if sidecar_header[0] != b"KODIFLT1" or sidecar_header[1] != 4 or \
                    sidecar_header[2] != 136:
                errors.append("recorder sidecar schema or record size is unsupported")
            sidecar_capacity, sidecar_selected, sidecar_overwritten = (
                sidecar_header[3], sidecar_header[5], sidecar_header[6])
            sidecar_failures, sidecar_filtered, sidecar_occupancy = (
                sidecar_header[7], sidecar_header[8], sidecar_header[9])
            sidecar_profile, sidecar_valid = sidecar_header[10], sidecar_header[11]
            profile_codes = {"FULL": 0, "CLOCK_CADENCE": 1, "VULKAN_PRESENTATION": 2,
                             "SHUTDOWN_OWNERSHIP": 3, "SLOT_ADMISSION": 4,
                             "OWNER_PROGRESS": 5, "RENDERER_COMPARISON": 6,
                             "GUI_NAVIGATION": 7, "VIDEO_QUALIFICATION": 8,
                             "AV_STARTUP_QUALIFICATION": 9, "GUI_CAUSALITY": 10,
                             "APPLICATION_LATENCY": 11, "DATABASE_PERFORMANCE": 12,
                             "MEMORY_PERFORMANCE": 13}
            expected_sidecar_bytes = 80 + sidecar_capacity * sidecar_header[2]
            if len(sidecar) != expected_sidecar_bytes:
                errors.append("recorder sidecar byte length does not match capacity")
            if (sidecar_capacity != summary.get("capacity") or
                    sidecar_selected != summary.get("selected") or
                    sidecar_overwritten != summary.get("overwritten") or
                    sidecar_failures != summary.get("write_failures") or
                    sidecar_filtered != summary.get("filtered") or
                    sidecar_occupancy != summary.get("highest_occupancy") or
                    sidecar_profile != profile_codes.get(summary.get("profile")) or
                    sidecar_valid != 1):
                errors.append("recorder sidecar counters/profile differ from qualification summary")
            for key in ("capacity", "recorded", "attempted", "selected", "overwritten",
                        "write_failures", "filtered", "highest_occupancy", "dropped",
                        "session", "profile", "profile_valid"):
                summary_key = "recorder_session" if key == "session" else key
                if trace_header.get(key) != summary.get(summary_key):
                    errors.append(f"trace header and qualification summary differ: {key}")
            if "capture_status=CAPTURED" not in capture_status:
                errors.append("archive is not marked CAPTURED")
            if diagnostic_only:
                if "capture_mode=NON_QUALIFICATION_DIAGNOSTIC" not in capture_status:
                    errors.append("capture status does not declare diagnostic-only mode")
                if "qualification_status=NOT_QUALIFIED_DIAGNOSTIC" not in capture_status:
                    errors.append("capture status incorrectly promotes a diagnostic capture")
                if "diagnostic_status=VALID_DIAGNOSTIC_CAPTURE" not in capture_status:
                    errors.append("capture status does not mark diagnostic integrity valid")
            elif summary.get("profile") in ("DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE"):
                if "capture_mode=PERFORMANCE_CAPTURE" not in capture_status:
                    errors.append("capture status does not identify a performance capture")
                if "performance_status=COMPLETE" not in capture_status:
                    errors.append("capture status does not report complete bounded aggregates")
            elif "qualification_status=VALID_FOR_QUALIFICATION" not in capture_status:
                errors.append("capture status does not mark the archive valid for qualification")
            if "capture_qualification=FAILED" in integrity:
                errors.append("inline recorder integrity validation failed")
            startup_identity = re.search(r"\bGit:([^\s)]+)", current_log)
            expected_identity = (summary.get("embedded_build_identity") if diagnostic_only else
                                 build_provenance.get("embedded_build_identity"))
            if not startup_identity or startup_identity.group(1) != expected_identity:
                errors.append("Kodi startup log identity does not match build-time embedded identity")
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("--expected-sha", required=True)
    parser.add_argument("--expected-head", required=True)
    parser.add_argument("--capture-mode", choices=("strict", "diagnostic-only"),
                        default="strict")
    args = parser.parse_args()
    # The summary is the archive's explicit mode declaration; require the command-line
    # validator mode to agree so diagnostic evidence cannot be accidentally promoted.
    errors = validate_archive(args.archive, args.expected_sha, args.expected_head,
                              args.capture_mode)
    if errors:
        print("CAPTURE_NOT_QUALIFIED")
        for error in errors:
            print(f"- {error}")
        return 1
    if args.capture_mode == "diagnostic-only":
        print("CAPTURE_DIAGNOSTIC_ONLY_VALID: archive integrity is consistent; source qualification is not claimed")
    else:
        print("CAPTURE_QUALIFIED: archive, integrity metadata, source HEAD and executable fingerprint match")
    return 0


if __name__ == "__main__":
    sys.exit(main())
