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
                     build_render_manager_submission_timing,
                     build_scheduler_timing, read_trace)


class FlightAnalyzerTest(unittest.TestCase):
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
            self.assertEqual(len(list((root / "out").glob("*.csv"))), 19)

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
            {"seq": 2, "mono_ns": 20, "component": 2, "event": 4,
             "reason": 0, "facts": source + [0] * 9},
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
            {"seq": 12, "mono_ns": 300, "component": 2, "event": 4, "result": 1,
             "reason": 0, "facts": [*source_a, 1, 7, 5, 501, 0, 0, 0, 0]},
        ]
        rows = build_scheduler_timing(events)
        first = rows[0]
        self.assertEqual(first["t_ready_state"], "COMPLETED_AFTER_SELECTION")
        self.assertEqual(first["scheduler_to_t_ns"], 200)
        self.assertEqual(first["distinct_scheduler_sources_while_waiting"], 1)
        self.assertEqual(first["scheduler_source_at_t_ready"], "2:42:3")
        self.assertEqual(first["scheduler_sequence_distance"], 1)
        self.assertEqual(first["paused"], 0)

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


if __name__ == "__main__":
    unittest.main()
