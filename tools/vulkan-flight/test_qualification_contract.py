#!/usr/bin/env python3
import unittest

from qualification_contract import (AV_FAMILIES, AV_REQUIRED_FAMILIES,
                                    AV_REQUIRED_WHEN_EXERCISED, VIDEO_FAMILIES,
                                    barrier_status, count_families)


class QualificationContractTest(unittest.TestCase):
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
            {"component": 18},
            {"component": 5, "event": 3},
            {"component": 5, "event": 4},
            {"component": 6, "event": 3, "reason": 112},
            {"component": 6, "event": 4, "reason": 0},
        ]
        counts = count_families(events, VIDEO_FAMILIES)
        self.assertEqual(set(counts), set(VIDEO_FAMILIES))
        self.assertTrue(all(value == (2 if name == "PQ_OUTPUT_SUBMISSION" else 1)
                            for name, value in counts.items()), counts)


if __name__ == "__main__":
    unittest.main()
