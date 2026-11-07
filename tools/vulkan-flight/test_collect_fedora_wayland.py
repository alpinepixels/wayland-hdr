#!/usr/bin/env python3
"""Hermetic regression tests for the supervised Fedora flight wrapper."""

from __future__ import annotations

import hashlib
import os
import re
import signal
import subprocess
import tempfile
import time
import unittest
from pathlib import Path


REPO = Path(__file__).resolve().parents[2]
RUNNER = REPO / "tools/vulkan-flight/collect-fedora-wayland.sh"


class CollectorTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="kodi-flight-test-")
        self.root = Path(self.temp.name)
        self.desktop = self.root / "Desktop"
        self.desktop.mkdir()
        self.profile = self.root / "profile"
        self.profile.mkdir()
        self.bin = self.root / "kodi-stub"
        self.bin.write_text(
            "#!/usr/bin/env python3\n"
            "import json, os, pathlib, struct, sys, time\n"
            "if '--help' in sys.argv:\n"
            " print('Available window systems are: wayland-vulkan, wayland, x11'); sys.exit(0)\n"
            "profile=pathlib.Path(os.environ['KODI_DATA'])\n"
            "(profile/'temp').mkdir(parents=True, exist_ok=True)\n"
            "(profile/'temp/kodi.log').write_text('Starting Kodi (stub)\\nRENDERER-SELECTION selected=VULKAN result=ACCEPTED\\nVIDEO-DECODE selected=VULKAN\\nGUI-OUTPUT resolved=SDR result=ACCEPTED\\n')\n"
            "overwritten=int(os.environ.get('KODI_STUB_OVERWRITTEN','0'))\n"
            "with open(os.environ['KODI_VULKAN_FLIGHT_RECORDER'], 'w') as f:\n"
            " f.write(json.dumps({'schema':2,'session':1,'capacity':int(os.environ['KODI_VULKAN_FLIGHT_RECORDER_EVENTS']),'profile':'RENDERER_COMPARISON','recorded':1,'attempted':1+overwritten,'overwritten':overwritten,'write_failures':0,'profile_valid':True,'dropped':0})+'\\n')\n"
            " f.write(json.dumps({'component':10,'event':1})+'\\n')\n"
            "capacity=int(os.environ['KODI_VULKAN_FLIGHT_RECORDER_EVENTS'])\n"
            "sidecar=pathlib.Path(os.environ['KODI_VULKAN_FLIGHT_RECORDER_SIDECAR'])\n"
            "session=int(os.environ.get('KODI_STUB_SIDECAR_SESSION','1'))\n"
            "sidecar.write_bytes(struct.pack('<8sIIQQQQQII', b'KODIFLT1', 2, 136, capacity, session, 1+overwritten, overwritten, 0, 6, 1))\n"
            "with sidecar.open('r+b') as f: f.truncate(64+capacity*136)\n"
            "sidecar.chmod(0o600)\n"
            "marker=os.environ.get('KODI_STUB_STARTED')\n"
            "if marker: pathlib.Path(marker).touch()\n"
            "print('stub Kodi launched')\n"
            "if os.environ.get('KODI_STUB_SLEEP'): time.sleep(float(os.environ['KODI_STUB_SLEEP']))\n"
        )
        self.bin.chmod(0o755)
        self.tools = self.root / "tools"
        self.tools.mkdir()
        for name in ("loginctl", "wayland-info", "kscreen-doctor", "vulkaninfo", "pw-cli",
                     "journalctl", "coredumpctl", "pkg-config"):
            stub = self.tools / name
            stub.write_text("#!/bin/sh\nexit 0\n")
            stub.chmod(0o755)

    def tearDown(self) -> None:
        self.temp.cleanup()

    def env(self, **extra: str) -> dict[str, str]:
        env = os.environ.copy()
        env.update(
            {
                "PATH": f"{self.tools}:{env['PATH']}",
                "KODI_SOURCE": str(REPO),
                "KODI_BUILD": str(self.root / "build"),
                "KODI_BIN": str(self.bin),
                "XDG_DESKTOP_DIR": str(self.desktop),
                "KODI_DATA": str(self.profile),
                "KODI_FLIGHT_CAPTURE_ONLY": "0",
                "KODI_FLIGHT_SKIP_BUILD": "1",
                "KODI_FLIGHT_SKIP_DRM_SNAPSHOT": "1",
                "KODI_VULKAN_FLIGHT_PROFILE": "RENDERER_COMPARISON",
                "KODI_FLIGHT_RECORDER_STORAGE": "disk",
                "KODI_VULKAN_FLIGHT_RECORDER_EVENTS": "4",
            }
        )
        env.update(extra)
        return env

    @staticmethod
    def evidence_dir(output: str) -> Path:
        match = re.search(r"Evidence directory: (.+)", output)
        if not match:
            raise AssertionError(f"collector did not report its evidence directory:\n{output}")
        return Path(match.group(1).strip())

    def run_capture(self, *args: str, **env_extra: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(RUNNER), "--windowing=wayland-vulkan", "--renderer=vulkan",
             "--decode=vulkan", "--gui=sdr", *args], input="y\n", text=True, capture_output=True,
            env=self.env(**env_extra), timeout=60, check=False
        )

    def test_capture_archives_raw_evidence_before_optional_analysis_failure(self) -> None:
        analyzer = self.root / "bad-analyzer"
        analyzer.write_text("import sys\nprint('intentional-test-failure')\nsys.exit(7)\n")
        analyzer.chmod(0o755)
        result = self.run_capture(
            "--analyze-after-capture", KODI_FLIGHT_ANALYZER=str(analyzer),
            KODI_STUB_SLEEP="0.2"
        )
        self.assertNotEqual(result.returncode, 0)
        evidence = self.evidence_dir(result.stdout)
        archive = Path(str(evidence) + ".tar.zst")
        self.assertTrue(archive.is_file(), result.stdout + result.stderr)
        self.assertIn("analysis_status=FAILED", Path(str(evidence) + ".analysis-status.txt").read_text())
        self.assertIn("raw evidence archive=", result.stdout)
        # tar's zstd support is used by production; inspect through the extracted source tree
        # as well to verify the raw files exist before analysis.
        self.assertTrue((evidence / "kodi/console.log").is_file())
        self.assertTrue((evidence / "kodi/vulkan-flight.jsonl").is_file())
        self.assertTrue((evidence / "kodi/vulkan-flight.jsonl.flightbin").is_file())
        self.assertIn("storage_mode=disk", (evidence / "kodi/flight-recorder-storage.txt").read_text())
        self.assertTrue((evidence / "system/recorder-metrics.jsonl").is_file())
        self.assertIn("SKIPPED (KODI_FLIGHT_SKIP_BUILD=1", (evidence / "build/build.log").read_text())
        binary_identity = dict(
            line.split("=", 1) for line in (evidence / "binary-identity.txt").read_text().splitlines()
        )
        self.assertEqual(binary_identity["path"], str(self.bin))
        self.assertEqual(binary_identity["sha256"], hashlib.sha256(self.bin.read_bytes()).hexdigest())
        command = (evidence / "kodi/command.txt").read_text()
        self.assertIn(str(self.bin), command)
        self.assertIn("--windowing=wayland-vulkan", command)
        self.assertIn("--renderer=vulkan", command)
        listing = subprocess.run(["tar", "--zstd", "-tf", str(archive)],
                                 text=True, capture_output=True, check=True).stdout.splitlines()
        self.assertTrue(any(name.endswith("/kodi/console.log") for name in listing))
        self.assertFalse(any("analysis" in name for name in listing))

    def test_analyze_only_is_rerunnable_without_changing_raw_capture(self) -> None:
        result = self.run_capture()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        archive = Path(str(evidence) + ".tar.zst")
        before = archive.stat().st_mtime_ns
        analyzer = self.root / "good-analyzer"
        analyzer.write_text("pass\n")
        analyzer.chmod(0o755)
        rerun = subprocess.run(
            [str(RUNNER), "--analyze-only", str(evidence), str(self.root / "analysis")],
            text=True, capture_output=True, env=self.env(KODI_FLIGHT_ANALYZER=str(analyzer)),
            timeout=30, check=False
        )
        self.assertEqual(rerun.returncode, 0, rerun.stdout + rerun.stderr)
        self.assertEqual(archive.stat().st_mtime_ns, before)
        self.assertIn("analysis_status=COMPLETED", (self.root / "analysis.status.txt").read_text())

    def test_analysis_interruption_preserves_archive_and_marks_status(self) -> None:
        analyzer = self.root / "slow-analyzer"
        marker = self.root / "analyzer-started"
        analyzer.write_text(
            "import pathlib, time\n"
            f"pathlib.Path({str(marker)!r}).touch()\n"
            "time.sleep(60)\n"
        )
        analyzer.chmod(0o755)
        proc = subprocess.Popen(
            [str(RUNNER), "--analyze-after-capture"], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            env=self.env(KODI_FLIGHT_ANALYZER=str(analyzer))
        )
        assert proc.stdin and proc.stdout
        proc.stdin.write("y\n")
        proc.stdin.flush()
        deadline = time.monotonic() + 45
        output = ""
        while time.monotonic() < deadline and not marker.exists():
            if proc.poll() is not None:
                stdout, stderr = proc.communicate()
                self.fail(f"collector exited before analysis started: {stdout}\n{stderr}")
            time.sleep(0.05)
        self.assertTrue(marker.exists(), "optional analyzer did not start")
        proc.send_signal(signal.SIGTERM)
        stdout, stderr = proc.communicate(timeout=15)
        output += stdout
        evidence = self.evidence_dir(output)
        self.assertEqual(proc.returncode, 143, stderr)
        self.assertTrue(Path(str(evidence) + ".tar.zst").is_file())
        status = Path(str(evidence) + ".analysis-status.txt").read_text()
        self.assertIn("analysis_status=INTERRUPTED", status)

    def test_failed_process_exit_is_not_reported_as_flight_success(self) -> None:
        self.bin.write_text(self.bin.read_text().replace("print('stub Kodi launched')", "print('stub Kodi launched')\nsys.exit(4)"))
        self.bin.chmod(0o755)
        result = self.run_capture()
        self.assertEqual(result.returncode, 4, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        self.assertTrue(Path(str(evidence) + ".tar.zst").is_file())
        self.assertIn("kodi_exit_status=4", (evidence / "capture-status.txt").read_text())
        self.assertNotIn("Capture validation completed", result.stdout)

    def test_diagnostic_selection_is_recorded_and_invalid_category_rejected(self) -> None:
        result = self.run_capture("--diagnostics=video,output")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        self.assertIn("diagnostic_categories=video,output",
                      (evidence / "kodi/video-diagnostic-config.txt").read_text())
        rejected = self.run_capture("--diagnostics=not-a-category")
        self.assertEqual(rejected.returncode, 2)
        self.assertIn("Unsupported Vulkan diagnostic category", rejected.stderr)

    def test_capture_only_skips_every_build_target(self) -> None:
        result = self.run_capture(KODI_FLIGHT_CAPTURE_ONLY="1")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        self.assertIn("SKIPPED (capture-only mode", (evidence / "build/build.log").read_text())

    def test_tmpfs_is_default_and_unavailable_storage_fails_before_launch(self) -> None:
        result = self.run_capture(KODI_FLIGHT_RECORDER_STORAGE="tmpfs", XDG_RUNTIME_DIR="")
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        self.assertTrue(Path(str(evidence) + ".tar.zst").is_file())
        self.assertIn("TMPFS_UNAVAILABLE_OR_INSUFFICIENT",
                      (evidence / "capture-status.txt").read_text())
        self.assertNotIn("stub Kodi launched", result.stdout + result.stderr)

    def test_disk_fallback_must_be_explicit_and_is_labelled(self) -> None:
        result = self.run_capture("--recorder-storage=disk")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        storage = (evidence / "kodi/flight-recorder-storage.txt").read_text()
        self.assertIn("fallback=EXPLICIT_DISK_BACKED_NOT_TMPFS_ISOLATED", storage)

    def test_overwritten_capture_is_archived_but_rejected_as_incomplete(self) -> None:
        result = self.run_capture(KODI_STUB_OVERWRITTEN="1")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        self.assertTrue(Path(str(evidence) + ".tar.zst").is_file())
        integrity = (evidence / "kodi/recorder-integrity.txt").read_text()
        self.assertIn("capture_qualification=FAILED", integrity)
        self.assertIn("OVERWRITTEN", integrity)

    def test_sidecar_session_mismatch_is_archived_but_rejected(self) -> None:
        result = self.run_capture(KODI_STUB_SIDECAR_SESSION="2")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        self.assertTrue(Path(str(evidence) + ".tar.zst").is_file())
        integrity = (evidence / "kodi/recorder-integrity.txt").read_text()
        self.assertIn("SIDECAR_SESSION_MISMATCH", integrity)

    def test_interrupted_kodi_capture_archives_sidecar_and_status(self) -> None:
        marker = self.root / "kodi-started"
        process = subprocess.Popen(
            [str(RUNNER), "--windowing=wayland-vulkan", "--renderer=vulkan", "--decode=vulkan",
             "--gui=sdr"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=self.env(KODI_STUB_STARTED=str(marker), KODI_STUB_SLEEP="1"),
        )
        assert process.stdin
        process.stdin.write("y\n")
        process.stdin.flush()
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline and not marker.exists():
            if process.poll() is not None:
                stdout, stderr = process.communicate()
                self.fail(f"collector exited before Kodi stub start: {stdout}\n{stderr}")
            time.sleep(0.02)
        self.assertTrue(marker.exists())
        process.send_signal(signal.SIGTERM)
        stdout, stderr = process.communicate(timeout=30)
        self.assertEqual(process.returncode, 143, stderr)
        evidence = self.evidence_dir(stdout)
        self.assertTrue(Path(str(evidence) + ".tar.zst").is_file())
        self.assertIn("capture_status=INTERRUPTED", (evidence / "capture-status.txt").read_text())
        self.assertTrue((evidence / "kodi/vulkan-flight.jsonl.flightbin").is_file())


if __name__ == "__main__":
    unittest.main(verbosity=2)
