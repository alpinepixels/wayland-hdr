#!/usr/bin/env python3
"""Tests for low-rate capture-resource observations."""

from __future__ import annotations

import json
import os
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

from record_capture_metrics import read_sidecar_counters, sample


class CaptureMetricsTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="kodi-recorder-metrics-")
        self.root = Path(self.temp.name)
        self.proc = self.root / "proc"
        (self.proc / "pressure").mkdir(parents=True)
        (self.proc / "123").mkdir()
        self.runtime = self.root / "runtime"
        self.runtime.mkdir(mode=0o700)
        self.mountinfo = self.root / "mountinfo"
        self.mountinfo.write_text(f"36 25 0:32 / {self.runtime} rw - tmpfs tmpfs rw,size=4G\n")
        (self.proc / "vmstat").write_text("nr_dirty 17\nnr_writeback 4\n")
        (self.proc / "pressure/io").write_text(
            "some avg10=0.11 avg60=0.22 avg300=0.33 total=440\n"
            "full avg10=0.01 avg60=0.02 avg300=0.03 total=44\n"
        )
        (self.proc / "123/io").write_text(
            "rchar: 101\nwchar: 202\nsyscr: 3\nsyscw: 4\nread_bytes: 5\n"
            "write_bytes: 6\ncancelled_write_bytes: 7\n"
        )
        (self.proc / "123/status").write_text(
            "VmRSS:\t1024 kB\nVmHWM:\t2048 kB\nVmData:\t512 kB\n"
            "RssAnon:\t384 kB\nRssFile:\t512 kB\nRssShmem:\t128 kB\n")
        self.sidecar = self.root / "flightbin"
        self.sidecar.write_bytes(struct.pack("<8sIIQQQQQQQII", b"KODIFLT1", 4, 136, 4,
                                             999, 8, 3, 0, 7, 4, 8, 1) + bytes(8))

    def tearDown(self) -> None:
        self.temp.cleanup()

    def test_sample_joins_monotonic_vmstat_psi_io_and_recorder_counters(self) -> None:
        row = sample(123, self.proc, self.runtime, self.sidecar, self.mountinfo)
        self.assertGreater(row["monotonic_ns"], 0)
        self.assertEqual(row["nr_dirty_pages"], 17)
        self.assertEqual(row["nr_writeback_pages"], 4)
        self.assertEqual(row["io_pressure"]["some"]["total"], 440)
        self.assertEqual(row["process_io_bytes_and_calls"]["write_bytes"], 6)
        self.assertEqual(row["process_memory_kib"], {
            "VmRSS": 1024, "VmHWM": 2048, "VmData": 512,
            "RssAnon": 384, "RssFile": 512, "RssShmem": 128,
        })
        self.assertEqual(row["capture_storage_filesystem"], "tmpfs")
        self.assertEqual(row["capture_storage_available_bytes"],
                         os.statvfs(self.runtime).f_bavail * os.statvfs(self.runtime).f_frsize)
        self.assertEqual(row["attempted"], 15)
        self.assertEqual(row["selected"], 8)
        self.assertEqual(row["overwritten"], 3)
        self.assertEqual(row["filtered"], 7)
        self.assertEqual(row["highest_occupancy"], 4)

    def test_missing_process_and_sidecar_are_reported_without_stopping_sampler(self) -> None:
        row = sample(999, self.proc, self.runtime, self.root / "absent", self.mountinfo)
        self.assertEqual(row["sidecar_state"], "MISSING")
        self.assertEqual(row["process_io_bytes_and_calls"], {})

    def test_sidecar_header_rejects_partial_or_unknown_data(self) -> None:
        self.assertEqual(read_sidecar_counters(self.root / "absent")["sidecar_state"], "MISSING")
        invalid = self.root / "invalid"
        invalid.write_bytes(b"short")
        self.assertEqual(read_sidecar_counters(invalid)["sidecar_state"], "INVALID_HEADER")

    def test_sampler_terminates_on_signal_after_writing_sample(self) -> None:
        output = self.root / "metrics.jsonl"
        script = Path(__file__).with_name("record_capture_metrics.py")
        process = subprocess.Popen(
            [sys.executable, str(script), "--pid", "123", "--output", str(output),
             "--sidecar", str(self.sidecar), "--runtime-dir", str(self.runtime),
             "--proc-root", str(self.proc), "--mountinfo", str(self.mountinfo),
             "--interval", "1"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline and not output.exists():
            time.sleep(0.02)
        self.assertTrue(output.exists())
        process.send_signal(signal.SIGTERM)
        self.assertEqual(process.wait(timeout=5), 0)
        rows = [json.loads(line) for line in output.read_text().splitlines()]
        self.assertGreaterEqual(len(rows), 1)
        self.assertEqual(rows[0]["pid"], 123)


if __name__ == "__main__":
    unittest.main(verbosity=2)
