#!/usr/bin/env python3
"""Low-rate monotonic observations for an active Kodi flight capture."""

from __future__ import annotations

import argparse
import json
import os
import signal
import struct
import time
from pathlib import Path

from flight_recorder_storage import StorageError, mount_for_path

stop = False


def _stop(_signum, _frame):
    global stop
    stop = True


def read_key_values(path: Path, keys: set[str]) -> dict[str, int]:
    values: dict[str, int] = {}
    try:
        for line in path.read_text().splitlines():
            parts = line.split()
            if len(parts) >= 2 and parts[0].rstrip(":") in keys:
                values[parts[0].rstrip(":")] = int(parts[1])
    except (OSError, ValueError):
        pass
    return values


def read_pressure(path: Path) -> dict[str, dict[str, float | int]]:
    result: dict[str, dict[str, float | int]] = {}
    try:
        for line in path.read_text().splitlines():
            parts = line.split()
            if not parts or parts[0] not in ("some", "full"):
                continue
            row: dict[str, float | int] = {}
            for part in parts[1:]:
                if "=" not in part:
                    continue
                key, value = part.split("=", 1)
                try:
                    row[key] = int(value) if key == "total" else float(value)
                except ValueError:
                    continue
            result[parts[0]] = row
    except OSError:
        pass
    return result


def read_memory_status(path: Path) -> dict[str, int]:
    """Return resident/high-water and anonymous/file/shared RSS buckets in KiB."""
    result: dict[str, int] = {}
    try:
        for line in path.read_text().splitlines():
            key, _, value = line.partition(":")
            if key in ("VmRSS", "VmHWM", "VmData", "RssAnon", "RssFile", "RssShmem"):
                parts = value.split()
                if parts:
                    result[key] = int(parts[0])
    except (OSError, ValueError):
        pass
    return result


def read_sidecar_counters(path: Path) -> dict:
    try:
        with path.open("rb") as source:
            header = source.read(80)
    except OSError:
        return {"sidecar_state": "MISSING"}
    if len(header) < 12 or header[:8] != b"KODIFLT1":
        return {"sidecar_state": "INVALID_HEADER"}
    version = struct.unpack_from("<I", header, 8)[0]
    if version not in (2, 3, 4):
        return {"sidecar_state": "UNSUPPORTED_VERSION", "sidecar_version": version}
    expected_header = {2: 64, 3: 72, 4: 80}[version]
    if len(header) < expected_header:
        return {"sidecar_state": "INVALID_HEADER", "sidecar_version": version}
    if version == 2:
        version, record_bytes, capacity, session, attempted, overwritten, failures, profile, valid = \
            struct.unpack_from("<IIQQQQQII", header, 8)
        selected, filtered, highest_occupancy = attempted, 0, None
    elif version == 3:
        version, record_bytes, capacity, session, attempted, overwritten, failures, filtered, profile, valid = \
            struct.unpack_from("<IIQQQQQQII", header, 8)
        selected, highest_occupancy = attempted, None
    else:
        version, record_bytes, capacity, session, selected, overwritten, failures, filtered, highest_occupancy, profile, valid = \
            struct.unpack_from("<IIQQQQQQQII", header, 8)
        attempted = selected + filtered
    try:
        size = path.stat().st_size
    except OSError:
        return {"sidecar_state": "MISSING"}
    return {"sidecar_state": "VALID", "sidecar_version": version,
            "sidecar_record_bytes": record_bytes, "sidecar_capacity": capacity,
            "sidecar_session": session, "attempted": attempted, "selected": selected,
            "overwritten": overwritten, "write_failures": failures, "filtered": filtered,
            "highest_occupancy": highest_occupancy,
            "sidecar_size_bytes": size}


def sample(pid: int, proc_root: Path, runtime_dir: Path, sidecar: Path,
           mountinfo_path: Path = Path("/proc/self/mountinfo")) -> dict:
    vmstat = read_key_values(proc_root / "vmstat", {"nr_dirty", "nr_writeback"})
    process_io = read_key_values(proc_root / str(pid) / "io",
                                 {"rchar", "wchar", "syscr", "syscw", "read_bytes",
                                  "write_bytes", "cancelled_write_bytes"})
    try:
        fs = os.statvfs(runtime_dir)
        available = fs.f_bavail * fs.f_frsize
    except OSError:
        available = None
    try:
        filesystem, mountpoint = mount_for_path(runtime_dir, mountinfo_path.read_text())
    except (OSError, ValueError, StorageError):
        filesystem, mountpoint = None, None
    return {
        "monotonic_ns": time.monotonic_ns(),
        "pid": pid,
        "nr_dirty_pages": vmstat.get("nr_dirty"),
        "nr_writeback_pages": vmstat.get("nr_writeback"),
        "io_pressure": read_pressure(proc_root / "pressure" / "io"),
        "process_io_bytes_and_calls": process_io,
        "process_memory_kib": read_memory_status(proc_root / str(pid) / "status"),
        "capture_storage_filesystem": filesystem,
        "capture_storage_mountpoint": mountpoint,
        "capture_storage_available_bytes": available,
        **read_sidecar_counters(sidecar),
    }


def run(pid: int, output: Path, sidecar: Path, runtime_dir: Path,
        proc_root: Path, interval: float, mountinfo_path: Path) -> int:
    signal.signal(signal.SIGTERM, _stop)
    signal.signal(signal.SIGINT, _stop)
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("a", encoding="utf-8") as stream:
        os.chmod(output, 0o600)
        while not stop:
            stream.write(json.dumps(sample(pid, proc_root, runtime_dir, sidecar, mountinfo_path),
                                    separators=(",", ":")) + "\n")
            stream.flush()
            deadline = time.monotonic() + interval
            while not stop:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    break
                time.sleep(min(remaining, 0.2))
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--pid", required=True, type=int)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--sidecar", required=True, type=Path)
    parser.add_argument("--runtime-dir", required=True, type=Path)
    parser.add_argument("--proc-root", type=Path, default=Path("/proc"))
    parser.add_argument("--mountinfo", type=Path, default=Path("/proc/self/mountinfo"))
    parser.add_argument("--interval", type=float, default=1.0)
    args = parser.parse_args()
    if args.pid <= 0 or args.interval < 0.5 or args.interval > 10:
        parser.error("PID must be positive and interval must be between 0.5 and 10 seconds")
    return run(args.pid, args.output, args.sidecar, args.runtime_dir,
               args.proc_root, args.interval, args.mountinfo)


if __name__ == "__main__":
    raise SystemExit(main())
