#!/usr/bin/env python3
import unittest

from qualification_contract import (AV_FAMILIES, AV_REQUIRED_FAMILIES,
                                    AV_REQUIRED_WHEN_EXERCISED, VIDEO_FAMILIES,
                                    barrier_status, count_families, decoder_selection_present,
                                    renderer_selection_present)


class QualificationContractTest(unittest.TestCase):
    def test_committed_renderer_evidence_checks_backend_and_identity(self):
        vulkan = ("RENDERER-SELECTION requested=VULKAN source=COMMAND_LINE "
                  "result=ACTIVE backend=VULKAN windowing=wayland-vulkan "
                  "windowSystemName=wayland-vulkan "
                  "identitySource=GetRenderSystem-after-full-initialization")
        gl = vulkan.replace("VULKAN", "OPENGL").replace("wayland-vulkan", "wayland")
        self.assertTrue(renderer_selection_present(vulkan, "vulkan"))
        self.assertTrue(renderer_selection_present(gl, "gl"))
        self.assertFalse(renderer_selection_present(gl, "vulkan"))
        self.assertFalse(renderer_selection_present(vulkan + "\n" + gl))
        self.assertFalse(renderer_selection_present(vulkan.replace(
            "identitySource=GetRenderSystem-after-full-initialization", "")))
        self.assertTrue(renderer_selection_present(
            "RENDERER-SELECTION selected=VULKAN result=ACCEPTED"))
        self.assertFalse(renderer_selection_present(vulkan, "invalid"))

    def test_decoder_evidence_requires_selected_format(self):
        for name in ("VULKAN_VIDEO", "VAAPI", "SOFTWARE"):
            self.assertTrue(decoder_selection_present(
                f"VIDEO-DECODE requested=AUTO formatSelected={name} codec=172"))
        self.assertTrue(decoder_selection_present("VIDEO-DECODE selected=vaapi"))
        self.assertFalse(decoder_selection_present("VIDEO-DECODE selected=UNAVAILABLE"))
        self.assertFalse(decoder_selection_present(
            "VIDEO-DECODE candidate=VAAPI result=REJECTED"))
        self.assertFalse(decoder_selection_present("VIDEO-DECODE formatSelected=UNKNOWN"))

    def test_manifest_and_family_count_share_barrier_contract(self):
        self.assertIn("AUDIO_SYNC_BARRIER", AV_REQUIRED_FAMILIES)
        self.assertIn("AUDIO_SYNC_BARRIER", AV_REQUIRED_WHEN_EXERCISED)
        self.assertIn("AUDIO_SYNC_BARRIER", AV_FAMILIES)
        self.assertNotIn("AUDIO_SYNC_BARRIER", VIDEO_FAMILIES)

    def test_barrier_requires_verified_producer_to_be_called_not_exercised(self):
        self.assertEqual(barrier_status([], True), "NOT_EXERCISED")
        self.assertEqual(barrier_status([], False), "SOURCE_UNVERIFIED")
        self.assertEqual(barrier_status([{"component": 8, "reason": 610}], False),
                         "EXERCISED")

    def test_sync_correction_event_is_in_av_profile_only(self):
        event = {"component": 8, "reason": 613, "event": 12}
        self.assertIn("AUDIO_SYNC_CORRECTION", AV_REQUIRED_FAMILIES)
        self.assertEqual(1, AV_FAMILIES["AUDIO_SYNC_CORRECTION"](event))
        self.assertNotIn("AUDIO_SYNC_CORRECTION", VIDEO_FAMILIES)

    def test_exact_video_families_are_counted(self):
        events = [
            {"component": 2, "event": 12, "reason": 500},
            {"component": 2, "event": 12, "reason": 501},
            {"component": 2, "event": 12, "reason": 502},
            {"component": 15, "event": 13},
            {"component": 16, "event": 12, "reason": 245},
            {"component": 16, "event": 12, "reason": 246},
            {"component": 16, "event": 12, "reason": 247},
            {"component": 16, "event": 12, "reason": 248},
            {"component": 18},
            {"component": 5, "event": 3},
            {"component": 5, "event": 4},
            {"component": 6, "event": 3, "reason": 112,
             "facts": [2, 123, 7, 0, 0, 44, 901, 5, 7, 2, 31, 0]},
            {"component": 6, "event": 4, "reason": 0},
        ]
        counts = count_families(events, VIDEO_FAMILIES)
        self.assertEqual(set(counts), set(VIDEO_FAMILIES))
        self.assertTrue(all(value == (2 if name == "PQ_OUTPUT_SUBMISSION" else 1)
                            for name, value in counts.items()), counts)

    def test_wsi_submission_requires_source_feedback_and_exact_native_identity(self):
        valid_sdr = {"component": 6, "event": 3, "reason": 112,
                     "facts": [2, 123, 7, 0, 0, 44, 901, 5, 7, 2, 31, 0]}
        self.assertEqual(1, VIDEO_FAMILIES["WSI_SUBMISSION"](valid_sdr))

        missing_source = {**valid_sdr, "facts": [0, 123, 7, 0, 0, 44, 901, 5, 7, 2, 31, 0]}
        missing_feedback = {**valid_sdr, "facts": [2, 123, 7, 0, 0, 0, 901, 5, 7, 2, 31, 0]}
        missing_serial = {**valid_sdr, "facts": [2, 123, 7, 0, 0, 44, 0, 5, 7, 2, 31, 0]}
        not_submitted = {**valid_sdr, "event": 6}
        malformed = {**valid_sdr, "facts": [2, 123, 7]}
        for event in (missing_source, missing_feedback, missing_serial, not_submitted, malformed):
            self.assertEqual(0, VIDEO_FAMILIES["WSI_SUBMISSION"](event), event)


if __name__ == "__main__":
    unittest.main()
