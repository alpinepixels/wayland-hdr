#!/usr/bin/env python3
import hashlib
import io
import json
import subprocess
import struct
import tarfile
import tempfile
import unittest
from pathlib import Path

from validate_capture import validate_archive, validate_summary
from qualification_contract import sidecar_copy_is_complete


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
    def test_sidecar_copy_status_accepts_both_collector_boolean_spellings(self):
        self.assertTrue(sidecar_copy_is_complete("sidecar_state=VALID\ncopy_complete=true\n"))
        self.assertTrue(sidecar_copy_is_complete("sidecar_state=VALID\ncopy_complete=1\n"))
        self.assertFalse(sidecar_copy_is_complete("sidecar_state=VALID\ncopy_complete=0\n"))
        self.assertFalse(
            sidecar_copy_is_complete("sidecar_state=INCOMPLETE_OR_INVALID\ncopy_complete=1\n")
        )

    def make_archive(self, root, summary=None, binary_sha=EXECUTABLE_SHA,
                     barrier_event=None, renderer_record=None, decoder_record=None):
        root = Path(root)
        tar_path = root / "capture.tar"
        archive = root / "capture.tar.zst"
        summary = dict(summary or complete_summary())
        trace_events = [{"seq": 1, "component": 10, "event": 1}]
        trace_schema = 2
        if summary.get("profile") == "VIDEO_QUALIFICATION":
            trace_schema = 4
            trace_events = [
                {"seq": 1, "component": 15, "event": 13},
                {"seq": 2, "component": 2, "event": 12, "reason": 500},
                {"seq": 3, "component": 2, "event": 12, "reason": 501},
                {"seq": 4, "component": 2, "event": 12, "reason": 502},
                {"seq": 5, "component": 18, "event": 3},
                {"seq": 6, "component": 5, "event": 3},
                {"seq": 7, "component": 6, "event": 3, "reason": 112,
                 "facts": [2, 123, 7, 0, 0, 44, 901, 5, 7, 2, 31, 0]},
                {"seq": 8, "component": 6, "event": 4, "reason": 0},
                {"seq": 9, "component": 16, "event": 12, "reason": 245},
                {"seq": 10, "component": 16, "event": 12, "reason": 246},
                {"seq": 11, "component": 16, "event": 12, "reason": 247},
                {"seq": 12, "component": 16, "event": 12, "reason": 248},
            ]
            summary["event_count"] = len(trace_events)
        elif summary.get("profile") == "AV_STARTUP_QUALIFICATION":
            trace_schema = 4
            trace_events = [
                {"seq": 1, "component": 15, "event": 13},
                {"seq": 2, "component": 2, "event": 12, "reason": 500},
                {"seq": 3, "component": 2, "event": 12, "reason": 501},
                {"seq": 4, "component": 2, "event": 12, "reason": 502},
                {"seq": 5, "component": 18, "event": 3},
                {"seq": 6, "component": 5, "event": 3},
                {"seq": 7, "component": 5, "event": 4},
                {"seq": 8, "component": 6, "event": 3, "reason": 112,
                 "facts": [2, 123, 7, 0, 0, 44, 901, 5, 7, 2, 31, 0]},
                {"seq": 9, "component": 6, "event": 4, "reason": 0},
                {"seq": 10, "component": 14, "event": 12, "reason": 600},
                {"seq": 11, "component": 14, "event": 12, "reason": 601},
                {"seq": 12, "component": 14, "event": 3, "reason": 602},
                {"seq": 13, "component": 8, "event": 12, "reason": 603},
                {"seq": 14, "component": 8, "event": 12, "reason": 604},
                {"seq": 15, "component": 8, "event": 1, "reason": 605},
                {"seq": 16, "component": 8, "event": 1, "reason": 606},
                {"seq": 17, "component": 8, "event": 3, "reason": 607},
                {"seq": 18, "component": 8, "event": 1, "reason": 608},
                {"seq": 19, "component": 8, "event": 1, "reason": 609},
                {"seq": 20, "component": 8, "event": 3, "reason": 10},
                {"seq": 21, "component": 8, "event": 3, "reason": 19},
                {"seq": 22, "component": 8, "event": 3, "reason": 20},
                {"seq": 23, "component": 8, "event": 3, "reason": 22},
                {"seq": 24, "component": 8, "event": 12, "reason": 611},
                {"seq": 25, "component": 8, "event": 12, "reason": 612},
                {"seq": 26, "component": 8, "event": 12, "reason": 613},
                {"seq": 27, "component": 16, "event": 12, "reason": 245},
                {"seq": 28, "component": 16, "event": 12, "reason": 246},
                {"seq": 29, "component": 16, "event": 12, "reason": 247},
                {"seq": 30, "component": 16, "event": 12, "reason": 248},
            ]
            if barrier_event is not None:
                trace_events.append({"seq": len(trace_events) + 1, "component": 8,
                                     "reason": 610, **barrier_event})
        qualification_profile = summary.get("profile") in (
            "VIDEO_QUALIFICATION", "AV_STARTUP_QUALIFICATION")
        if qualification_profile:
            target_count = max(len(trace_events), int(summary.get("selected", 0)))
            while len(trace_events) < target_count:
                trace_events.append({"seq": len(trace_events) + 1, "component": 3,
                                     "event": 12, "reason": 900})
            selected = len(trace_events)
            capacity = max(int(summary.get("capacity", 64)), selected)
            filtered = int(summary.get("filtered", 0))
            summary.update({
                "schema": 2, "recorder_schema": 4, "profile_valid": True,
                "capture_mode": "STRICT_QUALIFICATION",
                "trace_complete": True, "capacity": capacity,
                "attempted": selected + filtered, "selected": selected,
                "filtered": filtered, "recorded": selected, "overwritten": 0,
                "uncommitted": 0, "write_failures": 0, "dropped": 0,
                "highest_occupancy": selected, "event_count": selected,
                "row_count_matches_header": True, "recorder_session": 19,
                "binary_path": "/capture/kodi.bin",
                "launched_binary_path": "/capture/kodi.bin",
                "binary_sha256": binary_sha, "elf_build_id": "fixture-build-id",
                "embedded_build_identity": "fixture-git",
                "embedded_build_identity_match": True,
                "source_revision": HEAD, "dirty_source_fingerprint": "fixture-dirty",
                "source_verified": True, "barrier_instrumentation_available": True,
                "qualification_status": "VALID_FOR_QUALIFICATION",
                "barrier_status": ("EXERCISED" if any(
                    event.get("reason") == 610 for event in trace_events)
                                   else "NOT_EXERCISED"),
            })
        trace_header = ({"schema": trace_schema} if not qualification_profile else {
            "schema": 4, "session": 19, "capacity": summary["capacity"],
            "profile": summary["profile"], "profile_valid": True,
            "recorded": summary["recorded"], "attempted": summary["attempted"],
            "selected": summary["selected"], "overwritten": summary["overwritten"],
            "write_failures": summary["write_failures"], "filtered": summary["filtered"],
            "highest_occupancy": summary["highest_occupancy"], "dropped": summary["dropped"]
        })
        if not qualification_profile:
            summary["event_count"] = len(trace_events)
        sidecar = b""
        if qualification_profile:
            profile_code = 8 if summary["profile"] == "VIDEO_QUALIFICATION" else 9
            sidecar = struct.pack(
                "<8sIIQQQQQQQII", b"KODIFLT1", 4, 136, summary["capacity"], 19,
                summary["selected"], summary["overwritten"], summary["write_failures"],
                summary["filtered"], summary["highest_occupancy"], profile_code, 1)
            sidecar += bytes(summary["capacity"] * 136)
        files = {
            "flight/qualification-summary.json": json.dumps(summary).encode(),
            "flight/source-head.txt": (HEAD + "\n").encode(),
            "flight/binary-sha256.txt": (binary_sha + "  kodi.bin\n").encode(),
            "flight/source-tree-provenance.txt": (f"head={HEAD}\nbranch=fixture\n").encode(),
            "flight/source-diff.patch": b"diff fixture\n",
            "flight/source-status.txt": b"dirty tree preserved\n",
            "flight/kodi/vulkan-flight.jsonl": (
                json.dumps(trace_header) + "\n" +
                "".join(json.dumps(event) + "\n" for event in trace_events)
            ).encode(),
            "flight/kodi/runtime-selection-evidence.txt": (
                "Starting Kodi (22.0) Git:fixture-git\n"
                + (renderer_record if renderer_record is not None else
                   "RENDERER-SELECTION selected=VULKAN result=ACCEPTED") + "\n"
                + (decoder_record if decoder_record is not None else
                   "VIDEO-DECODE selected=VULKAN") + "\n"
                + "GUI-OUTPUT resolved=SDR result=ACCEPTED\n"
            ).encode(),
            "flight/kodi/kodi-log-status.txt": b"CURRENT_RUN copied=profile.log\n",
            "flight/kodi/kodi.log": b"Starting Kodi (22.0) Git:fixture-git\n",
            "flight/kodi/gui-navigation-observation.txt":
                b"profile=VULKAN_PRESENTATION\noperator_performed_home_navigation=0\n",
        }
        if qualification_profile:
            files.update({
                "flight/kodi/vulkan-flight.jsonl.flightbin": sidecar,
                "flight/build/binary-build-provenance.json": json.dumps({
                    "binary_sha256": binary_sha, "elf_build_id": "fixture-build-id",
                    "embedded_build_identity": "fixture-git", "source_revision": HEAD,
                    "dirty_source_fingerprint": "fixture-dirty",
                    "barrier_instrumentation_available": True,
                    "av_profile_instrumentation_available": True,
                }).encode(),
                "flight/build/source-provenance-verification.json": json.dumps({
                    "source_verified": True,
                    "current_source": {"dirty_source_fingerprint": "fixture-dirty"},
                }).encode(),
                "flight/kodi/recorder-integrity.txt":
                    b"capture_qualification=RECORDER_INTEGRITY_AND_TRACE_VALID\n",
                "flight/capture-status.txt":
                    b"capture_status=CAPTURED\nqualification_status=VALID_FOR_QUALIFICATION\n",
            })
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

    def test_current_committed_selection_archive_qualifies(self):
        renderer = ("RENDERER-SELECTION requested=VULKAN source=COMMAND_LINE "
                    "result=ACTIVE backend=VULKAN windowing=wayland-vulkan "
                    "windowSystemName=wayland-vulkan "
                    "identitySource=GetRenderSystem-after-full-initialization")
        decoder = ("VIDEO-DECODE requested=AUTO effective=AUTO preferenceSource=0 "
                   "renderer=VULKAN formatSelected=VULKAN_VIDEO codec=172 profile=2")
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory, renderer_record=renderer,
                                        decoder_record=decoder)
            self.assertEqual(validate_archive(archive, EXECUTABLE_SHA, HEAD), [])

    def test_provisional_renderer_and_unavailable_decoder_do_not_qualify(self):
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(
                directory,
                renderer_record="RENDERER-SELECTION candidate=wayland-vulkan "
                                "backend=VULKAN qualification=PROVISIONAL",
                decoder_record="VIDEO-DECODE requested=SOFTWARE selected=UNAVAILABLE")
            errors = validate_archive(archive, EXECUTABLE_SHA, HEAD)
            self.assertIn("accepted current-run renderer selection is absent", errors)
            self.assertIn("current-run decoder selection is absent", errors)

    def test_slot_admission_profile_is_a_supported_complete_capture(self):
        summary = complete_summary()
        summary["profile"] = "SLOT_ADMISSION"
        self.assertEqual(validate_summary(summary), [])

    def test_renderer_comparison_profile_is_supported(self):
        summary = complete_summary()
        summary["profile"] = "RENDERER_COMPARISON"
        self.assertEqual(validate_summary(summary), [])

    def test_video_qualification_requires_reconciled_counters_and_event_families(self):
        summary = complete_summary()
        summary.update({"recorder_schema": 4, "profile": "VIDEO_QUALIFICATION",
                        "capture_mode": "STRICT_QUALIFICATION",
                        "capacity": 32,
                        "attempted": 12, "selected": 10, "filtered": 2,
                        "recorded": 10, "highest_occupancy": 10,
                        "event_count": 7, "source_verified": True,
                        "binary_path": "/capture/kodi.bin",
                        "launched_binary_path": "/capture/kodi.bin",
                        "binary_sha256": EXECUTABLE_SHA,
                        "elf_build_id": "fixture-build-id",
                        "embedded_build_identity": "fixture-git",
                        "embedded_build_identity_match": True,
                        "source_revision": HEAD,
                        "dirty_source_fingerprint": "fixture-dirty",
                        "qualification_status": "VALID_FOR_QUALIFICATION"})
        self.assertEqual(validate_summary(summary), [])
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory, summary=summary)
            self.assertEqual(validate_archive(archive, EXECUTABLE_SHA, HEAD), [])

        lost = dict(summary)
        lost["overwritten"] = 1
        lost["trace_complete"] = False
        lost["selected"] = 11
        lost["recorded"] = 10
        self.assertTrue(validate_summary(lost))

    def test_diagnostic_only_summary_is_valid_but_never_qualification(self):
        summary = {
            "schema": 2, "recorder_schema": 4, "profile": "VIDEO_QUALIFICATION",
            "capture_mode": "NON_QUALIFICATION_DIAGNOSTIC",
            "diagnostic_status": "VALID_DIAGNOSTIC_CAPTURE",
            "qualification_status": "NOT_QUALIFIED_DIAGNOSTIC",
            "profile_valid": True, "trace_complete": True,
            "attempted": 0, "selected": 0, "filtered": 0, "recorded": 0,
            "overwritten": 0, "uncommitted": 0, "write_failures": 0, "dropped": 0,
            "capacity": 4, "highest_occupancy": 0, "event_count": 0,
            "row_count_matches_header": True, "source_verified": False,
            "provenance_errors": ["BUILD_PROVENANCE_SIDECAR_MISSING"],
            "binary_path": "/capture/kodi.bin", "launched_binary_path": "/capture/kodi.bin",
            "binary_sha256": EXECUTABLE_SHA, "elf_build_id": "observed-build-id",
            "embedded_build_identity": "runtime-git-id",
            "embedded_build_identity_match": False,
        }
        self.assertEqual(validate_summary(summary), [])
        promoted = dict(summary)
        promoted["qualification_status"] = "VALID_FOR_QUALIFICATION"
        self.assertTrue(any("NOT_QUALIFIED_DIAGNOSTIC" in error
                            for error in validate_summary(promoted)))

    def test_video_qualification_archive_rejects_missing_mandatory_family(self):
        summary = complete_summary()
        summary.update({"recorder_schema": 4, "profile": "VIDEO_QUALIFICATION",
                        "capacity": 32,
                        "attempted": 7, "selected": 7, "filtered": 0,
                        "recorded": 7, "highest_occupancy": 7,
                        "event_count": 7})
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory, summary=summary)
            with tarfile.open(archive, "r:zst") as source:
                files = {item.name: source.extractfile(item).read() for item in source
                         if item.isfile()}
            trace = files["flight/kodi/vulkan-flight.jsonl"].decode().splitlines()
            files["flight/kodi/vulkan-flight.jsonl"] = (trace[0] + "\n" + "\n".join(
                line for line in trace[1:] if '"reason": 500' not in line) + "\n").encode()
            tar_path = Path(directory) / "missing.tar"
            with tarfile.open(tar_path, "w") as target:
                for name, data in files.items():
                    info = tarfile.TarInfo(name); info.size = len(data)
                    target.addfile(info, io.BytesIO(data))
            archive = Path(directory) / "missing.tar.zst"
            subprocess.run(["zstd", "-q", "-f", str(tar_path), "-o", str(archive)], check=True)
            errors = validate_archive(archive, EXECUTABLE_SHA, HEAD)
            self.assertTrue(any("FQ_AUTHORIZED_OPERATION" in error for error in errors), errors)

    def test_av_startup_requires_video_and_cross_subsystem_families(self):
        summary = complete_summary()
        summary.update({"recorder_schema": 4, "profile": "AV_STARTUP_QUALIFICATION",
                        "capacity": 64, "attempted": 23, "selected": 21, "filtered": 2,
                        "recorded": 21, "highest_occupancy": 21, "event_count": 21})
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory, summary=summary)
            self.assertEqual(validate_archive(archive, EXECUTABLE_SHA, HEAD), [])

            with tarfile.open(archive, "r:zst") as source:
                files = {item.name: source.extractfile(item).read() for item in source
                         if item.isfile()}
            trace_name = "flight/kodi/vulkan-flight.jsonl"
            trace = files[trace_name].decode().splitlines()
            trace = [trace[0]] + [line for line in trace[1:] if '"reason": 605' not in line]
            files[trace_name] = ("\n".join(trace) + "\n").encode()
            changed_summary = json.loads(files["flight/qualification-summary.json"])
            changed_summary["event_count"] = len(trace) - 1
            files["flight/qualification-summary.json"] = json.dumps(changed_summary).encode()
            tar_path = Path(directory) / "missing-av.tar"
            with tarfile.open(tar_path, "w") as target:
                for name, data in files.items():
                    info = tarfile.TarInfo(name)
                    info.size = len(data)
                    target.addfile(info, io.BytesIO(data))
            missing_archive = Path(directory) / "missing-av.tar.zst"
            subprocess.run(["zstd", "-q", "-f", str(tar_path), "-o",
                            str(missing_archive)], check=True)
            errors = validate_archive(missing_archive, EXECUTABLE_SHA, HEAD)
            self.assertTrue(any("AUDIO_CODEC_INPUT" in error for error in errors), errors)

    def test_av_barrier_is_conditional_but_exercised_records_need_admission(self):
        summary = complete_summary()
        summary.update({"recorder_schema": 4, "profile": "AV_STARTUP_QUALIFICATION",
                        "capacity": 64})
        with tempfile.TemporaryDirectory() as directory:
            unexercised = self.make_archive(directory, summary=summary)
            self.assertEqual(validate_archive(unexercised, EXECUTABLE_SHA, HEAD), [])

            admitted = self.make_archive(directory, summary=summary,
                                         barrier_event={"event": 1, "result": 1})
            self.assertEqual(validate_archive(admitted, EXECUTABLE_SHA, HEAD), [])

            no_admission = self.make_archive(directory, summary=summary,
                                             barrier_event={"event": 12, "result": 0})
            errors = validate_archive(no_admission, EXECUTABLE_SHA, HEAD)
            self.assertTrue(any("constructor/admission" in error for error in errors), errors)

    def test_gui_navigation_profile_is_supported_but_requires_all_families_when_exercised(self):
        summary = complete_summary()
        summary["profile"] = "GUI_NAVIGATION"
        self.assertEqual(validate_summary(summary), [])
        with tempfile.TemporaryDirectory() as directory:
            archive = self.make_archive(directory, summary=summary)
            with tarfile.open(archive, "r:zst") as source:
                files = {item.name: source.extractfile(item).read() for item in source
                         if item.isfile()}
            observation = "flight/kodi/gui-navigation-observation.txt"
            files[observation] = b"profile=GUI_NAVIGATION\noperator_performed_home_navigation=1\n"
            tar_path = Path(directory) / "navigation.tar"
            with tarfile.open(tar_path, "w") as target:
                for name, data in files.items():
                    info = tarfile.TarInfo(name); info.size = len(data)
                    target.addfile(info, io.BytesIO(data))
            navigation_archive = Path(directory) / "navigation.tar.zst"
            subprocess.run(["zstd", "-q", "-f", str(tar_path), "-o",
                            str(navigation_archive)], check=True)
            errors = validate_archive(navigation_archive, EXECUTABLE_SHA, HEAD)
            self.assertTrue(any("GUI_NAVIGATION_KEY_ACTION" in error for error in errors))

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
            summary_name = "flight/qualification-summary.json"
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
