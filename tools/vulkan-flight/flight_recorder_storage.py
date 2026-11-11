#!/usr/bin/env python3
"""Bounded private storage for an opt-in Kodi flight-recorder capture."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import stat
import tempfile
from pathlib import Path

HEADER_BYTES = 80
RECORD_BYTES = 136
MAX_CAPACITY = 4_000_000
DEFAULT_RESERVE_BYTES = 128 * 1024 * 1024
DEFAULT_BUDGET_BYTES = 1024 * 1024 * 1024


class StorageError(RuntimeError):
    pass


def _unescape_mount_field(value: str) -> str:
    return (value.replace("\\040", " ").replace("\\011", "\t")
            .replace("\\012", "\n").replace("\\134", "\\"))


def mount_for_path(path: Path, mountinfo: str) -> tuple[str, str]:
    """Return filesystem type and mountpoint for the longest matching mount."""
    resolved = path.resolve()
    matches: list[tuple[int, str, str]] = []
    for line in mountinfo.splitlines():
        fields = line.split()
        try:
            separator = fields.index("-")
            mountpoint = Path(_unescape_mount_field(fields[4])).resolve()
            filesystem = fields[separator + 1]
        except (ValueError, IndexError):
            continue
        try:
            resolved.relative_to(mountpoint)
        except ValueError:
            continue
        matches.append((len(str(mountpoint)), filesystem, str(mountpoint)))
    if not matches:
        raise StorageError(f"no mount entry covers {resolved}")
    _, filesystem, mountpoint = max(matches)
    return filesystem, mountpoint


def sidecar_size(capacity: int) -> int:
    if not 0 < capacity <= MAX_CAPACITY:
        raise StorageError(f"recorder capacity must be in [1, {MAX_CAPACITY}]")
    return HEADER_BYTES + capacity * RECORD_BYTES


def validate_runtime_dir(runtime_dir: Path, capacity: int, reserve_bytes: int,
                         budget_bytes: int, mountinfo_path: Path = Path("/proc/self/mountinfo"),
                         statvfs=os.statvfs) -> dict:
    if runtime_dir.is_symlink():
        raise StorageError("XDG_RUNTIME_DIR must not be a symlink")
    runtime_dir = runtime_dir.resolve(strict=True)
    st = runtime_dir.stat()
    if not stat.S_ISDIR(st.st_mode) or st.st_uid != os.getuid():
        raise StorageError("XDG_RUNTIME_DIR must be a directory owned by the current user")
    if stat.S_IMODE(st.st_mode) & 0o077:
        raise StorageError("XDG_RUNTIME_DIR must not be accessible by group or other users")
    filesystem, mountpoint = mount_for_path(runtime_dir, mountinfo_path.read_text())
    if filesystem != "tmpfs":
        raise StorageError(f"XDG_RUNTIME_DIR is on {filesystem}, not tmpfs")
    required = sidecar_size(capacity)
    bounded = required + reserve_bytes
    if bounded > budget_bytes:
        raise StorageError(
            f"sidecar plus reserve ({bounded} bytes) exceeds the capture memory budget "
            f"({budget_bytes} bytes)"
        )
    stats = statvfs(runtime_dir)
    available = stats.f_bavail * stats.f_frsize
    if available < bounded:
        raise StorageError(
            f"tmpfs has {available} bytes available; {bounded} bytes are required"
        )
    return {
        "filesystem": filesystem,
        "mountpoint": mountpoint,
        "runtime_dir": str(runtime_dir),
        "available_bytes_before": available,
        "capacity": capacity,
        "sidecar_bytes_required": required,
        "reserve_bytes": reserve_bytes,
        "budget_bytes": budget_bytes,
    }


def prepare_tmpfs_capture(runtime_dir: Path, capacity: int,
                          reserve_bytes: int = DEFAULT_RESERVE_BYTES,
                          budget_bytes: int = DEFAULT_BUDGET_BYTES,
                          mountinfo_path: Path = Path("/proc/self/mountinfo")) -> dict:
    info = validate_runtime_dir(runtime_dir, capacity, reserve_bytes, budget_bytes,
                                mountinfo_path)
    capture_dir = Path(tempfile.mkdtemp(prefix="kodi-flight-recorder-",
                                        dir=info["runtime_dir"]))
    os.chmod(capture_dir, 0o700)
    info.update({
        "capture_dir": str(capture_dir),
        "jsonl_active_path": str(capture_dir / "vulkan-flight.jsonl"),
        "sidecar_active_path": str(capture_dir / "vulkan-flight.jsonl.flightbin"),
        "metrics_active_path": str(capture_dir / "capture-metrics.jsonl"),
        "mode": "tmpfs",
    })
    return info


def copy_capture_file(source: Path, destination: Path, expected_size: int | None = None) -> dict:
    """Copy one completed file atomically; leave destination untouched on failure."""
    source = source.resolve(strict=True)
    destination.parent.mkdir(parents=True, exist_ok=True)
    temporary_fd, temporary_name = tempfile.mkstemp(
        prefix=destination.name + ".partial-", dir=destination.parent)
    temporary = Path(temporary_name)
    try:
        with source.open("rb") as src, os.fdopen(temporary_fd, "wb") as dst:
            os.chmod(temporary, 0o600)
            shutil.copyfileobj(src, dst, length=1024 * 1024)
            dst.flush()
            os.fsync(dst.fileno())
        size = temporary.stat().st_size
        if expected_size is not None and size != expected_size:
            raise StorageError(f"copied {size} bytes; expected {expected_size}")
        os.replace(temporary, destination)
        os.chmod(destination, 0o600)
        return {"source": str(source), "destination": str(destination),
                "bytes": size, "copied": True}
    except Exception:
        temporary.unlink(missing_ok=True)
        raise


def cleanup_capture_dir(capture_dir: Path, runtime_dir: Path) -> None:
    if capture_dir.is_symlink():
        raise StorageError("refusing to remove a symlinked recorder directory")
    capture_dir = capture_dir.resolve(strict=True)
    runtime_dir = runtime_dir.resolve(strict=True)
    capture_stat = capture_dir.stat()
    if capture_stat.st_uid != os.getuid() or stat.S_IMODE(capture_stat.st_mode) != 0o700:
        raise StorageError("refusing to remove a recorder directory not owned privately by this user")
    try:
        capture_dir.relative_to(runtime_dir)
    except ValueError as exc:
        raise StorageError("refusing to remove a capture directory outside XDG_RUNTIME_DIR") from exc
    if not capture_dir.name.startswith("kodi-flight-recorder-"):
        raise StorageError("refusing to remove an unowned recorder directory")
    shutil.rmtree(capture_dir)


def _main() -> int:
    parser = argparse.ArgumentParser()
    subparsers = parser.add_subparsers(dest="command", required=True)
    for name in ("check", "prepare"):
        sub = subparsers.add_parser(name)
        sub.add_argument("--runtime-dir", required=True)
        sub.add_argument("--capacity", type=int, required=True)
        sub.add_argument("--reserve-bytes", type=int, default=DEFAULT_RESERVE_BYTES)
        sub.add_argument("--budget-bytes", type=int, default=DEFAULT_BUDGET_BYTES)
        sub.add_argument("--mountinfo", default="/proc/self/mountinfo")
    copy_parser = subparsers.add_parser("copy")
    copy_parser.add_argument("--source", required=True)
    copy_parser.add_argument("--destination", required=True)
    copy_parser.add_argument("--expected-size", type=int)
    cleanup_parser = subparsers.add_parser("cleanup")
    cleanup_parser.add_argument("--capture-dir", required=True)
    cleanup_parser.add_argument("--runtime-dir", required=True)
    args = parser.parse_args()
    try:
        if args.command == "check":
            result = validate_runtime_dir(Path(args.runtime_dir), args.capacity,
                                          args.reserve_bytes, args.budget_bytes,
                                          Path(args.mountinfo))
        elif args.command == "prepare":
            result = prepare_tmpfs_capture(Path(args.runtime_dir), args.capacity,
                                           args.reserve_bytes, args.budget_bytes,
                                           Path(args.mountinfo))
        elif args.command == "copy":
            result = copy_capture_file(Path(args.source), Path(args.destination),
                                       args.expected_size)
        else:
            cleanup_capture_dir(Path(args.capture_dir), Path(args.runtime_dir))
            result = {"removed": True, "capture_dir": args.capture_dir}
        print(json.dumps(result, sort_keys=True))
        return 0
    except (OSError, StorageError, ValueError) as exc:
        print(f"recorder storage unavailable: {exc}", file=__import__("sys").stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(_main())
