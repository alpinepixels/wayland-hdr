#!/usr/bin/env python3
"""Hermetic regression tests for the supervised Fedora flight wrapper."""

from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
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
        self.stub_script = self.root / "kodi-stub.py"
        self.stub_script.write_text(
            "#!/usr/bin/env python3\n"
            "import json, os, pathlib, struct, sys, time\n"
            "if '--help' in sys.argv:\n"
            " print('Available window systems are: wayland-vulkan, wayland, x11'); sys.exit(0)\n"
            "profile=pathlib.Path(os.environ['KODI_DATA'])\n"
            "(profile/'temp').mkdir(parents=True, exist_ok=True)\n"
            "backend='OPENGL' if '--renderer=gl' in sys.argv else 'VULKAN'\n"
            "windowing='wayland' if backend=='OPENGL' else 'wayland-vulkan'\n"
            "renderer='RENDERER-SELECTION requested='+backend+' source=COMMAND_LINE result=ACTIVE backend='+backend+' windowing='+windowing+' windowSystemName='+windowing+' identitySource=GetRenderSystem-after-full-initialization'\n"
            "decoder='VIDEO-DECODE requested=AUTO effective=AUTO preferenceSource=0 renderer='+backend+' formatSelected='+('VAAPI' if backend=='OPENGL' else 'VULKAN_VIDEO')+' codec=172 profile=2'\n"
            "if os.environ.get('KODI_STUB_PROVISIONAL_RENDERER')=='1': renderer='RENDERER-SELECTION candidate=wayland-vulkan backend=VULKAN qualification=PROVISIONAL'\n"
            "(profile/'temp/kodi.log').write_text('Starting Kodi (stub) Git:stub-id\\n'+renderer+'\\n'+decoder+'\\nGUI-OUTPUT resolved=SDR result=ACCEPTED\\n')\n"
            "profile_name=os.environ.get('KODI_VULKAN_FLIGHT_PROFILE','FULL') # GUI_NAVIGATION\n"
            "profile_codes={'FULL':0,'CLOCK_CADENCE':1,'VULKAN_PRESENTATION':2,'SHUTDOWN_OWNERSHIP':3,'SLOT_ADMISSION':4,'OWNER_PROGRESS':5,'RENDERER_COMPARISON':6,'GUI_NAVIGATION':7,'VIDEO_QUALIFICATION':8,'AV_STARTUP_QUALIFICATION':9,'GUI_CAUSALITY':10,'APPLICATION_LATENCY':11,'DATABASE_PERFORMANCE':12,'MEMORY_PERFORMANCE':13}\n"
            "records=[{'component':10,'event':1,'reason':0}]\n"
            "if profile_name=='GUI_NAVIGATION':\n"
            " records += [{'component':21,'event':12,'reason':23},{'component':21,'event':12,'reason':42},{'component':21,'event':12,'reason':43},{'component':13,'event':12,'reason':44},{'component':13,'event':3,'reason':45},{'component':13,'event':4,'reason':46},{'component':5,'event':3,'reason':47},{'component':5,'event':4,'reason':48},{'component':6,'event':3,'reason':49},{'component':6,'event':4,'reason':0},{'component':6,'event':5,'reason':0}]\n"
            "if profile_name=='VIDEO_QUALIFICATION':\n"
            " records += [{'component':2,'event':12,'reason':500},{'component':2,'event':12,'reason':501},{'component':2,'event':12,'reason':502},{'component':15,'event':13,'reason':28},{'component':16,'event':12,'reason':245},{'component':16,'event':12,'reason':246},{'component':16,'event':12,'reason':247},{'component':16,'event':12,'reason':248},{'component':18,'event':3,'reason':1},{'component':5,'event':3,'reason':0},{'component':5,'event':4,'reason':0},{'component':6,'event':3,'reason':112,'facts':[2,123,7,0,0,44,901,5,7,2,31,0]},{'component':6,'event':4,'reason':0}]\n"
            "if profile_name=='AV_STARTUP_QUALIFICATION':\n"
            " records += [{'component':2,'event':12,'reason':500},{'component':2,'event':12,'reason':501},{'component':2,'event':12,'reason':502},{'component':15,'event':13,'reason':28},{'component':16,'event':12,'reason':245},{'component':16,'event':12,'reason':246},{'component':16,'event':12,'reason':247},{'component':16,'event':12,'reason':248},{'component':18,'event':3,'reason':1},{'component':5,'event':3,'reason':0},{'component':5,'event':4,'reason':0},{'component':6,'event':3,'reason':112,'facts':[2,123,7,0,0,44,901,5,7,2,31,0]},{'component':6,'event':4,'reason':0},{'component':14,'event':12,'reason':600},{'component':14,'event':12,'reason':601},{'component':14,'event':3,'reason':602},{'component':8,'event':12,'reason':603},{'component':8,'event':12,'reason':604},{'component':8,'event':1,'reason':605},{'component':8,'event':1,'reason':606},{'component':8,'event':3,'reason':607},{'component':8,'event':1,'reason':608},{'component':8,'event':1,'reason':609},{'component':8,'event':3,'reason':10},{'component':8,'event':3,'reason':20},{'component':8,'event':3,'reason':22},{'component':8,'event':1,'reason':610,'facts':[700,701,23,702,2,8589934595,0,3,8589934595,1,4294967296,123456]},{'component':8,'event':12,'reason':610,'facts':[700,701,23,702,2,8589934595,1,3,8589934595,1,4294967296,123456]},{'component':8,'event':12,'reason':611},{'component':8,'event':12,'reason':612},{'component':8,'event':12,'reason':613,'result':1,'facts':[4,12,34,7,3,4]}]\n"
            "if profile_name=='DATABASE_PERFORMANCE': records += [{'component':29,'event':12,'reason':1,'result':0,'facts':[1,2,3,1,10,2,0,0,0,0,0,10]},{'component':29,'event':12,'reason':65535,'result':0,'facts':[1,0,0,1024]+[0]*8}]\n"
            "if profile_name=='MEMORY_PERFORMANCE': records += [{'component':30,'event':12,'reason':6,'result':0,'facts':[1,2,3,1,10,2,4,5,6,7,8,10]},{'component':30,'event':12,'reason':65535,'result':0,'facts':[1,0,0,1024]+[0]*8}]\n"
            "if os.environ.get('KODI_STUB_OMIT_PERFORMANCE_HEALTH')=='1': records=[r for r in records if r.get('reason')!=65535]\n"
            "if os.environ.get('KODI_STUB_NO_RECORDER')=='1': sys.exit(0)\n"
            "omit=os.environ.get('KODI_STUB_OMIT_GUI_NAV_FAMILY')\n"
            "records=[r for r in records if str(r.get('reason'))!=omit]\n"
            "overwritten=int(os.environ.get('KODI_STUB_OVERWRITTEN','0'))\n"
            "with open(os.environ['KODI_VULKAN_FLIGHT_RECORDER'], 'w') as f:\n"
            " filtered=int(os.environ.get('KODI_STUB_FILTERED','0'))\n"
            " selected=len(records)+overwritten\n"
            " occupancy=min(selected,int(os.environ['KODI_VULKAN_FLIGHT_RECORDER_EVENTS']))\n"
            " f.write(json.dumps({'schema':4,'session':1,'capacity':int(os.environ['KODI_VULKAN_FLIGHT_RECORDER_EVENTS']),'profile':profile_name,'recorded':len(records),'attempted':selected+filtered,'selected':selected,'overwritten':overwritten,'write_failures':0,'filtered':filtered,'highest_occupancy':occupancy,'profile_valid':True,'dropped':0})+'\\n')\n"
            " for r in records: f.write(json.dumps(r)+'\\n')\n"
            "capacity=int(os.environ['KODI_VULKAN_FLIGHT_RECORDER_EVENTS'])\n"
            "sidecar=pathlib.Path(os.environ['KODI_VULKAN_FLIGHT_RECORDER_SIDECAR'])\n"
            "session=int(os.environ.get('KODI_STUB_SIDECAR_SESSION','1'))\n"
            "sidecar.write_bytes(struct.pack('<8sIIQQQQQQQII', b'KODIFLT1', 4, 136, capacity, session, selected, overwritten, 0, filtered, occupancy, profile_codes[profile_name], 1))\n"
            "with sidecar.open('r+b') as f: f.truncate(80+capacity*136)\n"
            "sidecar.chmod(0o600)\n"
            "marker=os.environ.get('KODI_STUB_STARTED')\n"
            "if marker: pathlib.Path(marker).touch()\n"
            "print('stub Kodi launched')\n"
            "if os.environ.get('KODI_STUB_SLEEP'): time.sleep(float(os.environ['KODI_STUB_SLEEP']))\n"
        )
        self.fel_sample = self.root / "p7-fel-sample.mkv"
        self.fel_sample.write_bytes(b"stub media path; capture preflight only")
        cc = shutil.which("cc")
        if not cc:
            self.skipTest("a C compiler is required for ELF Build ID provenance fixtures")
        c_source = self.root / "kodi-stub-launcher.c"
        python = json.dumps(shutil.which("python3") or "/usr/bin/python3")
        script = json.dumps(str(self.stub_script))
        c_source.write_text(
            "#include <stdlib.h>\n#include <unistd.h>\n"
            "static const char *profiles[] __attribute__((used)) = {"
            "\"GUI_NAVIGATION\",\"VIDEO_QUALIFICATION\","
            "\"AV_STARTUP_QUALIFICATION\",\"GUI_CAUSALITY\",\"APPLICATION_LATENCY\","
            "\"DATABASE_PERFORMANCE\",\"MEMORY_PERFORMANCE\"};\n"
            "int main(int argc, char **argv) {\n"
            "  char **args = calloc((size_t)argc + 2, sizeof(char *));\n"
            f"  args[0] = {python}; args[1] = {script};\n"
            "  for (int i = 1; i < argc; ++i) args[i + 1] = argv[i];\n"
            f"  execv({python}, args); return 127;\n"
            "}\n")
        subprocess.run([cc, "-Wl,--build-id", str(c_source), "-o", str(self.bin)],
                       check=True, capture_output=True, text=True)
        provenance = REPO / "tools/vulkan-flight/source_provenance.py"
        subprocess.run(["python3", str(provenance), "write", "--source", str(REPO),
                        "--binary", str(self.bin), "--output",
                        str(self.bin) + ".build-provenance.json",
                        "--embedded-build-identity", "stub-id"],
                       check=True, capture_output=True, text=True)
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
                "KODI_FLIGHT_GUI_NAVIGATION_PERFORMED": "0",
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

    def run_gl_capture(self, *args: str, **env_extra: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(RUNNER), "--windowing=wayland", "--renderer=gl", "--decode=vaapi",
             "--gui=sdr", "--diagnostics=video,color,ownership,output,presentation",
             *args, str(self.fel_sample)], input="y\n", text=True, capture_output=True,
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
        self.assertTrue((evidence / "system/gpu-telemetry.jsonl").is_file())
        gpu_status = json.loads((evidence / "system/gpu-telemetry-status.json").read_text())
        self.assertEqual(gpu_status["provider"], "sample-gpu.py")
        self.assertIn(gpu_status["status"], {"STOPPED", "FAILED"})
        self.assertGreaterEqual(gpu_status["sample_count"], 0)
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

    def test_gui_navigation_profile_preflight_reports_exact_configuration(self) -> None:
        result = subprocess.run(
            [str(RUNNER), "--windowing=wayland-vulkan", "--renderer=vulkan",
             "--decode=vulkan", "--gui=sdr"], text=True, capture_output=True,
            env=self.env(KODI_FLIGHT_DRY_RUN="1", KODI_VULKAN_FLIGHT_PROFILE="GUI_NAVIGATION",
                         KODI_VULKAN_FLIGHT_RECORDER_EVENTS="20000"), timeout=60, check=False
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for family in (
            "GUI_ACTION_DISPATCH", "GUI_NAVIGATION_KEY_ACTION", "GUI_NAVIGATION_CONTENT",
            "GUI_NAVIGATION_COMPOSITION", "GUI_NAVIGATION_GPU_SUBMIT",
            "GUI_NAVIGATION_GPU_COMPLETE", "GUI_NAVIGATION_OUTPUT_SUBMIT",
            "GUI_NAVIGATION_OUTPUT_COMPLETE", "GUI_NAVIGATION_WSI_PRESENT",
            "WAYLAND_PRESENTED_OR_DISCARDED",
        ):
            self.assertIn(f"event_family={family} enabled=yes", result.stdout)
        self.assertIn("profile=GUI_NAVIGATION", result.stdout)
        self.assertIn("recorder_capacity=20000", result.stdout)
        self.assertIn("binary_sha256=", result.stdout)
        self.assertIn("source_diff_sha256=", result.stdout)

    def test_database_and_memory_profiles_capture_bounded_aggregates(self) -> None:
        for profile in ("DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE"):
            with self.subTest(profile=profile):
                result = self.run_capture(
                    KODI_VULKAN_FLIGHT_PROFILE=profile,
                    KODI_FLIGHT_SCENARIO="performance_profile_test",
                    KODI_STUB_SLEEP="0.1")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                evidence = self.evidence_dir(result.stdout)
                summary = json.loads((evidence / "qualification-summary.json").read_text())
                integrity = (evidence / "kodi/recorder-integrity.txt").read_text()
                self.assertEqual(profile, summary["profile"])
                self.assertEqual("PERFORMANCE_CAPTURE", summary["capture_mode"])
                self.assertEqual("COMPLETE", summary["performance_status"])
                self.assertEqual(1, summary["performance_aggregate_rows"])
                self.assertIn("PERFORMANCE_TRACE_INTEGRITY_VALID", integrity)
                config = (evidence / "kodi/flight-recorder-config.txt").read_text()
                self.assertIn("profile-specific aggregate rows", config)
                self.assertIn("capacity=1024", config)

    def test_performance_capture_rejects_missing_aggregation_health(self) -> None:
        result = self.run_capture(
            KODI_VULKAN_FLIGHT_PROFILE="DATABASE_PERFORMANCE",
            KODI_FLIGHT_SCENARIO="performance_missing_health_test",
            KODI_STUB_OMIT_PERFORMANCE_HEALTH="1",
            KODI_STUB_SLEEP="0.1")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        self.assertIn("PERFORMANCE_AGGREGATION_INCOMPLETE",
                      (evidence / "kodi/recorder-integrity.txt").read_text())

    def test_standard_profile_defaults_to_full_without_navigation_families(self) -> None:
        result = subprocess.run(
            [str(RUNNER), "--windowing=wayland-vulkan", "--renderer=vulkan",
             "--decode=vulkan", "--gui=sdr"], text=True, capture_output=True,
            env=self.env(KODI_FLIGHT_DRY_RUN="1", KODI_VULKAN_FLIGHT_PROFILE="",
                         KODI_VULKAN_FLIGHT_RECORDER_EVENTS="20000"), timeout=60,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("profile=FULL", result.stdout)
        self.assertIn("default=FULL", result.stdout)
        self.assertNotIn("GUI_NAVIGATION_KEY_ACTION enabled=yes", result.stdout)
        self.assertNotIn("GUI_NAVIGATION_CONTENT enabled=yes", result.stdout)

    def test_gl_video_profile_is_explicit_diagnostic_and_preserves_existing_logs(self) -> None:
        strict = subprocess.run(
            [str(RUNNER), "--windowing=wayland", "--renderer=gl", "--decode=vaapi",
             "--gui=sdr", str(self.fel_sample)], text=True, capture_output=True,
            env=self.env(KODI_FLIGHT_DRY_RUN="1",
                         KODI_VULKAN_FLIGHT_PROFILE="VIDEO_QUALIFICATION",
                         KODI_FLIGHT_NON_QUALIFICATION="0"), timeout=60, check=False)
        self.assertEqual(strict.returncode, 2, strict.stdout + strict.stderr)
        self.assertIn("strict validation is not available for GL", strict.stderr)

        dry_run = subprocess.run(
            [str(RUNNER), "--windowing=wayland", "--renderer=gl", "--decode=vaapi",
             "--gui=sdr", "--diagnostics=video,color,ownership,output,presentation",
             str(self.fel_sample)], text=True, capture_output=True,
            env=self.env(KODI_FLIGHT_DRY_RUN="1",
                         KODI_VULKAN_FLIGHT_PROFILE="VIDEO_QUALIFICATION",
                         KODI_FLIGHT_NON_QUALIFICATION="1"), timeout=60, check=False)
        self.assertEqual(dry_run.returncode, 0, dry_run.stdout + dry_run.stderr)
        self.assertIn("renderer_profile_support=DIAGNOSTIC_ONLY_GL_REQUIRED_FAMILIES_UNAVAILABLE",
                      dry_run.stdout)
        self.assertIn("capture_mode=NON_QUALIFICATION_DIAGNOSTIC", dry_run.stdout)
        self.assertIn("diagnostic_categories=video,color,ownership,output,presentation",
                      dry_run.stdout)

        self.bin.with_name(self.bin.name + ".build-provenance.json").unlink()
        capture = self.run_gl_capture(
            KODI_VULKAN_FLIGHT_PROFILE="VIDEO_QUALIFICATION",
            KODI_FLIGHT_NON_QUALIFICATION="1",
            KODI_VULKAN_FLIGHT_RECORDER_EVENTS="16")
        self.assertEqual(capture.returncode, 0, capture.stdout + capture.stderr)
        evidence = self.evidence_dir(capture.stdout)
        config = (evidence / "kodi/video-diagnostic-config.txt").read_text()
        self.assertIn("renderer=gl", config)
        self.assertIn("capture_mode=NON_QUALIFICATION_DIAGNOSTIC", config)
        self.assertIn("diagnostic_categories=video,color,ownership,output,presentation", config)
        summary = json.loads((evidence / "qualification-summary.json").read_text())
        self.assertEqual(summary["qualification_status"], "NOT_QUALIFIED_DIAGNOSTIC")
        self.assertEqual(summary["diagnostic_status"], "VALID_DIAGNOSTIC_CAPTURE")
        self.assertFalse(summary["source_verified"])
        self.assertIn("BUILD_PROVENANCE_SIDECAR_MISSING", summary["provenance_errors"])
        self.assertEqual(summary["binary_sha256"], hashlib.sha256(self.bin.read_bytes()).hexdigest())
        self.assertEqual(summary["requested_renderer"], "gl")
        self.assertTrue((evidence / "kodi/kodi.log").is_file())
        self.assertTrue((evidence / "kodi/console.log").is_file())
        archive = Path(str(evidence) + ".tar.zst")
        validation = subprocess.run(
            ["python3", str(REPO / "tools/vulkan-flight/validate_capture.py"), str(archive),
             "--expected-sha", summary["binary_sha256"], "--expected-head",
             (evidence / "source-head.txt").read_text().strip(),
             "--capture-mode", "diagnostic-only"], text=True, capture_output=True,
            env=self.env(), check=False)
        self.assertEqual(validation.returncode, 0, validation.stdout + validation.stderr)
        self.assertIn("CAPTURE_DIAGNOSTIC_ONLY_VALID", validation.stdout)

    def test_capture_declined_before_launch_is_archived_as_not_launched(self) -> None:
        result = subprocess.run(
            [str(RUNNER), "--windowing=wayland-vulkan", "--renderer=vulkan",
             "--decode=vulkan", "--gui=sdr"], input="n\n", text=True, capture_output=True,
            env=self.env(), timeout=60, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        self.assertIn("capture_status=NOT_LAUNCHED",
                      (evidence / "capture-status.txt").read_text())
        self.assertFalse((evidence / "kodi/launch-time.txt").exists())
        self.assertTrue(Path(str(evidence) + ".tar.zst").is_file())

    def test_early_build_failure_preserves_stage_and_status(self) -> None:
        result = self.run_capture(KODI_FLIGHT_SKIP_BUILD="0",
                                  KODI_FLIGHT_BUILD_TARGETS="unsupported-target")
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        status = (evidence / "capture-status.txt").read_text()
        self.assertIn("FAILED_BEFORE_RUNTIME", status)
        self.assertIn("BUILD_STARTED", (evidence / "capture-stage.txt").read_text())
        self.assertTrue(Path(str(evidence) + ".tar.zst").is_file())

    def test_unsupported_profile_is_actionable_and_never_launches(self) -> None:
        marker = self.root / "unsupported-profile-launched"
        result = subprocess.run(
            [str(RUNNER), "--windowing=wayland-vulkan", "--renderer=vulkan",
             "--decode=vulkan", "--gui=sdr"], text=True, capture_output=True,
            env=self.env(KODI_VULKAN_FLIGHT_PROFILE="TYPO_PROFILE",
                         KODI_STUB_STARTED=str(marker)), timeout=30, check=False)
        self.assertEqual(result.returncode, 2)
        self.assertIn("Unsupported KODI_VULKAN_FLIGHT_PROFILE: TYPO_PROFILE", result.stderr)
        self.assertFalse(marker.exists())

    def test_missing_provenance_refuses_strict_capture_before_output_creation(self) -> None:
        self.bin.with_name(self.bin.name + ".build-provenance.json").unlink()
        result = subprocess.run(
            [str(RUNNER), "--windowing=wayland-vulkan", "--renderer=vulkan",
             "--decode=vulkan", "--gui=sdr"], text=True, capture_output=True,
            env=self.env(KODI_FLIGHT_DRY_RUN="1",
                         KODI_VULKAN_FLIGHT_PROFILE="VIDEO_QUALIFICATION",
                         KODI_FLIGHT_NON_QUALIFICATION="0"), timeout=30, check=False)
        self.assertEqual(result.returncode, 2)
        self.assertIn("has no build-time source provenance sidecar", result.stderr)
        self.assertFalse(any(self.desktop.glob("kodi-vulkan-flight-*")))

    def test_recorder_initialization_failure_is_archived_and_invalid(self) -> None:
        result = self.run_capture(KODI_VULKAN_FLIGHT_PROFILE="VIDEO_QUALIFICATION",
                                  KODI_FLIGHT_NON_QUALIFICATION="1",
                                  KODI_STUB_NO_RECORDER="1")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        init_status = (evidence / "kodi/recorder-initialization-status.txt").read_text()
        self.assertIn("recorder_initialization=FAILED", init_status)
        summary = json.loads((evidence / "qualification-summary.json").read_text())
        self.assertEqual(summary["qualification_status"], "NOT_QUALIFIED_DIAGNOSTIC")
        self.assertEqual(summary["diagnostic_status"], "INCOMPLETE_DIAGNOSTIC_CAPTURE")
        self.assertTrue(Path(str(evidence) + ".tar.zst").is_file())

    def test_video_qualification_profile_is_preflighted_and_filtered_calls_are_not_loss(self) -> None:
        dry_run = subprocess.run(
            [str(RUNNER), "--windowing=wayland-vulkan", "--renderer=vulkan",
             "--decode=vulkan", "--gui=sdr"], text=True, capture_output=True,
            env=self.env(KODI_FLIGHT_DRY_RUN="1",
                         KODI_VULKAN_FLIGHT_PROFILE="VIDEO_QUALIFICATION",
                         KODI_VULKAN_FLIGHT_RECORDER_EVENTS="20000"), timeout=60,
            check=False,
        )
        self.assertEqual(dry_run.returncode, 0, dry_run.stdout + dry_run.stderr)
        for family in ("FQ_AUTHORIZED_OPERATION", "VIDEO_CONTRIBUTOR", "FQ_SIGNAL_ENVELOPE", "VIDEO_PRODUCER_WORK",
                       "VIDEO_COMPOSITION_START", "VIDEO_FRAME_INPUT_RESOLUTION",
                       "VIDEO_FRAME_INPUT_TRANSFER", "VIDEO_FRAME_INPUT_STATE",
                       "LIBPLACEBO_SUBMISSION", "PQ_OUTPUT_SUBMISSION", "WSI_SUBMISSION",
                       "WSI_FEEDBACK"):
            self.assertIn(f"event_family={family} enabled=yes", dry_run.stdout)
        self.assertIn("profile=VIDEO_QUALIFICATION", dry_run.stdout)

        result = self.run_capture(
            KODI_VULKAN_FLIGHT_PROFILE="VIDEO_QUALIFICATION",
            KODI_VULKAN_FLIGHT_RECORDER_EVENTS="32",
            KODI_STUB_FILTERED="1000",
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        capture_status = (evidence / "capture-status.txt").read_text()
        self.assertIn("capture_status=CAPTURED", capture_status)
        self.assertIn("qualification_status=VALID_FOR_QUALIFICATION", capture_status)
        archive = Path(str(evidence) + ".tar.zst")
        archive_listing = subprocess.run(["tar", "--zstd", "-tf", str(archive)],
                                         capture_output=True, text=True, check=True).stdout
        self.assertIn("qualification-summary.json", archive_listing)
        integrity = (evidence / "kodi/recorder-integrity.txt").read_text()
        self.assertIn("capture_qualification=RECORDER_INTEGRITY_AND_VIDEO_TRACE_VALID", integrity)
        self.assertIn("attempted=1014 selected=14 recorded=14", integrity)
        self.assertIn("filtered=1000 overwritten=0", integrity)
        for family in ("FQ_AUTHORIZED_OPERATION", "VIDEO_CONTRIBUTOR", "FQ_SIGNAL_ENVELOPE", "VIDEO_PRODUCER_WORK",
                       "VIDEO_COMPOSITION_START", "VIDEO_FRAME_INPUT_RESOLUTION",
                       "VIDEO_FRAME_INPUT_TRANSFER", "VIDEO_FRAME_INPUT_STATE",
                       "LIBPLACEBO_SUBMISSION", "PQ_OUTPUT_SUBMISSION", "WSI_SUBMISSION",
                       "WSI_FEEDBACK"):
            self.assertRegex(integrity, rf"video_qualification_family={family} count=[1-9]")

        lost = self.run_capture(
            KODI_VULKAN_FLIGHT_PROFILE="VIDEO_QUALIFICATION",
            KODI_VULKAN_FLIGHT_RECORDER_EVENTS="32",
            KODI_STUB_OVERWRITTEN="1",
        )
        self.assertEqual(lost.returncode, 1, lost.stdout + lost.stderr)
        lost_evidence = self.evidence_dir(lost.stdout)
        lost_integrity = (lost_evidence / "kodi/recorder-integrity.txt").read_text()
        self.assertIn("capture_qualification=FAILED", lost_integrity)
        self.assertIn("overwritten=1", lost_integrity)
        self.assertIn("OVERWRITTEN", lost_integrity)
        lost_status = (lost_evidence / "capture-status.txt").read_text()
        self.assertIn("capture_status=CAPTURED", lost_status)
        self.assertIn("qualification_status=INVALID_FOR_QUALIFICATION", lost_status)

    def test_av_startup_profile_preflight_and_lossless_family_validation(self) -> None:
        dry_run = subprocess.run(
            [str(RUNNER), "--windowing=wayland-vulkan", "--renderer=vulkan",
             "--decode=vulkan", "--gui=sdr"], text=True, capture_output=True,
            env=self.env(KODI_FLIGHT_DRY_RUN="1",
                         KODI_VULKAN_FLIGHT_PROFILE="AV_STARTUP_QUALIFICATION",
                         KODI_VULKAN_FLIGHT_RECORDER_EVENTS="4000000"), timeout=60,
            check=False,
        )
        self.assertEqual(dry_run.returncode, 0, dry_run.stdout + dry_run.stderr)
        for family in (
            "FQ_AUTHORIZED_OPERATION", "VIDEO_CONTRIBUTOR", "FQ_SIGNAL_ENVELOPE",
            "VIDEO_PRODUCER_WORK", "VIDEO_COMPOSITION_START", "VIDEO_FRAME_INPUT_RESOLUTION",
            "VIDEO_FRAME_INPUT_TRANSFER", "VIDEO_FRAME_INPUT_STATE",
            "LIBPLACEBO_SUBMISSION", "PQ_OUTPUT_SUBMISSION",
            "WSI_SUBMISSION", "WSI_FEEDBACK", "AV_CLOCK_FRONTIER", "AUDIO_DEMUX",
            "AUDIO_CODEC_OUTPUT", "AUDIO_ACTIVEAE", "AUDIO_SINK_HANDOFF",
            "AUDIO_BACKEND", "AUDIO_PHYSICAL_RECEIPT", "AUDIO_SYNC_CORRECTION",
        ):
            self.assertIn(f"event_family={family} enabled=yes", dry_run.stdout)
        self.assertIn("profile=AV_STARTUP_QUALIFICATION", dry_run.stdout)
        self.assertIn("event_family=AUDIO_SYNC_BARRIER enabled=yes", dry_run.stdout)

        result = self.run_capture(
            KODI_VULKAN_FLIGHT_PROFILE="AV_STARTUP_QUALIFICATION",
            KODI_VULKAN_FLIGHT_RECORDER_EVENTS="64",
            KODI_STUB_FILTERED="5000",
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        integrity = (evidence / "kodi/recorder-integrity.txt").read_text()
        self.assertIn("capture_qualification=RECORDER_INTEGRITY_AND_AV_STARTUP_TRACE_VALID", integrity)
        self.assertIn("attempted=5032 selected=32 recorded=32", integrity)
        self.assertIn("filtered=5000 overwritten=0", integrity)
        barrier_records = [
            json.loads(line)
            for line in (evidence / "kodi/vulkan-flight.jsonl").read_text().splitlines()
            if line.strip()
        ]
        barrier = next(record for record in barrier_records
                       if record.get("component") == 8 and record.get("reason") == 610)
        self.assertEqual(barrier["facts"][0:5], [700, 701, 23, 702, 2])
        self.assertEqual(barrier["facts"][9], 1)
        for family in (
            "AV_CLOCK_FRONTIER", "AV_RESYNC_DECISION", "AUDIO_DEMUX", "AUDIO_CODEC_INPUT",
            "AUDIO_CODEC_OUTPUT", "AUDIO_ACTIVEAE", "AUDIO_SINK_HANDOFF", "AUDIO_BACKEND",
            "AUDIO_STARTED", "AUDIO_SINK_OPEN", "AUDIO_PHYSICAL_RECEIPT",
            "AUDIO_SYNC_BARRIER", "AUDIO_BACKEND_UNDERRUN", "AUDIO_SYNC_CORRECTION",
        ):
            self.assertRegex(integrity, rf"av_startup_family={family} count=[1-9]")

        lost = self.run_capture(
            KODI_VULKAN_FLIGHT_PROFILE="AV_STARTUP_QUALIFICATION",
            KODI_VULKAN_FLIGHT_RECORDER_EVENTS="64",
            KODI_STUB_OVERWRITTEN="1",
        )
        self.assertEqual(lost.returncode, 1, lost.stdout + lost.stderr)
        lost_integrity = (self.evidence_dir(lost.stdout) / "kodi/recorder-integrity.txt").read_text()
        self.assertIn("capture_qualification=FAILED", lost_integrity)
        self.assertIn("OVERWRITTEN", lost_integrity)

        incomplete = self.run_capture(
            KODI_VULKAN_FLIGHT_PROFILE="AV_STARTUP_QUALIFICATION",
            KODI_VULKAN_FLIGHT_RECORDER_EVENTS="64",
            KODI_STUB_OMIT_GUI_NAV_FAMILY="601",
        )
        # The stub filter above only removes an event reason, so absence of a mandatory AV
        # observation is detected independently of the recorder's zero-loss counters.
        self.assertNotEqual(incomplete.returncode, 0)
        incomplete_integrity = (self.evidence_dir(incomplete.stdout) /
                                "kodi/recorder-integrity.txt").read_text()
        self.assertIn("AV_CLOCK_FRONTIER", incomplete_integrity)

        missing_barrier = self.run_capture(
            KODI_VULKAN_FLIGHT_PROFILE="AV_STARTUP_QUALIFICATION",
            KODI_VULKAN_FLIGHT_RECORDER_EVENTS="64",
            KODI_STUB_OMIT_GUI_NAV_FAMILY="610",
        )
        self.assertEqual(missing_barrier.returncode, 0, missing_barrier.stdout + missing_barrier.stderr)
        missing_barrier_integrity = (self.evidence_dir(missing_barrier.stdout) /
                                     "kodi/recorder-integrity.txt").read_text()
        self.assertIn("AUDIO_SYNC_BARRIER status=NOT_EXERCISED",
                      missing_barrier_integrity)
        missing_barrier_status = (self.evidence_dir(missing_barrier.stdout) /
                                  "capture-status.txt").read_text()
        self.assertIn("barrier_status=NOT_EXERCISED", missing_barrier_status)

    def test_gui_navigation_capture_requires_every_join_family(self) -> None:
        result = self.run_capture(
            KODI_VULKAN_FLIGHT_PROFILE="GUI_NAVIGATION",
            KODI_VULKAN_FLIGHT_RECORDER_EVENTS="16",
            KODI_FLIGHT_GUI_NAVIGATION_PERFORMED="1",
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        integrity = (evidence / "kodi/recorder-integrity.txt").read_text()
        self.assertIn("capture_qualification=RECORDER_INTEGRITY_AND_VIDEO_TRACE_VALID", integrity)
        self.assertIn("gui_navigation_family=WAYLAND_PRESENTED_OR_DISCARDED count=2", integrity)

        incomplete = self.run_capture(
            KODI_VULKAN_FLIGHT_PROFILE="GUI_NAVIGATION",
            KODI_VULKAN_FLIGHT_RECORDER_EVENTS="16",
            KODI_FLIGHT_GUI_NAVIGATION_PERFORMED="1",
            KODI_STUB_OMIT_GUI_NAV_FAMILY="49",
        )
        self.assertNotEqual(incomplete.returncode, 0)
        incomplete_evidence = self.evidence_dir(incomplete.stdout)
        incomplete_integrity = (incomplete_evidence / "kodi/recorder-integrity.txt").read_text()
        self.assertIn("GUI_NAVIGATION_WSI_PRESENT", incomplete_integrity)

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
        self.stub_script.write_text(self.stub_script.read_text().replace(
            "print('stub Kodi launched')", "print('stub Kodi launched')\nsys.exit(4)"))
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

    def test_provisional_renderer_does_not_satisfy_startup_evidence(self) -> None:
        result = self.run_capture(KODI_FLIGHT_CAPTURE_ONLY="1",
                                  KODI_STUB_PROVISIONAL_RENDERER="1")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        evidence = self.evidence_dir(result.stdout)
        self.assertIn("reason=STARTUP_SELECTION_EVIDENCE",
                      (evidence / "kodi/recorder-integrity.txt").read_text())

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
