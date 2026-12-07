#!/usr/bin/env python3
"""Write a compact qualification summary and final capture validity marker."""

from __future__ import annotations

import argparse
import json
import re
from pathlib import Path

from qualification_contract import (AV_FAMILIES, AV_REQUIRED_FAMILIES,
                                    AV_REQUIRED_WHEN_EXERCISED, VIDEO_FAMILIES,
                                    barrier_status)


def main() -> int:
    parser = argparse.ArgumentParser()
    for name in ("trace", "sidecar", "binary_identity", "build_provenance",
                 "source_verification", "integrity", "kodi_log", "capture_status",
                 "output"):
        parser.add_argument("--" + name.replace("_", "-"), type=Path, required=True)
    parser.add_argument("--profile", required=True)
    parser.add_argument("--capture-mode", choices=("strict", "diagnostic-only"),
                        default="strict")
    parser.add_argument("--renderer", default="unknown")
    parser.add_argument("--kodi-exit-status", type=int, required=True)
    args = parser.parse_args()
    trace_error = ""
    try:
        with args.trace.open(encoding="utf-8") as stream:
            header = json.loads(next(stream))
            counts = {}
            barrier_seen = False
            barrier_admit = False
            performance_rows = 0
            performance_health = []
            rows = 0
            for line in stream:
                if not line.strip():
                    continue
                event = json.loads(line)
                rows += 1
                performance_component = (29 if args.profile == "DATABASE_PERFORMANCE" else
                                         30 if args.profile == "MEMORY_PERFORMANCE" else None)
                if (performance_component is not None and
                        event.get("component") == performance_component and
                        event.get("event") == 12):
                    if event.get("reason") == 65535:
                        performance_health.append(event)
                    elif event.get("reason") in (
                            range(1, 6) if performance_component == 29 else range(1, 7)):
                        performance_rows += 1
                if event.get("component") == 8 and event.get("reason") == 610:
                    barrier_seen = True
                    barrier_admit |= event.get("event") == 1
                for name, predicate in VIDEO_FAMILIES.items():
                    if predicate(event):
                        counts[name] = counts.get(name, 0) + 1
                if args.profile == "AV_STARTUP_QUALIFICATION":
                    for name, predicate in AV_FAMILIES.items():
                        if predicate(event):
                            counts[name] = counts.get(name, 0) + 1
    except (OSError, StopIteration, json.JSONDecodeError, ValueError) as exc:
        trace_error = f"TRACE_MISSING_OR_MALFORMED:{exc}"
        header, counts, rows = {}, {}, 0
        barrier_seen = barrier_admit = False
        performance_rows, performance_health = 0, []
    try:
        build = json.loads(args.build_provenance.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError):
        build = {}
    try:
        verification = json.loads(args.source_verification.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError):
        verification = {}
    try:
        integrity = args.integrity.read_text(encoding="utf-8")
    except OSError:
        integrity = "INTEGRITY_RECORD_MISSING"
    try:
        log = args.kodi_log.read_text(encoding="utf-8", errors="replace")
    except OSError:
        log = ""
    try:
        identity = dict(line.split("=", 1) for line in
                        args.binary_identity.read_text(encoding="utf-8").splitlines()
                        if "=" in line)
    except OSError:
        identity = {}
    try:
        prior_capture_status = args.capture_status.read_text(encoding="utf-8")
    except OSError:
        prior_capture_status = ""

    startup = re.search(r"\bGit:([^\s)]+)", log)
    embedded_match = bool(startup and
                          startup.group(1) == build.get("embedded_build_identity"))
    runtime_identity = startup.group(1) if startup else ""
    instrumentation_available = bool(build.get("barrier_instrumentation_available")) and \
        verification.get("source_verified") is True
    bstatus = barrier_status(
        ({"component": 8, "reason": 610} for _ in range(1 if barrier_seen else 0)),
        instrumentation_available)
    if bstatus == "EXERCISED" and not barrier_admit:
        integrity += "\ncapture_qualification=FAILED reason=AUDIO_SYNC_BARRIER_ADMISSION_MISSING\n"

    selected = header.get("selected", header.get("recorded", 0))
    attempted = header.get("attempted", selected + header.get("filtered", 0))
    recorded = header.get("recorded", rows)
    overwritten = header.get("overwritten", 0)
    dropped = header.get("dropped", header.get("uncommitted", 0))
    write_failures = header.get("write_failures", 0)
    filtered = header.get("filtered", 0)
    counters_ok = (
        attempted == selected + filtered and
        selected == recorded + overwritten + dropped and
        rows == recorded and not overwritten and not dropped and not write_failures
    )
    profile_ok = header.get("profile") == args.profile and header.get("profile_valid") is True
    required_missing = []
    qualification_missing = []
    if args.profile == "VIDEO_QUALIFICATION":
        qualification_missing = [name for name, value in VIDEO_FAMILIES.items()
                                 if counts.get(name, 0) == 0]
        if args.capture_mode == "strict":
            required_missing.extend(qualification_missing)
    elif args.profile == "AV_STARTUP_QUALIFICATION":
        qualification_missing = [name for name, value in VIDEO_FAMILIES.items()
                                 if counts.get(name, 0) == 0]
        qualification_missing += [name for name in AV_REQUIRED_FAMILIES
                                  if name not in AV_REQUIRED_WHEN_EXERCISED and
                                  counts.get(name, 0) == 0]
        if bstatus == "EXERCISED" and not barrier_admit:
            qualification_missing.append("AUDIO_SYNC_BARRIER_ADMISSION")
        if bstatus == "SOURCE_UNVERIFIED":
            qualification_missing.append("AUDIO_SYNC_BARRIER_SOURCE_UNVERIFIED")
        if args.capture_mode == "strict":
            required_missing.extend(qualification_missing)
    performance_profile = args.profile in ("DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE")
    health = performance_health[0] if len(performance_health) == 1 else {}
    health_facts = health.get("facts", [])
    performance_complete = (not performance_profile or (
        health.get("result") == 0 and len(health_facts) == 12 and
        health_facts[0] == performance_rows and health_facts[1] == 0 and
        health_facts[2] == 0 and health_facts[3] == 1024 and performance_rows > 0))
    if performance_profile and not performance_complete:
        required_missing.append("PERFORMANCE_AGGREGATION_INCOMPLETE")
    if trace_error:
        required_missing.append(trace_error)
    trace_complete = counters_ok and profile_ok and args.kodi_exit_status == 0 and \
        "capture_qualification=FAILED" not in integrity and not required_missing
    source_verified = verification.get("source_verified") is True
    qualification_profile = args.profile in ("VIDEO_QUALIFICATION", "AV_STARTUP_QUALIFICATION")
    diagnostic_only = args.capture_mode == "diagnostic-only"
    qualification_ok = (qualification_profile and not diagnostic_only and trace_complete and
                        source_verified and embedded_match)
    diagnostic_ok = (diagnostic_only and trace_complete and bool(startup) and
                     bool(identity.get("sha256")) and bool(identity.get("path")))

    provenance_errors = verification.get("verification_errors", [])
    if not isinstance(provenance_errors, list):
        provenance_errors = ["PROVENANCE_ERROR_LIST_INVALID"]
    if not build.get("provenance_available", True):
        provenance_errors = [*provenance_errors,
                             str(build.get("reason", "BUILD_PROVENANCE_UNAVAILABLE"))]
    if not embedded_match:
        logged_identity = runtime_identity or "MISSING"
        built_identity = build.get("embedded_build_identity") or "MISSING"
        provenance_errors = [*provenance_errors,
                             f"EMBEDDED_IDENTITY_MISMATCH:build={built_identity}:runtime={logged_identity}"]

    summary = {
        "schema": 2,
        "capture_mode": ("NON_QUALIFICATION_DIAGNOSTIC" if diagnostic_only else
                         "PERFORMANCE_CAPTURE" if performance_profile else
                         "STRICT_QUALIFICATION" if qualification_profile else
                         "STANDARD_CAPTURE"),
        "diagnostic_status": ("VALID_DIAGNOSTIC_CAPTURE" if diagnostic_ok else
                              "INCOMPLETE_DIAGNOSTIC_CAPTURE" if diagnostic_only else
                              "NOT_REQUESTED"),
        "requested_renderer": args.renderer,
        "recorder_schema": header.get("schema"),
        "profile": header.get("profile"),
        "profile_valid": profile_ok,
        "trace_complete": trace_complete,
        "attempted": attempted,
        "selected": selected,
        "filtered": filtered,
        "recorded": recorded,
        "overwritten": overwritten,
        "uncommitted": dropped,
        "write_failures": write_failures,
        "dropped": dropped,
        "capacity": header.get("capacity", 0),
        "highest_occupancy": header.get("highest_occupancy", 0),
        "event_count": rows,
        "row_count_matches_header": rows == recorded,
        "recorder_session": header.get("session", 0),
        "binary_path": identity.get("path", ""),
        "launched_binary_path": identity.get("launched_path", identity.get("path", "")),
        "binary_sha256": build.get("binary_sha256") or identity.get("sha256", ""),
        "elf_build_id": build.get("elf_build_id") or identity.get("build_id", ""),
        "embedded_build_identity": build.get("embedded_build_identity") or runtime_identity,
        "embedded_build_identity_match": embedded_match,
        "source_revision": build.get("source_revision", ""),
        "dirty_source_fingerprint": build.get("dirty_source_fingerprint", ""),
        "source_verified": source_verified,
        "barrier_instrumentation_available": instrumentation_available,
        "barrier_status": bstatus,
        "barrier_event_count": counts.get("AUDIO_SYNC_BARRIER", 0),
        "family_counts": counts,
        "performance_status": ("COMPLETE" if performance_complete and performance_profile else
                               "INCOMPLETE" if performance_profile else "NOT_APPLICABLE"),
        "performance_aggregate_rows": performance_rows,
        "qualification_missing_families": qualification_missing,
        "missing_required_families": required_missing,
        "provenance_errors": provenance_errors,
        "qualification_status": ("NOT_QUALIFIED_DIAGNOSTIC" if diagnostic_only else
                                  "VALID_FOR_QUALIFICATION" if qualification_ok else
                                  "INVALID_FOR_QUALIFICATION" if qualification_profile else
                                  "NOT_REQUESTED"),
    }
    args.output.write_text(json.dumps(summary, sort_keys=True, indent=2) + "\n",
                           encoding="utf-8")
    reasons = []
    if args.kodi_exit_status != 0:
        reasons.append(f"KODI_EXIT_STATUS_{args.kodi_exit_status}")
    if not counters_ok:
        reasons.append("RECORDER_COUNTER_OR_LOSS_FAILURE")
    if not source_verified:
        reasons.append("SOURCE_UNVERIFIED")
    if not embedded_match:
        reasons.append("EMBEDDED_IDENTITY_MISMATCH")
    if "capture_qualification=FAILED" in integrity:
        reasons.append("REQUIRED_EVIDENCE_OR_INLINE_VALIDATION_FAILED")
    if required_missing:
        reasons.append("MISSING_REQUIRED_EVIDENCE:" + ",".join(required_missing))
    if not profile_ok:
        reasons.append("PROFILE_HEADER_MISMATCH_OR_INVALID")
    if "recorder_initialization=FAILED" in prior_capture_status:
        reasons.append("RECORDER_INITIALIZATION_FAILED")
    args.capture_status.write_text(
        "capture_status=CAPTURED\n"
        f"capture_mode={summary['capture_mode']}\n"
        f"kodi_exit_status={args.kodi_exit_status}\n"
        f"qualification_status={summary['qualification_status']}\n"
        f"diagnostic_status={summary['diagnostic_status']}\n"
        f"performance_status={summary['performance_status']}\n"
        f"recorder_initialization={'FAILED' if 'recorder_initialization=FAILED' in prior_capture_status else 'INITIALIZED_OR_NOT_RECORDED'}\n"
        f"barrier_status={bstatus}\n"
        f"source_provenance={'VERIFIED' if source_verified else 'SOURCE_UNVERIFIED'}\n"
        f"embedded_identity_match={str(embedded_match).lower()}\n"
        f"provenance_errors={','.join(provenance_errors) if provenance_errors else 'none'}\n"
        f"qualification_reasons={','.join(reasons) if reasons else 'none'}\n",
        encoding="utf-8")
    print(f"capture_mode={summary['capture_mode']} "
          f"qualification_status={summary['qualification_status']} "
          f"diagnostic_status={summary['diagnostic_status']} barrier_status={bstatus} "
          f"attempted={attempted} selected={selected} filtered={filtered} recorded={recorded} "
          f"overwritten={overwritten} dropped={dropped} write_failures={write_failures}")
    if diagnostic_only and not diagnostic_ok:
        return 1
    return 0 if (qualification_ok or diagnostic_ok or
                  (not qualification_profile and
                   (not performance_profile or performance_complete))) else 1


if __name__ == "__main__":
    raise SystemExit(main())
