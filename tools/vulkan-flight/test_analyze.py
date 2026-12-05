import csv
import json
import struct
import tempfile
import unittest
from pathlib import Path

from analyze import (analyze, build_frame_pipeline, build_invariants, build_playback_control,
                     build_gpu_command_timing, build_playback_segments,
                     build_video_producer_hot_path,
                     build_video_producer_submission_reconciliation,
                     build_current_t_reconciliation,
                     build_application_render_waits,
                     build_render_manager_submission_timing,
                     build_producer_target_ownership,
                     build_scheduler_timing, build_physical_presentation,
                     build_native_present_attempts,
                     build_render_manager_owner_iterations,
                     build_wayland_frame_callback_timeline,
                     build_wayland_callback_gate,
                     build_wayland_render_callback_gate,
                     build_wayland_callback_commit_liveness,
                     build_first_presentation_liveness, read_trace)
from analyze import (build_exact_command_associations, build_gpu_exact_attribution_coverage,
                     build_gpu_execution_overlap, build_gpu_execution_stage_summaries,
                     build_typed_command_stage_rows, build_typed_stage_coverage,
                     build_typed_stage_timing_summary, build_queue_gap_analysis,
                     build_shutdown_presentation_ownership, build_source_gpu_timing,
                     build_vulkan_resource_reports, build_owner_operation_attribution)
from analyze import build_owner_wait_observations, build_producer_capacity_waits
from analyze import build_sdr_output_to_present_reports
from analyze import build_gui_only_pq_readyoutput_reports
from analyze import build_cadence_timing_breakdown
from analyze import (build_first_present_causal_chain, build_source_presentation_authority,
                     build_output_lifetimes, build_wsi_present_eligibility,
                     build_first_present_recovery, build_gui_progression_reports,
                     build_renderer_comparison_timeline,
                     build_generic_sdr_present_decisions,
                     build_generic_sdr_progression_chain,
                     build_generic_sdr_gui_returns,
                     build_generic_sdr_gui_internal_returns,
                     build_gui_resolver_pending_binding,
                     build_generic_sdr_publication_lifecycle,
                     build_gui_semantic_presentation,
                     build_owner_opportunities, build_gui_composition_chain,
                     build_wsi_image_lifecycle, build_gui_progression_reports,
                     build_resource_admission_reports,
                     build_application_process_operations)
from analyze import build_gui_snapshot_presentation_correlations
from analyze import build_wayland_output_routes
from analyze import build_video_color_policy_decisions
from analyze import build_wayland_image_description_presentations
from analyze import build_gui_causality_reports, build_gui_application_causality


