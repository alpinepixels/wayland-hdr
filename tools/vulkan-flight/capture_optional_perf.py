#!/usr/bin/env python3
"""Optional, bounded kernel scheduler/block trace for one supervised Kodi flight."""

from __future__ import annotations

import argparse
import json
import os
import resource
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

stop_requested = False
MAX_SECONDS = 60
MAX_OUTPUT_BYTES = 256 * 1024 * 1024
EVENTS = ("block:block_rq_issue", "sched:sched_switch", "sched:sched_wakeup",
          "sched:sched_waking")


def request_stop(_signum, _frame):
    global stop_requested
    stop_requested = True


def tracefs_events(root: Path) -> set[str]:
    result = set()
    for event in EVENTS:
        system, name = event.split(":", 1)
        if (root / "events" / system / name / "format").is_file():
            result.add(event)
    return result


def capability(perf: str | None, tracefs_root: Path,
               paranoid_path: Path = Path("/proc/sys/kernel/perf_event_paranoid"),
               status_path: Path = Path("/proc/self/status")) -> dict:
    available_events = sorted(tracefs_events(tracefs_root))
    try:
        paranoid = int(paranoid_path.read_text().strip())
    except (OSError, ValueError):
        paranoid = None
    try:
        status = status_path.read_text()
        cap_eff_line = next(line for line in status.splitlines() if line.startswith("CapEff:"))
        cap_eff = int(cap_eff_line.split()[1], 16)
        has_perfmon = bool(cap_eff & (1 << 38))
    except (OSError, ValueError, StopIteration, IndexError):
        has_perfmon = False
    missing = sorted(set(EVENTS) - set(available_events))
    # This is advisory only: the actual perf open is authoritative because perf permissions
    # also depend on kernel configuration, capabilities, and LSM policy.
    permission_advisory = "POSSIBLE" if os.geteuid() == 0 or has_perfmon or \
        (paranoid is not None and paranoid <= 0) else "MAY_BE_RESTRICTED"
    return {
        "perf_path": perf,
        "perf_present": bool(perf),
        "tracefs_root": str(tracefs_root),
        "available_events": available_events,
        "missing_events": missing,
        "perf_event_paranoid": paranoid,
        "cap_perfmon": has_perfmon,
        "permission_advisory": permission_advisory,
        "available": bool(perf) and not missing,
    }


def tracepoint_schemas(root: Path) -> dict[str, str]:
    schemas = {}
    for event in EVENTS:
        system, name = event.split(":", 1)
        path = root / "events" / system / name / "format"
        try:
            schemas[event] = path.read_text()
        except OSError:
            schemas[event] = "UNAVAILABLE\n"
    return schemas


def kodi_tids(proc_root: Path, pid: int) -> list[int]:
    try:
        return sorted(int(path.name) for path in (proc_root / str(pid) / "task").iterdir()
                      if path.name.isdigit())
    except OSError:
        return [pid]


def _limit_output() -> None:
    resource.setrlimit(resource.RLIMIT_FSIZE, (MAX_OUTPUT_BYTES, MAX_OUTPUT_BYTES))


def record(pid: int, output: Path, status_path: Path, seconds: int,
           perf_path: str | None = None, tracefs_root: Path = Path("/sys/kernel/tracing"),
           proc_root: Path = Path("/proc")) -> int:
    global stop_requested
    if pid <= 0 or not 1 <= seconds <= MAX_SECONDS:
        raise ValueError(f"PID must be positive; seconds must be 1..{MAX_SECONDS}")
    os.umask(0o077)
    signal.signal(signal.SIGTERM, request_stop)
    signal.signal(signal.SIGINT, request_stop)
    perf_path = perf_path or shutil.which("perf")
    caps = capability(perf_path, tracefs_root)
    result = {"status": "UNAVAILABLE", "max_seconds": seconds, "output_cap_bytes": MAX_OUTPUT_BYTES,
              **caps}
    output.parent.mkdir(parents=True, exist_ok=True)
    schemas_path = output.parent / "perf-tracepoint-schemas.txt"
    with schemas_path.open("w", encoding="utf-8") as schemas_file:
        for event, schema in tracepoint_schemas(tracefs_root).items():
            schemas_file.write(f"### {event}\n{schema.rstrip()}\n")
    result["tracepoint_schemas_path"] = str(schemas_path)
    if not caps["available"]:
        status_path.write_text(json.dumps(result, sort_keys=True) + "\n")
        os.chmod(status_path, 0o600)
        return 0

    tids = kodi_tids(proc_root, pid)
    result["kodi_pid"] = pid
    result["kodi_tids_at_attach"] = tids
    # Tracepoint filters use task IDs (TIDs), not merely the process group ID.
    switch_filter = " || ".join(f"prev_pid == {tid} || next_pid == {tid}" for tid in tids)
    wake_filter = " || ".join(f"pid == {tid}" for tid in tids)
    command = [perf_path, "record", "-a", "--no-buildid", "-o", str(output), "-m", "64",
               "-e", "block:block_rq_issue",
               "-e", "sched:sched_switch", "--filter", switch_filter,
               "-e", "sched:sched_wakeup", "--filter", wake_filter,
               "-e", "sched:sched_waking", "--filter", wake_filter,
               "--", "sleep", str(seconds)]
    log_path = output.with_suffix(output.suffix + ".log")
    start = time.monotonic()
    with log_path.open("wb") as log:
        try:
            process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT,
                                       preexec_fn=_limit_output)
        except OSError as exc:
            result.update({"status": "FAILED", "error": str(exc),
                           "elapsed_seconds": round(time.monotonic() - start, 3),
                           "command": command, "log_path": str(log_path),
                           "output_path": str(output), "output_bytes": 0})
            status_path.write_text(json.dumps(result, sort_keys=True) + "\n")
            os.chmod(status_path, 0o600)
            return 0
        while process.poll() is None and not stop_requested:
            if not (proc_root / str(pid)).exists() or time.monotonic() - start >= seconds:
                break
            time.sleep(0.1)
        if process.poll() is None:
            process.send_signal(signal.SIGINT)
        try:
            return_code = process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            return_code = process.wait()
    result.update({"status": "CAPTURED" if return_code == 0 else "FAILED",
                   "exit_status": return_code, "elapsed_seconds": round(time.monotonic() - start, 3),
                   "command": command, "log_path": str(log_path),
                   "output_path": str(output), "output_bytes": output.stat().st_size
                   if output.exists() else 0})
    if output.exists():
        os.chmod(output, 0o600)
    status_path.write_text(json.dumps(result, sort_keys=True) + "\n")
    os.chmod(status_path, 0o600)
    return 0  # Optional trace failure never invalidates the basic flight capture.


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--pid", required=True, type=int)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--status", required=True, type=Path)
    parser.add_argument("--seconds", type=int, default=30)
    parser.add_argument("--perf")
    parser.add_argument("--tracefs-root", type=Path, default=Path("/sys/kernel/tracing"))
    parser.add_argument("--proc-root", type=Path, default=Path("/proc"))
    args = parser.parse_args()
    if args.pid <= 0 or not 1 <= args.seconds <= MAX_SECONDS:
        parser.error(f"PID must be positive; seconds must be 1..{MAX_SECONDS}")
    return record(args.pid, args.output, args.status, args.seconds, args.perf,
                  args.tracefs_root, args.proc_root)


if __name__ == "__main__":
    raise SystemExit(main())
