#!/usr/bin/env python3
import hashlib
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from source_provenance import verify_provenance, write_provenance


class SourceProvenanceTest(unittest.TestCase):
    def setUp(self):
        self.cc = shutil.which("cc")
        if not self.cc or not shutil.which("readelf"):
            self.skipTest("C compiler and readelf are required for ELF provenance tests")
        self.temp = tempfile.TemporaryDirectory(prefix="kodi-provenance-test-")
        self.root = Path(self.temp.name)
        self.source = self.root / "source"
        self.source.mkdir()
        subprocess.run(["git", "init", "-q", str(self.source)], check=True)
        subprocess.run(["git", "-C", str(self.source), "config", "user.email",
                        "test@example.invalid"], check=True)
        subprocess.run(["git", "-C", str(self.source), "config", "user.name",
                        "Test Fixture"], check=True)
        (self.source / "xbmc/cores/VideoPlayer").mkdir(parents=True)
        (self.source / "xbmc/utils").mkdir()
        (self.source / "xbmc/cores/VideoPlayer/DVDMessage.cpp").write_text(
            "FlightAvStartupReason::AUDIO_SYNC_BARRIER\n"
            "FlightRecorderProfile::AV_STARTUP_QUALIFICATION\n")
        (self.source / "xbmc/utils/FlightRecorder.cpp").write_text(
            "AV_STARTUP_QUALIFICATION\n")
        (self.source / "tracked.txt").write_text("baseline\n")
        subprocess.run(["git", "-C", str(self.source), "add", "."], check=True)
        subprocess.run(["git", "-C", str(self.source), "commit", "-qm", "baseline"],
                       check=True)
        source_c = self.root / "binary.c"
        source_c.write_text("int main(void) { return 0; }\n")
        self.binary = self.root / "kodi-fixture"
        subprocess.run([self.cc, "-Wl,--build-id", str(source_c), "-o", str(self.binary)],
                       check=True)
        self.sidecar = self.root / "kodi-fixture.build-provenance.json"
        self.write()

    def tearDown(self):
        self.temp.cleanup()

    def write(self):
        write_provenance(self.source, self.binary, self.sidecar, "test-build-id")

    def test_build_sidecar_matches_exact_source_and_binary(self):
        result, errors = verify_provenance(self.source, self.binary, self.sidecar)
        self.assertEqual(errors, [])
        self.assertTrue(result["source_verified"])
        self.assertEqual(result["embedded_build_identity"], "test-build-id")
        self.assertEqual(result["binary_sha256"],
                         hashlib.sha256(self.binary.read_bytes()).hexdigest())

    def test_tracked_and_untracked_source_changes_invalidate_sidecar(self):
        (self.source / "tracked.txt").write_text("changed\n")
        result, errors = verify_provenance(self.source, self.binary, self.sidecar)
        self.assertFalse(result["source_verified"])
        self.assertTrue(any("tracked_diff_sha256" in error for error in errors), errors)

    def test_untracked_content_and_binary_replacement_invalidate_sidecar(self):
        (self.source / "new-diagnostic.cpp").write_text("untracked\n")
        result, errors = verify_provenance(self.source, self.binary, self.sidecar)
        self.assertFalse(result["source_verified"])
        self.assertTrue(any("untracked_content_sha256" in error for error in errors), errors)
        self.binary.write_bytes(self.binary.read_bytes() + b"changed")
        result, errors = verify_provenance(self.source, self.binary, self.sidecar)
        self.assertFalse(result["source_verified"])
        self.assertTrue(any("binary_sha256" in error for error in errors), errors)
        binary_mismatch = next(error for error in errors if "binary_sha256" in error)
        self.assertIn("build_record=", binary_mismatch)
        self.assertIn("observed_now=", binary_mismatch)
        comparison = result["comparisons"]["binary_sha256"]
        self.assertNotEqual(comparison["build_record"], comparison["observed_now"])


if __name__ == "__main__":
    unittest.main()