class FlightAnalyzerTest(unittest.TestCase):
    def test_gui_causality_reports_distinguish_rejected_unevaluated_and_missing(self):
        facts = [11, 90, 1, 0x3ff, 0x1ff, 9, 0, 1, 100, 1, 0, 0]
        reports = build_gui_causality_reports([
            {"seq": 1, "mono_ns": 1000, "component": 21, "event": 12,
             "reason": 73, "result": 0, "facts": facts},
            {"seq": 2, "mono_ns": 2000, "component": 21, "event": 12,
             "reason": 73, "result": 0,
             "facts": [12, 91, 1, 0x1ff, 0x1ff, 0xff, 0, 1, 100, 1, 0, 0]},
        ])
        self.assertEqual("no_unrendered_gui_changes",
                         reports["gui_retention_eligibility"][0]["first_failed_predicate"])
        self.assertEqual("NONE_OR_UNKNOWN",
                         reports["gui_retention_eligibility"][1]["first_failed_predicate"])
        predicates = {row["predicate"]: row for row in reports["gui_retention_predicates"]}
        self.assertEqual(1, predicates["no_unrendered_gui_changes"]["rejected"])
        self.assertEqual(2, predicates["backend_retained_composite"]["unevaluated"])
        empty = build_gui_causality_reports([])
        self.assertEqual([], empty["gui_retention_eligibility"])
        self.assertEqual([], empty["gui_invalidation_origins"])

    def test_application_causality_joins_all_wakes_and_decodes_wait_boundaries(self):
        def event(seq, component, kind, reason, result, facts):
            return {"seq": seq, "mono_ns": seq * 1000, "component": component,
                    "event": kind, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}

        events = [
            event(1, 21, 12, 40, 10, [4, 5, 100, 1100, 77]),
            event(2, 21, 12, 75, 1, [31, 4, 5, 1, 0, 500, 2000, 1, 0, 77]),
            event(3, 21, 5, 74, 0, [1, 32, 8, 9, (1 << 0) | (1 << 8),
                                   1, 8, 0, 0, 0, 0, 0]),
            event(4, 21, 5, 74, 0, [2, 33, 8, 9, (1 << 9), 0, 9, 0, 0, 0, 0, 0]),
            event(5, 21, 13, 76, 0, [55, 34, 1000, 2, 0]),
            event(6, 21, 14, 76, 1, [55, 34, 1000, 900, 800, 8, 9, 10,
                                   (2 << 32) | 3, 20, 21, 1]),
        ]
        reports = build_gui_application_causality(events)
        self.assertEqual("VIDEO_ADMISSION", reports["application_wake_attribution"][0]["wait_mode"])
        self.assertEqual("VIDEO_ADMISSION",
                         reports["application_wake_attribution"][0]["joined_wake_causes"])
        deferred = build_gui_application_causality([
            event(9, 21, 12, 40, 11, [5, 6, 101, 9000, 77]),
            event(10, 21, 12, 75, 0, [32, 5, 6, 0, 0, 2000, 2000, 20 | 64, 0, 77]),
        ])["application_wake_attribution"][0]
        self.assertEqual("PRESENTATION_RELEASE", deferred["wait_mode"])
        self.assertEqual("VIDEO_QUEUE_REPLENISHMENT", deferred["joined_wake_causes"])
        script = build_gui_application_causality([
            event(11, 21, 12, 40, 13, [6, 7, 0, 10000, 77]),
            event(12, 21, 12, 75, 1, [33, 6, 7, 1, 0, 500, 2000, 1, 0, 77]),
        ])["application_wake_attribution"][0]
        self.assertEqual("SCRIPT_WORK", script["joined_wake_causes"])
        self.assertTrue(script["notified"])
        self.assertFalse(deferred["notified"])
        self.assertEqual(6, deferred["wake_generation_after"])
        self.assertEqual("RUNTIME_REJECTED", reports["producer_wait_decisions"][0]["classification"])
        self.assertEqual("SCHEDULER_REJECTED", reports["producer_wait_decisions"][1]["classification"])
        self.assertEqual("NOT_EVALUATED",
                         reports["producer_wait_decisions"][0]["producer_observation_status"])
        observed = event(7, 21, 5, 74, 1,
                         [3, 35, 8, 9, (1 << 13) | (1 << 14),
                          (1 << 13) | (1 << 14), 255, 0, 0, 0, 10, 20])
        detail = event(8, 21, 12, 74, 0, [35, 8, 9, 1, 20, 2, 0, 0, 30, 0, 40, 50])
        observed_report = build_gui_application_causality([observed, detail])
        self.assertEqual("ACQUIRED", observed_report["producer_wait_decisions"][0]
                         ["producer_observation_status"])
        self.assertEqual("ACQUIRED", observed_report["producer_wait_decisions"][0]
                         ["predicate_state"]["producer_observation_status"])
        self.assertEqual("PROGRESSED", reports["application_output_waits"][0]["outcome"])
        self.assertEqual("2:3", reports["application_output_waits"][0]["queue_coordinate"])

    def test_gui_causality_separates_manager_and_dialog_propagation_and_decodes_latches(self):
        marker = 0x47554950524f50
        events = [
            {"seq": 1, "mono_ns": 10, "component": 21, "event": 12,
             "reason": 68, "result": 1,
             "facts": [1, 12005, 12901, 1, 2, 3, 40, 50, 8, 0, 0, marker]},
            {"seq": 2, "mono_ns": 20, "component": 21, "event": 12,
             "reason": 77, "result": 1,
             "facts": [2, 9, 12901, 12005, 3, 1, 0, 0, 0, 0, 0, 0]},
            {"seq": 3, "mono_ns": 30, "component": 21, "event": 12,
             "reason": 70, "result": 1,
             "facts": [3, 9, 1, 1, 2, 12005, 4, 1, 2, 3, 4, 0]},
            {"seq": 4, "mono_ns": 40, "component": 21, "event": 12,
             "reason": 70, "result": 0,
             "facts": [4, 10, 1, 0, 4, 12005, 0, 0, 0, 0, 0, 0]},
            {"seq": 5, "mono_ns": 50, "component": 21, "event": 12,
             "reason": 69, "result": 0,
             "facts": [5, 11, 12901, 0, 0, 0, 0, 0, 0, 0, 0, 21]},
            {"seq": 6, "mono_ns": 60, "component": 21, "event": 12,
             "reason": 69, "result": 2,
             "facts": [6, 12, 12901, 1, 0, 2, 0, 0, 10, 10, 0, 22]},
            {"seq": 7, "mono_ns": 70, "component": 21, "event": 12,
             "reason": 79, "result": 3,
             "facts": [7, 22, 3, 2, 1, 2, 0, 0, 0, 0, 0, 0]},
            {"seq": 8, "mono_ns": 80, "component": 21, "event": 12,
             "reason": 78, "result": 8,
             "facts": [8, 22, 8, 13007, 255, 0, 0, 0, 1, 1, 1, 3]},
        ]
        reports = build_gui_causality_reports(events)
        self.assertEqual("WINDOW_MANAGER", reports["gui_invalidation_origins"][0]
                         ["source_window_id"])
        self.assertEqual("MARK_DIRTY_TO_DIALOG", reports["gui_window_manager_mark_dirty_propagation"][0]
                         ["cause"])
        self.assertEqual([12901], [row["source_window_id"]
                                   for row in reports["gui_dialog_to_active_window_propagation"]])
        self.assertEqual(1, len(reports["gui_dialog_fullscreen_propagation"]))
        self.assertEqual(["SET", "CONSUME"], [row["transition"]
                                               for row in reports["gui_invalidation_latch_lifecycle"]])
        contribution = reports["gui_window_dirty_contributions"][0]
        self.assertEqual(2, contribution["total_processing_calls"])
        self.assertEqual(1, contribution["zero_contribution_calls"])
        self.assertEqual(1, contribution["calls_contributing_dirty_regions"])
        self.assertEqual("21:22", contribution["application_iteration_ids"])
        self.assertEqual(2, reports["gui_inactive_dialog_contribution_totals"]
                         ["zero_contribution_calls"])
        self.assertEqual("COMPANION_DIALOG_DIRTY", reports["gui_unrendered_gui_checks"][0]
                         ["authority"])
        self.assertEqual(13007, reports["gui_unrendered_gui_checks"][0]
                         ["rejecting_window_id"])
        authority_events = [{"seq": 20 + authority, "mono_ns": 100 + authority,
            "component": 21, "event": 12, "reason": 78, "result": authority,
            "facts": [1, 30 + authority, authority, 0, 0, 2, 2, 0, 3, 3, 3, 0]}
            for authority in range(9)]
        self.assertEqual(["CLEAN", "UNRENDERED_LATCH", "DIRTY_REGION_LIST",
                          "PENDING_INVALIDATION", "MISSING_FULLSCREEN_WINDOW",
                          "MISSING_STANDARD_OSD_WINDOW", "FULLSCREEN_WINDOW_DIRTY",
                          "STANDARD_OSD_DIRTY", "COMPANION_DIALOG_DIRTY"],
                         [row["authority"] for row in
                          build_gui_causality_reports(authority_events)["gui_unrendered_gui_checks"]])

    def test_gui_publication_reuse_uses_admissions_only(self):
        def composition(seq, event_kind, iteration):
            return {"seq": seq, "mono_ns": seq * 100, "component": 13,
                    "event": event_kind, "reason": 310, "result": event_kind,
                    "facts": [iteration, 0, 0, 0, 0, 0, 0, 4, 5, 6, 7, 0]}

        reports = build_gui_causality_reports([
            composition(1, 1, 50), composition(2, 5, 51), composition(3, 1, 52)])
        self.assertEqual(2, reports["gui_publication_reuse"][0]
                         ["successful_composition_admissions"])
        self.assertTrue(reports["gui_publication_reuse"][0]["reuse_observed"])
        self.assertEqual(1, reports["gui_composition_rejections"][0]["rejected_attempts"])

    def test_gui_causal_timeline_selects_iterations_and_rejection_reason_without_default_cap(self):
        events = []
        for index in range(24):
            events.append({"seq": index + 1, "mono_ns": index + 100,
                           "component": 21, "event": 12, "reason": 73, "result": 0,
                           "facts": [index + 1, 1000 + index, 1, 0xffff, 0x1ff, 9,
                                     0, 1, 12005, 1, 0, 1]})
        by_reason = build_gui_application_causality(
            events, retention_rejection_reason="no_unrendered_gui_changes")
        self.assertEqual(24, len(by_reason["selected_application_iterations"]))
        self.assertEqual(24, len(by_reason["gui_application_iteration_timeline"]))
        by_iteration = build_gui_application_causality(events, timeline_iterations=[1017])
        self.assertEqual([1017], by_iteration["selected_application_iterations"])

    def test_policy_decisions_decode_exact_inputs_without_inference(self):
        def event(seq, identity, preference, hdr_enabled, tone_method, sdr_requested,
                  can_tone_map, output, processing):
            inputs = (preference | (hdr_enabled << 8) | (tone_method << 16) |
                      (sdr_requested << 24) | (1 << 25) | (1 << 26) |
                      (can_tone_map << 27))
            facts = [*identity, 4, 12, 13, 3, inputs, 0, 0, output, processing]
            return {"seq": seq, "mono_ns": seq * 500, "component": 2, "event": 12,
                    "reason": 503, "result": 0, "facts": facts}

        rows = build_video_color_policy_decisions([
            event(1, [2, 2, 3], 0, 1, 1, 0, 1, 1, 0),
            event(2, [2, 3, 3], 2, 1, 3, 1, 1, 0, 1),
        ])
        self.assertEqual(2, len(rows))
        self.assertEqual("AUTO", rows[0]["hdr_output_preference"])
        self.assertEqual(1, rows[0]["display_hdr_enabled"])
        self.assertEqual("REINHARD", rows[0]["tone_map_method"])
        self.assertEqual(1, rows[0]["can_tone_map_evaluated"])
        self.assertEqual(1, rows[0]["can_tone_map"])
        self.assertEqual("2:2:3", rows[0]["source_identity"])
        self.assertEqual("FORCE_SDR", rows[1]["hdr_output_preference"])
        self.assertEqual("HABLE", rows[1]["tone_map_method"])
        self.assertEqual(1, rows[1]["sdr_output_requested"])

    def test_image_description_joins_exact_wsi_serial_and_feedback(self):
        def event(seq, component, kind, reason, result, facts, mono=None):
            return {"seq": seq, "mono_ns": mono if mono is not None else seq * 1000,
                    "component": component, "event": kind, "reason": reason,
                    "result": result, "facts": facts + [0] * (12 - len(facts))}

        attach = [3, 7, 88, 2, 55, 9, 4, 10, 5, 11, 12, 13]
        binding = [900, 77, 5, 13, 3, 7, 88, 2, 10, 5, 11, 12]
        details = [900, 77, 5, 13, 55, 9, 4, 10, 5, 11, 12, 13]
        events = [
            event(1, 6, 12, 352, 1, attach, mono=99000),
            event(2, 6, 12, 353, 1, binding, mono=10),
            event(3, 6, 12, 354, 1, details, mono=80000),
            # Same generations but a different present serial must not join.
            event(4, 6, 3, 100, 0, [5, 13, 31, 1, 901, 2, 1000104013, 64]),
            event(5, 6, 3, 100, 0, [5, 13, 31, 1, 900, 2, 1000104013, 64]),
            event(6, 6, 4, 318, 0, [0, 77, 1, 2, 3, 4, 0, 1, 1, 88, 1, 1]),
            # Result 2 is the WSI-owned local commit trace and matches the exact target tuple.
            event(7, 6, 3, 118, 2, [501, 5, 12, 13, 77, 3, 7, 64, 1000, 1, 3, 9]),
            # A separate Kodi commit has application iteration 77 in facts[4], coincidentally
            # equal to the feedback ID. It must not be treated as the WSI commit correlation.
            event(8, 6, 3, 118, 1, [502, 5, 44, 13, 77, 3, 7, 64, 1000, 1, 3, 9]),
            # A WSI-owned trace with the same feedback but a different target generation is stale.
            event(9, 6, 3, 118, 2, [503, 5, 99, 13, 77, 3, 7, 64, 1000, 1, 3, 9]),
        ]
        rows = build_wayland_image_description_presentations(events)
        self.assertEqual(1, len(rows))
        row = rows[0]
        self.assertEqual(900, row["present_serial"])
        self.assertEqual("MATCHED", row["description_marshal_record"])
        self.assertEqual(1, row["description_identity_exact"])
        self.assertEqual("MATCHED", row["wsi_present_record"])
        self.assertEqual("QUEUE_PRESENT_ACCEPTED", row["wsi_status"])
        self.assertEqual("NOT_EXPOSED_BY_VULKAN_WSI",
                         row["wl_surface_commit_protocol_identity"])
        self.assertEqual("MATCHED", row["wsi_surface_commit_trace_record"])
        self.assertEqual("501", row["wsi_surface_commit_trace_ids"])
        self.assertEqual("7", row["wsi_surface_commit_trace_seqs"])
        self.assertEqual("EXACT_DESCRIPTION_WSI_AND_LOCAL_COMMIT_TRACE;PROTOCOL_SERIAL_UNAVAILABLE",
                         row["commit_relation"])
        self.assertEqual(0, row["separate_kodi_surface_commits_joined"])
        self.assertEqual("MATCHED", row["feedback_record"])
        self.assertEqual("PRESENTED", row["feedback_outcomes"])
        self.assertFalse(row["timestamp_join_used"])

        mismatched = list(events)
        mismatched[2] = event(3, 6, 12, 354, 0, details)
        row = build_wayland_image_description_presentations(mismatched)[0]
        self.assertEqual(0, row["description_identity_exact"])

        mismatched = list(events)
        mismatched[0] = event(1, 6, 12, 352, 0, attach)
        row = build_wayland_image_description_presentations(mismatched)[0]
        self.assertEqual(0, row["description_identity_exact"])

    def test_wayland_output_contract_joins_exact_runtime_surface_and_swapchain(self):
        def event(seq, reason, facts):
            return {"seq": seq, "mono_ns": seq * 1000, "component": 6,
                    "event": 12, "reason": reason, "result": 1,
                    "facts": facts + [0] * (12 - len(facts))}

        capability_flags = 1 | (1 << 8) | (1 << 10) | (1 << 11) | (2 << 16)
        selected = [3, 7, 4, 19, 64, 0x1234, 5, 8, 9, capability_flags, 88, 2]
        contract_flags = 10 | (1 << 24) | (1 << 32) | (1 << 40) | (1 << 41) | (1 << 42)
        realized = [3, 7, 4, 19, 64, 1000104008, 1, 1, 1, 1, 0, contract_flags]
        # Same owner/runtime but a different swapchain generation must not inherit selection.
        orphan_contract = list(realized)
        orphan_contract[3] = 20
        def wsi(seq, surface_generation, swapchain_generation, color_space, fmt, kind=3):
            return {"seq": seq, "mono_ns": seq * 1000, "component": 6,
                    "event": kind, "reason": 100, "result": 0 if kind == 3 else -1,
                    "facts": [surface_generation, swapchain_generation, 101, 2, seq,
                              1, color_space, fmt, 0, 0, 0, 0]}

        rows = build_wayland_output_routes([
            event(10, 350, selected), event(11, 351, realized),
            event(12, 351, orphan_contract),
            wsi(13, 4, 19, 1000104013, 64),
            wsi(14, 4, 19, 1000104013, 64, 5),
            wsi(15, 4, 20, 1000104008, 44),
        ])
        self.assertEqual(2, len(rows))
        row = next(item for item in rows if item["swapchain_generation"] == 19)
        self.assertEqual("PRESENT", row["selection_record"])
        self.assertEqual("PRESENT", row["realized_contract_record"])
        self.assertEqual(64, row["selected_output_global"])
        self.assertEqual(1, row["display_capability_query_status"])
        self.assertEqual(1, row["supports_hdr10"])
        self.assertEqual(1, row["effective_kodi_hdr_enabled"])
        self.assertEqual(1, row["policy_snapshot_matches_runtime_environment"])
        self.assertEqual(2, row["hdr_output_preference"])
        self.assertEqual(1000104008, row["vk_color_space"])
        self.assertEqual(10, row["channel_depth"])
        self.assertEqual(1, row["policy_encoding"])
        self.assertEqual("EXACT_SURFACE_SWAPCHAIN_GENERATIONS", row["wsi_join"])
        self.assertEqual(2, row["wsi_present_call_count"])
        self.assertEqual(1, row["wsi_present_success_count"])
        self.assertEqual(1, row["wsi_present_reject_count"])
        self.assertEqual("64", row["wsi_vk_formats"])
        self.assertEqual("1000104013", row["wsi_vk_color_spaces"])
        orphan = next(item for item in rows if item["swapchain_generation"] == 20)
        self.assertEqual("MISSING", orphan["selection_record"])
        self.assertEqual("PRESENT", orphan["realized_contract_record"])
        self.assertEqual("44", orphan["wsi_vk_formats"])
        self.assertEqual("1000104008", orphan["wsi_vk_color_spaces"])

    def test_legacy_wsi_contract_is_kept_without_fabricating_runtime_owner(self):
        event = {"seq": 1, "mono_ns": 1000, "component": 6, "event": 3, "reason": 100,
                 "result": 0, "facts": [1, 3, 5, 2, 9, 1, 1000104013, 64, 0, 0, 0, 0]}
        rows = build_wayland_output_routes([event])
        self.assertEqual(1, len(rows))
        self.assertEqual("", rows[0]["runtime_owner"])
        self.assertEqual("", rows[0]["runtime_generation"])
        self.assertEqual("MISSING", rows[0]["selection_record"])
        self.assertEqual("MISSING", rows[0]["realized_contract_record"])
        self.assertEqual("EXACT_SURFACE_SWAPCHAIN_GENERATIONS", rows[0]["wsi_join"])
        self.assertEqual("64", rows[0]["wsi_vk_formats"])
        self.assertEqual("1000104013", rows[0]["wsi_vk_color_spaces"])

    def test_gui_snapshot_exact_resource_feedback_chain_and_rejections(self):
        def event(seq, component, kind, reason, facts, result=1):
            return {"seq": seq, "mono_ns": seq * 1000, "component": component,
                    "event": kind, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}

        snapshot = [7, 70, 700, 9, 2, 3, 4, 5, 6, 8]
        comp_target = [7, 100, 11, 31, 2, 3, 4, 5, 6, 9, 5, 6]
        comp_snapshot = [7, 100, 11, 70, 700, 9, 2, 3, 4, 5, 6, 8]
        output_source = [7, 200, 31, 2, 3, 4, 5, 6, 41, 1, 2, 3]
        output_snapshot = [7, 70, 700, 200, 9, 2, 3, 4, 5, 6, 8, 12]
        output_target = [7, 200, 12, 41, 1, 2, 3, 4, 5, 0, 0, 0]
        wsi_snapshot = [501, 7, 70, 700, 9, 2, 3, 4, 5, 6, 8, 12]
        wsi_output = [501, 12, 41, 1, 2, 3, 4, 5, 900, 13, 2, 8]
        events = [
            event(1, 21, 2, 51, snapshot),
            event(2, 13, 12, 56, comp_target),
            event(3, 13, 12, 57, comp_snapshot),
            event(4, 5, 12, 58, output_source),
            event(5, 5, 12, 59, output_snapshot),
            event(6, 5, 12, 60, output_target),
            event(7, 6, 12, 62, wsi_snapshot),
            event(8, 6, 12, 63, wsi_output),
            # PQ's first WSI record carries present status at fact 5, followed by a
            # separately correlated record with feedback ID and submission-time surface gen.
            event(9, 6, 3, 49, [7, 70, 700, 501, 900, 1]),
            event(10, 6, 3, 49, [7, 501, 12, 13, 900, 1]),
            event(11, 6, 4, 364, [501, 1, 0, 123456, 16666666, 1, 0, 1, 1, 100, 12]),
        ]
        rows = build_gui_snapshot_presentation_correlations(events)
        self.assertEqual(1, len(rows))
        row = rows[0]
        self.assertEqual("PRESENTED", row["feedback_result"])
        self.assertEqual(1, row["source_lease_matches_composition"])
        self.assertEqual(1, row["output_target_matches_wsi"])
        self.assertEqual("31:2:3:4:5:6", row["composition_destination_identity"])
        self.assertEqual("31:2:3:4:5:6", row["output_source_identity"])
        self.assertEqual("41:1:2:3:4:5", row["output_target_identity"])

        # Resource slot reuse with a different generation must not join composition to output.
        wrong_source = list(output_source)
        wrong_source[4] += 1
        mismatched = [*events[:3], event(4, 5, 12, 58, wrong_source), *events[4:]]
        mismatch_row = build_gui_snapshot_presentation_correlations(mismatched)[0]
        self.assertEqual(0, mismatch_row["source_lease_matches_composition"])
        self.assertEqual("PRESENTED", mismatch_row["feedback_result"])

        # Feedback identity alone is insufficient across a reused surface generation.
        wrong_callback = event(11, 6, 4, 364,
                               [501, 1, 0, 123456, 16666666, 1, 0, 1, 1, 100, 99])
        feedback_mismatch = [*events[:-1], wrong_callback]
        feedback_row = build_gui_snapshot_presentation_correlations(feedback_mismatch)[0]
        self.assertEqual("FEEDBACK_NOT_OBSERVED", feedback_row["feedback_result"])

        discarded = [*events[:-1], event(11, 6, 5, 365,
            [501, 1, 0, 123456, 0, 0, 0, 1, 1, 100, 12])]
        discarded_row = build_gui_snapshot_presentation_correlations(discarded)[0]
        self.assertEqual("DISCARDED", discarded_row["feedback_result"])

    def test_application_process_operation_spans_preserve_parent_and_message_identity(self):
        def event(kind, seq, facts, result=0):
            return {"component": 21, "event": kind, "reason": 41, "result": result,
                    "mono_ns": seq * 10, "seq": seq,
                    "facts": facts + [0] * (12 - len(facts))}

        facts = [701, 99, 7, 55, 1234, 0xAABB, 1, 0]
        rows = build_application_process_operations([
            event(13, 10, facts),
            event(14, 11, facts + [0, 0, 0, 250000000], result=1),
            event(13, 12, [702, 100, 9, 0, 5678, 44, 1, 0]),
        ])
        paired = rows[0]
        self.assertEqual("MESSENGER_APP_MESSAGE", paired["operation"])
        self.assertEqual(701, paired["span_identity"])
        self.assertEqual(99, paired["application_iteration"])
        self.assertEqual(55, paired["parent_process_identity"])
        self.assertEqual(1234, paired["owner_thread_identity"])
        self.assertEqual(0xAABB, paired["related_identity"])
        self.assertEqual(250000000, paired["duration_ns"])
        self.assertEqual("PAIRED", paired["boundary_status"])
        self.assertEqual("BEGIN_WITHOUT_END", rows[1]["boundary_status"])

    def test_renderer_comparison_pairs_exact_backend_and_wayland_feedback_identity(self):
        pts_bits = struct.unpack("<Q", struct.pack("<d", 12.5))[0]

        def event(component, kind, result, reason, mono_ns, facts):
            return {"component": component, "event": kind, "result": result,
                    "reason": reason, "mono_ns": mono_ns, "seq": mono_ns,
                    "thread": 44, "facts": facts + [0] * (12 - len(facts))}

        source = [8, 19, 3]
        render_identity = source + [2, 7, pts_bits, 5, 33, 12]
        render_begin = event(1, 13, 0, 360, 1000, render_identity + [0, 1, 900])
        render_end = event(1, 14, 4, 361, 1250,
                           render_identity + [4, 1, 900])
        egl_facts = [77, 900, 6, 501, 1, 1, 1, 0, 12] + source
        egl_decision = event(6, 1, 1, 362, 1300, egl_facts)
        egl_result = event(6, 4, 1, 363, 1400, egl_facts)
        feedback = event(6, 4, 0, 364, 2000,
                         [501, 0, 0, 987654321, 6944444, 22, 0, 2, 1, 1990, 12, 77])

        rows = build_renderer_comparison_timeline(
            [render_begin, render_end, egl_decision, egl_result, feedback])
        spans = [row for row in rows if row["kind"] == "backend_render_span"]
        self.assertEqual(1, len(spans))
        self.assertEqual(250, spans[0]["duration_ns"])
        self.assertEqual(12.5, spans[0]["pts_dvd_time"])
        self.assertEqual((8, 19, 3), (spans[0]["source_epoch"],
                                      spans[0]["source_sequence"],
                                      spans[0]["timeline_generation"]))
        decisions = [row for row in rows if row["kind"].startswith("egl_present_")]
        self.assertEqual([77, 77], [row["opportunity_id"] for row in decisions])
        self.assertEqual([501, 501], [row["feedback_id"] for row in decisions])
        self.assertEqual("PRESENTED", rows[-1]["feedback_result"])
        self.assertEqual(501, rows[-1]["feedback_id"])
        self.assertEqual(77, rows[-1]["opportunity_id"])

    def test_owner_wait_preserves_generation_and_does_not_infer_eligibility(self):
        def event(component, kind, reason, result, time, facts):
            return {"component": component, "event": kind, "reason": reason,
                    "result": result, "mono_ns": time, "seq": time,
                    "facts": facts + [0] * (12-len(facts))}
        events = [
            event(1, 12, 300, 1, 80, [9, 2, 7, 3, 1, 11, 4600, 4500, 20, 1, 4, 1]),
            event(1, 12, 302, 0x100, 80, [9, 2, 7, 3, 1, 11, 4, 8, 3, 1, 0, 0]),
            {"component": 6, "event": 1, "reason": 115, "result": 0, "mono_ns": 90,
             "seq": 90, "facts": [123, 7, 1] + [0] * 9},
            event(21, 13, 39, 0, 100, [9, 4, 500, 100, 1, 0, 1, 99, 123]),
            event(21, 12, 40, 5, 120, [4, 5, 123, 119, 99]),
            event(21, 12, 40, 3, 130, [5, 6, 0, 129, 99]),
            event(21, 12, 40, 1, 135, [2, 3, 0, 134, 99]),
            {"component": 6, "event": 4, "reason": 114, "result": 0, "mono_ns": 136,
             "seq": 136, "facts": [123, 7, 400, 1] + [0] * 8},
            event(21, 14, 39, 1, 140, [9, 4, 6, 100, 140, 1, 0, 500, 99, 0, 123]),
            event(21, 14, 39, 0, 200, [10, 6, 6, 150, 200, 0, 0, 50, 99, 0]),
        ]
        rows = build_owner_wait_observations(events, True)
        self.assertEqual(rows[0]["wake_sources"], "5,3")
        self.assertEqual(rows[0]["wake_attribution"], "MULTIPLE_POSSIBLE_NOTIFIERS")
        self.assertEqual(rows[0]["scheduler_source"], "2:7:3")
        self.assertEqual(rows[0]["scheduler_slot"], "1:11")
        self.assertEqual(rows[0]["scheduler_snapshot_readiness"],
                         "KNOWN_READY_AT_SCHEDULER_SNAPSHOT")
        self.assertEqual(rows[0]["readiness_during_wait"], "UNKNOWN_NOT_RESAMPLED")
        self.assertEqual(rows[0]["pending_callback_identity"], 123)
        self.assertEqual(rows[0]["callback_lifecycle_join"],
                         "EXACT_REQUEST_AND_TERMINAL_EVENT")
        self.assertEqual(rows[1]["evidence"], "INCOMPLETE_OR_MISSING_ENTRY")
        self.assertEqual(build_owner_wait_observations(events, False)[0]["evidence"],
                         "INCOMPLETE_OR_MISSING_ENTRY")

    def test_owner_wait_distinguishes_timeout_stop_close_and_missing_signal_identity(self):
        def event(kind, reason, result, time, facts):
            return {"component": 21, "event": kind, "reason": reason, "result": result,
                    "mono_ns": time, "seq": time, "facts": facts + [0] * (12-len(facts))}
        events = [
            event(13, 39, 0, 10, [1, 3, 20, 10, 1, 0, 1, 70]),
            event(14, 39, 0, 30, [1, 3, 3, 10, 30, 0, 0, 20, 70, 0]),
            event(13, 39, 0, 40, [2, 8, 20, 40, 1, 0, 1, 70]),
            event(12, 40, 8, 50, [8, 9, 0, 49, 70]),
            event(14, 39, 1, 55, [2, 8, 9, 40, 55, 1, 0, 20, 70, 1]),
            event(13, 39, 0, 60, [3, 1, 20, 60, 1, 0, 1, 70]),
            event(12, 40, 3, 65, [1, 2, 0, 64, 71]),
            event(14, 39, 1, 70, [3, 1, 2, 60, 70, 1, 0, 20, 0, 0]),
            event(13, 39, 0, 80, [4, 1, 20, 80, 1, 0, 1, 70]),
            event(14, 39, 1, 90, [4, 1, 2, 80, 90, 1, 1, 20, 70, 0]),
        ]
        rows = build_owner_wait_observations(events, True)
        self.assertEqual([row["wake_attribution"] for row in rows],
                         ["TIMEOUT", "SIGNAL_CLOSED_AT_RETURN",
                          "SIGNAL_IDENTITY_MISSING_OR_MISMATCHED", "STOP_OBSERVED"])

    def test_owner_wait_joins_multiple_waits_in_one_iteration(self):
        def event(kind, reason, result, time, facts):
            return {"component": 21, "event": kind, "reason": reason,
                    "result": result, "mono_ns": time, "seq": time,
                    "facts": facts + [0] * (12-len(facts))}
        events = [
            event(13, 39, 0, 10, [7, 3, 20, 10, 0, 0, 1, 70]),
            event(12, 40, 12, 14, [3, 4, 1, 13, 70]),
            event(14, 39, 1, 15, [7, 3, 4, 10, 15, 1, 0, 20, 70, 0]),
            event(13, 39, 0, 18, [7, 4, 12, 18, 0, 0, 1, 70]),
            event(12, 40, 3, 21, [4, 5, 0, 20, 70]),
            event(14, 39, 1, 22, [7, 4, 5, 18, 22, 1, 0, 12, 70, 0]),
            event(13, 39, 0, 25, [7, 5, 5, 25, 0, 0, 1, 70]),
        ]
        rows = build_owner_wait_observations(events, True)
        self.assertEqual([row["iteration"] for row in rows], [7, 7, 7])
        self.assertEqual([row["entry_ns"] for row in rows], [10, 18, 25])
        self.assertEqual([row["wake_attribution"] for row in rows],
                         ["MATCHING_NOTIFICATION", "MATCHING_NOTIFICATION",
                          "MISSING_WAIT_RETURN"])
        self.assertEqual([row["wake_sources"] for row in rows[:2]], ["12", "3"])

    def test_owner_timeout_and_exact_resource_blocker_remain_distinct(self):
        owner_events = [
            {"component": 21, "event": 13, "reason": 39, "result": 0,
             "mono_ns": 100, "seq": 1,
             "facts": [7, 2, 500, 100, 1, 0, 1, 99, 123] + [0] * 3},
            {"component": 21, "event": 14, "reason": 39, "result": 0,
             "mono_ns": 200, "seq": 2,
             "facts": [7, 2, 2, 100, 200, 0, 0, 100, 99, 0, 123] + [0]},
        ]
        waits = build_owner_wait_observations(owner_events, True)
        self.assertEqual(waits[0]["wake_attribution"], "TIMEOUT")
        self.assertEqual(waits[0]["readiness_during_wait"], "UNKNOWN_NOT_RESAMPLED")

        resource_event = {
            "component": 26, "event": 6, "reason": 1, "result": 1,
            "mono_ns": 150, "seq": 3,
            "facts": [901, 2, 4, 5, 6, 7, 8, 3, 9, 1, 0, 1],
        }
        with tempfile.TemporaryDirectory() as directory:
            attempts, _, _, _ = build_resource_admission_reports(
                [resource_event], Path(directory))
        self.assertEqual(len(attempts), 1)
        self.assertEqual(attempts[0]["first_reason"], "NO_SLOT_AVAILABLE")
        self.assertEqual(attempts[0]["observed_compatible_free_targets"], 0)

    def test_producer_capacity_wait_pairs_exact_attempts_and_all_results(self):
        events = []
        outcomes = [(0, 1, 1), (0, 2, 2), (2, 3, 3), (3, 4, 4), (4, 5, 5), (5, 6, 6),
                    (1, 7, 7)]
        for index, (result, branch, capacity_result) in enumerate(outcomes, start=1):
            start = 100 * index
            attempt = 1000 + index
            events.append({"component": 1, "event": 13, "reason": 301, "result": 0,
                           "mono_ns": start, "facts": [attempt, 2, index, 9, 0, 250, 44,
                                                         1, 0, 0, 0, 0x101]})
            if branch not in (6, 7):
                has_free = capacity_result != 3
                backend_checked = has_free
                backend_blocked = capacity_result == 4
                available = capacity_result == 1
                events.append({"component": 1, "event": 12, "reason": 301,
                               "result": available, "mono_ns": start + 1,
                               "facts": [attempt, int(has_free), 1, 0, 2, int(has_free),
                                         int(backend_checked), int(backend_blocked), int(available),
                                         1, 44, 1]})
            events.append({"component": 1, "event": 14, "reason": 301, "result": result,
                           "mono_ns": start + 5, "facts": [attempt, 2, index, 9, 5,
                                                             0 if result == 0 else (1 << 64) - 1,
                                                             6 if result == 0 else 0, 1, 1,
                                                             0, 2, branch]})
        rows = build_producer_capacity_waits(events, True)
        self.assertEqual(len(rows), len(outcomes))
        self.assertTrue(all(row["identity_match"] for row in rows))
        self.assertTrue(all(row["evidence"] == "COMPLETE_EXACT_ATTEMPT" for row in rows))
        self.assertEqual([row["result"] for row in rows],
                         ["AVAILABLE", "AVAILABLE", "TIMEOUT", "INTERRUPTED", "STOPPED",
                          "ADMISSION_CLOSED", "ALREADY_SATISFIED"])
        self.assertEqual(rows[0]["branch"], "IMMEDIATE_RESERVATION")
        self.assertEqual(rows[1]["branch"], "RESERVATION_AFTER_CAPACITY_WAIT")
        self.assertEqual(rows[2]["capacity_at_first_check"], "NO_FREE_RENDER_SLOT")

    def test_producer_capacity_wait_marks_missing_exit_and_identity_mismatch(self):
        events = [
            {"component": 1, "event": 13, "reason": 301, "result": 0, "mono_ns": 10,
             "facts": [11, 2, 7, 3, 0, 250, 9, 1, 0, 0, 0, 0x101]},
            {"component": 1, "event": 14, "reason": 301, "result": 0, "mono_ns": 20,
             "facts": [12, 2, 7, 3, 10, 0, 6, 1, 0, 0, 2, 1]},
        ]
        rows = build_producer_capacity_waits(events, True)
        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["evidence"], "MISSING_EXIT")
        self.assertEqual(rows[1]["evidence"], "MISSING_ENTRY")
        missing = build_producer_capacity_waits(events[:1], True)[0]
        self.assertEqual(missing["result"], "MISSING_EXIT")
        self.assertEqual(missing["evidence"], "MISSING_EXIT")

    def test_producer_capacity_wait_duplicate_events_have_one_canonical_row(self):
        entry = {"component": 1, "event": 13, "reason": 301, "result": 0,
                 "seq": 1, "mono_ns": 10,
                 "facts": [41, 7, 8, 9, 0, 250, 3, 1, 0, 0, 0, 0x101]}
        state = {"component": 1, "event": 12, "reason": 301, "result": 1,
                 "seq": 2, "mono_ns": 11,
                 "facts": [41, 1, 0, 0, 0, 1, 1, 0, 1, 1, 3, 1]}
        exit_event = {"component": 1, "event": 14, "reason": 301, "result": 0,
                      "seq": 3, "mono_ns": 12,
                      "facts": [41, 7, 8, 9, 2, 0, 5, 1, 0, 0, 0, 1]}
        rows = build_producer_capacity_waits(
            [entry, entry.copy(), state, state.copy(), exit_event, exit_event.copy()], True)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["result"], "AVAILABLE")
        self.assertEqual(rows[0]["evidence"], "COMPLETE_EXACT_ATTEMPT")
        self.assertEqual(rows[0]["duplicate_begin_count"], 2)
        self.assertEqual(rows[0]["duplicate_exit_count"], 2)

    def test_producer_capacity_waits_keep_independent_attempts_and_mark_loss_incomplete(self):
        def pair(attempt, source_sequence, start):
            return [
                {"component": 1, "event": 13, "reason": 301, "result": 0,
                 "seq": start, "mono_ns": start,
                 "facts": [attempt, 5, source_sequence, 2, 0, 250, 3, 1, 0, 0, 0, 0x101]},
                {"component": 1, "event": 14, "reason": 301, "result": 0,
                 "seq": start + 1, "mono_ns": start + 1,
                 "facts": [attempt, 5, source_sequence, 2, 1, 0, 6, 1, 0, 0, 0, 1]},
            ]
        events = pair(51, 10, 100) + pair(52, 11, 200)
        rows = build_producer_capacity_waits(events, True)
        self.assertEqual([row["attempt_identity"] for row in rows], [51, 52])
        self.assertTrue(all(row["evidence"] == "COMPLETE_EXACT_ATTEMPT" for row in rows))
        lost_rows = build_producer_capacity_waits(events, False)
        self.assertEqual(len(lost_rows), 2)
        self.assertTrue(all(row["evidence"] == "TRACE_INCOMPLETE" for row in lost_rows))

    def test_producer_capacity_wait_conflicting_duplicate_is_ambiguous_once(self):
        entry_a = {"component": 1, "event": 13, "reason": 301, "result": 0,
                   "seq": 1, "mono_ns": 10,
                   "facts": [61, 1, 2, 3, 0, 250, 1, 1, 0, 0, 0, 0x101]}
        entry_b = dict(entry_a, seq=2, mono_ns=11,
                       facts=[61, 1, 99, 3, 0, 250, 1, 1, 0, 0, 0, 0x101])
        rows = build_producer_capacity_waits([entry_a, entry_b], True)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["result"], "MISSING_EXIT")
        self.assertEqual(rows[0]["evidence"], "DUPLICATE_IDENTITY_CONFLICT")

    def test_resource_admission_preserves_retries_and_marks_local_snapshot(self):
        events = [
            {"seq": 1, "mono_ns": 100, "component": 26, "event": 6, "result": 1,
             "reason": 1, "facts": [501, 2, 9, 4, 7, 31, 88, 6, 1, 1, 0, 1]},
            {"seq": 2, "mono_ns": 100, "component": 26, "event": 12, "result": 2,
             "reason": 2, "facts": [501, 0, 4, 5, 12, 2, 70, 3, 0, 0, 49, 6]},
            {"seq": 3, "mono_ns": 110, "component": 26, "event": 6, "result": 1,
             "reason": 1, "facts": [502, 2, 9, 4, 7, 31, 88, 6, 1, 1, 0, 1]},
            {"seq": 4, "mono_ns": 110, "component": 26, "event": 12, "result": 2,
             "reason": 2, "facts": [502, 0, 4, 5, 12, 2, 70, 3, 0, 0, 49, 6]},
        ]
        with tempfile.TemporaryDirectory() as directory:
            attempts, slots, summary, owner_states = build_resource_admission_reports(
                events, Path(directory))
            self.assertEqual([row["attempt_id"] for row in attempts], [501, 502])
            self.assertEqual([row["snapshot_status"] for row in attempts],
                             ["OWNER_LOCAL_COMPLETE", "OWNER_LOCAL_COMPLETE"])
            self.assertEqual([row["occupied_slot_count"] for row in attempts], [1, 1])
            self.assertEqual(len(slots), 2)
            self.assertEqual(summary[0]["attempts"], 2)
            self.assertEqual(owner_states, [])

    def test_resource_admission_does_not_infer_missing_target_as_free(self):
        events = [
            {"seq": 1, "mono_ns": 100, "component": 26, "event": 6, "result": 1,
             "reason": 3, "facts": [601, 3, 12, 4, 8, 40, 91, 6, 0, 0x90, 2, 0]},
            {"seq": 2, "mono_ns": 100, "component": 26, "event": 12, "result": 2,
             "reason": 4, "facts": [601, 0, 8, 7, 19, 2, 88, 5, 3, 3, 6, 6]},
        ]
        with tempfile.TemporaryDirectory() as directory:
            attempts, slots, _, _ = build_resource_admission_reports(events, Path(directory))
        self.assertEqual(len(slots), 1)
        self.assertEqual(attempts[0]["snapshot_status"],
                         "INCOMPLETE_OR_DROPPED_SLOT_OBSERVATION")
        self.assertEqual(attempts[0]["observed_compatible_free_targets"], 0)
        self.assertEqual(attempts[0]["blocker_mask"], 0x90)

    def test_resource_admission_decodes_complete_emitter_payloads(self):
        attempt = 7001
        events = [
            # C++ composition emitter: capacity=facts[9], free=facts[10],
            # acquisition result=facts[11].
            {"seq": 1, "mono_ns": 100, "component": 26, "event": 6, "result": 1,
             "reason": 1, "facts": [attempt, 2, 9, 14, 3, 8, 55, 12, 44, 3, 1, 1]},
            # Composition target emitter: flags in facts[10], context generation in [11].
            {"seq": 2, "mono_ns": 100, "component": 26, "event": 12, "result": 2,
             "reason": 2, "facts": [attempt, 0, 6, 7, 31, 2, 90, 4, 91, 5, 0b111111, 44]},
            # Direct PQ path packs path=0 and failure=20; capacity/free are [10]/[11].
            {"seq": 3, "mono_ns": 200, "component": 26, "event": 6, "result": 3,
             "reason": 3, "facts": [attempt + 1, 2, 9, 15, 8, 56, 12, 44, 20,
                                      0b10110101, 2, 1]},
            # PQ target layout differs from composition: validity, queue, context, image gen.
            {"seq": 4, "mono_ns": 200, "component": 26, "event": 12, "result": 2,
             "reason": 4, "facts": [attempt + 1, 1, 10, 11, 32, 2, 93, 6, 7,
                                      (5 << 32) | 2, 77, 901]},
            {"seq": 5, "mono_ns": 200, "component": 26, "event": 12, "result": 1,
             "reason": 5, "facts": [attempt + 1, 1, 10, 1, 11, 32, 2, 9, 15, 8, 56, 902]},
            {"seq": 6, "mono_ns": 200, "component": 26, "event": 12, "result": 3,
             "reason": 6, "facts": [attempt + 1, 3, 1, 1, 1, 2, 9, 15, 8, 56, 31, 93]},
        ]
        with tempfile.TemporaryDirectory() as directory:
            attempts, slots, _, owner_states = build_resource_admission_reports(
                events, Path(directory))
            with (Path(directory) / "resource_admission_slots.csv").open() as stream:
                slot_csv = list(csv.DictReader(stream))
            with (Path(directory) / "resource_admission_owner_state.csv").open() as stream:
                owner_csv = list(csv.DictReader(stream))

        composition = next(row for row in attempts if row["owner"] == "COMPOSITION")
        self.assertEqual(composition["configured_target_capacity"], 3)
        self.assertEqual(composition["observed_compatible_free_targets"], 1)
        self.assertEqual(composition["event_result"], 1)
        self.assertEqual(composition["execution_context_generation"], 44)
        self.assertEqual(composition["first_reason"], "NO_SLOT_AVAILABLE")
        comp_slot = next(row for row in slots if row["pool"] == "COMPOSITION")
        self.assertEqual(comp_slot["execution_context_generation"], 44)
        self.assertEqual(comp_slot["producer_complete"], 1)
        self.assertEqual(comp_slot["dependent_read_reserved"], 1)
        self.assertEqual(comp_slot["dependent_read_submitted"], 1)
        self.assertEqual(comp_slot["dependent_complete"], 1)
        self.assertEqual(comp_slot["target_present"], 1)
        self.assertEqual(comp_slot["target_valid"], 1)

        pq = next(row for row in attempts if row["owner"] == "PQ")
        self.assertEqual(pq["owner_path"], 0)
        self.assertEqual(pq["first_reason"], "DIRECT_INPUT_INVALID_OR_TRANSFORM_REJECTED")
        self.assertEqual(pq["configured_target_capacity"], 2)
        self.assertEqual(pq["observed_compatible_free_targets"], 1)
        self.assertEqual(pq["execution_context_generation"], 44)
        self.assertEqual(pq["blocker_mask"], 0b10110101)
        pq_slot = next(row for row in slots if row["pool"] == "PQ_OUTPUT")
        self.assertEqual(pq_slot["target_present"], 1)
        self.assertEqual(pq_slot["target_valid"], 1)
        self.assertEqual(pq_slot["target_exact_current"], 1)
        self.assertEqual((pq_slot["queue_family"], pq_slot["queue_index"]), (5, 2))
        self.assertEqual(pq_slot["execution_context_generation"], 77)
        self.assertEqual(pq_slot["image_generation"], 901)
        self.assertEqual(len(owner_states), 2)
        self.assertEqual({row["state_kind"] for row in owner_states},
                         {"PQ_PUBLICATION", "PQ_EXECUTOR"})
        publication = next(row for row in owner_states if row["state_kind"] == "PQ_PUBLICATION")
        self.assertEqual(publication["occupied"], 1)
        self.assertEqual(publication["source"], "2:9:15")
        self.assertEqual(publication["image_generation"], 902)
        executor = next(row for row in owner_states if row["state_kind"] == "PQ_EXECUTOR")
        self.assertEqual((executor["output_lease"], executor["completed_result"],
                          executor["pending_source_read"]), (1, 1, 1))
        self.assertEqual(executor["completion_timeline"], 93)
        self.assertEqual(len(slot_csv), 2)
        self.assertEqual({row["image_generation"] for row in slot_csv}, {"", "901"})
        self.assertEqual(len(owner_csv), 2)

    def test_direct_and_pending_pq_failure_code_domains_are_distinct(self):
        events = [
            {"seq": 1, "mono_ns": 1, "component": 26, "event": 6, "result": 1,
             "reason": 3, "facts": [1, 1, 2, 3, 4, 5, 6, 7, 20, 0, 1, 0]},
            {"seq": 2, "mono_ns": 2, "component": 26, "event": 6, "result": 1,
             "reason": 3, "facts": [2, 1, 2, 3, 4, 5, 6, 7, (1 << 32) | 20, 0, 1, 0]},
            {"seq": 3, "mono_ns": 3, "component": 26, "event": 6, "result": 1,
             "reason": 3, "facts": [3, 1, 2, 3, 4, 5, 6, 7, 21, 0, 1, 0]},
        ]
        with tempfile.TemporaryDirectory() as directory:
            attempts, _, _, _ = build_resource_admission_reports(events, Path(directory))
        self.assertEqual([row["first_reason"] for row in attempts], [
            "DIRECT_INPUT_INVALID_OR_TRANSFORM_REJECTED",
            "UNKNOWN_PENDING_PREDICATE",
            "DIRECT_DESCRIPTOR_UNAVAILABLE",
        ])

    def test_gui_resolver_pending_binding_preserves_exact_dependency_and_pressure(self):
        event = {"seq": 18, "mono_ns": 900, "component": 9, "event": 4,
                 "reason": 263, "result": 112,
                 "facts": [2, 7, 11, 991, (1 << 16) | 1, 88, 123, 456, 789, 55,
                           (3 << 32) | 1,
                           (int(0x10000000) << 32) | (8 << 16) | 8]}
        row = build_gui_resolver_pending_binding([event])[0]
        self.assertEqual(row["source_identity"], 991)
        self.assertEqual(row["admission_result"], "CREATE_DESCRIPTOR_POOL_EXHAUSTED")
        self.assertEqual(row["recording_identity"], 88)
        self.assertEqual(row["dependency_semaphore"], 789)
        self.assertEqual(row["dependency_timeline_value"], 55)
        self.assertEqual((row["queue_family"], row["queue_index"]), (3, 1))
        self.assertEqual((row["descriptor_capacity"], row["descriptor_outstanding"],
                          row["descriptor_available"]), (8, 8, 0))
        self.assertEqual(row["native_allocation_result"], 0x10000000)

    def test_nested_key_release_stages_preserve_input_and_handler_identity(self):
        events = [
            {"seq": 1, "mono_ns": 100, "component": 21, "event": 13, "result": 0,
             "reason": 37, "facts": [10, 4, 900, 1, 0, 0x1234, 13, 0, 0, 0, 0, 0]},
            {"seq": 2, "mono_ns": 160, "component": 21, "event": 14, "result": 1,
             "reason": 37, "facts": [10, 4, 900, 1, 0, 0x1234, 13, 0, 0, 0, 0, 60]},
            {"seq": 3, "mono_ns": 170, "component": 21, "event": 13, "result": 0,
             "reason": 37, "facts": [11, 4, 900, 3, 7, 10000, 13, 0, 0, 0, 0, 0]},
            {"seq": 4, "mono_ns": 400, "component": 21, "event": 14, "result": 1,
             "reason": 37, "facts": [11, 4, 900, 3, 7, 10000, 13, 0, 0, 0, 0, 230]},
        ]
        rows = build_gui_progression_reports(events, [])
        stages = rows["input_key_release_stages"]
        self.assertEqual(len(stages), 2)
        self.assertEqual(stages[0]["input_identity"], 900)
        self.assertEqual(stages[0]["phase"], "KEY_RELEASE_HANDLER")
        self.assertEqual(stages[0]["handler_or_window"], 0x1234)
        self.assertEqual(stages[0]["duration_ns"], 60)
        self.assertEqual(stages[1]["phase"], "ACTION_EXECUTION")
        self.assertEqual(stages[1]["ordinal_or_action_id"], 7)
        self.assertEqual(stages[1]["duration_ns"], 230)

    def test_application_render_waits_join_owner_iteration_and_existing_timer(self):
        events = [
            {"seq": 1, "mono_ns": 200, "component": 21, "event": 9, "result": 1,
             "reason": 34, "facts": [77, 4, 5, 501_000_000, 42_000_000, 1, 0] + [0] * 5},
            {"seq": 2, "mono_ns": 700, "component": 21, "event": 6, "result": 0,
             "reason": 34, "facts": [78, 5, 5, 500_000_000, 500_000_000, 0, 0] + [0] * 5},
        ]
        rows = build_application_render_waits(events)
        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["application_iteration"], 77)
        self.assertTrue(rows[0]["wake_generation_changed"])
        self.assertEqual(rows[0]["wait_result"], "WORK_NOTIFIED")
        self.assertEqual(rows[0]["wake_source_join"], "JOIN_INPUT_MESSAGE_OR_CALLBACK_EVENTS")
        self.assertFalse(rows[1]["wake_generation_changed"])
        self.assertEqual(rows[1]["wait_result"], "PROCESS_SLOW_DEADLINE")

    def test_wayland_nonblocking_callback_gate_preserves_opportunity_and_exact_callback(self):
        events = [
            {"seq": 1, "mono_ns": 100, "component": 6, "event": 6, "result": 0,
             "reason": 348, "facts": [77, 12, 900, 1, 0] + [0] * 7},
            {"seq": 2, "mono_ns": 200, "component": 6, "event": 4, "result": 1,
             "reason": 348, "facts": [78, 12, 901, 1, 1] + [0] * 7},
        ]
        rows = build_wayland_callback_gate(events)
        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["present_opportunity_identity"], 77)
        self.assertEqual(rows[0]["completed_callback_generation"], 12)
        self.assertEqual(rows[0]["gate_result"], "PENDING")
        self.assertFalse(rows[0]["presentation_permitted"])
        self.assertEqual(rows[1]["present_opportunity_identity"], 78)
        self.assertEqual(rows[1]["gate_result"], "READY")
        self.assertTrue(rows[1]["presentation_permitted"])

    def test_wayland_render_callback_gate_is_separate_from_present_gate(self):
        events = [
            {"seq": 1, "mono_ns": 100, "component": 6, "event": 6, "result": 0,
             "reason": 349, "facts": [901, 12, 13, 7, 1, 0] + [0] * 6},
            {"seq": 2, "mono_ns": 200, "component": 6, "event": 4, "result": 1,
             "reason": 349, "facts": [902, 13, 13, 7, 0, 1] + [0] * 6},
        ]
        rows = build_wayland_render_callback_gate(events)
        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["application_iteration"], 901)
        self.assertEqual(rows[0]["gate_result"], "PENDING")
        self.assertTrue(rows[0]["callback_request_pending"])
        self.assertFalse(rows[0]["render_permitted"])
        self.assertEqual(rows[1]["completed_callback_generation"], 13)
        self.assertEqual(rows[1]["gate_result"], "READY")
        self.assertTrue(rows[1]["render_permitted"])

    def test_nested_input_handler_spans_have_stable_analyzer_names(self):
        events = [
            {"seq": 1, "mono_ns": 100, "component": 21, "event": 13, "result": 0,
             "reason": 30, "facts": [501, 7, 88, 1, 0] + [0] * 7},
            {"seq": 2, "mono_ns": 150, "component": 21, "event": 14, "result": 2,
             "reason": 30, "facts": [501, 7, 88, 1, 0] + [0] * 6 + [50]},
            {"seq": 3, "mono_ns": 160, "component": 21, "event": 13, "result": 0,
             "reason": 32, "facts": [502, 7, 88, 1, 100] + [0] * 7},
            {"seq": 4, "mono_ns": 190, "component": 21, "event": 14, "result": 1,
             "reason": 32, "facts": [502, 7, 88, 1, 100] + [0] * 6 + [30]},
        ]
        rows = build_gui_progression_reports(events, [])["owner_pacing"]
        self.assertEqual({row["operation"] for row in rows},
                         {"INPUT_MANAGER_MOUSE_HANDLER", "INPUT_MANAGER_PROCESS_MOUSE"})
        self.assertEqual({row["operation_id"] for row in rows}, {501, 502})

    def test_producer_capacity_snapshot_joins_exact_entries_and_readers(self):
        events = [
            {"seq": 10, "mono_ns": 100, "component": 15, "event": 12,
             "result": 1, "reason": 40,
             "facts": [700, 55, 1, 1, 9, 21, 1, 2, 44, 3, 7, 0]},
            {"seq": 11, "mono_ns": 101, "component": 15, "event": 12,
             "result": 1, "reason": 41,
             "facts": [700, 55, 0, 2, 17, 4, 9, 20, 1, 2, 6, 88]},
            {"seq": 12, "mono_ns": 101, "component": 15, "event": 12,
             "result": 1, "reason": 42,
             "facts": [700, 55, 0, 1, 9, 20, 1, 88, 5, 0, 0, 0]},
            {"seq": 13, "mono_ns": 102, "component": 15, "event": 12,
             "result": 1, "reason": 48,
             "facts": [9, 21, 1, 2, 44, 3, 7, 6, 3, 4, 0, 0]},
        ]
        lifecycle, capacity = build_producer_target_ownership(events)
        self.assertEqual([row["record_type"] for row in lifecycle],
                         ["capacity_snapshot", "capacity_entry", "capacity_reader",
                          "reservation_result"])
        self.assertEqual(len(capacity), 1)
        row = capacity[0]
        self.assertEqual(row["snapshot_identity"], 700)
        self.assertEqual(row["attempt_source"], "9:21:1")
        self.assertEqual(row["attempt_ticket"], 44)
        self.assertEqual(row["held_source"], "9:20:1")
        self.assertEqual(row["pool_state"], "CANDIDATE")
        self.assertEqual(row["reader_type"], "PRODUCER_RENDER_USE")
        self.assertEqual(row["reader_generation"], 0)
        self.assertEqual(row["join_quality"], "EXACT_SNAPSHOT_ENTRY_READER")
        self.assertNotIn("completion_token", row)

    def test_producer_capacity_snapshot_never_temporally_joins_foreign_reader(self):
        events = [
            {"seq": 20, "mono_ns": 200, "component": 15, "event": 12,
             "result": 1, "reason": 40,
             "facts": [701, 56, 1, 1, 9, 22, 1, 2, 45, 4, 8, 0]},
            {"seq": 21, "mono_ns": 201, "component": 15, "event": 12,
             "result": 0, "reason": 41,
             "facts": [701, 56, 0, 2, 18, 4, 9, 21, 1, 2, 6, 89]},
            {"seq": 22, "mono_ns": 201, "component": 15, "event": 12,
             "result": 1, "reason": 42,
             "facts": [702, 56, 0, 1, 9, 21, 1, 89, 5, 0, 0, 0]},
        ]
        _, capacity = build_producer_target_ownership(events)
        self.assertEqual(len(capacity), 1)
        self.assertEqual(capacity[0]["snapshot_identity"], 701)
        self.assertEqual(capacity[0]["reader_type"], "NO_READER_RECORD")
        self.assertEqual(capacity[0]["join_quality"], "EXACT_SNAPSHOT_ENTRY_NO_READER")

    def test_gui_semantic_chain_uses_exact_content_output_and_feedback_keys(self):
        target_identity = "7:0:3:11"
        mutation = {"seq": 1, "mono_ns": 100, "mutation_identity": 41,
                    "input_identity": 31, "application_iteration": 5,
                    "selection_changed": True, "selected_before": 2, "selected_after": 3}
        target = {"mutation_identity": 41, "content_generation": 9,
                  "target_identity": target_identity,
                  "completion_join": "EXACT_SUBMISSION_AND_COMPLETION",
                  "composition_join": "EXACT_GUI_TARGET_CONTENT",
                  "submission_seq": 3, "completion_seq": 4, "composition_seq": 5}
        input_row = {"navigation_mutation_ids": "41", "input_arrival_ns": 80,
                     "wayland_delivery_ns": 90}
        native_attempt = {"feedback_id": 501, "feedback_outcome": "PRESENTED",
                          "feedback_event_seq": 9, "feedback_callback_arrival_ns": 180}
        events = [
            {"seq": 2, "mono_ns": 110, "component": 21, "reason": 25,
             "facts": [0, 5, 31, 7, 0, 11, 8, 9, 4, 41, 3, 0]},
            {"seq": 3, "mono_ns": 120, "component": 0, "reason": 0, "facts": []},
            {"seq": 4, "mono_ns": 130, "component": 0, "reason": 0, "facts": []},
            {"seq": 5, "mono_ns": 140, "component": 0, "reason": 0, "facts": []},
            {"seq": 6, "mono_ns": 150, "component": 22, "reason": 101,
             "facts": [70, 1, 0, 2, 4, 6, 7, 0, 3, 11, 9, 41]},
            {"seq": 7, "mono_ns": 160, "component": 22, "reason": 103,
             "facts": [70, 1, 0, 2, 4, 6, 501, 7, 0, 3, 11, 9]},
        ]
        rows = build_gui_semantic_presentation(
            events, [mutation], [target], [native_attempt], [input_row])
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["classification"], "EXACT_PRESENTED")
        self.assertEqual((rows[0]["feedback_id"], rows[0]["feedback_outcome"]),
                         (501, "PRESENTED"))
        self.assertEqual(rows[0]["publication_to_native_ms"], "0.000010")
        self.assertEqual(rows[0]["arrival_to_feedback_ms"], "0.000100")

    def test_gui_semantic_chain_does_not_infer_mutation_from_zero_content_link(self):
        mutation = {"seq": 1, "mono_ns": 100, "mutation_identity": 41,
                    "input_identity": 31, "application_iteration": 5,
                    "selection_changed": True, "selected_before": 2, "selected_after": 3}
        events = [{"seq": 2, "mono_ns": 110, "component": 21, "reason": 25,
                   "facts": [0, 5, 0, 7, 0, 11, 8, 9, 4, 0, 3, 0]}]
        rows = build_gui_semantic_presentation(events, [mutation], [], [], [])
        self.assertEqual(rows[0]["classification"], "MISSING_IDENTITY_FIELDS")
        self.assertEqual(rows[0]["semantic_join_quality"],
                         "MUTATION_NOT_LINKED_TO_CONTENT_SNAPSHOT")

    def test_gui_semantic_chain_does_not_infer_coalescing_from_container_and_time(self):
        mutations = [
            {"seq": 1, "mono_ns": 100, "mutation_identity": 41, "input_identity": 31,
             "application_iteration": 5, "container_identity": 8, "selection_changed": True,
             "selected_before": 2, "selected_after": 3},
            {"seq": 2, "mono_ns": 110, "mutation_identity": 42, "input_identity": 32,
             "application_iteration": 6, "container_identity": 8, "selection_changed": True,
             "selected_before": 3, "selected_after": 4},
        ]
        events = [{"seq": 3, "mono_ns": 120, "component": 21, "reason": 25,
                   "facts": [0, 6, 32, 7, 0, 11, 8, 9, 4, 42, 3, 0]}]
        rows = build_gui_semantic_presentation(events, mutations, [], [], [])
        first = next(row for row in rows if row["mutation_identity"] == 41)
        self.assertEqual(first["classification"], "MISSING_IDENTITY_FIELDS")
        self.assertEqual(first["coalesced_into_mutation_identity"], "")
        self.assertEqual(first["semantic_join_quality"],
                         "MUTATION_NOT_LINKED_TO_CONTENT_SNAPSHOT")

    def test_gui_semantic_chain_accepts_downstream_proof_without_target_completion_row(self):
        mutation = {"seq": 1, "mono_ns": 100, "mutation_identity": 41,
                    "input_identity": 31, "application_iteration": 5,
                    "selection_changed": True, "selected_before": 2, "selected_after": 3}
        target = {"mutation_identity": 41, "content_generation": 9,
                  "target_identity": "7:0:3:11", "completion_join": "NO_MATCHING_TARGET_EVENT_RECORDED",
                  "composition_join": "EXACT_GUI_TARGET_CONTENT", "submission_seq": "",
                  "completion_seq": "", "composition_seq": 5}
        events = [
            {"seq": 2, "mono_ns": 110, "component": 21, "reason": 25,
             "facts": [90, 5, 31, 7, 0, 11, 8, 9, 4, 41, 3, 0]},
            {"seq": 6, "mono_ns": 150, "component": 22, "reason": 101,
             "facts": [70, 1, 0, 2, 4, 6, 7, 0, 3, 11, 9, 41]},
            {"seq": 7, "mono_ns": 155, "component": 22, "reason": 103,
             "facts": [70, 1, 0, 2, 4, 6, 0, 7, 0, 3, 11, 9]},
        ]
        row = build_gui_semantic_presentation(events, [mutation], [target], [], [])[0]
        self.assertEqual(row["classification"], "EXACT_NATIVE_SUBMITTED_FEEDBACK_ID_UNAVAILABLE")
        self.assertEqual(row["gui_target_completion_join"], "NO_MATCHING_TARGET_EVENT_RECORDED")
        self.assertEqual(row["native_attempt_seq"], 7)
        self.assertEqual(row["feedback_id"], "")

    def test_gui_semantic_chain_treats_repeated_exact_output_frames_as_reuse(self):
        mutation = {"seq": 1, "mono_ns": 100, "mutation_identity": 41,
                    "input_identity": 31, "application_iteration": 5,
                    "selection_changed": True, "selected_before": 2, "selected_after": 3}
        target = {"mutation_identity": 41, "content_generation": 9,
                  "target_identity": "7:0:3:11",
                  "completion_join": "NO_MATCHING_TARGET_EVENT_RECORDED",
                  "composition_join": "EXACT_GUI_TARGET_CONTENT", "submission_seq": "",
                  "completion_seq": "", "composition_seq": 5}
        events = [
            {"seq": 2, "mono_ns": 110, "component": 21, "reason": 25,
             "facts": [90, 5, 31, 7, 0, 11, 8, 9, 4, 41, 3, 0]},
            {"seq": 6, "mono_ns": 150, "component": 22, "reason": 101,
             "facts": [70, 1, 0, 2, 4, 6, 7, 0, 3, 11, 9, 41]},
            {"seq": 7, "mono_ns": 155, "component": 22, "reason": 103,
             "facts": [70, 1, 0, 2, 4, 6, 0, 7, 0, 3, 11, 9]},
            {"seq": 8, "mono_ns": 160, "component": 22, "reason": 101,
             "facts": [71, 1, 0, 2, 5, 6, 7, 0, 3, 11, 9, 41]},
            {"seq": 9, "mono_ns": 165, "component": 22, "reason": 103,
             "facts": [71, 1, 0, 2, 5, 6, 0, 7, 0, 3, 11, 9]},
        ]
        row = build_gui_semantic_presentation(events, [mutation], [target], [], [])[0]
        self.assertEqual(row["classification"], "EXACT_NATIVE_SUBMITTED_FEEDBACK_ID_UNAVAILABLE")
        self.assertEqual(row["output_publication_count"], 2)
        self.assertEqual(row["native_attempt_count"], 2)
        self.assertEqual(row["output_publication_seqs"], "6;8")
        self.assertEqual(row["native_attempt_seqs"], "7;9")

    def test_gui_composition_join_uses_executor_transaction_and_counts_reuse(self):
        events = [
            {"seq": 1, "mono_ns": 100, "component": 21, "event": 12, "result": 1,
             "reason": 26,
             "facts": [41, 31, 5, 0, 8, 4, 0, 2, 3, 0, 0, 0]},
            {"seq": 2, "mono_ns": 110, "component": 21, "event": 12, "result": 1,
             "reason": 25,
             "facts": [50, 5, 31, 7, 0, 11, 8, 9, 4, 41, 3, 0]},
            # Executor-owned transaction identity facts: app iteration, mode, source/ticket,
            # GUI content generation, then exact GUI target dimensions.
            {"seq": 3, "mono_ns": 120, "component": 13, "event": 12, "result": 0,
             "reason": 313,
             "facts": [5, 0, 0, 0, 0, 0, 0, 9, 7, 0, 3, 11]},
            {"seq": 4, "mono_ns": 130, "component": 13, "event": 12, "result": 0,
             "reason": 313,
             "facts": [6, 0, 0, 0, 0, 0, 0, 9, 7, 0, 3, 11]},
        ]
        report = build_gui_progression_reports(events, [])
        row = report["gui_navigation_target_chain"][0]
        self.assertEqual(row["composition_join"], "EXACT_GUI_TARGET_CONTENT")
        self.assertEqual(row["composition_transaction_count"], 2)
        self.assertEqual(row["composition_transaction_seqs"], "3;4")

    def test_gui_semantic_chain_preserves_discarded_feedback_outcome(self):
        mutation = {"seq": 1, "mono_ns": 100, "mutation_identity": 41,
                    "input_identity": 31, "application_iteration": 5,
                    "selection_changed": True, "selected_before": 2, "selected_after": 3}
        events = [
            {"seq": 2, "mono_ns": 110, "component": 21, "reason": 25,
             "facts": [0, 5, 31, 7, 0, 11, 8, 9, 4, 41, 3, 0]},
            {"seq": 6, "mono_ns": 150, "component": 22, "reason": 101,
             "facts": [70, 1, 0, 2, 4, 6, 7, 0, 3, 11, 9, 41]},
            {"seq": 7, "mono_ns": 160, "component": 22, "reason": 103,
             "facts": [70, 1, 0, 2, 4, 6, 501, 7, 0, 3, 11, 9]},
        ]
        target = {"mutation_identity": 41, "content_generation": 9,
                  "target_identity": "7:0:3:11",
                  "completion_join": "EXACT_SUBMISSION_AND_COMPLETION",
                  "composition_join": "EXACT_GUI_TARGET_CONTENT",
                  "submission_seq": "", "completion_seq": "", "composition_seq": ""}
        attempt = {"feedback_id": 501, "feedback_outcome": "DISCARDED",
                   "feedback_event_seq": 8, "feedback_callback_arrival_ns": 180}
        row = build_gui_semantic_presentation(
            events, [mutation], [target], [attempt], [])[0]
        self.assertEqual(row["classification"], "EXACT_DISCARDED")
        self.assertEqual(row["feedback_outcome"], "DISCARDED")

    def test_gui_semantic_chain_does_not_temporally_match_wrong_feedback_id(self):
        mutation = {"seq": 1, "mono_ns": 100, "mutation_identity": 41,
                    "input_identity": 31, "application_iteration": 5,
                    "selection_changed": True, "selected_before": 2, "selected_after": 3}
        target = {"mutation_identity": 41, "content_generation": 9,
                  "target_identity": "7:0:3:11",
                  "completion_join": "EXACT_SUBMISSION_AND_COMPLETION",
                  "composition_join": "EXACT_GUI_TARGET_CONTENT",
                  "submission_seq": 3, "completion_seq": 4, "composition_seq": 5}
        events = [
            {"seq": 2, "mono_ns": 110, "component": 21, "reason": 25,
             "facts": [90, 5, 31, 7, 0, 11, 8, 9, 4, 41, 3, 0]},
            {"seq": 6, "mono_ns": 150, "component": 22, "reason": 101,
             "facts": [70, 1, 0, 2, 4, 6, 7, 0, 3, 11, 9, 41]},
            {"seq": 7, "mono_ns": 160, "component": 22, "reason": 103,
             "facts": [70, 1, 0, 2, 4, 6, 501, 7, 0, 3, 11, 9]},
        ]
        wrong_feedback = [{"feedback_id": 502, "feedback_outcome": "PRESENTED",
                           "feedback_event_seq": 8, "feedback_callback_arrival_ns": 180}]
        row = build_gui_semantic_presentation(
            events, [mutation], [target], wrong_feedback, [])[0]
        self.assertEqual(row["classification"], "EXACT_NATIVE_SUBMITTED_FEEDBACK_PENDING")
        self.assertEqual(row["feedback_id"], 501)
        self.assertEqual(row["feedback_outcome"], "")

    def test_gui_only_readyoutput_join_uses_publication_and_presenter_authorities(self):
        handle = [4, 1, 9, 22, 31]
        records = [
            {"seq": 1, "mono_ns": 100, "component": 25, "event": 3, "reason": 11,
             "result": 1, "facts": [0, 2, 7, 44, 8, 15, *handle, 73]},
            {"seq": 2, "mono_ns": 120, "component": 25, "event": 2, "reason": 13,
             "result": 1, "facts": [8, 44, 7, *handle, 2, 0, 1, 1]},
            {"seq": 3, "mono_ns": 120, "component": 25, "event": 12, "reason": 14,
             "result": 0, "facts": [8, 90, 1, 0, 1, 66, 7, 22, 0, 1, 1]},
            {"seq": 4, "mono_ns": 120, "component": 25, "event": 12, "reason": 15,
             "result": 0, "facts": [8, 44, 7, 3, 2, 1, 0, 0, 0, 1, 1, 501]},
            {"seq": 5, "mono_ns": 121, "component": 25, "event": 6, "reason": 12,
             "result": 0, "facts": [8, 44, 7, *handle, 501, 2, 0]},
            {"seq": 6, "mono_ns": 130, "component": 25, "event": 2, "reason": 13,
             "result": 2, "facts": [9, 44, 7, *handle, 3, 0, 0, 0]},
            {"seq": 7, "mono_ns": 130, "component": 25, "event": 12, "reason": 14,
             "result": 0, "facts": [9, 91, 1, 0, 1, 66, 7, 22, 0, 1, 1]},
            {"seq": 8, "mono_ns": 130, "component": 25, "event": 12, "reason": 15,
             "result": 0, "facts": [9, 44, 7, 1, 2, 0, 0, 0, 1, 1, 1, 502]},
            {"seq": 9, "mono_ns": 130, "component": 25, "event": 12, "reason": 12,
             "result": 1, "facts": [9, 44, 7, *handle, 502, 3, 0]},
            {"seq": 10, "mono_ns": 131, "component": 6, "event": 3, "reason": 273,
             "result": 1, "facts": [44, 7, 0, 0, 0, 0, 22, 0, 502, 3, 0, 1]},
            {"seq": 11, "mono_ns": 140, "component": 6, "event": 4, "reason": 0,
             "result": 0, "facts": [502, 0, 140, 150, 16_666_667]},
        ]
        summary, attempts = build_gui_only_pq_readyoutput_reports(records)
        self.assertEqual(len(summary), 1)
        self.assertEqual(len(attempts), 2)
        self.assertEqual(summary[0]["publication_opportunity_id"], 0)
        self.assertEqual(summary[0]["first_opportunity_id"], 8)
        self.assertEqual(summary[0]["native_submission_ns"], 131)
        self.assertEqual(summary[0]["feedback_ns"], 140)
        self.assertEqual(attempts[0]["classification"], "DELAYED_BY_COORDINATOR_PENDING")
        self.assertTrue(attempts[0]["callback_outstanding"])
        self.assertEqual(attempts[0]["callback_blocked_native_issue"], "UNPROVEN")
        self.assertEqual(attempts[1]["classification"], "PRESENTED")
        self.assertTrue(attempts[1]["callback_outstanding"])
        self.assertEqual(attempts[1]["callback_blocked_native_issue"], "NO")

    def test_sdr_output_publication_and_native_feedback_join_exact_target(self):
        records = [
            {"seq": 1, "mono_ns": 100, "component": 24, "event": 3,
             "reason": 11, "result": 0,
             "facts": [10, 10, 77, 1, 1, 5, 0, 2, 44, 90, 33, 1]},
            {"seq": 2, "mono_ns": 110, "component": 24, "event": 4,
             "reason": 6, "result": 2,
             "facts": [10, 11, 77, 1, 1, 2, 2, 90, 5, 0, 2, 44]},
            {"seq": 3, "mono_ns": 112, "component": 24, "event": 9,
             "reason": 8, "result": 1,
             "facts": [11, 90, 5, 0, 2, 44, 0, 1, 1, 3, 1, (1 << 32)]},
            {"seq": 4, "mono_ns": 115, "component": 24, "event": 12,
             "reason": 9, "result": 9,
             "facts": [11, 9, 2, 3, 5, 0, 2, 44, 3, 3, 0, 0]},
            {"seq": 5, "mono_ns": 120, "component": 24, "event": 3,
             "reason": 10, "result": 0,
             "facts": [11, 2, 3, 5, 0, 2, 44, 3, 3, 1, 0, 500]},
            {"seq": 6, "mono_ns": 200, "component": 6, "event": 4,
             "reason": 0, "result": 0,
             "facts": [500, 0, 190, 250, 16_666_667, 4, 0, 1, 1, 1, 1, 1]},
        ]
        chain, summary, _ = build_sdr_output_to_present_reports(records)
        self.assertEqual(len(chain), 5)
        self.assertEqual([row["ordinal"] for row in chain], [1, 2, 3, 4, 5])
        self.assertEqual(len(summary), 1)
        output = summary[0]
        self.assertEqual(output["output_identity"], "5:0:2:44")
        self.assertEqual(output["output_host_complete_ns"], 110)
        self.assertEqual(output["publication_ns"], 112)
        self.assertEqual(output["presentation_admission_ns"], 115)
        self.assertEqual(output["native_submission_ns"], 120)
        self.assertEqual(output["feedback_id"], 500)
        self.assertEqual(output["feedback_ns"], 200)
        self.assertEqual([row["ordinal"] for row in chain], [1, 2, 3, 4, 5])
        self.assertEqual(chain[0]["async_dependency_identity"], "completionToken=90")
        self.assertEqual(chain[2]["blocker"], "NONE")
        self.assertEqual(chain[2]["next_legal_edge"], "PRESENTATION_ADMISSION")

    def test_video_source_binding_joins_exact_sdr_output_handle_to_feedback(self):
        target = [31, 0, 4, 55]
        records = [
            {"seq": 1, "mono_ns": 100, "component": 24, "event": 3,
             "reason": 11, "result": 0,
             "facts": [8, 8, 91, 1, 1, *target, 7, 100, 12, 0]},
            {"seq": 2, "mono_ns": 110, "component": 24, "event": 9,
             "reason": 8, "result": 1,
             "facts": [9, 100, *target, 0, 1, 1, 3, 1, (1 << 32)]},
            {"seq": 3, "mono_ns": 111, "component": 24, "event": 3,
             "reason": 16, "result": 1,
             "facts": [*target, 55, 66, 7, 22, 4, 91, 2, 31]},
            {"seq": 4, "mono_ns": 120, "component": 24, "event": 3,
             "reason": 10, "result": 0,
             "facts": [9, 2, 3, 31, 0, 4, 55, 7, 0, 1, 0, 501]},
            {"seq": 5, "mono_ns": 130, "component": 6, "event": 4,
             "reason": 0, "result": 0,
             "facts": [501, 0, 120, 130, 16_666_667]},
        ]
        _, summary, _ = build_sdr_output_to_present_reports(records)
        self.assertEqual(len(summary), 1)
        row = summary[0]
        self.assertEqual(row["source_binding_status"], "EXACT_OUTPUT_HANDLE_JOIN")
        self.assertEqual((row["video_source_epoch"], row["video_source_sequence"],
                          row["video_source_timeline"]), (66, 7, 22))
        self.assertEqual((row["work_ticket_authority_generation"], row["work_ticket_value"]),
                         (4, 91))
        self.assertEqual(row["source_binding_image_generation"], 55)
        self.assertEqual((row["native_submission_ns"], row["feedback_ns"],
                          row["feedback_result"]), (120, 130, "complete"))
        with tempfile.TemporaryDirectory() as directory:
            build_sdr_output_to_present_reports(records, Path(directory))
            with (Path(directory) / "video_source_to_presentation.csv").open(
                    encoding="utf-8", newline="") as stream:
                source_rows = list(csv.DictReader(stream))
        self.assertEqual(len(source_rows), 1)
        self.assertEqual(source_rows[0]["video_source_sequence"], "7")
        self.assertEqual(source_rows[0]["ticket_binding_status"], "EXACT_TICKET")
        self.assertEqual(source_rows[0]["feedback_result"], "complete")

    def test_video_source_binding_refuses_ambiguous_target_handle_join(self):
        target = [31, 0, 4, 55]
        records = [
            {"seq": 1, "mono_ns": 100, "component": 24, "event": 3,
             "reason": 11, "result": 0,
             "facts": [8, 8, 91, 1, 1, *target, 7, 100, 12, 0]},
            {"seq": 2, "mono_ns": 110, "component": 24, "event": 9,
             "reason": 8, "result": 1,
             "facts": [9, 100, *target, 0, 1, 1, 3, 1, (1 << 32)]},
            {"seq": 3, "mono_ns": 111, "component": 24, "event": 3,
             "reason": 16, "result": 1,
             "facts": [*target, 55, 66, 7, 22, 4, 91, 2, 31]},
            {"seq": 4, "mono_ns": 112, "component": 24, "event": 3,
             "reason": 16, "result": 1,
             "facts": [*target, 56, 67, 8, 22, 4, 92, 2, 31]},
        ]
        _, summary, _ = build_sdr_output_to_present_reports(records)
        self.assertEqual(summary[0]["source_binding_status"],
                         "AMBIGUOUS_OUTPUT_HANDLE_BINDING")
        self.assertEqual(summary[0]["video_source_sequence"], "")

    def test_sdr_publication_records_explicit_gui_only_provenance(self):
        target = [31, 0, 4, 55]
        records = [
            {"seq": 1, "mono_ns": 100, "component": 24, "event": 3,
             "reason": 11, "result": 0,
             "facts": [8, 8, 91, 1, 1, *target, 7, 100, 12, 0]},
            {"seq": 2, "mono_ns": 110, "component": 24, "event": 9,
             "reason": 8, "result": 1,
             "facts": [9, 100, *target, 0, 1, 1, 3, 1, (1 << 32)]},
            {"seq": 3, "mono_ns": 111, "component": 24, "event": 3,
             "reason": 16, "result": 2,
             "facts": [*target, 55, 0, 0, 0, 0, 0, 0, 0, 31]},
        ]
        _, summary, _ = build_sdr_output_to_present_reports(records)
        self.assertEqual(summary[0]["source_binding_status"], "SOURCELESS_GUI_ONLY")
        self.assertEqual(summary[0]["video_source_sequence"], "")
        self.assertEqual(summary[0]["ticket_binding_status"], "NO_EXACT_TICKET")

    def test_sdr_publication_joins_video_expected_gui_only_fallback_context(self):
        target = [31, 0, 4, 55]
        records = [
            {"seq": 1, "mono_ns": 100, "component": 24, "event": 3,
             "reason": 11, "result": 0,
             "facts": [8, 8, 91, 1, 1, *target, 7, 100, 12, 0]},
            {"seq": 2, "mono_ns": 110, "component": 24, "event": 9,
             "reason": 8, "result": 1,
             "facts": [9, 100, *target, 0, 1, 1, 3, 1, (1 << 32)]},
            {"seq": 3, "mono_ns": 111, "component": 24, "event": 3,
             "reason": 16, "result": 3,
             "facts": [*target, 55, 0, 0, 0, 0, 0, 0, 0, 31]},
            {"seq": 4, "mono_ns": 112, "component": 24, "event": 12,
             "reason": 17, "result": 3,
             "facts": [700, 9, *target, 55, 1, 2, 0, 100, 77]},
            {"seq": 5, "mono_ns": 90, "component": 16, "event": 12,
             "reason": 245, "result": 2,
             "facts": [700, 9, 0, 0, 0, 0, 0, 1, 2, 1, 1, 0]},
        ]
        _, summary, _ = build_sdr_output_to_present_reports(records)
        self.assertEqual(summary[0]["source_binding_status"], "SOURCELESS_VIDEO_MODE")
        with tempfile.TemporaryDirectory() as directory:
            build_sdr_output_to_present_reports(records, Path(directory))
            with (Path(directory) / "video_output_provenance.csv").open(
                    encoding="utf-8", newline="") as stream:
                output_rows = list(csv.DictReader(stream))
            with (Path(directory) / "video_composition_decisions.csv").open(
                    encoding="utf-8", newline="") as stream:
                decision_rows = list(csv.DictReader(stream))
        self.assertEqual(len(output_rows), 1)
        self.assertEqual(output_rows[0]["video_expected_at_start"], "True")
        self.assertEqual(output_rows[0]["composition_decision"], "NO_VIDEO_FRAME")
        self.assertEqual(output_rows[0]["context_join"], "EXACT_OUTPUT_HANDLE")
        self.assertEqual(decision_rows[0]["transaction_identity"], "700")
        self.assertEqual(decision_rows[0]["decision"], "NO_VIDEO_FRAME")

    def test_video_expected_fallback_joins_exact_current_t_resolution_and_transfer(self):
        target = [31, 0, 4, 55]
        opportunity = 900
        transaction = 701
        records = [
            {"seq": 1, "mono_ns": 100, "component": 16, "event": 12,
             "reason": 246, "result": 8,
             "facts": [opportunity, 2, 7, 5, 42, 3, 4, 55, 0, 0, 3, 6]},
            {"seq": 2, "mono_ns": 101, "component": 16, "event": 12,
             "reason": 247, "result": 1,
             "facts": [opportunity, 2, 7, 1, 1, 5, 41, 3, 0, 0, 0, 0]},
            {"seq": 3, "mono_ns": 102, "component": 16, "event": 12,
             "reason": 248, "result": 8,
             "facts": [opportunity, 1, 1, 1, 0, 0, 0, 1, 1, 1, 3, 7]},
            {"seq": 4, "mono_ns": 103, "component": 16, "event": 12,
             "reason": 245, "result": 2,
             "facts": [transaction, opportunity, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0]},
            {"seq": 5, "mono_ns": 104, "component": 24, "event": 12,
             "reason": 17, "result": 2,
             "facts": [transaction, opportunity, *target, 60, 1, 1, 2, 0, 61, 8]},
            {"seq": 6, "mono_ns": 105, "component": 24, "event": 3,
             "reason": 11, "result": 1,
             "facts": [8, 8, 91, 1, 1, *target, 7, 100, 12, 0]},
            {"seq": 7, "mono_ns": 106, "component": 24, "event": 3,
             "reason": 8, "result": 1,
             "facts": [99, 100, *target, 1, 1, 1, 0, 61, 0, 0, 0, 0]},
        ]
        with tempfile.TemporaryDirectory() as directory:
            _, summary, _ = build_sdr_output_to_present_reports(records, Path(directory))
            with (Path(directory) / "video_output_provenance.csv").open(
                    encoding="utf-8", newline="") as stream:
                outputs = list(csv.DictReader(stream))
            with (Path(directory) / "video_composition_decisions.csv").open(
                    encoding="utf-8", newline="") as stream:
                decisions = list(csv.DictReader(stream))
            with (Path(directory) / "video_frame_input_resolution.csv").open(
                    encoding="utf-8", newline="") as stream:
                inputs = list(csv.DictReader(stream))
        self.assertEqual(len(summary), 1)
        self.assertEqual(outputs[0]["input_current_source"], "5:42:3")
        self.assertEqual(outputs[0]["input_resolution_reason"],
                         "EXACT_COMPLETED_VIDEO_TARGET_ABSENT")
        self.assertEqual(outputs[0]["input_ticket_value"], "55")
        self.assertEqual(outputs[0]["input_exact_completed_t"], "False")
        self.assertEqual(decisions[0]["owner_opportunity_identity"], str(opportunity))
        self.assertEqual(decisions[0]["input_old_source"], "5:41:3")
        self.assertEqual(inputs[0]["owner_opportunity_identity"], str(opportunity))
        self.assertEqual(inputs[0]["transfer_new_frame_accepted"], "True")

    def test_gui_only_pq_report_distinguishes_pending_handoff_and_release(self):
        records = [
            {"seq": 1, "mono_ns": 10, "component": 25, "event": 3, "reason": 3,
             "result": 1,
             "facts": [77, 4, 2, 9, 31, 38, 38, 42, 91, 1, 1, 0]},
            {"seq": 2, "mono_ns": 11, "component": 25, "event": 12, "reason": 4,
             "result": 1,
             "facts": [78, 4, 2, 9, 31, 38, 38, 42, 2, 0, 0, 0]},
            {"seq": 3, "mono_ns": 12, "component": 25, "event": 11, "reason": 6,
             "result": 1,
             "facts": [79, 4, 2, 9, 31, 38, 42, 42, 2, 1, 0, 0]},
            {"seq": 4, "mono_ns": 20, "component": 25, "event": 12, "reason": 9,
             "result": 1,
             "facts": [81, 7, 12, 4, 2, 9, 31, 44, 0, 0, 5, 6]},
            {"seq": 5, "mono_ns": 21, "component": 25, "event": 12, "reason": 10,
             "result": 3,
             "facts": [81, 7, 12, 4, 2, 9, 31, 44, 501, 3, 0, 0]},
        ]
        _, _, rows = build_sdr_output_to_present_reports(records)
        self.assertEqual([row["transition"] for row in rows],
                         ["OUTPUT_SUBMITTED", "HOST_COMPOSITION_COMPLETE",
                          "DEPENDENT_READ_RELEASED", "SAME_OWNER_PRESENT_REEVALUATION",
                          "SAME_OWNER_PRESENT_RESULT"])
        self.assertEqual(rows[0]["producer_token"], 38)
        self.assertEqual(rows[3]["opportunity_id"], 81)
        self.assertEqual(rows[3]["output_identity"], "4:2:9:31:44")
        self.assertEqual(rows[4]["output_identity"], "4:2:9:31:44")
        self.assertEqual(rows[4]["presentation_feedback_id"], 501)
        self.assertEqual(rows[0]["dependency_token"], 38)
        self.assertEqual(rows[2]["output_token"], "")

    def test_sdr_same_owner_publication_recheck_joins_native_receipt(self):
        target = [31, 0, 4, 55]
        records = [
            {"seq": 1, "mono_ns": 100, "component": 24, "event": 3,
             "reason": 11, "result": 0,
             "facts": [8, 8, 91, 1, 1, *target, 7, 100, 12, 0]},
            {"seq": 2, "mono_ns": 110, "component": 24, "event": 4,
             "reason": 6, "result": 2,
             "facts": [8, 9, 91, 1, 1, 2, 2, 100, 31, 0, 4, 55]},
            {"seq": 3, "mono_ns": 112, "component": 24, "event": 9,
             "reason": 8, "result": 1,
             "facts": [9, 100, *target, 0, 1, 1, 3, 1, (1 << 32)]},
            {"seq": 4, "mono_ns": 115, "component": 24, "event": 3,
             "reason": 10, "result": 0,
             "facts": [9, 2, 3, 31, 0, 4, 55, 7, 0, 1, 0, 501]},
            {"seq": 5, "mono_ns": 116, "component": 24, "event": 12,
             "reason": 14, "result": 1,
             "facts": [9, 1, 2, 31, *target, 7, 0, 55, (1 << 3) | (1 << 4)]},
        ]
        chain, summary, _ = build_sdr_output_to_present_reports(records)
        continuation = chain[-1]
        self.assertEqual(continuation["component_function"],
                         "SAME_OWNER_PRESENT_CONTINUATION")
        self.assertEqual(continuation["blocker"], "NONE")
        self.assertEqual(continuation["next_legal_edge"], "WAYLAND_FEEDBACK_OR_RELEASE")
        self.assertEqual(len(summary), 1)
        self.assertEqual(summary[0]["same_owner_recheck_ns"], 116)
        self.assertEqual(summary[0]["same_owner_recheck_opportunity"], 9)
        self.assertEqual(summary[0]["same_owner_native_attempted"], 1)
        self.assertEqual(summary[0]["same_owner_native_result"], 0)
        self.assertEqual(summary[0]["same_owner_last_presented_after_generation"], 55)

    def test_generic_sdr_gui_internal_return_preserves_executor_dependency(self):
        event = {"seq": 1, "mono_ns": 12, "component": 22, "event": 12,
                 "reason": 344, "result": 5,
                 "facts": [77, 401, 2, 3, 3, 9, 4, 88, 401, 1, 2, 11]}
        row = build_generic_sdr_gui_internal_returns([event])[0]
        self.assertEqual(row["diagnostic_opportunity_identity"], 77)
        self.assertEqual(row["source_component"], "VulkanGuiFrameExecutor")
        self.assertEqual(row["function"], "POLL_GPU_PENDING")
        self.assertEqual(row["state_before"], row["state_after"])
        self.assertEqual(row["next_legal_edge_available_now"], "NO")
        self.assertTrue(row["requires_async_completion"])
        self.assertIn("completionToken=88", row["async_dependency"])

    def test_generic_sdr_gui_pool_unknown_opportunity_and_exact_slot(self):
        event = {"seq": 2, "mono_ns": 13, "component": 22, "event": 12,
                 "reason": 347, "result": 0,
                 "facts": [0, 102, 1, 0, 0, 3, (1 << 64) - 1, 0, 0, 0, 0,
                           (102 << 48) | (1 << 32) | (2 << 16) | 3]}
        row = build_generic_sdr_gui_internal_returns([event])[0]
        self.assertTrue(row["origin_opportunity_unavailable"])
        self.assertEqual(row["source_component"], "VulkanGuiTargetPool")
        self.assertEqual(row["next_legal_edge_available_now"], "UNKNOWN")
        self.assertTrue(row["next_edge_availability_unknown"])
        self.assertIn("slotStateCountsPacked=0", row["identity"])

    def test_generic_sdr_gui_consumer_draw_return_keeps_source_and_reason(self):
        event = {"seq": 3, "mono_ns": 14, "component": 22, "event": 12,
                 "reason": 345, "result": 1,
                 "facts": [901, 9, 2, 1, 1, 44, 7, 55, 12, 3, 88, (4 << 16) | 2]}
        row = build_generic_sdr_gui_internal_returns([event])[0]
        self.assertEqual(row["function"], "RESOLVER_PENDING")
        self.assertEqual(row["diagnostic_opportunity_identity"], 901)
        self.assertTrue(row["requires_async_completion"])
        self.assertEqual(row["next_legal_edge_available_now"], "NO")
        self.assertIn("source=12:3", row["identity"])
        self.assertIn("RESOLVER", row["next_legal_edge"])

    def test_generic_sdr_gui_bridge_return_exposes_exact_state_and_async_dependency(self):
        event = {"seq": 5, "mono_ns": 700, "component": 22, "event": 12,
                 "reason": 343, "result": 1,
                 "facts": [901, 6, 2, 3, 3, 13, 0, 1, 44, 17, 4, 1]}
        row = build_generic_sdr_gui_returns([event])[0]
        self.assertEqual(row["diagnostic_opportunity_identity"], 901)
        self.assertFalse(row["origin_opportunity_unavailable"])
        self.assertEqual(row["function"], "POLL")
        self.assertEqual(row["result_name"], "PENDING")
        self.assertEqual((row["state_before"], row["state_after"]), (3, 3))
        self.assertEqual(row["dependency_identity"], "completionToken=44;targetGeneration=17")
        self.assertTrue(row["current_content_available"])
        self.assertTrue(row["defined_content_available"])
        self.assertTrue(row["requires_asynchronous_dependency"])
        self.assertEqual(row["next_legal_edge_available_now"], "NO")
        self.assertTrue(row["pool_present"])
        self.assertIn("per-slot rows", row["pool_slot_availability_source"])

    def test_generic_sdr_gui_bridge_classifies_synchronous_return_edge(self):
        event = {"seq": 6, "mono_ns": 701, "component": 22, "event": 12,
                 "reason": 343, "result": 2,
                 "facts": [902, 1, 0, 0, 1, 1, 0, 0, (1 << 64) - 1,
                           (1 << 64) - 1, 1, 0]}
        row = build_generic_sdr_gui_returns([event])[0]
        self.assertEqual(row["next_legal_edge_available_now"], "YES")
        self.assertFalse(row["next_edge_availability_unknown"])
        self.assertEqual(row["next_legal_edge"], "CONSUME_DRAW_ITEMS")

    def test_generic_sdr_gui_pool_retained_content_rejection_names_predicate(self):
        packed = (440 << 48) | (1 << 32) | (0 << 16) | 440
        event = {"seq": 7, "mono_ns": 702, "component": 22, "event": 12,
                 "reason": 347, "result": 1,
                 "facts": [903, 440, 3, 4, 4, 8, 1, 9, 12, 9, 6, packed]}
        row = build_generic_sdr_gui_internal_returns([event])[0]
        self.assertEqual(row["function"], "RETAINABLE_CONTENT_REJECTED")
        self.assertEqual(row["predicate_name"], "SLOT_OR_CONSUMER_ABSENT")
        self.assertEqual(row["next_legal_edge_available_now"], "NO")
        self.assertEqual(row["lease_identity"], "9")

    def test_generic_sdr_gui_pool_read_rejection_identifies_authority_predicate(self):
        packed = (417 << 48) | (1 << 32) | (0 << 16) | 1
        event = {"seq": 8, "mono_ns": 703, "component": 22, "event": 12,
                 "reason": 347, "result": 1,
                 "facts": [904, 410, 3, 4, 4, 8, 1, 9, 12, 15, 6, packed]}
        row = build_generic_sdr_gui_internal_returns([event])[0]
        self.assertEqual(row["function"], "RECORD_CONSUMER_USE_INVALID_TOKEN_OR_LEASE")
        self.assertEqual(row["predicate_name"], "SEMAPHORE_AUTHORITY_MISMATCH")
        self.assertEqual(row["lease_identity"], "15")

    def test_generic_sdr_present_decision_joins_exact_opportunity_and_handles(self):
        def ev(seq, reason, result, facts, event=3):
            return {"seq": seq, "mono_ns": seq * 100, "component": 6,
                    "event": event, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}

        opportunity = 901
        events = [
            ev(1, 297, 2, [opportunity, 90, 44, 7, 8, 3, 4, 9, 22, 13, 1, 1]),
            ev(2, 300, 9, [opportunity, 2, 0, 22, 31, 5, 1, 6, 7, 4, 0, 0]),
            ev(3, 299, 0, [opportunity, 31, 5, 1, 6, 7, 4, 9, 3, 4, 101, 102]),
            ev(4, 301, 1, [opportunity, 31, 5, 1, 6, 9, 4, 8]),
            ev(5, 301, 2, [opportunity, 29, 5, 0, 2, 8, 3, 8]),
            ev(6, 303, 0, [opportunity, 0, 9, 9, 3, 3, 4, 4, 8, 8, 31, 1]),
            ev(7, 304, 1, [opportunity, 0, 1, 0, 0, 2, 4, 55, 101, 102, 0, 1]),
            ev(8, 308, 0, [opportunity, 0, 0, 9]),
            ev(9, 309, 0, [opportunity, 0, 9, 2, 4, 101, 102]),
            ev(10, 307, 0, [opportunity, 9, 2, 4]),
            ev(11, 306, 0, [opportunity, 0, 1, 9, 2, 4, 0, 0, 77, 1, 0, 0]),
            ev(12, 302, 6, [opportunity, 1, 1, 2, 1, 0, 0, 0, 2, 4, 55, 44]),
            ev(13, 318, 0, [opportunity, 44, 1200, 1300, 16683000, 72, 3, 1, 1, 0, 1, 1], event=4),
            ev(14, 320, 6, [opportunity, 44, 7, 8, 1, 1, 0, 1, 1, 1, 0, 0]),
            ev(15, 317, 1, [opportunity, 44, 1, 0], event=12),
            ev(16, 118, 1, [123, 8, 13, 1, 44, opportunity]),
            {"seq": 17, "mono_ns": 1700, "component": 13, "event": 12,
             "reason": 338, "result": 0,
             "facts": [opportunity, 2, 2, 88, 3, 6, 70, 220, 3, 4, 8, 9]},
        ]
        rows = build_generic_sdr_present_decisions(events)
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual(row["opportunity_identity"], opportunity)
        self.assertEqual(row["runtime_gate"], "DISPATCHED_TO_SDR_COORDINATOR")
        self.assertEqual(row["publication_generation"], 31)
        self.assertIn("slot=1", row["output_handle"])
        self.assertIn("slot=0", row["last_presented_handle"])
        self.assertTrue(row["native_wsi_call_entered"])
        self.assertEqual(row["native_wsi_call_return"], 0)
        self.assertEqual(row["reconcile_result"], 6)
        self.assertEqual(row["feedback_outcome"], "PRESENTED")
        self.assertEqual(row["present_render_route"], "SDR_OUTPUT_PUBLICATION_CURRENT")
        self.assertEqual(row["feedback_association"], "ASSOCIATED")
        self.assertEqual(row["surface_commit_identity"], 123)
        chain = build_generic_sdr_progression_chain(events)
        self.assertEqual(len(chain), 14)
        self.assertEqual(chain[0]["opportunity_identity"], opportunity)
        self.assertIn("WAYLAND_NATIVE_PRESENT_ENTER", {r["attempted_edge"] for r in chain})
        gui_chain = build_gui_composition_chain(events)
        self.assertEqual(gui_chain[0]["join_quality"],
                         "EXACT_PRESENT_OPPORTUNITY_AND_COMPOSITION_TRANSACTION")
        self.assertIn("EXACT_OPPORTUNITY_SOURCE=2:88:3", gui_chain[0]["composition_submission"])

    def test_generic_sdr_owner_and_lifecycle_outputs_preserve_opportunity_identity(self):
        def ev(seq, component, reason, result, facts, event=12):
            return {"seq": seq, "mono_ns": seq * 100, "component": component,
                    "event": event, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}
        opportunity = 945
        events = [
            ev(1, 6, 322, 1, [opportunity, 100, 7, 1, 1, 10, 0, 4, 12, 3, 8, 0]),
            ev(2, 6, 323, 1, [opportunity, (1 << 0) | (1 << 1) | (1 << 7), 4, 12, 3, 12, 3, 12, 3, 8, 5, 0]),
            ev(3, 6, 324, 1, [opportunity, 0, 1, 12, 3, 4, 1, 2, 2, 1, 1, 0]),
            ev(4, 6, 325, 1, [opportunity, 0, 1, 12, 3, 1, 1, 2, 2, 2, 2, 0]),
            ev(5, 6, 297, 2, [opportunity, 100, 7, 12, 3, 4, 5, 8, 0, 10, 0, 0]),
            ev(6, 6, 326, 3, [opportunity, 7, 1, 0, 0, 12, 3, 1, 2, 2, 1, 0]),
            ev(7, 6, 101, 0, [99, 0, 4, 5, 7, 0, 0, 0, 0, 0, 0, opportunity]),
        ]
        owner = build_owner_opportunities(events)
        self.assertEqual(len(owner), 1)
        self.assertEqual(owner[0]["opportunity_identity"], opportunity)
        self.assertEqual(owner[0]["progress_calls"], 1)
        self.assertEqual(owner[0]["native_disposition"], 2)
        chain = build_generic_sdr_progression_chain(events)
        self.assertEqual(len(chain), 6)
        self.assertEqual([row["ordinal"] for row in chain], list(range(6)))
        wsi = build_wsi_image_lifecycle(events)
        self.assertEqual(wsi[0]["opportunity_identity"], opportunity)
        gui_chain = build_gui_composition_chain(events)
        self.assertEqual(len(gui_chain), 1)
        self.assertEqual(gui_chain[0]["opportunity_identity"], opportunity)
        self.assertIn("NOT_EXACTLY_JOINED", gui_chain[0]["composition_submission"])

    def test_generic_sdr_publication_and_gui_content_join_by_exact_output_handle(self):
        def event(seq, component, operation, reason, result, facts):
            return {"seq": seq, "mono_ns": seq * 100, "component": component,
                    "event": operation, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}
        opportunity = 902
        output_handle = (5, 1, 8, 12)
        events = [
            event(1, 6, 3, 297, 2, [opportunity, 90, 44, 7, 8, 3, 4, 9, 22, 13, 1, 1]),
            event(2, 6, 12, 299, 0, [opportunity, 31, *output_handle, 4, 9, 3, 4, 101, 102]),
            event(3, 6, 2, 301, 1, [opportunity, 31, *output_handle, 6]),
            event(4, 5, 12, 312, 1, [44, 1, 0, 0, *output_handle, 22, 31, 71]),
            event(5, 13, 12, 311, 0, [44, 2, 77, 88, 3, 4, 9, 12, *output_handle]),
            event(6, 13, 12, 313, 0, [44, 2, 2, 99, 3, 6, 71, 222, 3, 4, 9, 12]),
        ]
        row = build_generic_sdr_present_decisions(events)[0]
        self.assertEqual(row["publication_available_seq"], 4)
        self.assertEqual(row["gui_content_generation"], 222)
        self.assertEqual(row["gui_transaction_identity"], "mode=2;source=2:99:3;ticket=6:71")
        publication = build_generic_sdr_publication_lifecycle(events)[0]
        self.assertEqual(publication["owner_fact"], "SUCCESSFUL_PUBLICATION")
        self.assertEqual(publication["output_handle"],
                         "pool=5,slot=1,slotGeneration=8,targetGeneration=12,imageGeneration=22")

    def test_wsi_eligibility_joins_activation_output_and_exact_native_call(self):
        def ev(seq, operation, reason, result, facts):
            return {"seq": seq, "mono_ns": seq * 100, "component": 6,
                    "event": operation, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}
        events = [
            ev(1, 1, 290, 0, [700, 31, 2, 9, 4, 88, 3, 1, 6, 12, 55, 91]),
            ev(2, 12, 291, 0, [700, 0, 18, 3, 7, 41, 0, 18, 3, 7, 41, 5]),
            ev(3, 12, 295, 1, [700, 31, 55, 91, 283, 2, 8, 4, 1, 1, 0, 15]),
            ev(4, 12, 296, 1, [700, 0, 99, 4, 12, 8, 14, 2, 8, 2, 8, 1]),
            ev(4, 12, 297, 1, [700, 610, 55, 91, 2, 9, 0, 18, 3, 41, 88, 6]),
            ev(5, 12, 294, 1, [700, 55, 91, 0, 18, 3, 7, 41, 88, 1, 6, 10]),
            ev(6, 12, 294, 2, [700, 1, 1, 6, 10, 9, 2, 3, 0, 1, 0, 1]),
            ev(6, 1, 252, 1, [500, 55, 7, 0, 18, 3, 1, 6, 0, 0, 0, 0]),
            ev(6, 2, 271, 0, [1, 1023, 0, 2, 9, 0, 18, 3, 41, 6, 10, 9]),
            ev(9, 12, 286, 5, [610, 2, 9, 18, 3, 41, 55, 6, 10, 3, 0, 1]),
            ev(10, 3, 112, 0, [0, 18, 3, 7, 41, 91, 555, 6, 10, 1, 0, 0]),
            ev(11, 13, 274, 0, [555, 6, 10, 3, 1, 9, 8, 7, 5, 1, 0, 0]),
            ev(12, 14, 275, 0, [555, 6, 10, 3, 1, 9, 0, 8, 7, 5, 1, 0]),
            # Only result=2 is the WSI-owned commit schema; result=1 has application iteration
            # 91, coincidentally equal to this candidate's feedback ID.
            ev(13, 3, 118, 2, [777, 3, 12, 9, 91, 8, 21, 3, 9, 0, 0, 0]),
            ev(14, 3, 118, 1, [778, 3, 12, 9, 91, 8, 21, 3, 9, 0, 0, 0]),
        ]
        rows = build_wsi_present_eligibility(events)
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual(row["activation_fpa_identity"], 31)
        self.assertEqual(row["output_source_sequence"], 18)
        self.assertEqual(row["output_ticket"], 41)
        self.assertEqual(row["permit_request_id"], 500)
        self.assertEqual(row["pq_graph_invocation_id"], 610)
        self.assertEqual(
            row["can_present_at_issue"],
            "PASS_REACHED_BEGIN_ISSUE_AFTER_EXACT_GRAPH_VALIDATION")
        self.assertEqual(row["pq_graph_result"], "SUBMITTED")
        self.assertEqual(row["first_failed_predicate"], "ACCEPTED")
        self.assertEqual(
            row["expected_vs_observed"],
            "expected=all issue gates pass; observed=BeginIssue accepted")
        self.assertEqual(row["callback_request_generation"], 283)
        self.assertEqual(row["recipe_matches_activation"], "MATCH")
        self.assertEqual(row["image_index"], 1)
        self.assertEqual(row["native_present_serials"], "555")
        self.assertEqual(row["native_call_enter_count"], 1)
        self.assertEqual(row["kodi_surface_commit_trace_ids"], "777")
        self.assertEqual(row["native_call_return_count"], 1)

    def test_first_present_recovery_reports_sealed_no_retarget_edge(self):
        def ev(reason, result, facts):
            return {"seq": reason, "mono_ns": reason * 100, "component": 6,
                    "event": 5, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}
        events = [
            ev(292, 1, [31, 3, 9, 4, 12, 0, 18, 3, 2, 8, 4, 0]),
            ev(293, 0, [31, 0, 19, 3, 7, 42, 0, 19, 3, 7, 42, 14]),
        ]
        rows = build_first_present_recovery(events)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["result"], "NO_RECOVERY_EDGE_AVAILABLE")
        self.assertEqual(rows[0]["first_failed_predicate"], "SEALED_FPA_AUTHORITY_NOT_CURRENT")
        self.assertEqual(rows[0]["replacement_ticket"], 42)
        self.assertEqual(rows[0]["rebind_legal"], 0)
        self.assertEqual(rows[0]["binding_sealed"], 1)

    def test_output_lifetime_joins_exact_target_generation_through_wsi(self):
        def ev(seq, component, operation, reason, result, facts):
            return {"seq": seq, "mono_ns": seq * 100, "component": component,
                    "event": operation, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}
        events = [
            ev(1, 5, 1, 278, 1, [2, 18, 3, 7, 41, 5, 1, 9, 189, 3, 4, 6]),
            ev(2, 5, 4, 279, 1, [2, 18, 3, 7, 41, 5, 1, 9, 189, 77, 3, 4]),
            ev(3, 5, 9, 280, 1, [2, 18, 3, 7, 41, 51, 5, 1, 9, 189, 77, 3]),
            ev(4, 6, 2, 258, 1, [3, 4, 8, 2, 18, 3, 41, 51, 1, 9, 189, 99]),
            ev(5, 6, 2, 260, 1, [3, 4, 2, 18, 3, 41, 51, 5, 1, 9, 189, 99]),
            ev(6, 6, 2, 249, 0, [88, 41, 2, 18, 3, 1, 2, 51, 9, 189, 99, 1]),
            ev(7, 6, 1, 252, 1, [88, 90, 41, 2, 18, 3, 3, 4, 6, 51, 99, 0]),
            ev(8, 6, 3, 112, 0, [2, 18, 3, 7, 41, 99, 555, 8, 9, 1, 90, 0]),
            ev(9, 11, 11, 5, 0, [5, 1, 9, 189, 3, 4, 6, 2, 0, 77, 0, 0]),
        ]
        rows = build_output_lifetimes(events)
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual(row["diagnostic_lifetime_key"], "2:18:3:7:41:51:5:1:9:189:3:4")
        self.assertEqual(row["completed_seq"], 2)
        self.assertEqual(row["published_seq"], 3)
        self.assertEqual(row["permit_request_ids"], "88")
        self.assertEqual(row["native_attempt_seqs"], "8")
        self.assertEqual(row["terminal_classification"], "NATIVE_ATTEMPT")

    def test_first_present_causal_chain_joins_exact_permit_and_graph_rejection(self):
        def ev(seq, component, operation, reason, result, facts):
            return {"seq": seq, "mono_ns": seq * 100, "component": component,
                    "event": operation, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}

        events = [
            ev(1, 5, 9, 262, 1, [2, 18, 3, 7, 41, 5, 1, 0, 9, 189, 3, 1]),
            ev(2, 6, 2, 122, 2, [3, 1, 4, 1, 3, 3, 1, 2, 1, 4, 1, 3]),
            ev(3, 6, 6, 117, 6, [2, 19, 3, 1, 8, 3, 1, 4, 3, 289, 283, 0]),
            ev(4, 6, 2, 258, 1, [3, 1, 4, 2, 18, 3, 41, 5, 0, 9, 189, 289]),
            ev(5, 6, 2, 260, 1, [3, 1, 2, 18, 3, 41, 5, 1, 0, 9, 189, 289]),
            ev(6, 6, 5, 251, 8, [77, 41, 2, 18, 3, 5, 8, 3, 1, 4, 189, 289]),
            ev(7, 6, 2, 254, 0, [10, 3, 1, 2, 18, 3, 41, 5, 0, 9, 189, 0]),
            ev(8, 6, 5, 255, 5, [10, 5, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0]),
            ev(9, 6, 3, 118, 2, [88, 4, 3, 9, 289]),
            ev(10, 6, 3, 112, 0, [2, 18, 3, 1, 2, 289, 555, 4, 9, 1, 77, 0]),
            ev(10, 6, 2, 249, 0, [77, 41, 2, 18, 3, 0, 9, 5, 9, 189, 289, 1]),
            ev(10, 6, 5, 250, 13, [77, 41, 2, 18, 3, 1, 2, 3, 5, 9, 189, 289]),
            ev(11, 6, 5, 270, 13, [77, 13, 0, 1, 0, 2, 18, 3, 41, 7, 41, 189]),
            ev(12, 6, 5, 283, 1, [55, 3, 1, 1, 1, 1, 1, 9, 189, 2, 18, 41]),
            ev(13, 6, 5, 283, 0, [55, 3, 1, 2, 0, 1, 0, 9, 189, 2, 18, 41]),
            ev(14, 6, 5, 271, 0, [55, 0x1, 2, 3, 1, 2, 18, 3, 41, 189, 9, 1]),
            ev(15, 6, 2, 272, 0, [3, 1, 3, 9, 2, 18, 3, 41, 88, 289, 4, 1]),
            ev(16, 6, 5, 273, 4, [3, 1, 2, 18, 3, 41, 189, 88, 289, 4, 1, 1]),
            ev(17, 6, 13, 274, 0, [555, 4, 9, 1, 2, 77, 88, 99, 100, 1, 0, 0]),
            ev(18, 6, 14, 275, 0, [555, 4, 9, 1, 2, 77, 0, 88, 99, 100, 1, 0]),
        ]
        rows = build_first_present_causal_chain(events)
        first = next(row for row in rows if row["runtime_owner"] == 3)
        self.assertEqual(first["source_sequence"], 18)
        self.assertEqual(first["ticket"], 41)
        self.assertEqual(first["permit_first_failure"], 8)
        self.assertEqual(first["pq_invalid_reason"], "VIDEO_OUTPUT_WITHOUT_PERMIT")
        self.assertEqual(first["callback_request_ids"], "283")
        self.assertEqual(first["terminal_classification"], "WSI_ISSUED")
        self.assertIn("13:1->0", first["permit_predicate_expected_observed"])
        self.assertIn("call=55,result=0,mask=1,first_failed=2", first["can_present_decisions"])
        self.assertIn("1:1:1->1,2:0:1->0", first["can_present_decisions"])
        self.assertIn("272:0", first["wsi_eligibility_and_owner_result"])
        self.assertIn("555", first["wsi_call_serials"])

    def test_pq_presentation_outcome_joins_exact_graph_invocation(self):
        def ev(seq, operation, reason, result, facts):
            return {"seq": seq, "mono_ns": seq * 100, "component": 6,
                    "event": operation, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}

        events = [
            ev(1, 2, 258, 1, [3, 4, 8, 2, 18, 3, 41, 51, 1, 9, 189, 99]),
            ev(2, 3, 254, 0, [88, 3, 4, 2, 18, 3, 41, 51, 1, 9, 189, 77]),
            ev(3, 6, 286, 4, [88, 3, 9, 2, 18, 3, 41, 77, 189, 4, 11, 1]),
        ]
        rows = build_first_present_causal_chain(events)
        self.assertEqual(len(rows), 1)
        self.assertIn("invocation=88,status=4,executor=11",
                      rows[0]["pq_presentation_outcomes"])

    def test_source_authority_rows_retain_output_and_attempt_identity(self):
        def ev(seq, component, reason, facts, result=1):
            return {"seq": seq, "mono_ns": seq * 100, "component": component,
                    "event": 2, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}
        events = [
            ev(8, 1, 269, [2, 17, 3, 3, 40, 2, 18, 3, 7, 41, 1, 5]),
            ev(9, 1, 269, [2, 18, 3, 7, 41, 2, 19, 3, 8, 42, 1, 5]),
            ev(10, 5, 262, [2, 18, 3, 7, 41, 5, 1, 0, 9, 189, 3, 1]),
            ev(11, 6, 260, [3, 1, 2, 18, 3, 41, 5, 1, 0, 9, 189, 289]),
            ev(12, 6, 261, [3, 1, 2, 18, 3, 41, 5, 189, 289, 88, 1, 1]),
            ev(13, 6, 263, [289, 2, 18, 3, 41, 2, 19, 3, 41, 3, 1, 4]),
            ev(14, 6, 112, [2, 18, 3, 1, 2, 289, 555, 4, 9, 1, 77, 0]),
            ev(15, 6, 249, [77, 41, 2, 18, 3, 0, 9, 5, 9, 189, 289, 1]),
            ev(16, 6, 250, [77, 41, 2, 18, 3, 1, 2, 3, 5, 9, 189, 289], result=13),
            ev(17, 6, 265, [77, 0x1ff, 0x1e7, 13, 2, 6, 41, 7, 1, 3, 189, 289]),
            ev(18, 1, 276, [2, 18, 3, 2, 19, 3, 88, 1, 2, 6, 189, 289]),
        ]
        rows = build_source_presentation_authority(events)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["source_sequence"], 18)
        self.assertEqual(rows[0]["ticket"], 41)
        self.assertEqual(rows[0]["publication_generation"], 5)
        self.assertEqual(rows[0]["output_published_seq"], 10)
        self.assertEqual(rows[0]["became_current_seq"], 8)
        self.assertEqual(rows[0]["ceased_current_seq"], 9)
        self.assertEqual(rows[0]["permit_request_seq"], 11)
        self.assertEqual(rows[0]["permit_result_seq"], 12)
        self.assertEqual(rows[0]["current_sequence"], 19)
        self.assertEqual(rows[0]["native_attempt_seq"], 14)
        self.assertEqual(rows[0]["permit_diagnostic_request_ids"], "77")
        self.assertEqual(rows[0]["permit_diagnostic_first_failure"], 13)
        self.assertEqual(rows[0]["output_disposition_state"], 2)
        self.assertEqual(rows[0]["output_disposition_reason"], 6)
        self.assertIn("permit=88", rows[0]["current_binding_revalidation"])

    def test_wayland_liveness_join_covers_callback_commit_recipe_and_first_present_cases(self):
        def ev(seq, ns, component, operation, reason, result, facts):
            return {"seq": seq, "mono_ns": ns, "component": component,
                    "event": operation, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}

        events = [
            # Request 10: timeout returns to the same caller, deferred commit, recipe wait,
            # later accepted WSI attempt, then callback completion.
            ev(1, 100, 6, 1, 115, 0, [10, 4, 55]),
            ev(2, 110, 6, 1, 121, 2, [700, 8, 21, 3, 9, 77, 2, 6, (4 << 32) | 3, 10, 1, 4]),
            ev(3, 120, 6, 6, 113, 0, [10, 1, 0, 1, 50_000_000, 50_000_000, 4]),
            ev(4, 120 + 50_000_000, 6, 4, 121, 0,
               [700, 0, 10, 4, 8, 21, 3, 9, (4 << 32) | 3, 10, 4]),
            ev(5, 50_000_130, 6, 6, 117, 6,
               [2, 33, 5, 7, 19, 8, 21, 3, 9, 44, 10, (2 | (3 << 8) | (1 << 16))]),
            ev(6, 50_000_140, 12, 6, 5, 6, [2, 1, 1, 1, 3]),
            ev(7, 50_000_150, 6, 3, 118, 2, [88, 4, 3, 9, 44]),
            ev(8, 50_000_160, 6, 3, 112, 0,
               [2, 33, 5, 7, 19, 44, 555, 4, 9, 1, 77, 0]),
            ev(9, 50_000_180, 6, 4, 114, 0, [10, 4, 1000, 1]),
            # Candidate observation/readiness, exact target preflight, and feedback outcome.
            ev(10, 100, 6, 12, 122, 2, [8, 21, 3, 4, 77, 9, 1, 2, 1, 4, 1, 3]),
            ev(11, 50_000_130, 6, 6, 120, 3, [8, 21, 3, 4, 77, 2, 33, 5, 44, 9, 3, 0]),
            ev(12, 50_000_170, 6, 4, 0, 0,
               [44, 7, 50_000_160, 0, 0, 0, 0, 0, 0, 1, 1, 1]),
            ev(22, 50_000_165, 6, 3, 110, 0,
               [2, 33, 5, 8, 21, 3, 77, 3, 9, 0, 44, 2]),
            # Request 11: signalled callback, marked stale, plus a second candidate generation.
            ev(13, 60_000_000, 6, 1, 115, 0, [11, 4, 55]),
            ev(14, 60_000_001, 6, 6, 113, 1, [11, 1, 1, 1, 10, 50_000_000, 4]),
            ev(15, 60_000_002, 6, 5, 114, 1, [11, 4, 1001, 0]),
            ev(16, 60_000_003, 6, 10, 116, 1, [11, 4, 1]),
            ev(17, 60_000_004, 6, 12, 122, 2, [8, 21, 4, 4, 78, 9, 1, 2, 1, 4, 1, 3]),
            ev(18, 60_000_005, 6, 6, 117, 2,
               [2, 34, 5, 7, 20, 8, 21, 4, 9, 45, 11, (2 | (3 << 8) | (1 << 16))]),
            # Request 12: same callback receives repeated deferrals and no WSI attempt.
            ev(19, 70_000_000, 6, 1, 115, 0, [12, 4, 56]),
            ev(20, 70_000_001, 6, 6, 117, 6,
               [2, 35, 5, 7, 21, 8, 21, 5, 9, 46, 12, (2 | (3 << 8) | (1 << 16))]),
            ev(21, 70_000_002, 6, 6, 117, 6,
               [2, 35, 5, 7, 21, 8, 21, 5, 9, 46, 12, (2 | (3 << 8) | (1 << 16))]),
        ]
        callback_rows = build_wayland_callback_commit_liveness(events)
        self.assertEqual([row["callback_request_id"] for row in callback_rows], [10, 11, 12])
        first = callback_rows[0]
        self.assertEqual(first["timeout_count"], 1)
        self.assertEqual(first["completion_outcome"], "COMPLETED")
        self.assertEqual(first["candidate_defer_count"], 1)
        self.assertEqual(first["native_wsi_attempt_count"], 1)
        self.assertEqual(first["wsi_surface_commit_correlations"], "88")
        self.assertEqual(first["direct_commit_ids_temporal"], "")
        self.assertEqual(first["recipe_wait_codes_temporal_only"], "6")
        self.assertTrue(first["owner_returned_after_timeout_then_candidate_progress"])
        self.assertEqual(first["cycle_classification"], "TIMEOUT_ONLY_PROGRESS")
        self.assertEqual(callback_rows[1]["completion_outcome"], "STALE")
        self.assertEqual(callback_rows[1]["signalled_wait_count"], 1)
        self.assertEqual(callback_rows[2]["candidate_defer_count"], 2)
        self.assertEqual(callback_rows[2]["cycle_classification"], "INSUFFICIENT_EVIDENCE")

        candidate_rows = build_first_presentation_liveness(events)
        self.assertEqual(len(candidate_rows), 3)
        self.assertEqual(candidate_rows[0]["candidate_target_generation"], 3)
        self.assertEqual(candidate_rows[0]["terminal_outcome"], "PRESENTED")
        self.assertEqual(candidate_rows[0]["surface_commit_correlation_ids"], "88")
        self.assertEqual(candidate_rows[0]["exact_target_gate_results"], "3")
        self.assertEqual(candidate_rows[1]["candidate_target_generation"], 4)
        self.assertEqual(candidate_rows[1]["terminal_outcome"], "NO_MATCHED_NATIVE_WSI_ISSUE")
        self.assertEqual(candidate_rows[1]["cycle_classification"], "INSUFFICIENT_EVIDENCE")
        self.assertEqual(candidate_rows[2]["candidate_target_generation"], 5)
        self.assertEqual(candidate_rows[2]["defer_count"], 2)

    def test_wayland_frame_callback_wait_joins_request_wakeup_and_present_progress(self):
        events = [
            {"seq": 1, "mono_ns": 100, "component": 6, "event": 1, "reason": 115,
             "result": 0, "facts": [9] + [0] * 11},
            {"seq": 2, "mono_ns": 200, "component": 6, "event": 6, "reason": 113,
             "result": 0, "facts": [9, 1, 0, 1, 50_000_000, 50_000_000] + [0] * 6},
            {"seq": 3, "mono_ns": 210, "component": 6, "event": 3, "reason": 100,
             "result": 0, "facts": [0] * 12},
            {"seq": 4, "mono_ns": 220, "component": 6, "event": 4, "reason": 114,
             "result": 0, "facts": [9] + [0] * 11},
        ]
        rows = build_wayland_frame_callback_timeline(events)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["wait_outcome"], "TIMEOUT")
        self.assertEqual(rows[0]["callback_request_event_seq"], 1)
        self.assertEqual(rows[0]["callback_done_event_seq"], 4)
        self.assertEqual(rows[0]["request_to_done_ns"], 120)
        self.assertEqual(rows[0]["native_present_calls_between_request_and_done"], 1)
        self.assertEqual(rows[0]["commit_identity"], "NOT_EXPOSED_BY_WAYLAND_VULKAN_WSI")

    def test_native_present_attempts_join_exact_image_feedback_and_overlap(self):
        def event(seq, ns, component, operation, reason, result, facts):
            return {"seq": seq, "mono_ns": ns, "component": component, "event": operation,
                    "reason": reason, "result": result, "facts": facts}

        def attempt(sequence, feedback_id, serial, ns):
            facts = [2, sequence, 3, 7, sequence + 100, feedback_id, serial,
                     11, 13, sequence % 4, 17 + sequence,
                     0x100000000 | 0x1000000000 | (0x00000000 & 0xffffffff)]
            return event(serial, ns, 6, 3, 112, 0, facts)

        events = [
            event(90, 950, 16, 14, 243, 0,
                  [2, 10, 3, 7, 110, 4, 1, 500, 1, 0, 0, 0]),
            attempt(10, 51, 100, 1000),
            attempt(11, 52, 101, 1100),
            event(102, 1200, 6, 4, 0, 0,
                  [51, 900, 1190, 1_100_000_000, 8_333_000, 0, 7, 4, 3, 1, 1, 1]),
            event(103, 1300, 6, 4, 0, 1,
                  [52, 901, 1290, 0, 0, 0, 0, 7, 0, 1, 1, 1]),
        ]
        rows = build_native_present_attempts(events)
        self.assertEqual(len(rows), 2)
        first, second = rows
        self.assertEqual((first["source_epoch"], first["source_sequence"],
                          first["timeline_generation"], first["feedback_id"],
                          first["vulkan_present_serial"], first["image_index"],
                          first["image_generation"]), (2, 10, 3, 51, 100, 2, 27))
        self.assertTrue(first["later_attempt_before_feedback"])
        self.assertEqual(first["feedback_outcome"], "PRESENTED")
        self.assertEqual(first["frame_callback_wait_event_seq"], 90)
        self.assertEqual(first["surface_commit_identity"], "NOT_EXPOSED_BY_VULKAN_WSI")
        self.assertFalse(second["later_attempt_before_feedback"])
        self.assertEqual(second["feedback_outcome"], "DISCARDED")

    def test_render_manager_owner_iteration_joins_scheduler_clock_and_queue_snapshot(self):
        def event(seq, ns, operation, reason, result, facts):
            return {"seq": seq, "mono_ns": ns, "component": 1, "event": operation,
                    "reason": reason, "result": result, "facts": facts}

        pts = struct.unpack("<Q", struct.pack("<d", 4_200_000.0))[0]
        media = struct.unpack("<Q", struct.pack("<d", 4_180_000.0))[0]
        speed = struct.unpack("<Q", struct.pack("<d", 1.0))[0]
        decision = event(10, 1000, 2, 10, 1,
                         [2, 22, 4, 3, 8, pts, media, speed, 16683, 0, 9, 1])
        owner = event(11, 1_100_000, 14, 11, 4,
                      [44, 850_000, 2, 22, 4, 2, 2, 23, 4, pts, 3, 0x0000000200000001])
        rows = build_render_manager_owner_iterations([decision, owner])
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual(row["duration_ns"], 850_000)
        self.assertEqual(row["current_source"], "2:22:4")
        self.assertEqual(row["queued_front_source"], "2:23:4")
        self.assertAlmostEqual(row["queued_front_pts"], 4_200_000.0)
        self.assertEqual(row["last_current_decision_type"], "PRESENT")
        self.assertEqual(row["last_current_decision_reason"], "DUE")
        self.assertAlmostEqual(row["decision_media_time"], 4_180_000.0)
        self.assertEqual((row["free_slot_count"], row["retiring_slot_count"]), (1, 2))

    def test_cadence_breakdown_keeps_gpu_and_host_clocks_separate(self):
        frames = [
            {"source_epoch": 1, "source_sequence": 10, "timeline_generation": 2,
             "scheduler_current_ns": 100, "video_t_ready_ns": 110,
             "composition_submit_ns": 120, "pq_output_submit_ns": 130},
            {"source_epoch": 1, "source_sequence": 11, "timeline_generation": 2,
             "scheduler_current_ns": 200},
        ]
        commands = [{"stage": "VIDEO_GUI_COMPOSITION", "source_epoch": 1,
                     "source_sequence": 10, "timeline_generation": 2,
                     "ticket_authority_generation": 7, "ticket_identity": 88,
                     "command_instance": 501, "first_host_poll_ns": 150,
                     "first_pending_poll_ns": 151, "observed_complete_ns": 160}]
        gpu = [{"command_instance": 501, "query_result": 0, "timestamp_start": 900,
                "timestamp_end": 930, "gpu_command_duration_ns": 30,
                "queue_handle": 4, "queue_family": 2, "queue_index": 0}]
        gaps = [{"source_epoch": 1, "source_sequence": 10, "timeline": 2,
                 "eligibility_known_ns": 140, "owner_action_ns": 160,
                 "owner_action_result": "ELIGIBLE"}]
        rows = build_cadence_timing_breakdown(frames, commands, gpu, gaps)
        first = rows[0]
        self.assertEqual(first["next_current_ns"], 200)
        self.assertEqual(first["margin_after_composition_submit_ns"], 80)
        self.assertEqual(first["ticket_authority"], 7)
        self.assertEqual(first["ticket"], 88)
        self.assertEqual(first["composition_gpu_start_ticks"], 900)
        self.assertEqual(first["composition_gpu_first_pending_poll_ns"], 151)
        self.assertEqual(first["eligibility_to_owner_action_ns"], 20)
        self.assertEqual(first["margin_after_owner_action_ns"], 40)
        self.assertEqual(first["gpu_clock_calibration"], "UNAVAILABLE_IN_CAPTURE")
        self.assertEqual(first["composition_gpu_timestamp_status"], "RAW_QUEUE_DOMAIN_ONLY")

    def test_cadence_deadline_is_next_current_in_same_epoch_and_timeline(self):
        frames = [
            {"source_epoch": 1, "source_sequence": 10, "timeline_generation": 2,
             "scheduler_current_ns": 100, "composition_complete_ns": 200},
            {"source_epoch": 1, "source_sequence": 11, "timeline_generation": 2,
             "scheduler_current_ns": 200},
            # A seek/timeline replacement is not the previous source's deadline.
            {"source_epoch": 1, "source_sequence": 12, "timeline_generation": 3,
             "scheduler_current_ns": 300},
            # Nor may a new recorder source epoch supply a deadline.
            {"source_epoch": 2, "source_sequence": 1, "timeline_generation": 3,
             "scheduler_current_ns": 400},
        ]
        rows = build_cadence_timing_breakdown(frames, [], [], [])
        by_source = {(row["source_epoch"], row["source_sequence"],
                      row["timeline_generation"]): row for row in rows}

        first = by_source[(1, 10, 2)]
        self.assertEqual(first["next_current_ns"], 200)
        self.assertEqual(first["first_deadline_crossing_stage"],
                         "composition_complete_ns")  # equality is already late
        self.assertEqual(first["first_causal_boundary"],
                         "FIRST_OBSERVED_DEADLINE_CROSSING")
        self.assertEqual(by_source[(1, 11, 2)]["next_current_ns"], "")
        self.assertEqual(by_source[(1, 12, 3)]["next_current_ns"], "")
        self.assertEqual(by_source[(2, 1, 3)]["next_current_ns"], "")

    def test_shutdown_owner_admission_csv_retains_each_exact_snapshot_event(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            events = [{"seq": 1, "mono_ns": 10, "thread": 4, "component": 20,
                       "event": 5, "result": 20, "reason": 1,
                       "facts": [1, 1, 1, 0, 1, 2, 0, 0, 1, 1, 0, 0]},
                      {"seq": 2, "mono_ns": 11, "thread": 4, "component": 20,
                       "event": 12, "result": 1, "reason": 7,
                       "facts": [123, 0, 55, 0, 1, 1, 3] + [0] * 5},
                      {"seq": 3, "mono_ns": 12, "thread": 4, "component": 20,
                       "event": 12, "result": 0, "reason": 6,
                       "facts": [77, 9, 0, 1, 2, 3, 1, 9901] + [0] * 4},
                      {"seq": 4, "mono_ns": 13, "thread": 4, "component": 20,
                       "event": 5, "result": 8, "reason": 8,
                       "facts": [77, 4, 9, 9901, 8801, 5, 1, 1, 0, 1, 3, 11]}]
            trace.write_text(json.dumps({"schema": 1, "session": 1, "capacity": 4,
                                         "recorded": 4, "attempted": 4, "dropped": 0}) + "\n" +
                             "\n".join(json.dumps(event) for event in events) + "\n",
                             encoding="utf-8")
            analyze(trace, root / "out")
            with (root / "out" / "shutdown_owner_admission.csv").open(
                    encoding="utf-8") as stream:
                rows = list(csv.DictReader(stream))
            self.assertEqual(len(rows), 4)
            self.assertEqual(rows[0]["blocker_mask"], "20")
            self.assertEqual(rows[1]["request_id"], "55")
            self.assertEqual(rows[1]["owner_id"], "123")
            self.assertEqual(rows[1]["state"], "RUNNING")
            self.assertEqual(rows[1]["request_purpose"], "IMAGE_DESCRIPTION_RETIREMENT")
            self.assertEqual(rows[1]["progression_route_exists"], "1")
            self.assertEqual(rows[2]["owner_instance_id"], "9901")
            self.assertEqual(rows[2]["resource_id"], "9")
            self.assertEqual(rows[2]["retirement_reject_reason"],
                             "GUI_BACKEND_COMPLETION_PENDING")
            self.assertEqual(rows[2]["related_retirement_event_seqs"], "4")
            self.assertEqual(rows[3]["owner_instance_id"], "9901")
            self.assertEqual(rows[3]["retirement_completion_attempted"], "1")
            self.assertEqual(rows[3]["retirement_completion_result"], "STALE")
            self.assertEqual(rows[3]["retirement_reject_reason"],
                             "COMPLETION_STATUS_REJECTED")
            self.assertEqual(rows[3]["related_retirement_event_seqs"], "3")
            self.assertEqual((rows[3]["source_epoch"], rows[3]["source_sequence"],
                              rows[3]["timeline_generation"]), ("1", "2", "3"))

    def test_completion_poll_transition_is_exact_command_bound_and_not_proximity_joined(self):
        source = [1, 10, 2]
        events = [
            {"seq": 1, "mono_ns": 100, "component": 13, "event": 12, "reason": 3,
             "result": 0, "facts": source + [7, 88, 99, 501, 4, 5, 6, 7, 8]},
            {"seq": 2, "mono_ns": 110, "component": 4, "event": 3, "reason": 0,
             "result": 0, "facts": [501, 9, 3, 8, 1, 2] + [0] * 6},
            {"seq": 3, "mono_ns": 120, "component": 17, "event": 6, "reason": 11,
             "result": 1, "facts": [501, 99, 0, 9, 3, 6, 1, 2, 0]},
            {"seq": 4, "mono_ns": 121, "component": 17, "event": 6, "reason": 12,
             "result": 1, "facts": [501, 99, 0, 9, 3, 6, 1, 2, 0]},
            # This is the one first-pending transition marker, not a count of all Poll calls.
            {"seq": 5, "mono_ns": 130, "component": 4, "event": 6, "reason": 2,
             "result": 1, "facts": [501, 9, 3, 99, 0, 8, 1, 2] + [0] * 4},
            {"seq": 6, "mono_ns": 140, "component": 4, "event": 4, "reason": 1,
             "result": 0, "facts": [501, 9, 3, 99, 4, 8] + [0] * 6},
            {"seq": 7, "mono_ns": 140, "component": 17, "event": 4, "reason": 13,
             "result": 1, "facts": [501, 99, 0, 0, 8, 3, 2, 115, 121, 130, 10,
                                     (2 << 32)]},
        ]
        rows, _ = build_gpu_command_timing(events)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["first_host_poll_ns"], 115)
        self.assertEqual(rows[0]["first_pending_poll_ns"], 121)
        self.assertEqual(rows[0]["observed_complete_ns"], 140)
        self.assertTrue(rows[0]["token_matches_completion"])
        self.assertEqual(rows[0]["poll_attempt_count"], 3)
        self.assertEqual(rows[0]["pending_poll_result_count"], 2)
        self.assertEqual(rows[0]["maximum_poll_interval_ns"], 10)
        self.assertEqual(rows[0]["last_pending_poll_ns"], 130)

    def test_completed_on_first_poll_allows_absent_pending_timestamp(self):
        # Mirrors the latest flight's first-poll-COMPLETE commands: the bounded summary
        # represents the never-observed PENDING timestamp as zero, which the join converts
        # to the CSV empty sentinel. It must not be subtracted from a host timestamp.
        source = [2, 1170, 3]
        events = [
            {"seq": 1, "mono_ns": 100, "component": 13, "event": 12, "reason": 3,
             "result": 0, "facts": source + [8, 91, 44, 700, 4, 5, 6, 7, 8]},
            {"seq": 2, "mono_ns": 110, "component": 4, "event": 3, "reason": 0,
             "result": 0, "facts": [700, 9, 3, 8, 1, 2] + [0] * 6},
            {"seq": 3, "mono_ns": 120, "component": 4, "event": 4, "reason": 1,
             "result": 0, "facts": [700, 44, 1, 44, 5, 8] + [0] * 6},
            {"seq": 4, "mono_ns": 120, "component": 17, "event": 4, "reason": 13,
             "result": 0, "facts": [700, 44, 0, 0, 8, 1, 0, 105, 0, 0, 0,
                                     (2 << 32)]},
        ]
        rows, _ = build_gpu_command_timing(events)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["first_host_poll_ns"], 105)
        self.assertEqual(rows[0]["pending_poll_result_count"], 0)
        self.assertEqual(rows[0]["last_pending_poll_ns"], "")
        self.assertEqual(rows[0]["submit_to_observed_completion_ns"], 10)
        self.assertEqual(rows[0]["last_pending_to_observed_completion_ns"], "")

    def test_gpu_command_timing_rejects_text_in_timestamp_field(self):
        source = [2, 1170, 3]
        events = [
            {"seq": 1, "mono_ns": 100, "component": 13, "event": 12, "reason": 3,
             "result": 0, "facts": source + [8, 91, 44, 700, 4, 5, 6, 7, 8]},
            {"seq": 2, "mono_ns": "not-a-timestamp", "component": 4, "event": 3,
             "reason": 0, "result": 0, "facts": [700, 9, 3, 8, 1, 2] + [0] * 6},
        ]
        with self.assertRaisesRegex(ValueError, "invalid submit_ns timestamp"):
            build_gpu_command_timing(events)

    def test_libplacebo_submit_dependencies_join_explicit_execution_binding(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            events = [
                {"seq": 1, "mono_ns": 10, "thread": 8, "component": 18, "event": 3,
                 "result": 0, "reason": 5,
                 "facts": [77, 1, 4, 1752, 3, 19, 71, 2, 8, 6, 12, 9]},
                {"seq": 2, "mono_ns": 11, "thread": 8, "component": 18, "event": 3,
                 "result": 0, "reason": 6, "facts": [77, 1, 22, 33]},
                {"seq": 3, "mono_ns": 12, "thread": 8, "component": 18, "event": 3,
                 "result": 65532, "reason": 1,
                 "facts": [77, 9, 0xAA, 3, 0, 1, 2, 1, 1, 1, 1, 11]},
                {"seq": 4, "mono_ns": 13, "thread": 8, "component": 18, "event": 3,
                 "result": 0, "reason": 8, "facts": [77, 1, 0xCC]},
                {"seq": 5, "mono_ns": 14, "thread": 8, "component": 18, "event": 3,
                 "result": 0, "reason": 4, "facts": [77, 1, 0, 0, 0xDD]},
                {"seq": 6, "mono_ns": 15, "thread": 8, "component": 18, "event": 3,
                 "result": 0, "reason": 2,
                 "facts": [77, 1, 0, 0, 0xBB, 41, 0x100, 0, 1]},
                {"seq": 7, "mono_ns": 16, "thread": 8, "component": 18, "event": 3,
                 "result": 0, "reason": 3,
                 "facts": [77, 1, 0, 0, 0xBC, 43, 0x200, 0, 1]},
                {"seq": 8, "mono_ns": 17, "thread": 8, "component": 18, "event": 3,
                 "result": 0, "reason": 10, "facts": [77, 1, 0xFFFFFFFC]},
            ]
            trace.write_text(json.dumps({"schema": 1, "session": 9, "capacity": 7,
                                         "recorded": len(events), "attempted": len(events),
                                         "dropped": 0}) + "\n" +
                             "\n".join(json.dumps(event) for event in events) + "\n",
                             encoding="utf-8")
            analyze(trace, root / "out")
            with (root / "out" / "vulkan_submission_dependencies.csv").open(
                    encoding="utf-8") as stream:
                rows = list(csv.DictReader(stream))
            submission = next(row for row in rows if row["record_type"] == "libplacebo_submission")
            self.assertEqual((submission["execution_id"], submission["queue_sequence"],
                              submission["queue_family"], submission["queue_index"],
                              submission["submit_api"], submission["host_submit_begin_ns"]),
                             ("77", "1", "3", "0", "2", "11"))
            self.assertEqual((submission["source_epoch"], submission["source_sequence"],
                              submission["timeline"], submission["ticket_authority"],
                              submission["ticket"]), ("4", "1752", "3", "19", "71"))
            self.assertEqual((submission["source_slot"], submission["slot_generation"],
                              submission["target_generation"], submission["work_generation"]),
                             ("2", "8", "22", "33"))
            self.assertEqual(submission["fence"], str(0xCC))
            self.assertEqual(submission["vk_result"], "-4")
            wait = next(row for row in rows if row["record_type"] == "libplacebo_wait")
            self.assertEqual((wait["semaphore"], wait["semaphore_value"], wait["stage_mask"]),
                             (str(0xBB), "41", str(0x100)))
            command = next(row for row in rows if row["record_type"] == "libplacebo_command")
            self.assertEqual(command["command_buffer"], str(0xDD))

    @staticmethod
    def _physical_events(source=(2, 7, 3), feedback_id=100, presented_ns=1_002_000_000,
                         arrival_ns=1_004_000_000, refresh_ns=6_947_000,
                         sequence=500, flags=1, clock_id=1, recorder_clock_id=1,
                         valid=True, clock_known=True):
        def bits(value):
            return struct.unpack("<Q", struct.pack("<d", value))[0]

        return [
            {"seq": 1, "mono_ns": 1_000_000_000, "component": 1, "event": 2,
             "result": 1, "reason": 10,
             "facts": list(source) + [2, 11, bits(101_001_000.0), bits(101_000_000.0), bits(1.0),
                                       bits(.0167), 0, 9, 0]},
            {"seq": 2, "mono_ns": 1_000_100_000, "component": 5, "event": 4,
             "result": 0, "reason": 1,
             "facts": list(source) + [721, 1, 3, 90, 7, 7, 88, 44, 1234]},
            {"seq": 3, "mono_ns": 1_001_200_000, "component": 11, "event": 2,
             "result": 0, "reason": 208,
             "facts": list(source) + [9, 1, 4, 721, 3, 90, 7, 88, feedback_id]},
            {"seq": 4, "mono_ns": 1_001_500_000, "component": 6, "event": 3,
             "result": 0, "reason": 110,
             "facts": list(source) + [90, 7, 721, 2, *source, feedback_id, 1]},
            {"seq": 5, "mono_ns": arrival_ns, "component": 6, "event": 4,
             "result": 0, "reason": 0,
             "facts": [feedback_id, 55, arrival_ns, presented_ns if valid else 0,
                       refresh_ns if valid else 0, sequence if valid else 0, flags,
                       clock_id, int(valid), 1, recorder_clock_id, int(clock_known)]},
            # The later owner-thread consumption has no callback schema and must not replace it.
            {"seq": 6, "mono_ns": arrival_ns + 3_000_000, "component": 6, "event": 4,
             "result": 0, "reason": 0, "facts": [feedback_id, 55, 0, 0, 0, 0, 0, 0]},
        ]

    def test_physical_presentation_exact_join_preserves_protocol_and_arrival(self):
        rows, summary = build_physical_presentation(self._physical_events())
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual(row["native_attempt_id"], 4)
        self.assertEqual((row["source_epoch"], row["source_sequence"],
                          row["timeline_generation"]), (2, 7, 3))
        self.assertEqual((row["ticket_authority_generation"], row["ticket_identity"]), (7, 88))
        self.assertEqual((row["output_slot"], row["slot_generation"],
                          row["target_generation"]), (1, 4, 721))
        self.assertEqual(row["compositor_presented_ns"], 1_002_000_000)
        self.assertEqual(row["callback_arrival_mono_ns"], 1_004_000_000)
        self.assertEqual(row["callback_delivery_delay_ns"], 2_000_000)
        self.assertEqual(row["refresh_interval_ns"], 6_947_000)
        self.assertEqual(row["compositor_sequence"], 500)
        self.assertEqual(row["presentation_flags"], 1)
        self.assertEqual(row["physical_presentation_phase_ns"], 1_000_000)
        self.assertEqual(summary["clock_comparable_presented"], 1)

    def test_physical_output_identity_join_survives_selection_feedback_dedup(self):
        events = self._physical_events()
        # The output-selection record is keyed to an earlier owner opportunity, while
        # the eventual native attempt has its own feedback ID. Exact source and target
        # generation still identify the same immutable output without temporal matching.
        events[2]["facts"][11] = 99
        rows, _ = build_physical_presentation(events)
        self.assertEqual(len(rows), 1)
        self.assertEqual((rows[0]["output_slot"], rows[0]["slot_generation"],
                          rows[0]["target_generation"]), (1, 4, 721))
        self.assertTrue(rows[0]["selected_output_source_matches"])

    def test_physical_output_identity_join_rejects_ambiguous_source_generation(self):
        events = self._physical_events()
        conflicting = dict(events[2], seq=7, facts=list(events[2]["facts"]))
        conflicting["facts"][4] = 2  # another slot claims the same source/target generation
        conflicting["facts"][11] = 101
        events.append(conflicting)
        events[2]["facts"][11] = 99
        rows, _ = build_physical_presentation(events)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["output_slot"], "")
        self.assertEqual(rows[0]["selected_output_source_matches"], "")

    def test_physical_feedback_duplicate_stale_id_and_clock_mismatch_fail_closed(self):
        events = self._physical_events()
        duplicate = dict(events[4], seq=7, mono_ns=1_005_000_000)
        events.append(duplicate)
        stale = dict(events[4], seq=8, facts=[999] + events[4]["facts"][1:])
        events.append(stale)
        # A separate exact submission whose compositor clock is not comparable.
        events.extend(self._physical_events((2, 8, 3), 101, clock_id=2)[1:])
        rows, summary = build_physical_presentation(events)
        by_id = {row["feedback_id"]: row for row in rows}
        self.assertEqual(set(by_id), {100, 101})
        self.assertEqual(summary["duplicate_feedback_ids"], 1)
        self.assertEqual(summary["feedback_without_exact_native_attempt"], 1)
        self.assertTrue(by_id[100]["clock_comparable"])
        self.assertFalse(by_id[101]["clock_comparable"])
        self.assertEqual(by_id[101]["physical_presentation_phase_ns"], "")

    def test_physical_presentation_missing_timestamp_and_sequence_wrap(self):
        first = self._physical_events((2, 20, 3), 200, sequence=(1 << 64) - 2)
        second = self._physical_events((2, 21, 3), 201, presented_ns=1_035_000_000,
                                       arrival_ns=1_036_000_000, sequence=0)
        missing = self._physical_events((2, 22, 3), 202, valid=False)
        rows, summary = build_physical_presentation(first + second + missing)
        row_map = {row["feedback_id"]: row for row in rows}
        self.assertEqual(row_map[202]["compositor_presented_ns"], "")
        self.assertEqual(row_map[202]["refresh_interval_ns"], "")
        self.assertEqual(row_map[202]["physical_presentation_phase_ns"], "")
        self.assertEqual(summary["refresh_count_spacing"]["p50"], 2)
        self.assertEqual(summary["refresh_count_spacing_histogram"]["2"], 1)

    def test_physical_presentation_selected_interval_uses_current_time(self):
        events = self._physical_events((2, 30, 3), 300)
        rows, summary = build_physical_presentation(events, 999_000_000, 1_001_000_000)
        self.assertEqual(len(rows), 1)
        self.assertEqual(summary["selection_window_mono_ns"],
                         {"start_inclusive": 999_000_000, "end_exclusive": 1_001_000_000})
        rows, _ = build_physical_presentation(events, 1_001_000_000, None)
        self.assertEqual(rows, [])

    def test_physical_phase_with_unknown_protocol_clock_is_not_inferred(self):
        rows, summary = build_physical_presentation(
            self._physical_events(clock_id=1, recorder_clock_id=1, clock_known=False))
        self.assertFalse(rows[0]["clock_comparable"])
        self.assertEqual(rows[0]["compositor_presented_ns"], 1_002_000_000)
        self.assertEqual(rows[0]["physical_presentation_phase_ns"], "")
        self.assertEqual(summary["clock_comparable_presented"], 0)

    def test_discarded_feedback_keeps_arrival_but_has_no_physical_time(self):
        events = self._physical_events(valid=False)
        events[4]["result"] = 1
        rows, summary = build_physical_presentation(events)
        self.assertEqual(rows[0]["feedback_result"], "DISCARDED")
        self.assertEqual(rows[0]["callback_arrival_mono_ns"], 1_004_000_000)
        self.assertEqual(rows[0]["compositor_presented_ns"], "")
        self.assertEqual(rows[0]["refresh_interval_ns"], "")
        self.assertEqual(summary["discarded_feedback_count"], 1)

    def test_current_t_reconciliation_preserves_each_opportunity_and_exact_result(self):
        source = [2, 17, 4]
        other_guard_mask = ((1 << 28) - 1) & ~1
        events = [
            {"seq": 1, "mono_ns": 10, "thread": 9, "component": 16, "event": 12,
             "result": 7, "reason": 244,
             "facts": source + [5, 88, 2, 18, 4, 5, 89, (1 | (3 << 8)), 1 | (1 << 1) |
                                (1 << 3) | (1 << 7) | (1 << 8)]},
            {"seq": 2, "mono_ns": 11, "thread": 9, "component": 16, "event": 12,
             "result": 0, "reason": 240,
             "facts": source + [5, 88, other_guard_mask, 0, 0, 4, 1, 3, 0, 0]},
            {"seq": 3, "mono_ns": 20, "thread": 9, "component": 16, "event": 12,
             "result": 6, "reason": 244,
             "facts": source + [5, 88, 0, 0, 0, 0, 0, 0xff,
                                (1 << 5) | (1 << 10)]},
            {"seq": 4, "mono_ns": 21, "thread": 9, "component": 16, "event": 12,
             "result": 0, "reason": 240,
             "facts": source + [5, 88, other_guard_mask, 0, 0, 4, 1, 3, 0, 0]},
            {"seq": 5, "mono_ns": 30, "thread": 9, "component": 16, "event": 12,
             "result": 6, "reason": 244,
             "facts": source + [5, 88, 0, 0, 0, 0, 0, 0xff,
                                (1 << 5) | (1 << 10)]},
            {"seq": 6, "mono_ns": 31, "thread": 9, "component": 16, "event": 12,
             "result": 1, "reason": 240,
             "facts": source + [5, 88, other_guard_mask | 1, 0, 0, 4, 1, 3, 0, 0]},
        ]
        rows = build_current_t_reconciliation(events)
        self.assertEqual(len(rows), 3)  # repeated identical source is not deduplicated
        self.assertEqual(rows[0]["producer_source"], "2:18:4")
        self.assertEqual(rows[0]["reconcile_status"], "PENDING")
        self.assertEqual(rows[0]["pending_count"], 3)
        self.assertEqual(rows[0]["classification"], "C_GENUINELY_PENDING")
        self.assertEqual(rows[0]["other_continuation_guards_pass"], 1)
        self.assertEqual(rows[1]["reconcile_status"], "NOT_ATTEMPTED")
        self.assertEqual(rows[1]["exact_t_before"], 1)
        self.assertEqual(rows[1]["classification"],
                         "B_SYNCHRONOUS_T_BUT_CONTINUATION_NOT_ADMITTED")
        self.assertEqual(rows[2]["current_t_ready_for_continuation"], 1)
        self.assertEqual(rows[2]["continuation_admitted"], 1)
        self.assertEqual(rows[2]["classification"], "B_EXACT_T_CONTINUATION_ADMITTED")

    def test_video_diagnostic_mode_and_conversion_lineage_are_explicit(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            events = [
                {"seq": 1, "mono_ns": 10, "thread": 1, "component": 16,
                 "event": 12, "result": 2, "reason": 0,
                 "facts": [7, 9, 1] + [0] * 9},
                {"seq": 2, "mono_ns": 20, "thread": 1, "component": 16,
                 "event": 12, "result": 2, "reason": 1,
                 "facts": [2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 0]},
                {"seq": 3, "mono_ns": 30, "thread": 1, "component": 13,
                 "event": 3, "result": 0, "reason": 3,
                 "facts": [2, 3, 4, 9, 0, 1, 11, 0, 0, 7, 8, 10]},
                {"seq": 4, "mono_ns": 40, "thread": 1, "component": 16,
                 "event": 12, "result": 1, "reason": 2,
                 "facts": [7, 9] + [0] * 10},
            ]
            trace.write_text(json.dumps({"schema": 1, "session": 9, "capacity": 8,
                                         "recorded": len(events), "dropped": 0}) + "\n" +
                             "\n".join(json.dumps(event) for event in events) + "\n",
                             encoding="utf-8")
            report = analyze(trace, root / "out")
            mode = report["video_diagnostic"]
            self.assertEqual(mode["modes_observed"], ["VIDEO_ONLY"])
            self.assertEqual(mode["source_ticket_count"], 1)
            self.assertEqual(mode["video_only_conversion_submissions"], 1)
            self.assertEqual(mode["video_only_direct_input_submissions"], 0)
            self.assertEqual(mode["video_only_video_gui_composition_violations"], 0)
            self.assertEqual(mode["gui_suppression_transition_count"], 1)
            with (root / "out" / mode["mode_lineage_csv"]).open(encoding="utf-8") as stream:
                rows = list(csv.DictReader(stream))
            self.assertEqual(rows[0]["event_kind"], "flight_mode_selection")
            self.assertEqual(rows[0]["mode"], "VIDEO_ONLY")
            self.assertEqual(rows[1]["source"], "2:3:4")

    def test_pq_pending_composition_reports_join_invocation_transitions(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            events = [
                {"seq": 1, "mono_ns": 100, "thread": 1, "component": 23,
                 "event": 12, "result": 2, "reason": 1,
                 "facts": [7, 55, 2, 1, 3, 1, 9, 12, 4, 88, 88, 0]},
                {"seq": 2, "mono_ns": 110, "thread": 1, "component": 23,
                 "event": 12, "result": 2, "reason": 2,
                 "facts": [7, 55, 2, 1, 2, 2, 88, 88, 0, 0, 1, 88]},
                {"seq": 3, "mono_ns": 120, "thread": 1, "component": 23,
                 "event": 12, "result": 5, "reason": 3,
                 "facts": [7, 55, 0, 0, 5, 1, 0, 0, 0, 0, 4, 6]},
                {"seq": 4, "mono_ns": 130, "thread": 1, "component": 23,
                 "event": 12, "result": 0, "reason": 14,
                 "facts": [7, 55, 1, 2, 3, 4, 2, 3, 4, 9, 10, 88]},
            ]
            trace.write_text("\n".join([
                json.dumps({"schema": 1, "session": 1, "capacity": 4,
                            "recorded": len(events), "dropped": 0}),
                *(json.dumps(event) for event in events),
            ]) + "\n", encoding="utf-8")
            analyze(trace, root / "out")
            with (root / "out" / "pq_pending_composition_reconcile.csv").open(
                    encoding="utf-8") as stream:
                rows = list(csv.DictReader(stream))
            self.assertEqual(len(rows), 1)
            self.assertEqual(rows[0]["invocation_id"], "7")
            self.assertEqual(rows[0]["opportunity_id"], "55")
            self.assertEqual(rows[0]["composition_reconcile_result"], "2")
            self.assertEqual(rows[0]["pq_execution_capacity"], "0")
            self.assertEqual(rows[0]["blocker"], "PUBLICATION_OCCUPIED")
            self.assertEqual(rows[0]["pending_source_identity"], "2:3:4")
            self.assertEqual(rows[0]["pending_work_ticket"], "9:10")
            self.assertEqual(rows[0]["pending_composition_target"], "1:2:3:4")
            self.assertEqual(rows[0]["pending_producer_token"], "88")
            with (root / "out" / "pq_pending_composition_chain.csv").open(
                    encoding="utf-8") as stream:
                chain = list(csv.DictReader(stream))
            self.assertEqual([row["ordinal"] for row in chain], ["1", "2", "3", "4"])
            self.assertEqual([row["transition"] for row in chain],
                             ["ENTRY", "COMPOSITION_RECONCILE", "EXECUTION_CAPACITY",
                              "PENDING_SOURCE_DETAILS"])

    def test_identity_and_chronological_merge(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            trace.write_text("\n".join([
                json.dumps({"schema": 1, "session": 44, "capacity": 4,
                            "recorded": 2, "dropped": 0}),
                json.dumps({"seq": 1, "mono_ns": 20, "thread": 2, "component": 6,
                            "event": 4, "result": 1, "reason": 0,
                            "facts": [9, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]}),
                json.dumps({"seq": 0, "mono_ns": 10, "thread": 1, "component": 1,
                            "event": 1, "result": 1, "reason": 0,
                            "facts": [9, 8, 0, 2, 3, 0, 0, 0, 0, 0, 0, 0]}),
            ]) + "\n", encoding="utf-8")
            header, events = read_trace(trace)
            self.assertEqual(header["session"], 44)
            self.assertEqual([event["seq"] for event in events], [0, 1])
            report = analyze(trace, root / "out")
            self.assertTrue(report["trace_complete"])
            self.assertEqual(report["gpu_exact_attribution"]["c2a_unresolved_timestamp_intervals"], 0)
            self.assertEqual(len(list((root / "out").glob("*.csv"))), 126)
            self.assertIn("applicability", (root / "out" / "gpu_exact_attribution_coverage.csv").read_text().splitlines()[0])
            self.assertTrue((root / "out" / "gpu_unresolved_command_instances.csv").exists())
            self.assertTrue((root / "out" / "gpu_execution_stage_summary.csv").exists())
            self.assertTrue((root / "out" / "gpu_execution_overlap.csv").exists())
            self.assertTrue((root / "out" / "gpu_typed_command_stages.csv").exists())
            self.assertTrue((root / "out" / "gpu_typed_stage_coverage.csv").exists())
            self.assertTrue((root / "out" / "gpu_typed_stage_timing_summary.csv").exists())
            self.assertEqual(report["queue_gap_analysis"]["csv"], "queue_gap_analysis.csv")
            self.assertEqual(report["shutdown_presentation_ownership"]["csv"],
                             "shutdown_presentation_ownership.csv")
            selected_report = analyze(trace, root / "out-selected",
                                      gui_timeline_iterations=[42])
            self.assertEqual([42], selected_report["gui_application_causality"]
                             ["selected_application_iterations"])
            selection = json.loads((root / "out-selected" /
                                    "gui_application_timeline_selection.json").read_text())
            self.assertEqual("EXPLICIT_ITERATIONS_AND_OR_REJECTION_REASON", selection["mode"])
            self.assertEqual([42], selection["selected_iterations"])
            for name in ("queue_gap_analysis.csv", "shutdown_presentation_ownership.csv",
                         "wayland_output_routing.csv",
                         "video_color_policy_decisions.csv",
                         "wayland_image_description_presentations.csv",
                         "vulkan_image_lifetimes.csv", "vulkan_target_lifecycle.csv",
                         "vulkan_resource_operations.csv", "owner_operation_attribution.csv",
                         "pq_pending_composition_reconcile.csv",
                         "pq_pending_composition_chain.csv",
                         "sdro_output_to_present_chain.csv",
                         "sdro_output_to_present_summary.csv",
                         "video_source_to_presentation.csv",
                         "video_composition_decisions.csv",
                         "video_output_provenance.csv",
                         "video_frame_input_resolution.csv",
                         "gui_only_pq_handoff.csv",
                         "gui_only_pq_readyoutput_to_present.csv",
                         "gui_only_pq_present_attempts.csv",
                         "cadence_timing_breakdown.csv", "shutdown_owner_admission.csv",
                         "gui_input_to_physical.csv", "gui_navigation_mutations.csv",
                         "gui_navigation_target_chain.csv",
                         "gui_navigation_snapshot_bindings.csv",
                         "gui_snapshot_presentation_correlations.csv",
                         "gui_dialog_to_active_window_propagation.csv",
                         "gui_window_manager_mark_dirty_propagation.csv",
                         "gui_inactive_dialog_contribution_summary.csv",
                         "gui_invalidation_latch_lifecycle.csv",
                         "gui_unrendered_gui_checks.csv",
                         "gui_composition_rejections.csv",
                         "application_wake_attribution.csv",
                         "producer_wait_decisions.csv", "application_output_waits.csv",
                         "application_output_wait_summary.csv",
                         "gui_application_iteration_timeline.csv",
                         "producer_target_ownership.csv", "producer_capacity_exhaustion.csv",
                         "owner_pacing.csv",
                         "gui_transaction_lifecycle.csv", "wayland_gui_presentation.csv",
                         "candidate_lifecycle.csv", "preparation_intent_lifecycle.csv",
                         "blocked_work.csv", "output_recipe_lifecycle.csv"):
                with (root / "out" / name).open(encoding="utf-8") as stream:
                    self.assertIsNotNone(next(csv.reader(stream)))

    def test_gui_progression_joins_application_iteration_without_inventing_content_identity(self):
        def event(seq, mono_ns, component, operation, reason, result, facts):
            return {"seq": seq, "mono_ns": mono_ns, "component": component,
                    "event": operation, "reason": reason, "result": result,
                    "facts": facts + [0] * (12 - len(facts))}

        events = [
            event(1, 100, 21, 13, 2, 0, [1001, 77, 0, 0]),
            event(2, 110, 21, 13, 7, 1, [1002, 77, 1, 0, 55]),
            event(3, 130, 21, 14, 2, 0, [1001, 77, 0, 0, 0, 0, 0, 0, 0, 0, 0, 30]),
            event(4, 140, 21, 13, 3, 0, [1003, 77, 0, 0]),
            event(5, 160, 21, 14, 3, 0, [1003, 77, 0, 0, 0, 0, 0, 0, 0, 0, 0, 20]),
            event(6, 170, 21, 13, 11, 0, [1004, 77, 88, 1]),
            event(7, 175, 21, 14, 11, 0, [1004, 77, 88, 1, 0, 0, 0, 0, 0, 0, 0, 5]),
            event(8, 165, 21, 1, 8, 1, [88, 0, 1, 165, 1, 103, 273, 0, 0, 4]),
            event(9, 176, 21, 5, 23, 1, [88, 77, 273, 82, 8, 0, 92, 1, 55, 12, 55, 13]),
            event(10, 100, 21, 5, 24, 1, [2000, 25, 500, 40]),
            event(11, 180, 21, 5, 25, 1,
                  [2001, 77, 88, 2, 1, 8, 0, 3, 9, 7001, 5]),
            event(12, 175, 21, 5, 26, 1,
                  [7001, 88, 77, 4, 55, 92, 1200, 3, 5, 50000, 0,
                   (16 << 32) | 2]),
            event(15, 185, 21, 5, 7, 1, [7004, 77, 1, 0, 0, 1, 1, 1, 0, 1]),
            event(13, 190, 21, 3, 27, 1,
                  [7002, 77, 7001, 88, 2, 1, 5, 8, 3, 4001, 71, 6]),
            event(14, 220, 21, 4, 28, 1,
                  [7003, 80, 2, 1, 5, 8, 3, 71, 6, 10, 2, 3]),
            event(16, 181, 13, 12, 313, 0,
                  [77, 2, 2, 5, 3, 1, 6, 3, 2, 1, 5, 8]),
        ]
        reports = build_gui_progression_reports(events, [])
        self.assertEqual(len(reports["owner_pacing"]), 3)
        self.assertEqual(reports["owner_pacing"][0]["application_iteration"], 77)
        self.assertEqual(reports["gui_input_to_physical"][0]["input_identity"], 88)
        input_row = reports["gui_input_to_physical"][0]
        self.assertEqual(input_row["key_scancode"], 103)
        self.assertEqual(input_row["key_symbol"], 273)
        self.assertEqual(input_row["action_ids"], "92")
        self.assertEqual(input_row["action_handled"], "1")
        self.assertEqual(input_row["window_before_after"], "55:55")
        self.assertEqual(input_row["focus_before_after"], "12:13")
        self.assertEqual(input_row["repeat_rate_cps"], 25)
        self.assertEqual(input_row["repeat_delay_ms"], 500)
        self.assertEqual(input_row["gui_content_generation"], 3)
        self.assertEqual(input_row["gui_render_eligibility"], 1)
        self.assertEqual(input_row["gui_content_target"], "2:1:8")
        self.assertEqual(input_row["repeat_ordinal"], 4)
        self.assertEqual(input_row["navigation_mutation_count"], 1)
        self.assertEqual(input_row["selection_before_after"], "3:5")
        self.assertEqual(input_row["move_calls"], "2")
        self.assertEqual(input_row["gui_content_navigation_mutation_identity"], 7001)
        self.assertEqual(input_row["gui_target_command_instance"], 4001)
        self.assertEqual(input_row["gui_target_completion_seq"], 14)
        chain = reports["gui_navigation_target_chain"][0]
        self.assertEqual(chain["target_identity"], "2:1:5:8")
        self.assertEqual(chain["completion_join"], "EXACT_SUBMISSION_AND_COMPLETION")
        self.assertEqual(chain["submission_join"], "EXACT_SUBMISSION")
        self.assertEqual(chain["composition_join"], "EXACT_GUI_TARGET_CONTENT")
        self.assertEqual(chain["composition_source_ticket"], "2:5:3;ticket=1:6")
        mutation = reports["gui_navigation_mutations"][0]
        self.assertEqual(mutation["mutation_identity"], 7001)
        self.assertEqual(mutation["selection_changed"], True)
        self.assertIn("NO_MATCHED_NATIVE_PRESENT",
                      reports["gui_input_to_physical"][0]["join_quality"])

    def test_gui_navigation_target_join_reports_pending_ambiguous_and_superseded(self):
        def event(seq, mono_ns, operation, reason, facts):
            return {"seq": seq, "mono_ns": mono_ns, "component": 21,
                    "event": operation, "reason": reason, "result": 1,
                    "facts": facts + [0] * (12 - len(facts))}

        # Slot 0 is valid. Semantic mutation 7001 is intentionally unrelated in magnitude to
        # content generation 3 and must join only through exact recorded identities.
        content = event(1, 10, 5, 25, [9001, 77, 88, 2, 0, 8, 2, 3, 9, 7001, 5])
        submit = event(2, 20, 3, 27, [9002, 77, 7001, 88, 2, 0, 5, 8, 3, 4001, 71, 6])
        pending = build_gui_progression_reports([content, submit], [])[
            "gui_navigation_target_chain"][0]
        self.assertEqual(pending["completion_join"], "SUBMISSION_PENDING")

        duplicate = event(3, 21, 3, 27, [9003, 77, 7001, 88, 2, 0, 5, 8, 3, 4002, 72, 6])
        ambiguous = build_gui_progression_reports([content, submit, duplicate], [])[
            "gui_navigation_target_chain"][0]
        self.assertEqual(ambiguous["completion_join"], "AMBIGUOUS_SUBMISSION")

        newer_content = event(4, 30, 5, 25, [9004, 78, 89, 2, 0, 8, 3, 4, 10, 7002, 5])
        superseded = build_gui_progression_reports([content, newer_content], [])[
            "gui_navigation_target_chain"][0]
        self.assertEqual(superseded["completion_join"],
                         "SUPERSEDED_BEFORE_TARGET_SUBMISSION")

        missing = event(5, 40, 5, 25, [9005, 78, 0, 2, 0, 8, 3, 4, 10, 0, 5])
        missing_row = build_gui_progression_reports([missing], [])[
            "gui_navigation_target_chain"][0]
        self.assertEqual(missing_row["completion_join"], "NO_MATCHING_TARGET_EVENT_RECORDED")
        self.assertEqual(missing_row["semantic_association"],
                         "SEMANTIC_LINK_NOT_RECORDED_ON_CONTENT_EVENT")

    def test_gui_navigation_snapshot_binding_joins_coalescing_and_exact_materialization(self):
        def event(seq, mono_ns, reason, facts):
            return {"seq": seq, "mono_ns": mono_ns, "component": 21,
                    "event": 12, "reason": reason, "result": 1,
                    "facts": facts + [0] * (12 - len(facts))}

        events = [
            event(1, 10, 26, [101, 11, 20, 1, 8, 5, 0, 4, 5]),
            event(2, 11, 26, [102, 12, 21, 2, 8, 5, 0, 5, 6]),
            event(3, 12, 26, [103, 13, 22, 3, 8, 5, 0, 6, 7]),
            # Exact submission has target identity and completion token; the provenance event
            # binds those identities to one immutable GUI transaction and the coalesced inputs.
            event(4, 20, 27, [500, 30, 103, 13, 1, 0, 4, 8, 4, 900, 77, 6]),
            event(5, 21, 35, [501, 5, 103, 13, 22, 101, 2, 1, 0, 4, 8, 77]),
            event(6, 30, 28, [502, 30, 1, 0, 4, 8, 5, 77, 6]),
            event(7, 31, 36, [503, 5, 103, 13, 22, 101, 2, 1, 0, 4, 8, 5]),
        ]
        report = build_gui_progression_reports(events, [])
        self.assertEqual(len(report["gui_navigation_snapshot_bindings"]), 1)
        row = report["gui_navigation_snapshot_bindings"][0]
        self.assertEqual(row["mutation_identity"], 103)
        self.assertEqual(row["input_identity"], 13)
        self.assertEqual(row["coalesced_mutation_identities"], "101;102;103")
        self.assertEqual(row["coalescing_join"], "EXACT_NAVIGATION_MUTATIONS")
        self.assertEqual(row["target_identity"], "1:0:4:8")
        self.assertEqual(row["submission_join"], "EXACT_TARGET_AND_TOKEN")
        self.assertEqual(row["completion_join"], "EXACT_COMPLETION")
        self.assertEqual(row["content_generation"], 5)
        self.assertEqual(row["materialization_join"], "EXACT_SUCCESSFUL_CONTENT")

        # No content-materialized event means the immutable snapshot did not establish a new
        # publishable GUI generation; the diagnostic join must not promote target completion.
        pending = build_gui_progression_reports(events[:-1], [])[
            "gui_navigation_snapshot_bindings"][0]
        self.assertEqual(pending["completion_join"], "EXACT_COMPLETION")
        self.assertEqual(pending["materialization_join"],
                         "NO_SUCCESSFUL_CONTENT_GENERATION_JOIN")

    def test_gui_target_with_zero_semantic_fields_still_joins_exact_target_lifecycle(self):
        def event(seq, mono_ns, operation, reason, facts):
            return {"seq": seq, "mono_ns": mono_ns, "component": 21,
                    "event": operation, "reason": reason, "result": 1,
                    "facts": facts + [0] * (12 - len(facts))}

        content = event(1, 10, 5, 25, [10, 4, 0, 3, 0, 8, 11, 12, 9, 0, 2])
        submit = event(2, 20, 3, 27, [11, 8, 901, 902, 3, 0, 2, 8, 12, 77, 88, 6])
        complete = event(3, 30, 4, 28, [12, 9, 3, 0, 2, 8, 12, 88, 6, 1, 2, 3])
        row = build_gui_progression_reports([content, submit, complete], [])[\
            "gui_navigation_target_chain"][0]
        self.assertEqual(row["completion_join"], "EXACT_SUBMISSION_AND_COMPLETION")
        self.assertEqual(row["target_identity"], "3:0:2:8")
        self.assertEqual(row["semantic_association"],
                         "SEMANTIC_LINK_NOT_RECORDED_ON_CONTENT_EVENT")

    def test_video_gui_owner_snapshot_classification_is_conservative(self):
        from analyze import classify_video_gui_owner_snapshot

        source = {"facts": [1, 2, 4, 5, 6, 7, 1, 1, 1, 1, 1, 9]}
        capacity = {"facts": [1, 3, 4, 1, 1, 3, 1, 3, 1, 0, 0, 0]}
        generations = {"facts": [1, 2, 3, 1, 1, 1, 7, 2, 0, 4, 8, 0]}
        authority = {"facts": [1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1]}
        no_start = {"facts": [42, 0, 2, 7, 3, 1, 1, 1, 1, 1, 1, 0]}
        attempted_start = {"facts": [42, 0, 2, 7, 3, 1, 1, 1, 1, 1, 1, 1 << 16]}
        self.assertEqual(classify_video_gui_owner_snapshot(
            source, capacity, generations, authority, no_start),
                         "ELIGIBLE_NOT_ATTEMPTED")
        self.assertEqual(classify_video_gui_owner_snapshot(
            source, capacity, generations, authority, attempted_start), "START_ATTEMPTED")
        pending = dict(capacity, facts=capacity["facts"][:3] + [3] + capacity["facts"][4:])
        self.assertEqual(classify_video_gui_owner_snapshot(
            source, pending, generations, authority, no_start),
                         "PENDING_TRANSACTION")
        self.assertEqual(classify_video_gui_owner_snapshot(
            None, capacity, generations, authority, no_start),
                         "INSUFFICIENT_EVIDENCE")

        owner_events = [
            {"seq": 1, "mono_ns": 1, "component": 6, "event": 1, "reason": 322,
             "result": 1, "facts": [42, 1, 7, 1, 0, 0, 1, 1, 9, 4, 3, 0]},
            {"seq": 2, "mono_ns": 2, "component": 6, "event": 1, "reason": 344,
             "result": 1, "facts": [42, *source["facts"][1:]]},
            {"seq": 3, "mono_ns": 3, "component": 6, "event": 1, "reason": 345,
             "result": 1, "facts": [42, *capacity["facts"][1:]]},
            {"seq": 4, "mono_ns": 4, "component": 6, "event": 1, "reason": 346,
             "result": 1, "facts": [42, *generations["facts"][1:]]},
            {"seq": 5, "mono_ns": 5, "component": 6, "event": 1, "reason": 347,
             "result": 1, "facts": [42, *authority["facts"][1:]]},
            {"seq": 6, "mono_ns": 6, "component": 6, "event": 1, "reason": 325,
             "result": 1, "facts": no_start["facts"]},
        ]
        owner_row = build_owner_opportunities(owner_events)[0]
        self.assertEqual(owner_row["opportunity_identity"], 42)
        self.assertEqual(owner_row["video_gui_start_classification"],
                         "ELIGIBLE_NOT_ATTEMPTED")
        self.assertFalse(owner_row["video_gui_start_attempted"])

        owner_events[-1] = dict(owner_events[-1], facts=attempted_start["facts"])
        attempted_row = build_owner_opportunities(owner_events)[0]
        self.assertEqual(attempted_row["video_gui_start_classification"], "START_ATTEMPTED")
        self.assertTrue(attempted_row["video_gui_start_attempted"])

    def test_candidate_arm_decodes_candidate_target_source_and_coordinator_identity(self):
        facts = [900, 41, 73, 12, 8, 19, 501, 22, 2, 49, 3, 7]
        events = [{"seq": 1, "mono_ns": 50, "component": 22, "event": 1,
                   "reason": 5, "result": 1, "facts": facts}]
        row = build_gui_progression_reports(events, [])["candidate_lifecycle"][0]
        self.assertEqual(row["candidate_owner"], 73)
        self.assertEqual(row["runtime_generation"], 12)
        self.assertEqual(row["target_generation"], 8)
        self.assertEqual(row["coordinator_lifetime"], 501)
        self.assertEqual(row["coordinator_transition"], 22)
        self.assertEqual(row["source_witness_or_selected"], "2:49:3")

    def test_queue_gap_output_joins_exact_composition_and_labels_unproven_execution(self):
        source = (2, 1752, 3)
        ticket = (19, 71)
        command = 99
        events = [
            {"seq": 1, "mono_ns": 100, "component": 4, "event": 4, "reason": 0,
             "result": 0, "facts": [98] + [0] * 11},
            {"seq": 2, "mono_ns": 120, "component": 18, "event": 3, "reason": 1,
             "result": 0, "facts": [77, 1, 0xAA, 0, 0, 2, 2, 0, 0, 0, 0, 150]},
            {"seq": 3, "mono_ns": 180, "component": 13, "event": 12, "reason": 3,
             "result": 0,
             "facts": [*source, *ticket, 90, command, 20, 1, 3, 1, 0]},
            {"seq": 4, "mono_ns": 200, "component": 17, "event": 3, "reason": 1,
             "result": 0, "facts": [3, 0xAA, 0, 0, command, 4, 5, 6, 1, 0, 0, 0]},
            {"seq": 5, "mono_ns": 195, "component": 17, "event": 3, "reason": 3,
             "result": 0, "facts": [3, 0xAA, command, 2, 0, 0xBB, 7, 0x100, 0, 0, 6, 0]},
            {"seq": 6, "mono_ns": 196, "component": 17, "event": 3, "reason": 4,
             "result": 0, "facts": [4, 0xAA, command, 3, 0, 0xCC, 8, 0x200, 0, 0, 6, 0]},
            {"seq": 7, "mono_ns": 190, "component": 16, "event": 12, "reason": 241,
             "result": 0,
             "facts": [*source, *ticket, 0, 0, 0, 0, 0, 1 << 10, 0]},
        ]
        timestamps = [
            {"command_instance": "98", "queue_sequence": "1", "queue_handle": str(0xAA),
             "queue_family": "0", "queue_index": "0", "timestamp_end": "500",
             "previous_end_to_start_ns": "", "query_result": 0},
            {"command_instance": str(command), "queue_sequence": "3",
             "queue_handle": str(0xAA), "queue_family": "0", "queue_index": "0",
             "timestamp_start": "900", "previous_end_to_start_ns": "1500000",
             "query_result": 0},
        ]
        submissions = [{"record_type": "submission", "command_instance": str(command)}]
        rows = build_queue_gap_analysis(events, timestamps, submissions)
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual((row["source_epoch"], row["source_sequence"], row["ticket"]),
                         (2, 1752, 71))
        self.assertEqual(row["first_classified_cause"], "EXPLICIT_DEPENDENCY")
        self.assertEqual(row["libplacebo_submits_in_interval"], 1)
        self.assertEqual(row["explicit_dependency_edges_for_next_composition"], 1)
        self.assertIn("semaphore=187", row["next_composition_dependency_facts"])
        self.assertIn("does not prove GPU execution", row["evidence_note"])

    def test_shutdown_presented_feedback_does_not_prove_wsi_release(self):
        owner, runtime, source, ticket = 5, 2, (3, 77, 4), (6, 8)
        image = (10, 11, 1, 13)  # surface, swapchain, image index, generation
        feedback = 55
        events = [
            {"seq": 1, "mono_ns": 100, "component": 19, "event": 12, "reason": 1,
             "result": 2,
             "facts": [owner, runtime, 9, *source, *ticket, *image]},
            {"seq": 2, "mono_ns": 101, "component": 19, "event": 12, "reason": 2,
             "result": 2,
             "facts": [owner, runtime, 9, 1, 13, 2, 2, 50, 90, 123, 6, 8]},
            {"seq": 3, "mono_ns": 102, "component": 19, "event": 12, "reason": 3,
             "result": 0,
             "facts": [owner, runtime, 11, 1, 13, 20, 1, 33, 44, feedback, 66, 1]},
            {"seq": 4, "mono_ns": 103, "component": 6, "event": 3, "reason": 100,
             "result": 0, "facts": [10, 11, 13, 1, 66, 7, 2, 3, 4, 5, 999, 1]},
            {"seq": 5, "mono_ns": 104, "component": 6, "event": 3, "reason": 110,
             "result": 1, "facts": [*source, owner, runtime, 44, 1, *source, feedback, 0]},
            {"seq": 6, "mono_ns": 105, "component": 6, "event": 4, "reason": 0,
             "result": 0,
             "facts": [feedback, 1, 105, 106, 16, 4, 1, 1, 1, 1, 1, 1]},
            {"seq": 7, "mono_ns": 106, "component": 4, "event": 4, "reason": 0,
             "result": 0, "facts": [90] + [0] * 11},
        ]
        rows = build_shutdown_presentation_ownership(events)
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual((row["target_pool_generation"], row["target_slot"],
                          row["target_slot_generation"], row["target_generation"]),
                         (20, 1, 33, 44))
        self.assertEqual(row["copy_state"], "COMPLETE")
        self.assertEqual(row["feedback_state"], "MATCHED_PRESENTED")
        self.assertEqual(row["present_fence"], 999)
        self.assertEqual(row["wsi_release_state"], "PRESENT_ENQUEUED_RELEASE_UNKNOWN")
        self.assertEqual(row["terminal_state"], "OWNED_AT_QUIESCENCE_SNAPSHOT")

    @staticmethod
    def gpu_timing_fixture(command=42, sequence=1, source=99, stage=0,
                           start=100, end=120, bits=64, period=1.0,
                           start_available=1, end_available=1,
                           query_event=4, query_result=0):
        def event(seq, t, c, v, r, f, result=0):
            return {'seq': seq, 'mono_ns': t, 'thread': 1, 'component': c, 'event': v,
                    'reason': r, 'result': result, 'facts': (f + [0] * 12)[:12]}
        values = [
            event(sequence*10, 1, 4, 12, 1, [command, 3, 1, 5, 0, 2], 1),
            event(sequence*10+1, 30, 17, 3, 1, [sequence, 0xAA, 2, 0, command, 3, 1, 5, 0, 0, 1, 88]),
            event(sequence*10+2, 95, 17, query_event, 8,
                  [command, start, end, bits, struct.unpack('<I', struct.pack('<f', period))[0],
                   2, 0, 0, 88, 5, start_available, end_available], query_result),
        ]
        if stage == 0:
            values.append(event(sequence*10+3, 35, 13, 12, 3,
                [2, source, 3, 7, 123, 88, command, 11, 0, 4, 19, 5]))
        else:
            values.append(event(sequence*10+3, 35, 17, 12, 7,
                [command, 2, source, 3, 7, 123, 11, 0, 4, 19, 88, 5], stage))
        return values

    def test_gpu_timing_joins_composition_payload_without_cpu_gpu_subtraction(self):
        events = self.gpu_timing_fixture(start=250, end=4, bits=8, period=0.5)
        row = build_source_gpu_timing(events)[0]
        self.assertEqual(row['gpu_command_duration_ns'], 5)
        self.assertEqual(row['gpu_timing_status'], 'GPU_LOCAL_INTERVAL_VALID')
        self.assertEqual(row['measurement_scope'], 'FP16_COMPOSITION_COMMAND')
        self.assertEqual((row['source_sequence'], row['ticket'], row['target_generation']), (99, 123, 19))
        self.assertEqual(row['context_generation'], 5)
        self.assertEqual(row['cpu_submit_to_gpu_start_ns'], '')
        self.assertEqual(row['gpu_end_to_host_observation_ns'], '')
        self.assertEqual(row['clock_correlation'], 'UNCALIBRATED_GPU_DOMAIN_ONLY')

    @staticmethod
    def association_event(seq, component, event, reason, facts, result=0):
        return {'seq': seq, 'mono_ns': seq * 10, 'thread': 1, 'component': component,
                'event': event, 'reason': reason, 'result': result,
                'facts': (facts + [0] * 12)[:12]}

    def test_exact_c2a_gui_sdr_fp16_and_duplicate_direct_associations(self):
        gui = self.association_event(1, 21, 3, 27, [1, 2, 3, 4, 5, 6, 7, 8, 9, 42], result=1)
        sdr = self.association_event(2, 24, 3, 11, [1, 2, 43, 4, 5, 6, 7, 8, 9, 10, 11, 12], result=1)
        fp16 = self.association_event(3, 13, 12, 3, [1, 2, 3, 4, 5, 6, 44, 8, 9, 10, 11, 12])
        duplicate = dict(gui)
        associations = build_exact_command_associations([gui, duplicate, sdr, fp16])
        self.assertEqual(associations[42][0]['stage'], 'GUI_TARGET_COMMAND')
        self.assertEqual(associations[42][0]['status'], 'EXACT')
        self.assertEqual(associations[42][0]['association_count'], 2)
        self.assertEqual(associations[43][0]['stage'], 'SDR_OUTPUT_COMMAND')
        self.assertEqual(associations[44][0]['stage'], 'FP16_COMPOSITION_COMMAND')

    def test_typed_command_stage_join_requires_one_successful_exact_submission(self):
        def stage(seq, command, stage_id=2, event=3, result=0, context=7, queue_seq=11):
            return self.association_event(
                seq, 17, event, 14,
                [command, stage_id, 3, 4, context, queue_seq, 1, 0, 0, 0xA0, 99, 5],
                result=result)

        timestamps = [{'command_instance': 42, 'gpu_timing_status': 'GPU_LOCAL_INTERVAL_VALID',
                       'gpu_command_duration_ns': 250, 'host_submit_observation_ns': 100,
                       'context_generation': 7, 'queue_sequence': 11, 'command_slot': 1,
                       'queue_handle': 0xA0, 'queue_family': 0, 'queue_index': 0,
                       'completion_value': 99}]
        rows = build_typed_command_stage_rows(
            [stage(1, 42), stage(2, 43, event=5, result=1), stage(3, 44),
             stage(4, 44), stage(5, 45, stage_id=2), stage(6, 45, stage_id=3)],
            timestamps)
        by_id = {row['command_instance']: row for row in rows}
        self.assertEqual(by_id[42]['association_status'], 'EXACT')
        self.assertEqual(by_id[42]['stage'], 'GUI_FRAME_TARGET')
        self.assertEqual(by_id[42]['gpu_command_duration_ns'], 250)
        self.assertEqual(by_id[43]['association_status'], 'REJECTED')
        self.assertEqual(by_id[44]['association_status'], 'AMBIGUOUS')
        self.assertEqual(by_id[44]['gpu_timing_status'], 'NO_GPU_TIMESTAMP_ROW')
        self.assertEqual(by_id[45]['association_status'], 'AMBIGUOUS')

    def test_typed_command_stage_missing_evidence_and_timing_summary_are_explicit(self):
        timestamps = [{'command_instance': 90, 'gpu_timing_status': 'GPU_LOCAL_INTERVAL_VALID',
                       'gpu_command_duration_ns': 80, 'host_submit_observation_ns': 100}]
        rows = build_typed_command_stage_rows([], timestamps)
        self.assertEqual(rows[0]['association_status'], 'MISSING_EVIDENCE')
        coverage = build_typed_stage_coverage(rows)
        self.assertTrue(all(item['exact_submissions'] == 0 for item in coverage))
        missing_stage = next(item for item in coverage if item['stage'] == 'NO_STAGE_EVIDENCE')
        self.assertEqual(missing_stage['missing_evidence_commands'], 1)
        self.assertEqual(build_typed_stage_timing_summary(rows, []), [])

    def test_fused_command_is_exact_and_fp16_intermediate_is_not_required(self):
        fused = self.association_event(
            1, 17, 3, 14,
            [73, 11, 5, 9, 7, 31, 2, 0, 0, 0xA0, 81, 12], result=0)
        associations = build_exact_command_associations([fused])
        self.assertEqual(associations[73][0]['stage'], 'FUSED_COMPOSITION_OUTPUT_COMMAND')
        self.assertEqual(associations[73][0]['status'], 'EXACT')
        coverage = build_gpu_exact_attribution_coverage([fused], [])
        fused_row = next(row for row in coverage
                         if row['stage'] == 'FUSED_COMPOSITION_OUTPUT_COMMAND')
        fp16_row = next(row for row in coverage
                        if row['stage'] == 'FP16_COMPOSITION_COMMAND')
        self.assertEqual(fused_row['exact_association_commands'], 1)
        self.assertEqual(fused_row['associated_commands_without_timestamp_row'], 1)
        self.assertEqual(fp16_row['applicability'], 'NOT_REQUIRED_FUSED_PATH')
        self.assertEqual(fp16_row['exact_association_commands'], 0)

    def test_mixed_fused_and_split_capture_preserves_split_applicability(self):
        fused = self.association_event(
            1, 17, 3, 14,
            [73, 11, 5, 9, 7, 31, 2, 0, 0, 0xA0, 81, 12], result=0)
        split = self.association_event(2, 13, 12, 3,
                                       [1, 2, 3, 4, 5, 6, 74, 8, 9, 10, 11, 12])
        coverage = build_gpu_exact_attribution_coverage([fused, split], [])
        fp16 = next(row for row in coverage if row['stage'] == 'FP16_COMPOSITION_COMMAND')
        self.assertEqual(fp16['exact_association_commands'], 1)
        self.assertEqual(fp16['applicability'], 'APPLICABLE')

    def test_reused_command_identity_with_conflicting_gui_evidence_is_ambiguous(self):
        first = self.association_event(1, 21, 3, 27, [1, 2, 3, 4, 5, 6, 7, 8, 9, 42], result=1)
        reused = self.association_event(2, 21, 3, 27, [99, 2, 3, 4, 5, 6, 7, 8, 9, 42], result=1)
        associations = build_exact_command_associations([first, reused])
        self.assertEqual(associations[42][0]['status'], 'AMBIGUOUS')

    def test_composition_token_join_requires_one_exact_marker_and_submit(self):
        # composition key (owner, runtime, context, token value)
        comp = self.association_event(1, 13, 3, 1,
                                      [0, 0, 0, 0, 0, 0, 0, 9, 10, 11, 12])
        marker = self.association_event(2, 17, 9, 10,
                                       [5, 0xAA, 77, 0xBB, 12, 0xAA, 3, 0, 11, 9, 10])
        result = build_exact_command_associations([comp, marker])
        self.assertEqual(result[77][0]['stage'], 'VULKAN_COMPOSITION_COMMAND')
        self.assertEqual(result[77][0]['status'], 'EXACT')
        missing = build_exact_command_associations([marker])
        self.assertEqual(missing[77][0]['status'], 'MISSING_EVIDENCE')
        duplicate_marker = dict(marker)
        duplicate_marker['seq'] = 3
        ambiguous = build_exact_command_associations([comp, marker, duplicate_marker])
        self.assertEqual(ambiguous[77][0]['status'], 'AMBIGUOUS')

    def test_texture_upload_requires_positive_binding_and_exact_command_id(self):
        rejected = self.association_event(1, 9, 12, 263, [1, 2, 3, 4, 5, 90], result=0)
        self.assertNotIn(90, build_exact_command_associations([rejected]))
        accepted = self.association_event(2, 9, 12, 263,
                                          [1, 2, 3, 4, 5, 91, 7, 8, 9, 10, 11], result=1)
        result = build_exact_command_associations([accepted])
        self.assertEqual(result[91][0]['stage'], 'GUI_TEXTURE_UPLOAD_COMMAND')

    def test_incomplete_capture_reports_association_without_timestamp_row(self):
        submitted = self.association_event(1, 21, 3, 27, [1, 2, 3, 4, 5, 6, 7, 8, 9, 92], result=1)
        coverage = build_gpu_exact_attribution_coverage([submitted], [])
        gui = next(row for row in coverage if row['stage'] == 'GUI_TARGET_COMMAND')
        self.assertEqual(gui['exact_association_commands'], 1)
        self.assertEqual(gui['associated_commands_without_timestamp_row'], 1)
        self.assertEqual(gui['capture_completeness'], 'INCOMPLETE_OR_AMBIGUOUS')

    def test_stage_summaries_and_overlap_keep_gpu_time_domain_and_phase_limits(self):
        rows = [
            {'gpu_timing_status': 'GPU_LOCAL_INTERVAL_VALID', 'gpu_command_duration_ns': 20,
             'host_submit_observation_ns': 15, 'supplemental_attribution_stage': 'GUI_TARGET_COMMAND',
             'measurement_scope': 'UNKNOWN_COMMAND', 'all_exact_association_stages': 'GUI_TARGET_COMMAND'},
            {'gpu_timing_status': 'GPU_LOCAL_INTERVAL_VALID', 'gpu_command_duration_ns': 10,
             'host_submit_observation_ns': '', 'supplemental_attribution_stage': '',
             'measurement_scope': 'UNKNOWN_COMMAND', 'all_exact_association_stages': ''},
        ]
        segments = [{'state': 'playing', 'start_mono_ns': 10, 'end_mono_ns': 20}]
        summary = build_gpu_execution_stage_summaries(rows, segments)
        self.assertEqual(summary[0]['submit_phase'], 'PLAYING')
        self.assertEqual(summary[0]['aggregate_command_duration_ns_may_overlap'], 20)
        self.assertIn('NOT_UTILIZATION', summary[0]['scope'])
        overlap = build_gpu_execution_overlap([
            {'gpu_timing_status': 'GPU_LOCAL_INTERVAL_VALID', 'queue_sequence': 1,
             'queue_handle': 1, 'queue_family': 0, 'queue_index': 0, 'context_generation': 1,
             'timestamp_valid_bits': 64, 'timestamp_period_ns': 1.0, 'timestamp_start': 100,
             'command_instance': 1, 'gpu_command_duration_ns': 30},
            {'gpu_timing_status': 'GPU_LOCAL_INTERVAL_VALID', 'queue_sequence': 2,
             'queue_handle': 1, 'queue_family': 0, 'queue_index': 0, 'context_generation': 1,
             'timestamp_valid_bits': 64, 'timestamp_period_ns': 1.0, 'timestamp_start': 110,
             'command_instance': 2, 'gpu_command_duration_ns': 20},
        ])
        self.assertEqual(overlap[0]['overlap_ns'], 20)
        self.assertIn('NOT_UTILIZATION', overlap[0]['scope'])

    def test_gpu_timing_rejects_wrong_context_token_slot_and_unobserved_submission(self):
        for field, value, status in [(9, 6, 'CONTEXT_MISMATCH'),
                                     (8, 99, 'COMPLETION_TOKEN_MISMATCH'),
                                     (7, 1, 'QUEUE_OR_SLOT_MISMATCH')]:
            events = self.gpu_timing_fixture()
            events[2]['facts'][field] = value
            row = build_source_gpu_timing(events)[0]
            self.assertEqual(row['gpu_timing_status'], status)
            self.assertEqual(row['gpu_command_duration_ns'], '')
        events = self.gpu_timing_fixture()
        events = [e for e in events if not (e['component'] == 17 and e['reason'] == 1)]
        self.assertEqual(build_source_gpu_timing(events)[0]['gpu_timing_status'], 'SUBMISSION_NOT_OBSERVED')
        self.assertEqual(build_source_gpu_timing(events[:1]), [])

    def test_gpu_timing_marks_conflicting_source_bindings_unjoined(self):
        events = self.gpu_timing_fixture()
        events.append({'seq': 20, 'mono_ns': 40, 'thread': 1, 'component': 13,
                       'event': 12, 'result': 0, 'reason': 3,
                       'facts': [2, 100, 3, 7, 123, 88, 42, 11, 0, 4, 19, 6]})
        row = build_source_gpu_timing(events)[0]
        self.assertEqual(row['gpu_timing_status'], 'GPU_LOCAL_INTERVAL_VALID')
        self.assertEqual(row['source_join_status'], 'CONFLICTING_BINDINGS')
        self.assertEqual(row['measurement_scope'], 'UNKNOWN_COMMAND')
        self.assertEqual(row['source_sequence'], '')

    def test_gpu_timing_uses_exact_separate_marker_for_unsynchronized_submission(self):
        events = self.gpu_timing_fixture()
        events[1]['facts'][10:12] = [0, 0]  # real unsynchronized HEADER
        marker = {'seq': 12, 'mono_ns': 31, 'thread': 1, 'component': 17,
                  'event': 9, 'result': 0, 'reason': 10,
                  'facts': [1, 2, 42, 0xBB, 88, 0xAA, 2, 0, 5, 3, 1, 0]}
        events.append(marker)
        self.assertEqual(build_source_gpu_timing(events)[0]['gpu_timing_status'],
                         'GPU_LOCAL_INTERVAL_VALID')
        for index in (0, 2, 4, 5, 6, 7, 8, 9, 10):
            original = marker['facts'][index]
            marker['facts'][index] += 1
            self.assertEqual(build_source_gpu_timing(events)[0]['gpu_timing_status'],
                             'COMPLETION_TOKEN_MISMATCH')
            marker['facts'][index] = original
        marker['event'] = 5
        self.assertEqual(build_source_gpu_timing(events)[0]['gpu_timing_status'],
                         'COMPLETION_TOKEN_MISMATCH')

    def test_gpu_timing_unavailable_invalid_clock_and_multiple_wraps_are_not_samples(self):
        for period, bits in [(0.0, 64), (float('nan'), 64), (1.0, 0), (1.0, 65)]:
            row = build_source_gpu_timing(self.gpu_timing_fixture(period=period, bits=bits))[0]
            self.assertEqual(row['gpu_timing_status'], 'INVALID_CLOCK_METADATA')
            self.assertEqual(row['gpu_command_duration_ns'], '')
        events = self.gpu_timing_fixture(bits=8)
        events[2]['mono_ns'] = 1000
        self.assertEqual(build_source_gpu_timing(events)[0]['gpu_timing_status'], 'WRAP_COUNT_AMBIGUOUS')
        events = self.gpu_timing_fixture()
        events[2]['event'], events[2]['result'] = 5, 1
        self.assertEqual(build_source_gpu_timing(events)[0]['gpu_timing_status'], 'QUERY_UNAVAILABLE')

    def test_gpu_timing_requires_query_availability_and_labels_legacy_records(self):
        row = build_source_gpu_timing(self.gpu_timing_fixture(
            query_event=5, start_available=0, end_available=0))[0]
        self.assertEqual(row['gpu_timing_status'], 'QUERY_AVAILABILITY_FALSE')
        self.assertEqual(row['timestamp_availability_status'], 'AVAILABILITY_FALSE')
        self.assertEqual(row['gpu_command_duration_ns'], '')

        row = build_source_gpu_timing(self.gpu_timing_fixture(
            query_event=4, start_available=1, end_available=0))[0]
        self.assertEqual(row['gpu_timing_status'], 'QUERY_AVAILABILITY_FALSE')
        self.assertEqual(row['timestamp_availability_status'],
                         'AVAILABILITY_CONTRADICTS_COMPLETION')
        self.assertEqual(row['gpu_command_duration_ns'], '')

        row = build_source_gpu_timing(self.gpu_timing_fixture(
            start_available=0, end_available=0))[0]
        self.assertEqual(row['gpu_timing_status'], 'GPU_LOCAL_INTERVAL_VALID')
        self.assertEqual(row['timestamp_availability_status'], 'NOT_RECORDED_BY_LEGACY_QUERY')
        self.assertEqual(row['timestamp_start_available'], '')

    def test_vulkan_resource_reports_exact_image_target_barrier_and_copy_facts(self):
        def event(seq, component, kind, reason, facts, result=0):
            return {'seq': seq, 'mono_ns': seq * 100, 'thread': 3,
                    'component': component, 'event': kind, 'reason': reason,
                    'result': result, 'facts': (facts + [0] * 12)[:12]}

        events = [
            event(1, 27, 1, 1, [200, 7, 99, 10, 20, 37, 0x11, 4096, 0xff, 2, 0xaa, 0xbb]),
            event(2, 27, 12, 9, [55, 0xcc, 1, 5, 6, 7, 0, 0, 1, 1]),
            event(3, 27, 12, 7,
                  [0xcc, 200, 0, 6, 10, 20, 37, 0x11, 5, 6, 7, (1 << 32) | 0]),
            event(4, 27, 3, 8, [55, 44, 200, 3, 2, 37, 44, 10, 20, 5, 6, 7]),
            event(5, 27, 12, 10,
                  [55, 3, 2, 44, 200, 5, 6, 0, 7, 37, 44, (10 << 32) | 20], 1),
            event(6, 27, 1, 4, [8, 1, 9, 4, 200, 5, 6, 7, 0, 1, 0, (1 << 32) | 2]),
            event(7, 27, 3, 4, [8, 1, 9, 4, 200, 5, 6, 7, 1, 2, 12, (1 << 32) | 2]),
            event(8, 27, 4, 4, [8, 1, 9, 4, 200, 5, 6, 7, 2, 3, 12, (1 << 32) | 2]),
            event(9, 27, 11, 4, [8, 1, 9, 4, 200, 5, 6, 7, 3, 0, 12, (1 << 32) | 2]),
            event(10, 27, 11, 2, [200, 7, 99, 10, 20, 37, 0x11, 4096, 0xff, 2, 0xaa, 0xbb]),
        ]
        images, targets, operations, summary = build_vulkan_resource_reports(events)
        self.assertEqual(len(images), 1)
        self.assertEqual(images[0]['terminal_status'], 'DESTROYED_BY_OWNER')
        self.assertEqual(images[0]['host_lifetime_ns'], 900)
        self.assertEqual(images[0]['vk_memory_requirements_size_bytes'], 4096)
        self.assertTrue(all(row['image_fact_join'] == 'EXACT_CONTEXT_AND_IMAGE_GENERATION'
                            for row in targets))
        self.assertTrue(all((row['image_width'], row['image_height'], row['image_vk_format'],
                             row['image_allocation_bytes']) == (10, 20, 37, 4096)
                            for row in targets))
        self.assertEqual([row['state_after'] for row in targets],
                         ['ACQUIRED', 'PENDING', 'COMPLETE', 'FREE'])
        self.assertTrue(all(row['queue_family'] == 1 and row['queue_index'] == 2
                            for row in targets))
        barrier = next(row for row in operations if row['operation'] == 'IMAGE_LAYOUT_BARRIER')
        self.assertEqual(barrier['command_identity_join'], 'EXACT_HANDLE_CONTEXT_ORDER')
        self.assertEqual(barrier['command_instance'], 55)
        self.assertEqual((barrier['source_stage_mask'], barrier['destination_stage_mask']), (1, 0))
        copy = next(row for row in operations if row['operation'] == 'SWAPCHAIN_IMAGE_COPY')
        self.assertEqual((copy['logical_read_bytes'], copy['logical_write_bytes']), (800, 800))
        self.assertEqual(copy['traffic_scope'], 'LOGICAL_COPY_EXTENT_ONLY_NOT_PHYSICAL_BANDWIDTH')
        present = next(row for row in operations
                       if row['operation'] == 'PRESENTATION_IMAGE_BARRIERS')
        self.assertEqual(present['command_identity_join'], 'DIRECT_RECORDING_INSTANCE')
        self.assertEqual(present['source_barrier_join'], 'EXACT_COMMAND_AND_IMAGE')
        self.assertEqual(present['source_barrier_seq'], 3)
        self.assertEqual((present['old_layout'], present['new_layout']), (0, 6))
        self.assertEqual(summary['physical_memory_bandwidth'], 'NOT_MEASURED')
        self.assertEqual(summary['unique_images_with_memory_requirements'], 1)
        self.assertEqual(summary['vk_memory_requirements_size_bytes_total'], 4096)

    def test_vulkan_resource_unknown_format_and_missing_command_binding_stay_explicit(self):
        events = [
            {'seq': 1, 'mono_ns': 100, 'thread': 1, 'component': 27, 'event': 12,
             'reason': 7, 'result': 0,
             'facts': [123, 456, 0, 6, 2, 999, 0, 0, 5, 6, 7, 0]},
            {'seq': 2, 'mono_ns': 200, 'thread': 1, 'component': 27, 'event': 3,
             'reason': 8, 'result': 1,
             'facts': [77, 1, 2, 3, 0, 999, 44, 10, 20, 5, 6, 7]},
        ]
        images, targets, operations, summary = build_vulkan_resource_reports(events)
        self.assertEqual(images, [])
        self.assertEqual(targets, [])
        barrier = next(row for row in operations if row['operation'] == 'IMAGE_LAYOUT_BARRIER')
        self.assertEqual(barrier['command_identity_join'], 'NO_RECORDING_BINDING')
        copy = next(row for row in operations if row['operation'] == 'SWAPCHAIN_IMAGE_COPY')
        self.assertEqual(copy['logical_read_bytes'], '')
        self.assertEqual(copy['logical_write_bytes'], 800)
        self.assertEqual(summary['copies_with_unknown_format_size'], 1)
        self.assertEqual(summary['logical_copy_read_bytes_known_formats'], 0)

    def test_owner_operation_attribution_joins_exact_wake_and_deadline_identity(self):
        def event(seq, kind, reason, result, facts):
            return {'seq': seq, 'mono_ns': seq * 100, 'thread': 7,
                    'component': 21, 'event': kind, 'reason': reason,
                    'result': result, 'facts': (facts + [0] * 12)[:12]}

        events = [
            event(1, 13, 93, 0, [50, 6, 1000, 300, 900, 0x1004, 4, 9, 777, 888]),
            event(2, 12, 93, 1, [900, 50, 6, 12, 5, 0xaa, 0xbb, 4, 5, 9, 11]),
            event(3, 1, 90, 0, [50, 777, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14]),
            event(4, 1, 91, 0, [50, 888, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14]),
            event(5, 14, 93, 1, [50, 6, 1500, 450, 900, 5, 11]),
        ]
        rows = build_owner_operation_attribution(events)
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual(row['operation'], 'VIDEO_SELECTION')
        self.assertEqual(row['operation_result'], 1)
        self.assertEqual(row['wall_duration_ns'], 500)
        self.assertEqual(row['thread_cpu_duration_ns'], 150)
        self.assertEqual(row['admitted_wake_reason'], 'GPU_COMPLETION')
        self.assertEqual(row['notification_generation'], 5)
        self.assertEqual(row['notification_related_identity'], 0xaa)
        self.assertEqual(row['notification_dependency_trace'], 0xbb)
        self.assertEqual(row['deadline_lifecycle_join'], 'EXACT_DEADLINE_TIMESTAMP')
        self.assertEqual(row['gpu_dependency_join'], 'EXACT_TRACE_ID')

    def test_owner_operation_without_notification_or_deadline_does_not_invent_identity(self):
        rows = build_owner_operation_attribution([
            {'seq': 1, 'mono_ns': 100, 'thread': 1, 'component': 21, 'event': 13,
             'reason': 93, 'result': 0,
             'facts': [1, 1, 10, 5, 44, 2, 0, 0, 0, 0, 0, 0]},
            {'seq': 2, 'mono_ns': 200, 'thread': 1, 'component': 21, 'event': 14,
             'reason': 93, 'result': 0,
             'facts': [1, 1, 20, 9, 44, 0, 0, 0, 0, 0, 0, 0]},
        ])
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]['admitted_wake_reason'], '')
        self.assertEqual(rows[0]['notification_related_identity'], '')
        self.assertEqual(rows[0]['notification_dependency_trace'], '')
        self.assertEqual(rows[0]['deadline_lifecycle_join'], 'NO_DEADLINE')
        self.assertEqual(rows[0]['gpu_dependency_join'], 'NO_DEPENDENCY_TRACE_ID')

    def test_gpu_timing_overlap_does_not_become_huge_idle_gap(self):
        events = self.gpu_timing_fixture(start=100, end=120)
        events += self.gpu_timing_fixture(command=43, sequence=2, source=100, stage=1, start=110, end=130)
        rows = build_source_gpu_timing(events)
        self.assertEqual(rows[1]['previous_end_to_start_ns'], '')
        self.assertEqual(rows[1]['previous_gap_status'], 'OVERLAP_OR_WRAP_AMBIGUOUS')
        self.assertEqual(rows[1]['measurement_scope'], 'PQ_OUTPUT_COMMAND')

    def test_gpu_timing_disposition_requires_exact_output_handle(self):
        events = self.gpu_timing_fixture(stage=1)
        reject = {'seq': 99, 'mono_ns': 100, 'thread': 1, 'component': 1, 'event': 5,
                  'result': 6, 'reason': 282, 'facts': [2, 99, 3, 7, 123, 44, 11, 0, 4, 19, 3, 1]}
        events.append(reject)
        row = build_source_gpu_timing(events)[0]
        self.assertEqual(row['first_exact_output_rejection_ns'], 100)
        reject['facts'][8] = 5
        row = build_source_gpu_timing(events)[0]
        self.assertEqual(row['first_exact_output_rejection_ns'], '')
        self.assertEqual(row['output_disposition_join'], 'NO_EXACT_OUTPUT_JOIN')

    def test_vulkan_submission_dependencies_join_exact_command_source(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            events = [
                {"seq": 0, "mono_ns": 0, "thread": 1, "component": 4,
                 "event": 12, "result": 1, "reason": 1,
                 "facts": [42, 3, 9, 5, 4, 5, 0, 0, 0, 0, 0, 0]},
                {"seq": 1, "mono_ns": 10, "thread": 1, "component": 17,
                 "event": 3, "result": 0, "reason": 1,
                 "facts": [7, 0xAA, 5, 0, 42, 3, 9, 5, 4, 1, 2, 88]},
                {"seq": 2, "mono_ns": 11, "thread": 1, "component": 17,
                 "event": 3, "result": 0, "reason": 3,
                 "facts": [7, 0xAA, 42, 88, 0, 0xBB, 91, 0x100, 0, 0, 5, 0]},
                {"seq": 3, "mono_ns": 12, "thread": 1, "component": 17,
                 "event": 12, "result": 0, "reason": 7,
                 "facts": [42, 2, 1752, 3, 19, 71, 1, 0, 4, 5, 88, 5]},
                {"seq": 4, "mono_ns": 13, "thread": 1, "component": 17,
                 "event": 4, "result": 0, "reason": 8,
                 "facts": [42, 100, 110, 36, struct.unpack("<I", struct.pack("<f", 1.0))[0],
                           5, 0, 4, 88, 5, 0, 0]},
                {"seq": 5, "mono_ns": 14, "thread": 1, "component": 17,
                 "event": 9, "result": 0, "reason": 10,
                 "facts": [6, 7, 42, 0xBB, 88, 0xAA, 5, 0, 5, 3, 9, 0]},
            ]
            trace.write_text(json.dumps({"schema": 1, "session": 9, "capacity": 5,
                                         "recorded": len(events), "attempted": len(events),
                                         "dropped": 0}) + "\n" +
                             "\n".join(json.dumps(event) for event in events) + "\n",
                             encoding="utf-8")
            analyze(trace, root / "out")
            with (root / "out" / "vulkan_submission_dependencies.csv").open(
                    encoding="utf-8") as stream:
                rows = list(csv.DictReader(stream))
            dependency = next(row for row in rows if row["record_type"] == "dependency")
            self.assertEqual((dependency["queue_sequence"], dependency["queue_handle"]),
                             ("7", str(0xAA)))
            self.assertEqual(dependency["command_instance"], "42")
            self.assertEqual((dependency["source_epoch"], dependency["source_sequence"],
                              dependency["timeline"]), ("2", "1752", "3"))
            self.assertEqual((dependency["ticket_authority"], dependency["ticket"]),
                             ("19", "71"))
            self.assertEqual((dependency["dependency"], dependency["semaphore"],
                              dependency["semaphore_value"], dependency["stage_mask"]),
                             ("WAIT_TIMELINE", str(0xBB), "91", str(0x100)))
            marker_link = next(row for row in rows
                               if row["record_type"] == "work_to_marker_link")
            self.assertEqual((marker_link["queue_sequence"], marker_link["dependency_index"],
                              marker_link["completion_value"]), ("6", "7", "88"))
            with (root / "out" / "vulkan_gpu_timestamps.csv").open(
                    encoding="utf-8") as stream:
                timestamps = list(csv.DictReader(stream))
            self.assertEqual(timestamps[0]["gpu_command_duration_ns"], "10.0")
            self.assertEqual((timestamps[0]["source_sequence"], timestamps[0]["ticket"]),
                             ("1752", "71"))

    def test_video_producer_spans_join_exact_source_ticket_and_queue_lock_phases(self):
        facts_begin = [2, 49, 3, 7, 88, 12, 55, 4, 9, 10, 0, 0]
        facts_end = facts_begin[:]
        facts_end[10:] = [721, 17]

        def event(seq, mono_ns, reason, event_code, facts, result=0):
            return {"seq": seq, "mono_ns": mono_ns, "thread": 42, "component": 15,
                    "event": event_code, "result": result, "reason": reason,
                    "facts": facts}

        queue_facts = [10, 2, 0] + [0] * 9
        events = [
            event(1, 100, 21, 13, facts_begin),
            event(2, 105, 90, 12, queue_facts),
            event(3, 110, 93, 12, queue_facts),
            event(4, 114, 94, 12, queue_facts, 1),
            event(5, 120, 91, 12, queue_facts, 1),
            event(6, 130, 92, 12, queue_facts, 1),
            event(11, 155, 31, 12, facts_end[:11] + [38], 1),
            event(12, 156, 35, 12, facts_end, 1),
            event(7, 160, 21, 14, facts_end, 1),
            # A queue use outside the source-qualified flush span must stay unjoined.
            event(8, 200, 93, 12, queue_facts),
            event(9, 201, 94, 12, queue_facts, 1),
            event(10, 170, 100, 12, facts_end[:11] + [45], 3),
        ]
        rows = build_video_producer_hot_path(events)
        flush = next(row for row in rows
                     if row["record_type"] == "span" and row["stage"] == "PL_GPU_FLUSH")
        self.assertEqual((flush["source_sequence"], flush["ticket_identity"],
                          flush["target_generation"], flush["work_generation"]),
                         (49, 88, 721, 17))
        mutex_wait = next(row for row in rows if row["record_type"] == "queue_mutex_wait")
        self.assertEqual(mutex_wait["duration_ns"], 4)
        self.assertEqual(mutex_wait["stage"], "VULKAN_QUEUE_MUTEX_ACQUIRE_WAIT")
        self.assertEqual((mutex_wait["source_sequence"], mutex_wait["ticket_identity"],
                          mutex_wait["detail"].split("source_join=")[-1]), (49, 88, "PL_GPU_FLUSH"))
        callback_wait = next(row for row in rows if row["record_type"] == "queue_wait")
        queue_held = next(row for row in rows if row["record_type"] == "queue_held")
        self.assertEqual(callback_wait["duration_ns"], 15)
        self.assertEqual(queue_held["duration_ns"], 10)
        self.assertEqual(callback_wait["source_sequence"], 49)
        unjoined_wait = [row for row in rows
                         if row["record_type"] == "queue_mutex_wait" and
                         row["source_epoch"] == 0]
        self.assertEqual(len(unjoined_wait), 1)
        log = next(row for row in rows if row["record_type"] == "aggregate")
        self.assertEqual((log["duration_ns"], log["result"]), (45, 3))
        signal = next(row for row in rows if row["record_type"] == "signal_binding")
        self.assertEqual((signal["work_generation"], signal["completion_token"]), (17, 38))

    def test_video_producer_spans_reconcile_to_outer_submission_and_target_lifecycle(self):
        submission = {
            "source_epoch": 2, "source_sequence": 49, "timeline_generation": 3,
            "ticket_authority_generation": 7, "ticket_identity": 88,
            "slot_index": 12, "slot_generation": 55,
            "renderer_submit_entered_ns": 90, "renderer_submit_returned_ns": 170,
        }

        def span(stage, start, end, result=1):
            return {"record_type": "span", "source_epoch": 2, "source_sequence": 49,
                    "timeline_generation": 3, "ticket_authority_generation": 7,
                    "ticket_identity": 88, "slot_index": 12, "slot_generation": 55,
                    "stage": stage, "start_ns": start, "end_ns": end,
                    "duration_ns": end - start, "result": result}

        rows = [
            span("RENDERER_GRAPH_SUBMIT", 95, 165),
            span("DECODED_FRAME_IMPORT", 98, 108),
            span("TARGET_RECLAIM_AND_RESERVE", 110, 130, 0),
            span("TARGET_REALIZE", 114, 121, 0),
            span("TIMELINE_SEMAPHORE_CREATE", 132, 137, 1),
            span("LIBPLACEBO_RENDERER_CREATE", 138, 145, 1),
            span("PL_RENDER_IMAGE", 150, 155),
            span("PL_GPU_FLUSH", 156, 160),
            {"record_type": "aggregate", "source_epoch": 2, "source_sequence": 49,
             "timeline_generation": 3, "ticket_authority_generation": 7,
             "ticket_identity": 88, "slot_index": 12, "slot_generation": 55,
             "duration_ns": 9, "result": 2},
        ]
        report = build_video_producer_submission_reconciliation([submission], rows)[0]
        self.assertEqual(report["outer_submit_ns"], 80)
        self.assertEqual(report["graph_submit_ns"], 70)
        self.assertEqual(report["instrumented_union_ns"], 70)
        self.assertEqual(report["uncovered_outer_ns"], 10)
        self.assertEqual(report["target_resource_disposition"], "CREATED")
        self.assertEqual(report["import_ns"], 10)
        self.assertEqual(report["pl_render_image_ns"], 5)
        self.assertEqual(report["pl_gpu_flush_ns"], 4)
        self.assertEqual((report["synchronous_log_count"], report["synchronous_log_ns"]), (2, 9))

        reused = [row for row in rows if row.get("stage") != "TARGET_REALIZE"]
        reused_report = build_video_producer_submission_reconciliation([submission], reused)[0]
        self.assertEqual(reused_report["target_resource_disposition"], "REUSED_EXISTING")

    def test_loss_is_explicit_and_not_called_complete(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            trace.write_text(json.dumps({"schema": 1, "session": 1, "capacity": 1,
                                         "recorded": 1, "dropped": 3}) + "\n" +
                             json.dumps({"seq": 0, "mono_ns": 5, "thread": 1,
                                         "component": 1, "event": 5, "result": 2,
                                         "reason": 7, "facts": [0] * 12}) + "\n",
                             encoding="utf-8")
            self.assertFalse(analyze(trace, root / "out")["trace_complete"])

    def test_truncated_event_file_is_not_called_complete(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            trace.write_text(json.dumps({"schema": 1, "session": 1, "capacity": 4,
                                         "recorded": 2, "dropped": 0}) + "\n" +
                             json.dumps({"seq": 0, "mono_ns": 5, "thread": 1,
                                         "component": 1, "event": 5, "result": 2,
                                         "reason": 7, "facts": [0] * 12}) + "\n",
                             encoding="utf-8")
            report = analyze(trace, root / "out")
            self.assertFalse(report["trace_complete"])
            self.assertFalse(report["row_count_matches_header"])

    def test_abnormal_exit_binary_recovers_prefix_tail_and_loss(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            binary = Path(str(trace) + ".flightbin")
            data = bytearray(struct.pack("<8sIIQQQ", b"KODIFLT1", 1, 136, 4, 77, 8))
            for sequence in (0, 1, 6, 7):
                data += struct.pack("<QQQHHHH12QQ", sequence, 100 + sequence, 3,
                                    9, 12, 1, 0, sequence, *([0] * 11), sequence * 2 + 2)
            binary.write_bytes(data)
            header, events = read_trace(trace)
            self.assertEqual([event["seq"] for event in events], [0, 1, 6, 7])
            self.assertEqual(header["dropped"], 4)
            self.assertEqual(header["capture_source"], "shared_mmap_after_process_exit")
            report = analyze(trace, root / "out")
            self.assertFalse(report["trace_complete"])

    def test_v2_binary_separates_tail_overwrite_from_writer_loss(self):
        with tempfile.TemporaryDirectory() as temp:
            trace = Path(temp) / "events.jsonl"
            binary = Path(str(trace) + ".flightbin")
            data = bytearray(struct.pack("<8sIIQQQQQII", b"KODIFLT1", 2, 136, 4, 77,
                                         8, 4, 0, 1, 1))
            for sequence in (0, 1, 6, 7):
                data += struct.pack("<QQQHHHH12QQ", sequence, 100 + sequence, 3,
                                    9, 12, 1, 0, sequence, *([0] * 11), sequence * 2 + 2)
            binary.write_bytes(data)
            header, events = read_trace(trace)
            self.assertEqual(header["schema"], 2)
            self.assertEqual(header["profile"], "CLOCK_CADENCE")
            self.assertTrue(header["profile_valid"])
            self.assertEqual(header["attempted"], 8)
            self.assertEqual(header["recorded"], 4)
            self.assertEqual(header["overwritten"], 4)
            self.assertEqual(header["write_failures"], 0)
            self.assertEqual(header["dropped"], 0)
            self.assertEqual([event["seq"] for event in events], [0, 1, 6, 7])
            report = analyze(trace, Path(temp) / "analysis")
            self.assertFalse(report["trace_complete"])
            self.assertEqual(report["overwritten"], 4)

            # The S0-D.1 profile is serialized independently; do not silently decode it as FULL.
            binary.write_bytes(struct.pack("<8sIIQQQQQII", b"KODIFLT1", 2, 136, 4, 79,
                                           4, 0, 0, 4, 1) + b"".join(
                struct.pack("<QQQHHHH12QQ", sequence, 300 + sequence, 3,
                            1, 2, 3, 4, sequence, *([0] * 11), sequence * 2 + 2)
                for sequence in range(4)))
            header, _ = read_trace(trace)
            self.assertEqual(header["profile"], "SLOT_ADMISSION")
            self.assertTrue(header["profile_valid"])

            # Renderer-comparison profile is a distinct serialized value.
            binary.write_bytes(struct.pack("<8sIIQQQQQII", b"KODIFLT1", 2, 136, 4, 80,
                                           4, 0, 0, 6, 1) + b"".join(
                struct.pack("<QQQHHHH12QQ", sequence, 400 + sequence, 3,
                            1, 2, 3, 4, sequence, *([0] * 11), sequence * 2 + 2)
                for sequence in range(4)))
            header, _ = read_trace(trace)
            self.assertEqual(header["profile"], "RENDERER_COMPARISON")
            self.assertTrue(header["profile_valid"])

            # A writer collision is actual event loss, not an intentional tail replacement.
            binary.write_bytes(struct.pack("<8sIIQQQQQII", b"KODIFLT1", 2, 136, 4, 78,
                                           8, 3, 1, 1, 1) + b"".join(
                struct.pack("<QQQHHHH12QQ", sequence, 200 + sequence, 3,
                            9, 12, 1, 0, sequence, *([0] * 11), sequence * 2 + 2)
                for sequence in (0, 1, 6, 7)))
            header, _ = read_trace(trace)
            self.assertEqual(header["overwritten"], 3)
            self.assertEqual(header["write_failures"], 1)
            self.assertEqual(header["dropped"], 1)

    def test_nonterminal_output_slot_reports_exact_owner_frame_and_dependency(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            events = [
                {"seq": 1, "mono_ns": 10, "thread": 1, "component": 11,
                 "event": 1, "result": 0, "reason": 10,
                 "facts": [2, 7, 3, 71, 4, 5, 0, 8, 9, 3, 6, 0]},
                {"seq": 2, "mono_ns": 20, "thread": 1, "component": 11,
                 "event": 12, "result": 2, "reason": 3,
                 "facts": [5, 0, 8, 9, 3, 4, 6, 1, 2, 99, 12, 0]},
            ]
            trace.write_text(json.dumps({"schema": 1, "session": 1, "capacity": 8,
                                         "recorded": 2, "dropped": 0}) + "\n" +
                             "\n".join(json.dumps(event) for event in events) + "\n",
                             encoding="utf-8")
            report = analyze(trace, root / "out")
            self.assertEqual(len(report["last_nonterminal_output_slots"]), 1)
            slot = report["last_nonterminal_output_slots"][0]
            self.assertEqual(slot["source_epoch"], 2)
            self.assertEqual(slot["source_sequence"], 7)
            self.assertEqual(slot["owner"], 3)
            self.assertEqual(slot["state_after"], 2)
            self.assertEqual(slot["completion_timeline"], 99)

    def test_stale_ready_output_reports_later_blocked_frame_and_slot_owner(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            events = [
                {"seq": 1, "mono_ns": 10, "thread": 1, "component": 11,
                 "event": 1, "result": 0, "reason": 10,
                 "facts": [2, 7, 3, 41, 4, 50, 0, 8, 721, 3, 6, 9]},
                {"seq": 2, "mono_ns": 20, "thread": 1, "component": 11,
                 "event": 1, "result": 0, "reason": 1,
                 "facts": [50, 0, 8, 721, 3, 6, 9, 0, 1, 0, 0, 0]},
                {"seq": 3, "mono_ns": 30, "thread": 1, "component": 11,
                 "event": 4, "result": 6, "reason": 5,
                 "facts": [50, 0, 8, 721, 3, 6, 9, 2, 3, 88, 12, 0]},
                {"seq": 4, "mono_ns": 40, "thread": 1, "component": 11,
                 "event": 5, "result": 0, "reason": 203,
                 "facts": [2, 7, 3, 721, 0, 50, 8, 2, 10, 3, 3, 6]},
                {"seq": 5, "mono_ns": 50, "thread": 1, "component": 11,
                 "event": 6, "result": 0, "reason": 204,
                 "facts": [2, 11, 3, 2, 7, 3, 3, 6, 0, 5, 8, 721]},
            ]
            trace.write_text(json.dumps({"schema": 1, "session": 2, "capacity": 8,
                                         "recorded": len(events), "dropped": 0}) + "\n" +
                             "\n".join(json.dumps(event) for event in events) + "\n",
                             encoding="utf-8")
            report = analyze(trace, root / "out")
            self.assertEqual(len(report["last_nonterminal_output_slots"]), 1)
            slot = report["last_nonterminal_output_slots"][0]
            self.assertEqual(slot["source_sequence"], 7)
            self.assertEqual(slot["owner"], 3)
            self.assertEqual(slot["state_after"], 3)
            self.assertEqual(slot["dependency"],
                             "GPU-complete target remains owned by publication/presentation consumer")
            self.assertEqual(slot["readiness_rejection_count"], 1)
            self.assertEqual(slot["last_scheduler_current"], "2:10:3")
            self.assertEqual(slot["producer_block_count"], 1)
            self.assertEqual(slot["last_producer_block_reason"], 5)
            self.assertEqual(slot["publication_count"], 0)

    def test_async_completed_pq_output_publishes_selects_and_presents_exact_frame(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            events = [
                {"seq": 1, "mono_ns": 10, "thread": 1, "component": 11,
                 "event": 1, "result": 0, "reason": 10,
                 "facts": [2, 7, 3, 41, 4, 50, 0, 8, 721, 3, 6, 9]},
                {"seq": 2, "mono_ns": 11, "thread": 1, "component": 11,
                 "event": 1, "result": 0, "reason": 1,
                 "facts": [50, 0, 8, 721, 3, 6, 9, 0, 1, 0, 0, 0]},
                {"seq": 3, "mono_ns": 12, "thread": 1, "component": 11,
                 "event": 12, "result": 5, "reason": 3,
                 "facts": [50, 0, 8, 721, 3, 6, 9, 1, 2, 90, 0, 0]},
                {"seq": 4, "mono_ns": 20, "thread": 1, "component": 11,
                 "event": 4, "result": 6, "reason": 5,
                 "facts": [50, 0, 8, 721, 3, 6, 9, 2, 3, 90, 12, 0]},
                {"seq": 5, "mono_ns": 21, "thread": 1, "component": 11,
                 "event": 9, "result": 1, "reason": 205,
                 "facts": [2, 7, 3, 50, 0, 8, 721, 3, 6, 9, 90, 4]},
                {"seq": 6, "mono_ns": 22, "thread": 1, "component": 11,
                 "event": 9, "result": 1, "reason": 206,
                 "facts": [2, 7, 3, 50, 0, 8, 721, 3, 6, 9, 90, 4]},
                {"seq": 7, "mono_ns": 23, "thread": 1, "component": 6,
                 "event": 3, "result": 1, "reason": 110,
                 "facts": [2, 7, 3, 3, 6, 4, 9, 2, 7, 3, 88, 1]},
                {"seq": 8, "mono_ns": 30, "thread": 1, "component": 11,
                 "event": 11, "result": 7, "reason": 6,
                 "facts": [50, 0, 8, 721, 3, 6, 9, 3, 0, 0, 0, 0]},
            ]
            trace.write_text(json.dumps({"schema": 1, "session": 3, "capacity": 8,
                                         "recorded": len(events), "dropped": 0}) + "\n" +
                             "\n".join(json.dumps(event) for event in events) + "\n",
                             encoding="utf-8")
            report = analyze(trace, root / "out")
            self.assertTrue(report["trace_complete"])
            self.assertEqual(report["last_nonterminal_output_slots"], [])
            with (root / "out" / "output_slot_lifecycle.csv").open(encoding="utf-8") as source:
                row = next(csv.DictReader(source))
            self.assertEqual(row["source_sequence"], "7")
            self.assertEqual(row["publication_count"], "1")
            self.assertEqual(row["presentation_selection_count"], "1")
            self.assertEqual(row["state_after"], "0")

    def test_native_present_source_classification_uses_kodi_observation_boundary(self):
        events = [
            # Low-level queue-present carries no video source and is deliberately not source-classified.
            {"seq": 1, "component": 6, "event": 3, "reason": 100,
             "facts": [0] * 12},
            # Kodi's PQ disposition identifies the exact output and current frame.
            {"seq": 2, "component": 6, "event": 3, "reason": 110,
             "facts": [2, 7, 3, 3, 6, 4, 9, 2, 7, 3, 88, 1]},
        ]
        findings = build_invariants(events)
        self.assertFalse(any(f["invariant"] == "SOURCELESS_OUTPUT_SUBMITTED_WHILE_VIDEO_CURRENT"
                             for f in findings))

    def test_identical_adjacent_output_environment_events_are_aggregated(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            facts = [3, 2, 3, 2, 1, 1, 0, 0, 0, 0, 0, 0]
            events = [
                {"seq": 1, "mono_ns": 10, "thread": 1, "component": 12,
                 "event": 5, "result": 2, "reason": 4, "facts": facts},
                {"seq": 2, "mono_ns": 20, "thread": 1, "component": 12,
                 "event": 5, "result": 2, "reason": 4, "facts": facts},
                {"seq": 3, "mono_ns": 30, "thread": 1, "component": 12,
                 "event": 4, "result": 10, "reason": 4, "facts": facts},
                {"seq": 4, "mono_ns": 40, "thread": 1, "component": 12,
                 "event": 5, "result": 2, "reason": 4, "facts": facts},
            ]
            trace.write_text(
                json.dumps({"schema": 1, "session": 9, "capacity": 4,
                            "recorded": len(events), "dropped": 0}) + "\n" +
                "\n".join(json.dumps(event) for event in events) + "\n",
                encoding="utf-8")
            report = analyze(trace, root / "out")
            self.assertEqual(report["output_environment_event_count"], 4)
            self.assertEqual(report["output_environment_distinct_run_count"], 3)
            self.assertEqual(report["output_environment_aggregated_repetitions"], 1)
            with (root / "out" / "output_environment_timeline.csv").open(
                    encoding="utf-8", newline="") as source:
                rows = list(csv.DictReader(source))
            self.assertEqual([row["repetition_count"] for row in rows], ["2", "1", "1"])
            self.assertEqual([row["last_seq"] for row in rows], ["2", "3", "4"])

    def test_recipe_wait_reason_is_not_misreported_as_authority_difference(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            event = {"seq": 1, "mono_ns": 10, "thread": 1, "component": 12,
                     "event": 6, "result": 6, "reason": 4,
                     "facts": [3, 2, 3, 2, 1, 1, 0, 0, 0, 0, 0, 6]}
            trace.write_text(
                json.dumps({"schema": 1, "session": 10, "capacity": 1,
                            "recorded": 1, "dropped": 0}) + "\n" +
                json.dumps(event) + "\n", encoding="utf-8")

            analyze(trace, root / "out")
            with (root / "out" / "output_environment_timeline.csv").open(
                    encoding="utf-8", newline="") as source:
                row = next(csv.DictReader(source))
            self.assertEqual(row["recipe_wait_reason"],
                             "ACTIVATION_TRANSACTION_NOT_RETARGETABLE")
            self.assertEqual(row["first_difference_code"], "")
            self.assertEqual(row["first_difference"], "")

    def test_recipe_wait_checkpoint_preserves_count_and_end_state(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            base = [6, 2, 3, 2, 1, 1, 0, 0, 0, 0, 0, 1]
            events = [
                {"seq": 1, "mono_ns": 10, "thread": 1, "component": 12,
                 "event": 6, "result": 2, "reason": 4, "facts": base},
                {"seq": 1025, "mono_ns": 2000, "thread": 1, "component": 12,
                 "event": 12, "result": 2, "reason": 5,
                 "facts": base[:11] + [1024]},
                {"seq": 1402, "mono_ns": 3000, "thread": 1, "component": 12,
                 "event": 4, "result": 2, "reason": 5,
                 "facts": base[:11] + [1400]},
            ]
            trace.write_text(
                json.dumps({"schema": 1, "session": 11, "capacity": 3,
                            "recorded": 3, "dropped": 0}) + "\n" +
                "\n".join(json.dumps(event) for event in events) + "\n",
                encoding="utf-8")
            analyze(trace, root / "out")
            with (root / "out" / "output_environment_timeline.csv").open(
                    encoding="utf-8", newline="") as source:
                rows = list(csv.DictReader(source))
            self.assertEqual([row["wait_observation"] for row in rows],
                             ["START", "CHECKPOINT", "END"])
            self.assertEqual([row["wait_repetitions"] for row in rows],
                             ["", "1024", "1400"])
            self.assertTrue(all(row["recipe_wait_reason"] ==
                                "INVALID_VIDEO_PREPARATION_INTENT" for row in rows))

    def test_frame_pipeline_joins_source_and_feedback_by_exact_identity(self):
        source = [2, 243, 3]
        events = [
            {"seq": 1, "mono_ns": 10, "component": 1, "event": 2,
             "reason": 0, "facts": source + [0] * 9},
            {"seq": 12, "mono_ns": 18, "component": 2, "event": 3,
             "result": 0, "reason": 0, "facts": source + [0] * 9},
            # This renderer result is deliberately not treated as exact producer T readiness.
            {"seq": 2, "mono_ns": 19, "component": 2, "event": 4,
             "reason": 0, "facts": source + [0] * 9},
            {"seq": 13, "mono_ns": 20, "component": 15, "event": 12,
             "reason": 49, "facts": [99, 0, 2, 3, 5, 1, *source, 1, 7, 501]},
            {"seq": 20, "mono_ns": 21, "component": 13, "event": 1,
             "result": 0, "reason": 2, "facts": source + [0] * 9},
            {"seq": 21, "mono_ns": 25, "component": 13, "event": 3,
             "result": 0, "reason": 2, "facts": source + [0] * 9},
            {"seq": 22, "mono_ns": 28, "component": 13, "event": 4,
             "result": 0, "reason": 2, "facts": source + [0] * 9},
            {"seq": 23, "mono_ns": 26, "component": 1, "event": 2,
             "result": 1, "reason": 10,
             "facts": [2, 244, 3, 1, 2, 0, 0, 0, 40000, 0, 2, 0]},
            {"seq": 3, "mono_ns": 30, "component": 5, "event": 3,
             "reason": 0, "facts": source + [0] * 9},
            {"seq": 4, "mono_ns": 40, "component": 5, "event": 4,
             "reason": 1, "facts": source + [0] * 9},
            {"seq": 5, "mono_ns": 45, "component": 11, "event": 9,
             "reason": 205, "facts": source + [0] * 9},
            {"seq": 6, "mono_ns": 48, "component": 11, "event": 2,
             "reason": 208, "facts": source + [1, 0, 2, 721, 3, 4, 5, 90, 1001]},
            # Source was cleared from the publication after ownership transfer.
            {"seq": 7, "mono_ns": 50, "component": 6, "event": 3,
             "reason": 110, "facts": [0, 0, 0, 3, 6, 4, 9, 0, 0, 0, 1001, 1]},
            {"seq": 8, "mono_ns": 60, "component": 6, "event": 4,
             "reason": 0, "result": 0, "facts": [1001] + [0] * 11},
            {"seq": 9, "mono_ns": 68, "component": 11, "event": 2,
             "reason": 208, "facts": source + [1, 0, 2, 721, 3, 4, 5, 90, 1002]},
            {"seq": 10, "mono_ns": 70, "component": 6, "event": 3,
             "reason": 110, "facts": [0, 0, 0, 3, 6, 4, 9, 0, 0, 0, 1002, 1]},
            {"seq": 11, "mono_ns": 80, "component": 6, "event": 4,
             "reason": 0, "result": 0, "facts": [1002] + [0] * 11},
        ]
        rows, summary = build_frame_pipeline(events)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["scheduler_to_t_ns"], 10)
        self.assertEqual(rows[0]["video_t_ready_event_seq"], 13)
        self.assertEqual(rows[0]["video_t_ready_observation"], "HOST_STABLE_PROMOTION")
        self.assertEqual(rows[0]["video_execution_to_t_ready_ns"], 2)
        self.assertEqual(rows[0]["composition_mode"], "VIDEO_GUI")
        self.assertEqual(rows[0]["t_to_composition_admission_ns"], 1)
        self.assertEqual(rows[0]["composition_submit_to_complete_ns"], 3)
        self.assertEqual(rows[0]["pq_submit_to_complete_ns"], 10)
        self.assertEqual(rows[0]["publication_wait_ns"], 3)
        self.assertEqual(rows[0]["native_submit_to_presented_ns"], 10)
        self.assertEqual(rows[0]["scheduler_advances_composition_submit_to_complete"], 1)
        self.assertTrue(rows[0]["physically_presented"])
        self.assertEqual(rows[0]["presented_feedback_count"], 2)
        self.assertEqual(summary["unique_presented_video_sources"], 1)
        self.assertEqual(summary["repeated_presentations_after_first"], 1)

    def test_frame_pipeline_joins_video_only_conversion_and_owner_boundary(self):
        source = [2, 244, 3]
        events = [
            {"seq": 1, "mono_ns": 10, "component": 1, "event": 2,
             "reason": 0, "facts": source + [0] * 9},
            {"seq": 2, "mono_ns": 16, "component": 6, "event": 3,
             "reason": 110, "facts": [0] * 10 + [778, 1]},
            {"seq": 3, "mono_ns": 20, "component": 13, "event": 1,
             "reason": 3, "facts": source + [0] * 9},
            {"seq": 4, "mono_ns": 25, "component": 13, "event": 3,
             "reason": 3, "facts": source + [0] * 9},
            {"seq": 5, "mono_ns": 30, "component": 13, "event": 4,
             "reason": 3, "facts": source + [0] * 9},
        ]

        rows, _ = build_frame_pipeline(events)

        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["composition_mode"], "VIDEO_ONLY_CONVERSION")
        self.assertEqual(rows[0]["t_to_composition_admission_ns"], "")
        self.assertEqual(rows[0]["composition_admission_to_submit_ns"], 5)
        self.assertEqual(rows[0]["presentation_boundaries_current_to_composition"], 1)

    def test_frame_pipeline_localizes_render_manager_submission_lead_loss(self):
        source = [2, 49, 3]
        events = []
        for sequence, stage, timestamp in (
            (1, 1, 100), (2, 2, 110), (3, 3, 900), (4, 4, 905),
            (5, 5, 950), (6, 6, 960), (7, 7, 980), (8, 8, 985),
            (9, 9, 989), (10, 10, 990),
        ):
            ticket = [7, 88] if stage >= 6 else [0, 0]
            events.append({"seq": sequence, "mono_ns": timestamp, "component": 1,
                           "event": 12, "result": stage, "reason": 31,
                           "facts": source + [2, 49] + ticket + [0] * 5})
        rows, _ = build_frame_pipeline(events)
        self.assertEqual(rows[0]["present_lock_wait_ns"], 10)
        self.assertEqual(rows[0]["present_lock_held_submission_ns"], 790)
        self.assertEqual(rows[0]["pre_lifecycle_lock_setup_ns"], 5)
        self.assertEqual(rows[0]["renderer_lifecycle_lock_wait_ns"], 45)
        self.assertEqual(rows[0]["renderer_lifecycle_lock_held_ns"], 35)
        self.assertEqual(rows[0]["renderer_submit_call_ns"], 20)
        self.assertEqual(rows[0]["post_lifecycle_lock_setup_ns"], 4)
        self.assertEqual(rows[0]["present_lock_reacquire_ns"], 1)
        submission_rows = build_render_manager_submission_timing(events)
        self.assertEqual(len(submission_rows), 1)
        self.assertEqual(submission_rows[0]["ticket_authority_generation"], 7)
        self.assertEqual(submission_rows[0]["ticket_identity"], 88)
        self.assertEqual(submission_rows[0]["present_lock_wait_ns"], 10)
        self.assertEqual(submission_rows[0]["present_lock_held_ns"], 790)
        self.assertEqual(submission_rows[0]["renderer_lifecycle_lock_wait_ns"], 45)
        self.assertEqual(submission_rows[0]["renderer_lifecycle_lock_held_ns"], 35)
        self.assertFalse(submission_rows[0]["ticket_conflict"])
        findings = build_invariants(events)
        self.assertFalse(any(f["invariant"] == "FRAME_SLOT_NOT_TERMINAL_AT_CAPTURE_END"
                             for f in findings))

    def test_gpu_command_join_bounds_completion_and_reconcile_by_source_ticket(self):
        source = [2, 49, 3]
        events = [
            {"seq": 1, "mono_ns": 100, "component": 13, "event": 12,
             "result": 1, "reason": 3,
             "facts": source + [7, 88, 12, 55, 4, 0, 9, 10, 6]},
            {"seq": 2, "mono_ns": 90, "component": 4, "event": 3,
             "result": 0, "reason": 0,
             "facts": [55, 2, 3, 6, 1, 0] + [0] * 6},
            {"seq": 3, "mono_ns": 120, "component": 4, "event": 6,
             "result": 1, "reason": 2,
             "facts": [55, 2, 3, 12, 0, 6, 1, 0] + [0] * 4},
            {"seq": 4, "mono_ns": 150, "component": 4, "event": 4,
             "result": 0, "reason": 1,
             "facts": [55, 2, 3, 12, 0, 6, 0, 0] + [0] * 4},
            {"seq": 5, "mono_ns": 155, "component": 13, "event": 4,
             "result": 2, "reason": 2,
             "facts": source + [4, 0, 9, 10, 2, 3, 6, 12, 0]},
            {"seq": 6, "mono_ns": 200, "component": 5, "event": 3,
             "result": 1, "reason": 0,
             "facts": source + [900, 0, 4, 3, 6, 7, 88, 13, 56]},
            {"seq": 7, "mono_ns": 190, "component": 4, "event": 3,
             "result": 0, "reason": 0,
             "facts": [56, 2, 3, 6, 2, 0] + [0] * 6},
            {"seq": 8, "mono_ns": 220, "component": 4, "event": 6,
             "result": 1, "reason": 2,
             "facts": [56, 2, 3, 13, 0, 6, 2, 0] + [0] * 4},
            {"seq": 9, "mono_ns": 250, "component": 4, "event": 4,
             "result": 0, "reason": 1,
             "facts": [56, 2, 3, 13, 0, 6, 0, 0] + [0] * 4},
            {"seq": 10, "mono_ns": 260, "component": 5, "event": 4,
             "result": 2, "reason": 1,
             "facts": source + [900, 0, 4, 3, 6, 7, 88, 13, 56]},
            {"seq": 11, "mono_ns": 150, "component": 17, "event": 4, "reason": 13,
             "result": 1, "facts": [55, 12, 0, 1, 6, 2, 1, 115, 120, 120, 5, 0]},
            {"seq": 12, "mono_ns": 250, "component": 17, "event": 4, "reason": 13,
             "result": 1, "facts": [56, 13, 0, 2, 6, 2, 1, 215, 220, 220, 5, 0]},
        ]
        rows, summary = build_gpu_command_timing(events)
        self.assertEqual(len(rows), 2)
        by_stage = {row["stage"]: row for row in rows}
        composition = by_stage["VIDEO_GUI_COMPOSITION"]
        self.assertEqual(composition["ticket_identity"], 88)
        self.assertEqual(composition["submit_to_observed_completion_ns"], 60)
        self.assertEqual(composition["last_pending_to_observed_completion_ns"], 30)
        self.assertEqual(composition["observed_completion_to_reconcile_ns"], 5)
        self.assertTrue(composition["token_matches_completion"])
        pq = by_stage["PQ_OUTPUT"]
        self.assertEqual(pq["source_sequence"], 49)
        self.assertEqual(pq["ticket_identity"], 88)
        self.assertEqual(pq["observed_completion_to_reconcile_ns"], 10)
        self.assertTrue(pq["token_matches_completion"])
        self.assertEqual(summary["linked_command_count"], 2)

    def test_repeated_paused_source_is_distinct_from_new_resumed_source(self):
        events = []
        for index, (source_sequence, feedback_id) in enumerate(
                ((20, 101), (20, 102), (21, 103))):
            source = [2, source_sequence, 3]
            facts = source + [0] * 7 + [feedback_id, 0]
            events.append({"seq": index * 2, "mono_ns": index * 10,
                           "component": 6, "event": 3, "result": 1,
                           "reason": 110, "facts": facts})
            events.append({"seq": index * 2 + 1, "mono_ns": index * 10 + 5,
                           "component": 6, "event": 4, "result": 0,
                           "reason": 0,
                           "facts": [feedback_id] + [0] * 11})
        rows, summary = build_frame_pipeline(events)
        self.assertEqual(len(rows), 2)
        self.assertEqual(summary["unique_presented_video_sources"], 2)
        self.assertEqual(summary["repeated_presentations_after_first"], 1)

    def test_frame_lifecycle_reports_unresolved_obligation_without_hiding_it(self):
        event = {"seq": 21, "component": 1, "event": 1, "reason": 0,
                 "facts": [4, 12, 2, 3, 8, 0, 0, 0, 0, 0, 0, 0]}
        findings = build_invariants([event])
        self.assertTrue(any(f["invariant"] == "ADMITTED_FRAME_WITHOUT_SLOT_TRANSITION"
                            and f["event_refs"] == [21] for f in findings))

    def test_explicit_slot_retirement_closes_frame_lifecycle(self):
        admitted = {"seq": 2, "component": 1, "event": 1, "reason": 0,
                    "facts": [4, 12, 2, 3, 8, 0, 0, 0, 0, 0, 0, 0]}
        retired = {"seq": 9, "component": 1, "event": 10, "reason": 6,
                   "facts": [4, 12, 2, 3, 8, 6, 1, 0, 0, 0, 0, 0]}
        findings = build_invariants([admitted, retired])
        self.assertFalse(any(f["invariant"] == "ADMITTED_FRAME_WITHOUT_SLOT_TRANSITION"
                             for f in findings))
        self.assertFalse(any(f["invariant"] == "FRAME_SLOT_NOT_TERMINAL_AT_CAPTURE_END"
                             for f in findings))

    def test_scheduler_snapshot_measures_source_advance_before_exact_t(self):
        def f64(value):
            return struct.unpack("<Q", struct.pack("<d", value))[0]

        def selection(seq, time_ns, source, handle, pts, clock, speed, paused):
            facts = [*source, *handle, f64(pts), f64(clock), f64(speed), f64(16683.0),
                     paused, 9, 6]
            return {"seq": seq, "mono_ns": time_ns, "component": 1, "event": 2,
                    "result": 1, "reason": 10, "facts": facts}

        source_a = (2, 41, 3)
        source_b = (2, 42, 3)
        events = [
            selection(10, 100, source_a, (1, 7), 410000.0, 411000.0, 1.0, 0),
            selection(11, 200, source_b, (2, 8), 426683.0, 427000.0, 1.0, 0),
            {"seq": 12, "mono_ns": 299, "component": 2, "event": 4, "result": 1,
             "reason": 0, "facts": [*source_a, 1, 7, 5, 501, 0, 0, 0, 0]},
            {"seq": 13, "mono_ns": 300, "component": 15, "event": 12, "result": 1,
             "reason": 49, "facts": [99, 0, 2, 3, 5, 1, *source_a, 1, 7, 501]},
        ]
        rows = build_scheduler_timing(events)
        first = rows[0]
        self.assertEqual(first["t_ready_state"], "COMPLETED_AFTER_SELECTION")
        self.assertEqual(first["scheduler_to_t_ns"], 200)
        self.assertEqual(first["distinct_scheduler_sources_while_waiting"], 1)
        self.assertEqual(first["scheduler_source_at_t_ready"], "2:42:3")
        self.assertEqual(first["scheduler_sequence_distance"], 1)
        self.assertEqual(first["paused"], 0)

    def test_current_t_reconciliation_joins_normal_ticketless_continuation(self):
        source = [3, 120, 4]
        passed = (1 << 11) - 1
        events = [
            {"seq": 1, "mono_ns": 100, "thread": 6, "component": 16, "event": 12,
             "result": 7, "reason": 244,
             "facts": source + [0, 0, *source, 0, 0, 0, 1 << 5]},
            {"seq": 2, "mono_ns": 101, "thread": 6, "component": 16, "event": 12,
             "result": 0, "reason": 249,
             "facts": source + [0, 0, passed, 0, 2, 1, 4, 77, 1]},
        ]
        rows = build_current_t_reconciliation(events)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["source"], "3:120:4")
        self.assertEqual(rows[0]["ticket_identity"], 0)
        self.assertEqual(rows[0]["normal_continuation_result"], "ADMITTED")
        self.assertEqual(rows[0]["normal_continuation_invoked"], 1)
        self.assertEqual(rows[0]["normal_continuation_event_seq"], 2)
        self.assertEqual(rows[0]["classification"], "NORMAL_EXACT_T_CONTINUATION_INVOKED")

    def test_composition_rejection_reports_exact_input_gate(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            event = {"seq": 1, "mono_ns": 10, "thread": 2, "component": 13,
                     "event": 5, "result": 12, "reason": 0,
                     "facts": [2, 8, 3, 1, 4, 0, 5, 6, 7, 0, 0, 0]}
            trace.write_text(json.dumps({"schema": 1, "session": 8, "capacity": 1,
                                         "recorded": 1, "dropped": 0}) + "\n" +
                             json.dumps(event) + "\n", encoding="utf-8")
            analyze(trace, root / "out")
            with (root / "out" / "timeline.csv").open(encoding="utf-8",
                                                         newline="") as source:
                row = next(csv.DictReader(source))
            self.assertEqual(row["component_detail"], "DESCRIPTOR_CONTRACT_INVALID")

    def test_queued_preparation_bridge_reason_is_readable(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            event = {"seq": 1, "mono_ns": 10, "thread": 2, "component": 15,
                     "event": 6, "result": 0, "reason": 211,
                     "facts": [2, 8, 3, 1, 4, 5, 6, 7, 8, 9, 0, 10]}
            trace.write_text(json.dumps({"schema": 1, "session": 8, "capacity": 1,
                                         "recorded": 1, "dropped": 0}) + "\n" +
                             json.dumps(event) + "\n", encoding="utf-8")
            analyze(trace, root / "out")
            with (root / "out" / "timeline.csv").open(encoding="utf-8",
                                                         newline="") as source:
                row = next(csv.DictReader(source))
            self.assertEqual(row["reason_detail"], "SNAPSHOT_UNAVAILABLE")

    def test_no_producer_candidate_observation_preserves_absent_ticket_and_owner_context(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            trace = root / "events.jsonl"
            event = {"seq": 4, "mono_ns": 40, "thread": 2, "component": 15,
                     "event": 12, "result": 0, "reason": 210,
                     "facts": [0, 0, 0, 0, 0, 0, 0, 0, 7, 8, 9, 10]}
            trace.write_text(json.dumps({"schema": 1, "session": 8, "capacity": 1,
                                         "recorded": 1, "dropped": 0}) + "\n" +
                             json.dumps(event) + "\n", encoding="utf-8")
            analyze(trace, root / "out")
            with (root / "out" / "timeline.csv").open(encoding="utf-8",
                                                         newline="") as source:
                row = next(csv.DictReader(source))
            self.assertEqual(row["reason_detail"], "NO_PRODUCER_CANDIDATE")
            self.assertEqual(row["facts_text"], "0:0:0:0:0:0:0:0:7:8:9:10")

    def test_user_pause_and_resume_are_distinct_from_clock_observation(self):
        events = [
            {"seq": 4, "mono_ns": 100, "component": 14, "event": 12,
             "facts": [190, 0, 1000000, 1, 0, 0, 0, 0, 0, 0, 0, 0]},
            {"seq": 9, "mono_ns": 200, "component": 14, "event": 12,
             "facts": [79, 1, 0, 0, 1000000, 0, 0, 0, 0, 0, 0, 0]},
        ]
        rows = build_playback_control(events)
        self.assertEqual(len(rows), 2)
        self.assertTrue(rows[0]["is_paused"])
        self.assertFalse(rows[1]["is_paused"])
        self.assertEqual(rows[1]["speed_after_micro"], 1000000)
        self.assertEqual(rows[0]["source"], "explicit_user_action")

    def test_playback_segments_follow_scheduler_clock_snapshots(self):
        def snapshot(seq, paused, source_sequence):
            facts = [2, source_sequence, 3, 1, seq, 0, 0, 0, 40000, paused, seq, 0]
            facts[6] = 0x3FF0000000000000 + seq  # valid double payloads, distinct samples
            facts[7] = 0x3FF0000000000000 if not paused else 0
            return {"seq": seq, "mono_ns": seq * 10, "component": 1,
                    "event": 2, "reason": 10, "facts": facts}

        segments = build_playback_segments([
            snapshot(1, 0, 40), snapshot(2, 0, 41),
            snapshot(3, 1, 41), snapshot(4, 1, 41), snapshot(5, 0, 42),
        ])
        self.assertEqual([segment["state"] for segment in segments],
                         ["playing", "paused", "playing"])
        self.assertEqual([segment["scheduler_snapshot_count"] for segment in segments],
                         [2, 2, 1])
        self.assertEqual(segments[1]["start_source"], "2:41:3")
        self.assertEqual(segments[1]["first_scheduler_source"], "2:41:3")
        self.assertEqual(segments[-1]["boundary"], "capture_end")

    def test_playback_segments_include_explicit_controls_without_fabricated_frame_ownership(self):
        def snapshot(seq, paused, source_sequence):
            facts = [2, source_sequence, 3, 1, seq, 0, 0, 0, 40000, paused, seq, 0]
            facts[6] = 0x3FF0000000000000 + seq
            facts[7] = 0 if paused else 0x3FF0000000000000
            return {"seq": seq, "mono_ns": seq * 10, "component": 1,
                    "event": 2, "reason": 10, "facts": facts}

        events = [snapshot(1, 0, 40)]
        paused = False
        for index in range(28):
            paused = not paused
            seq = index * 2 + 2
            events.append({"seq": seq, "mono_ns": seq * 10, "component": 14,
                           "event": 12, "facts": [12, int(not paused), 1000000 if not paused else 0,
                                                    int(paused), 0 if paused else 1000000, 0]})
            if index == 0:
                events.append(snapshot(seq + 1, int(paused), 41))

        segments = build_playback_segments(events)
        self.assertEqual(len(segments), 29)
        self.assertEqual(sum(segment["start_boundary"] == "explicit_control"
                             for segment in segments), 28)
        explicit_pause = segments[1]
        self.assertEqual(explicit_pause["state"], "paused")
        self.assertEqual(explicit_pause["start_source"], "")
        self.assertEqual(explicit_pause["first_scheduler_source"], "2:41:3")
        self.assertEqual(explicit_pause["scheduler_snapshot_count"], 1)

    def test_schema4_sidecar_separates_attempted_selected_filtered_and_occupancy(self):
        with tempfile.TemporaryDirectory() as directory:
            trace = Path(directory) / "trace.jsonl"
            sidecar = Path(str(trace) + ".flightbin")
            header = struct.pack("<8sIIQQQQQQQII", b"KODIFLT1", 4, 136, 4, 99,
                                 3, 0, 0, 2, 3, 8, 1)
            sidecar.write_bytes(header + bytes(4 * 136))
            trace.write_text(json.dumps({"schema": 4}) + "\n", encoding="utf-8")
            parsed, events = read_trace(trace)
        self.assertEqual(events, [])
        self.assertEqual(parsed["schema"], 4)
        self.assertEqual(parsed["attempted"], 5)
        self.assertEqual(parsed["selected"], 3)
        self.assertEqual(parsed["filtered"], 2)
        self.assertEqual(parsed["recorded"], 0)
        self.assertEqual(parsed["highest_occupancy"], 3)
        self.assertEqual(parsed["dropped"], 3)


if __name__ == "__main__":
    unittest.main()
