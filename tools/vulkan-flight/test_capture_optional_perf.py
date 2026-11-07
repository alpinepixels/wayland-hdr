#!/usr/bin/env python3
"""Capability and fail-open tests for optional kernel perf capture."""

from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

from capture_optional_perf import EVENTS, capability, record


class OptionalPerfTest(unittest.TestCase):
    def test_missing_perf_or_tracepoints_is_reported_without_attachment(self) -> None:
        with tempfile.TemporaryDirectory(prefix="kodi-perf-capability-") as temp:
            root = Path(temp)
            tracefs = root / "tracefs"
            tracefs.mkdir()
            caps = capability(None, tracefs, root / "missing-paranoid", root / "missing-status")
            self.assertFalse(caps["available"])
            self.assertEqual(caps["missing_events"], sorted(EVENTS))

    def test_missing_kernel_capability_does_not_fail_the_base_capture(self) -> None:
        with tempfile.TemporaryDirectory(prefix="kodi-perf-unavailable-") as temp:
            root = Path(temp)
            tracefs = root / "tracefs"
            tracefs.mkdir()
            proc = root / "proc"
            proc.mkdir()
            output = root / "perf.data"
            status = root / "perf-status.json"
            result = record(123, output, status, 5, "/missing/perf", tracefs, proc)
            self.assertEqual(result, 0)
            evidence = json.loads(status.read_text())
            self.assertEqual(evidence["status"], "UNAVAILABLE")
            self.assertFalse(output.exists())

    def test_record_duration_is_bounded_by_public_interface(self) -> None:
        with tempfile.TemporaryDirectory(prefix="kodi-perf-duration-") as temp:
            root = Path(temp)
            tracefs = root / "tracefs"
            tracefs.mkdir()
            proc = root / "proc"
            proc.mkdir()
            # Missing capability exits before any child process can attach.
            status = root / "status.json"
            record(123, root / "perf.data", status, 60, "/missing/perf", tracefs, proc)
            with self.assertRaises(ValueError):
                record(123, root / "perf.data", status, 61, "/missing/perf", tracefs, proc)

    def test_perf_permission_failure_is_reported_without_failing_base_capture(self) -> None:
        with tempfile.TemporaryDirectory(prefix="kodi-perf-denied-") as temp:
            root = Path(temp)
            tracefs = root / "tracefs"
            proc = root / "proc"
            tasks = proc / "123" / "task"
            tasks.mkdir(parents=True)
            (tasks / "123").mkdir()
            for event in EVENTS:
                system, name = event.split(":", 1)
                schema = tracefs / "events" / system / name / "format"
                schema.parent.mkdir(parents=True, exist_ok=True)
                schema.write_text("name: test\n")
            denied_perf = root / "perf"
            denied_perf.write_text("#!/bin/sh\necho permission-denied >&2\nexit 255\n")
            denied_perf.chmod(0o755)
            status = root / "status.json"
            result = record(123, root / "perf.data", status, 1, str(denied_perf),
                            tracefs, proc)
            self.assertEqual(result, 0)
            evidence = json.loads(status.read_text())
            self.assertEqual(evidence["status"], "FAILED")
            self.assertEqual(evidence["exit_status"], 255)
            self.assertFalse((root / "perf.data").exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
