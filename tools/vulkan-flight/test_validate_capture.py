#!/usr/bin/env python3
import hashlib
import io
import json
import subprocess
import tarfile
import tempfile
import unittest
from pathlib import Path

from validate_capture import validate_archive, validate_summary


HEAD = "86a527f84c4e07ce1b834f41221629bd66b8f733"
EXECUTABLE = b"fixture executable bytes"
EXECUTABLE_SHA = hashlib.sha256(EXECUTABLE).hexdigest()


def complete_summary():
    return {"schema": 2, "recorder_schema": 2, "profile": "VULKAN_PRESENTATION",
            "profile_valid": True, "trace_complete": True, "attempted": 25,
            "recorded": 25, "overwritten": 0, "uncommitted": 0,
            "write_failures": 0, "dropped": 0, "event_count": 1,
            "row_count_matches_header": True}


class CaptureValidationTest(unittest.TestCase):
    def make_archive(self, root, summary=None, binary_sha=EXECUTABLE_SHA):
        root = Path(root)
        tar_path = root / "capture.tar"
        archive = root / "capture.tar.zst"
        files = {
            "flight/analysis-summary.txt": json.dumps(summary or complete_summary()).encode(),
            "flight/source-head.txt": (HEAD + "\n").encode(),
            "flight/binary-sha256.txt": (binary_sha + "  kodi.bin\n").encode(),
            "flight/source-tree-provenance.txt": (f"head={HEAD}\nbranch=fixture\n").encode(),
            "flight/source-diff.patch": b"diff fixture\n",
            "flight/source-status.txt": b"dirty tree preserved\n",
            "flight/kodi/vulkan-flight.jsonl": (
                json.dumps({"schema": 2}) + "\n" +
                json.dumps({"seq": 1, "component": 10, "event": 1}) + "\n"
            ).encode(),
            "flight/kodi/runtime-selection-evidence.txt": (
                "Starting Kodi (22.0)\n"
                "RENDERER-SELECTION selected=VULKAN result=ACCEPTED\n"
                "VIDEO-DECODE selected=VULKAN\nGUI-OUTPUT resolved=SDR result=ACCEPTED\n"
            ).encode(),
            "flight/kodi/kodi-log-status.txt": b"CURRENT_RUN copied=profile.log\n",
            "flight/kodi/kodi.log": b"Starting Kodi (22.0)\n",
        }
        with tarfile.open(tar_path, "w") as tar:
            for name, data in files.items():
                info = tarfile.TarInfo(name)
                info.size = len(data)
                tar.addfile(info, io.BytesIO(data))
        subprocess.run(["zstd", "-q", "-f", str(tar_path), "-o", str(archive)], check=True)
        return archive

    def test_valid_complete_archive_qualifies(self):
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory)
            self.assertEqual(validate_archive(archive, EXECUTABLE_SHA, HEAD), [])

    def test_slot_admission_profile_is_a_supported_complete_capture(self):
        summary = complete_summary()
        summary["profile"] = "SLOT_ADMISSION"
        self.assertEqual(validate_summary(summary), [])

    def test_renderer_comparison_profile_is_supported(self):
        summary = complete_summary()
        summary["profile"] = "RENDERER_COMPARISON"
        self.assertEqual(validate_summary(summary), [])

    def test_required_integrity_fields_fail_closed(self):
        failures = []
        missing = complete_summary()
        del missing["recorded"]
        failures.append(missing)
        missing_uncommitted = complete_summary()
        del missing_uncommitted["uncommitted"]
        failures.append(missing_uncommitted)
        missing_profile = complete_summary()
        del missing_profile["profile"]
        failures.append(missing_profile)
        missing_write_failures = complete_summary()
        del missing_write_failures["write_failures"]
        failures.append(missing_write_failures)
        malformed_counter = complete_summary()
        malformed_counter["attempted"] = "25"
        failures.append(malformed_counter)
        overwritten = complete_summary()
        overwritten["overwritten"] = 1
        failures.append(overwritten)
        write_failure = complete_summary()
        write_failure["write_failures"] = 1
        failures.append(write_failure)
        dropped = complete_summary()
        dropped["dropped"] = 1
        failures.append(dropped)
        mismatch = complete_summary()
        mismatch["attempted"] += 1
        failures.append(mismatch)
        profile = complete_summary()
        profile["profile"] = "NOT_A_PROFILE"
        failures.append(profile)
        incomplete = complete_summary()
        incomplete["trace_complete"] = "true"
        failures.append(incomplete)
        for summary in failures:
            with self.subTest(summary=summary):
                self.assertTrue(validate_summary(summary))

    def test_missing_expected_sha_and_wrong_expected_sha_fail(self):
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory)
            self.assertTrue(validate_archive(archive, "", HEAD))
            self.assertTrue(validate_archive(archive, "0" * 64, HEAD))

    def test_corrupt_archive_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            archive = Path(directory) / "corrupt.tar.zst"
            archive.write_bytes(b"not a zstd archive")
            self.assertTrue(validate_archive(archive, EXECUTABLE_SHA, HEAD))

    def test_source_head_mismatch_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory)
            self.assertTrue(validate_archive(archive, EXECUTABLE_SHA, "1" * 40))

    def test_empty_trace_and_missing_playback_events_fail(self):
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory)
            with tarfile.open(archive, "r:zst") as source:
                files = {item.name: source.extractfile(item).read() for item in source
                         if item.isfile()}
            trace_name = "flight/kodi/vulkan-flight.jsonl"
            files[trace_name] = (json.dumps({"schema": 2}) + "\n").encode()
            summary_name = "flight/analysis-summary.txt"
            summary = json.loads(files[summary_name])
            summary["event_count"] = 0
            files[summary_name] = json.dumps(summary).encode()
            tar_path = Path(directory) / "empty.tar"
            with tarfile.open(tar_path, "w") as target:
                for name, data in files.items():
                    info = tarfile.TarInfo(name); info.size = len(data)
                    target.addfile(info, io.BytesIO(data))
            empty_archive = Path(directory) / "empty.tar.zst"
            subprocess.run(["zstd", "-q", "-f", str(tar_path), "-o", str(empty_archive)],
                           check=True)
            errors = validate_archive(empty_archive, EXECUTABLE_SHA, HEAD)
            self.assertTrue(any("non-empty current flight trace" in e for e in errors))
            self.assertTrue(any("decoder or video-producer" in e for e in errors))

    def test_non_video_trace_does_not_qualify_as_playback(self):
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory)
            with tarfile.open(archive, "r:zst") as source:
                files = {item.name: source.extractfile(item).read() for item in source
                         if item.isfile()}
            files["flight/kodi/vulkan-flight.jsonl"] = (
                json.dumps({"schema": 2}) + "\n" +
                json.dumps({"seq": 1, "component": 21, "event": 1}) + "\n"
            ).encode()
            tar_path = Path(directory) / "no-playback.tar"
            with tarfile.open(tar_path, "w") as target:
                for name, data in files.items():
                    info = tarfile.TarInfo(name); info.size = len(data)
                    target.addfile(info, io.BytesIO(data))
            no_playback_archive = Path(directory) / "no-playback.tar.zst"
            subprocess.run(["zstd", "-q", "-f", str(tar_path), "-o",
                            str(no_playback_archive)], check=True)
            errors = validate_archive(no_playback_archive, EXECUTABLE_SHA, HEAD)
            self.assertTrue(any("no decoder or video-producer" in e for e in errors))

    def test_missing_current_trace_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory)
            with tarfile.open(archive, "r:zst") as source:
                files = {item.name: source.extractfile(item).read() for item in source
                         if item.isfile() and not item.name.endswith("/vulkan-flight.jsonl")}
            tar_path = Path(directory) / "missing-trace.tar"
            with tarfile.open(tar_path, "w") as target:
                for name, data in files.items():
                    info = tarfile.TarInfo(name); info.size = len(data)
                    target.addfile(info, io.BytesIO(data))
            missing_archive = Path(directory) / "missing-trace.tar.zst"
            subprocess.run(["zstd", "-q", "-f", str(tar_path), "-o",
                            str(missing_archive)], check=True)
            errors = validate_archive(missing_archive, EXECUTABLE_SHA, HEAD)
            self.assertTrue(any("required trace member" in e for e in errors))

    def test_stale_kodi_log_cannot_qualify(self):
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory)
            with tarfile.open(archive, "r:zst") as source:
                files = {item.name: source.extractfile(item).read() for item in source
                         if item.isfile()}
            files["flight/kodi/kodi-log-status.txt"] = b"STALE_OR_MISSING_PROFILE_LOG\n"
            tar_path = Path(directory) / "stale.tar"
            with tarfile.open(tar_path, "w") as target:
                for name, data in files.items():
                    info = tarfile.TarInfo(name); info.size = len(data)
                    target.addfile(info, io.BytesIO(data))
            stale_archive = Path(directory) / "stale.tar.zst"
            subprocess.run(["zstd", "-q", "-f", str(tar_path), "-o", str(stale_archive)],
                           check=True)
            self.assertTrue(any("stale or missing" in e for e in
                                validate_archive(stale_archive, EXECUTABLE_SHA, HEAD)))


if __name__ == "__main__":
    unittest.main()
