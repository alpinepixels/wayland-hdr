#!/usr/bin/env python3
"""Hermetic tests for bounded FlightRecorder sidecar storage."""

from __future__ import annotations

import os
import stat
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

from flight_recorder_storage import (
    DEFAULT_BUDGET_BYTES,
    DEFAULT_RESERVE_BYTES,
    StorageError,
    cleanup_capture_dir,
    copy_capture_file,
    prepare_tmpfs_capture,
    sidecar_size,
    validate_runtime_dir,
)


class FlightRecorderStorageTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="kodi-recorder-storage-")
        self.root = Path(self.temp.name) / "runtime"
        self.root.mkdir(mode=0o700)
        self.mountinfo = Path(self.temp.name) / "mountinfo"
        self.mountinfo.write_text(f"36 25 0:32 / {self.root} rw - tmpfs tmpfs rw,size=4G\n")

    def tearDown(self) -> None:
        self.temp.cleanup()

    @staticmethod
    def fake_statvfs(available: int):
        return lambda _path: SimpleNamespace(f_bavail=available, f_frsize=1)

    def test_sidecar_size_is_bounded_by_recorder_capacity(self) -> None:
        self.assertEqual(sidecar_size(4_000_000), 64 + 4_000_000 * 136)
        with self.assertRaises(StorageError):
            sidecar_size(4_000_001)
        with self.assertRaises(StorageError):
            sidecar_size(0)

    def test_tmpfs_filesystem_and_available_space_are_required(self) -> None:
        required = sidecar_size(100) + 4096
        ok = validate_runtime_dir(self.root, 100, 4096, DEFAULT_BUDGET_BYTES,
                                  self.mountinfo, self.fake_statvfs(required))
        self.assertEqual(ok["filesystem"], "tmpfs")
        with self.assertRaisesRegex(StorageError, "not tmpfs"):
            self.mountinfo.write_text(f"36 25 0:32 / {self.root} rw - ext4 /dev/test rw\n")
            validate_runtime_dir(self.root, 100, 4096, DEFAULT_BUDGET_BYTES,
                                 self.mountinfo, self.fake_statvfs(required))

    def test_space_and_memory_budget_fail_closed(self) -> None:
        required = sidecar_size(100) + DEFAULT_RESERVE_BYTES
        with self.assertRaisesRegex(StorageError, "bytes are required"):
            validate_runtime_dir(self.root, 100, DEFAULT_RESERVE_BYTES, DEFAULT_BUDGET_BYTES,
                                 self.mountinfo, self.fake_statvfs(required - 1))
        with self.assertRaisesRegex(StorageError, "memory budget"):
            validate_runtime_dir(self.root, 100, DEFAULT_RESERVE_BYTES, required - 1,
                                 self.mountinfo, self.fake_statvfs(required * 2))

    def test_private_unique_capture_directories_and_safe_cleanup(self) -> None:
        first = prepare_tmpfs_capture(self.root, 10, 0, 4096, self.mountinfo)
        second = prepare_tmpfs_capture(self.root, 10, 0, 4096, self.mountinfo)
        first_path = Path(first["capture_dir"])
        second_path = Path(second["capture_dir"])
        self.assertNotEqual(first_path, second_path)
        self.assertEqual(stat.S_IMODE(first_path.stat().st_mode), 0o700)
        self.assertTrue(first["sidecar_active_path"].endswith(".flightbin"))
        cleanup_capture_dir(first_path, self.root)
        self.assertFalse(first_path.exists())
        self.assertTrue(second_path.exists())
        with self.assertRaises(StorageError):
            cleanup_capture_dir(Path(self.temp.name), self.root)

    def test_copy_is_atomic_private_and_size_checked(self) -> None:
        source = Path(self.temp.name) / "source.flightbin"
        destination = Path(self.temp.name) / "evidence" / "trace.flightbin"
        source.write_bytes(b"bounded-recorder-data")
        result = copy_capture_file(source, destination, source.stat().st_size)
        self.assertTrue(result["copied"])
        self.assertEqual(destination.read_bytes(), source.read_bytes())
        self.assertEqual(stat.S_IMODE(destination.stat().st_mode), 0o600)
        with self.assertRaisesRegex(StorageError, "expected"):
            copy_capture_file(source, destination, source.stat().st_size + 1)
        self.assertEqual(destination.read_bytes(), source.read_bytes())


if __name__ == "__main__":
    unittest.main(verbosity=2)
