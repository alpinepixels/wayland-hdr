#!/usr/bin/env python3
"""Reconstruct Kodi's opt-in numeric Vulkan flight-recorder stream (stdlib only)."""
import argparse
import csv
import json
import math
import struct
from collections import defaultdict
from pathlib import Path

COMPONENTS = {1: "render_manager", 2: "video_renderer", 3: "libplacebo",
              4: "vulkan_command", 5: "vulkan_output", 6: "wayland_present",
              7: "video_output_authority", 8: "audio_clock", 9: "runtime", 10: "decoder",
              11: "output_slot", 12: "output_environment", 13: "composition",
              14: "playback_control", 15: "video_producer"}
EVENTS = {1: "admit", 2: "select", 3: "submit", 4: "complete", 5: "reject",
          6: "defer", 7: "supersede", 8: "revoke", 9: "transfer", 10: "retire",
          11: "free", 12: "state", 13: "span_begin", 14: "span_end"}
VIDEO_PRODUCER_STAGES = {
    1: "RENDERER_PENDING_RECONCILE", 2: "RENDERER_GRAPH_SUBMIT",
    3: "GRAPH_ADMISSION", 4: "PRODUCER_SLOT_STAGE", 5: "IMPORT_ADMISSION",
    6: "DECODED_FRAME_IMPORT", 7: "IMPORTED_RESOURCE_ATTACH",
    8: "TARGET_RECLAIM_AND_RESERVE", 9: "TARGET_REALIZE",
    10: "TIMELINE_SEMAPHORE_CREATE", 11: "LIBPLACEBO_RENDERER_CREATE",
    12: "EXECUTOR_PRIMARY", 13: "EXECUTOR_SOURCE_TARGET_PARAMS",
    14: "EXECUTOR_BACKEND_LEASE", 15: "EXECUTOR_WORK_COMPLETION_RESERVATION",
    16: "RENDER_MUTEX_WAIT", 17: "RENDER_PEAK_STATE_PREPARE",
    18: "LIBPLACEBO_EXECUTION_PREPARE", 19: "PL_RENDER_IMAGE",
    20: "LIBPLACEBO_EXECUTION_FINALIZE", 21: "PL_GPU_FLUSH",
    22: "TARGET_HOLD_AFTER_FLUSH", 23: "TARGET_RECONCILE_AND_RECLAIM",
    24: "PQ_GRAPH_EXECUTE", 25: "PQ_EXECUTOR_EXECUTE", 26: "PQ_COMMAND_RECORD",
    27: "PQ_VULKAN_QUEUE_SUBMIT", 28: "PRODUCER_EXECUTE_PRODUCTION",
    29: "LIBPLACEBO_RENDERER_DESTROY", 30: "TIMELINE_SEMAPHORE_DESTROY",
    31: "LIBPLACEBO_SIGNAL_BOUND", 32: "PRODUCER_COMPLETION_POLL",
    33: "PRODUCER_TARGET_RECLAIM", 34: "GRAPH_COMPLETION_RECONCILE",
    35: "LIBPLACEBO_WORK_SIGNAL_BINDING", 36: "LIBPLACEBO_RENDERER_REUSE",
    90: "VULKAN_QUEUE_LOCK_ATTEMPT", 91: "VULKAN_QUEUE_LOCK_ACQUIRED",
    92: "VULKAN_QUEUE_LOCK_RELEASED", 93: "VULKAN_QUEUE_MUTEX_WAIT_BEGIN",
    94: "VULKAN_QUEUE_MUTEX_WAIT_END", 100: "RENDERER_LOGGING_TOTAL",
    35: "LIBPLACEBO_WORK_SIGNAL_BINDING",
}
STABLE_OUTPUT_DIFFERENCES = {
    1: "POLICY_DESIRED_OUTPUT", 2: "POLICY_RENDERER_GENERATION",
    3: "POLICY_DISPLAY_GENERATION", 4: "POLICY_SETTINGS_GENERATION",
    5: "POLICY_EXECUTION", 6: "POLICY_SAFE_FALLBACK",
    7: "OUTPUT_ENVIRONMENT_PRESENCE", 8: "OUTPUT_ENVIRONMENT_DISPLAY_FACTS",
    9: "OUTPUT_ENVIRONMENT_POLICY_FACTS", 10: "ADAPTER_PREPARATION_PRESENCE",
    11: "SURFACE_RESOURCE_GENERATION", 12: "SURFACE_CONTRACT",
    13: "METADATA_SEMANTIC_GENERATION", 14: "METADATA_RESOURCE_GENERATION",
    15: "METADATA_CONTRACT", 16: "FRAME_LOCAL_TARGET_GENERATION",
    17: "TARGET_EXECUTION_CONTEXT", 18: "TARGET_ENVIRONMENT", 19: "NONE",
    20: "UNKNOWN_COMPONENT", 21: "UNKNOWN",
}
RECIPE_WAIT_REASONS = {
    1: "OUTPUT_REQUEST_POLICY_MISMATCH", 2: "INVALID_VIDEO_PREPARATION_INTENT",
    3: "STALE_PREPARATION_INTENT", 4: "SHUTDOWN_REQUESTED",
    5: "RECIPE_REVISION_EXHAUSTED", 6: "ACTIVATION_TRANSACTION_NOT_RETARGETABLE",
    7: "ACTIVE_RUNTIME_NOT_QUIESCENT", 8: "RETAINED_PREDECESSOR_PRESENT",
}
COMPOSITION_INPUT_GATES = {
    1: "EXECUTOR_NOT_REARMED", 2: "COMMAND_ALREADY_RECORDING",
    3: "COMPLETED_RESULT_NOT_TAKEN", 4: "REQUIRED_AUTHORITY_MISSING",
    5: "HDR_GUI_REFERENCE_WHITE_INVALID", 6: "GUI_ONLY_PIPELINE_MISSING",
    7: "EXECUTION_CONTEXT_INVALID", 8: "AUTHORITY_SET_MISMATCH",
    9: "VIDEO_SOURCE_IDENTITY_INVALID", 10: "GUI_LEASE_INVALID",
    11: "GUI_POOL_GENERATION_MISMATCH", 12: "DESCRIPTOR_CONTRACT_INVALID",
    13: "BEGIN_RENDERING_CALLBACK_MISSING", 14: "END_RENDERING_CALLBACK_MISSING",
}
RENDER_MANAGER_SUBMISSION_STAGES = {
    1: "submission_entry_ns",
    2: "present_lock_acquired_ns",
    3: "present_lock_release_boundary_ns",
    4: "renderer_lifecycle_lock_attempt_ns",
    5: "renderer_lifecycle_lock_acquired_ns",
    6: "renderer_submit_entered_ns",
    7: "renderer_submit_returned_ns",
    8: "renderer_lifecycle_lock_released_ns",
    9: "present_lock_reacquire_attempt_ns",
    10: "present_lock_reacquired_ns",
}
RENDER_MANAGER_SUBMISSION_STAGES_LEGACY = {
    1: "submission_entry_ns",
    2: "present_lock_acquired_ns",
    3: "present_lock_release_boundary_ns",
    4: "renderer_lifecycle_lock_acquired_ns",
    5: "renderer_submit_entered_ns",
    6: "renderer_submit_returned_ns",
    7: "present_lock_reacquired_ns",
}
COORDINATOR_RESULTS = {
    1: "CANCELLED", 2: "CANCELLED_OLDER_PENDING", 3: "REBOUND_ACTIVE",
    4: "REQUESTED", 5: "ADOPTED_BASELINE", 6: "READY", 7: "DISCARDED",
    8: "ACTIVATING", 9: "PRESERVED", 10: "DESTROYED",
    11: "FAILED_PRESERVED_ACTIVE", 12: "ACTIVATION_FAILED_INACTIVE",
    13: "RESTORED_ACTIVE", 14: "RESTORATION_FAILED_INACTIVE",
}
COORDINATOR_OPERATIONS = {
    1: "cancel-pending-for-replacement", 2: "request-rebound-active",
    3: "request-pending", 4: "adopt-existing-baseline", 5: "mark-ready",
    6: "bind-runtime-output-target", 7: "replace-cancelled-runtime-candidate",
    8: "discard-prepared-runtime-candidate", 9: "begin-destructive-activation",
    10: "abort-destructive-activation", 11: "record-previous-surface",
    12: "fail-pending", 13: "fail-destructive-activation", 14: "restore-active",
    15: "fail-restoration",
}


def read_trace(path):
    durable_path = Path(str(path) + ".flightbin")
    if durable_path.exists():
        data = durable_path.read_bytes()
        if len(data) < 40:
            raise ValueError("durable flight recorder header is truncated")
        magic, version, record_bytes, capacity, session, attempted = struct.unpack_from(
            "<8sIIQQQ", data, 0)
        if magic != b"KODIFLT1" or version != 1 or record_bytes != 136:
            raise ValueError("unsupported durable flight recorder format")
        if len(data) != 40 + capacity * record_bytes:
            raise ValueError("durable flight recorder file size does not match its header")
        events = []
        for slot in range(capacity):
            values = struct.unpack_from("<QQQHHHH12QQ", data, 40 + slot * record_bytes)
            sequence, mono_ns, thread, component, event, result, reason = values[:7]
            facts = list(values[7:19])
            stamp = values[19]
            # Empty, in-progress, and torn slots are not evidence. The attempted counter
            # still includes their sequence, so loss remains explicit in the derived header.
            if stamp < 2 or stamp & 1 or stamp != sequence * 2 + 2:
                continue
            events.append({"seq": sequence, "mono_ns": mono_ns, "thread": thread,
                           "component": component, "event": event, "result": result,
                           "reason": reason, "facts": facts})
        recorded = len(events)
        header = {"schema": 1, "session": session, "capacity": capacity,
                  "recorded": recorded, "dropped": max(0, attempted - recorded),
                  "attempted": attempted, "capture_source": "shared_mmap_after_process_exit"}
    else:
        with path.open(encoding="utf-8") as source:
            header = json.loads(next(source))
            if header.get("schema") != 1:
                raise ValueError(f"unsupported recorder schema: {header.get('schema')}")
            events = [json.loads(line) for line in source if line.strip()]
    events.sort(key=lambda e: (e["mono_ns"], e["seq"]))
    return header, events


def write_csv(path, rows, fields):
    with path.open("w", newline="", encoding="utf-8") as output:
        writer = csv.DictWriter(output, fieldnames=fields, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(rows)


def build_invariants(events):
    findings = []
    by_frame = defaultdict(list)
    for e in events:
        f = e["facts"]
        if (e["component"] == 1 and e["reason"] not in (30, 31) and
                e["event"] in (1, 12, 10) and (f[0] or f[1] or f[2])):
            by_frame[(f[0], f[1], f[2], f[3], f[4])].append(e)
    for identity, records in by_frame.items():
        admissions = [e for e in records if e["event"] == 1]
        transitions = [e for e in records if e["event"] in (12, 10)]
        if admissions and not transitions:
            findings.append({"status": "OBSERVED", "invariant": "ADMITTED_FRAME_WITHOUT_SLOT_TRANSITION",
                             "event_refs": [e["seq"] for e in admissions], "identity": identity})
        elif transitions and transitions[-1]["event"] != 10:
            findings.append({"status": "OPEN_AT_CAPTURE_END",
                             "invariant": "FRAME_SLOT_NOT_TERMINAL_AT_CAPTURE_END",
                             "event_refs": [transitions[-1]["seq"]], "identity": identity})

    renderer_t = [e for e in events if e["component"] == 2 and e["event"] == 4]
    rm_t = {(e["facts"][0], e["facts"][1], e["facts"][2], e["facts"][3], e["facts"][4])
            for e in events if e["component"] == 1 and e["event"] == 4 and e["reason"] == 1}
    for e in renderer_t:
        f = e["facts"]
        key = (f[0], f[1], f[2], f[3], f[4])
        if key not in rm_t:
            findings.append({"status": "OBSERVED", "invariant": "RENDERER_T_WITHOUT_RM_T_PUBLICATION",
                             "event_refs": [e["seq"]], "identity": key})

    # reason=100 identifies the low-level vkQueuePresentKHR result, whose facts are
    # surface/swapchain/image/serial rather than source-frame identities.
    # Kodi's WinSystem disposition is the authoritative source-frame observation boundary:
    # 110 is the PQ path and 111 is another native presenter route. Lower-level swapchain
    # records (including reason=100 vkQueuePresentKHR) intentionally carry no source identity.
    presenter = [e for e in events if e["component"] == 6 and e["reason"] in (110, 111)]
    completed_outputs = [e for e in events if e["component"] == 5 and e["event"] == 4]
    submitted_sources = {(e["facts"][0], e["facts"][1], e["facts"][2]) for e in presenter
                         if e["event"] == 3 and e["facts"][0] != 0}
    for e in completed_outputs:
        f = e["facts"]
        if f[0] and (f[0], f[1], f[2]) not in submitted_sources:
            findings.append({"status": "OPEN_AT_CAPTURE_END",
                             "invariant": "COMPLETED_PQ_OUTPUT_NOT_SEEN_IN_NATIVE_SUBMIT",
                             "event_refs": [e["seq"]], "identity": (f[0], f[1], f[2], f[3], f[4])})
    for e in presenter:
        f = e["facts"]
        if e["event"] == 3 and f[7] and (f[0], f[1], f[2]) != (f[7], f[8], f[9]):
            findings.append({"status": "OBSERVED", "invariant": "STALE_SOURCE_SUBMITTED_VERSUS_SCHEDULER_CURRENT",
                             "event_refs": [e["seq"]], "output": (f[0], f[1], f[2]),
                             "scheduler_current": (f[7], f[8], f[9])})
        if e["event"] == 3 and e["reason"] == 110 and f[7] and not f[0]:
            findings.append({"status": "OBSERVED", "invariant": "SOURCELESS_OUTPUT_SUBMITTED_WHILE_VIDEO_CURRENT",
                             "event_refs": [e["seq"]], "scheduler_current": (f[7], f[8], f[9])})

    command_events = [e for e in events if e["component"] == 4]
    submitted = {e["facts"][0]: e for e in command_events
                 if e["event"] == 3 and e["facts"][0]}
    completed = {e["facts"][0] for e in command_events
                 if e["event"] == 4 and e["facts"][0]}
    for recording, event in submitted.items():
        if recording not in completed:
            findings.append({"status": "OPEN_AT_CAPTURE_END",
                             "invariant": "GPU_SUBMISSION_WITHOUT_RECORDED_COMPLETION",
                             "event_refs": [event["seq"]], "recording_id": recording,
                             "runtime_owner": event["facts"][1],
                             "runtime_generation": event["facts"][2]})
    for e in command_events:
        if e["event"] in (1, 3) and e["facts"][1] == 0:
            findings.append({"status": "OBSERVED", "invariant": "COMMAND_ORIGIN_UNKNOWN",
                             "event_refs": [e["seq"]], "recording_id": e["facts"][0]})

    findings.extend([
        {"status": "UNINSTRUMENTED", "invariant": name, "event_refs": []}
        for name in ("PTA_COORDINATOR_DISAGREEMENT",
                     "RESOURCE_FREE_BEFORE_GPU_OR_WSI_TERMINAL", "UNCHANGED_CONTRACT_COORDINATOR_CHURN",
                     "MISSING_EVENT_NOTIFICATION", "AUDIO_VIDEO_CLOCK_CAUSALITY",
                     "PIXEL_CONTENT_OR_COLOR_TRANSFORM_VALIDITY")
    ])
    return findings


def build_frame_pipeline(events):
    """Join only source-bearing production observations; leave missing stages blank."""
    frames = defaultdict(dict)
    submissions = {}
    selected_output_by_feedback = {}
    feedback = {}
    scheduler_changes = []
    previous_scheduler_source = None

    def source_key(event):
        f = event["facts"]
        key = tuple(f[:3])
        return key if key[0] else None

    for e in events:
        c, op, reason, f = e["component"], e["event"], e["reason"], e["facts"]
        if c == 1 and op == 12 and reason in (30, 31) and (f[0] or f[1] or f[2]):
            stage_map = (RENDER_MANAGER_SUBMISSION_STAGES if reason == 31 else
                         RENDER_MANAGER_SUBMISSION_STAGES_LEGACY)
            stage_name = stage_map.get(e["result"])
            if stage_name:
                frames[tuple(f[:3])].setdefault(stage_name, e["mono_ns"])
        if c == 1 and op == 2 and reason == 10:
            scheduler_source = tuple(f[:3])
            if scheduler_source != previous_scheduler_source:
                scheduler_changes.append((e["mono_ns"], scheduler_source))
                previous_scheduler_source = scheduler_source
        is_source_observation = (
            (c == 1 and op == 2 and reason == 0)
            or (c == 2 and op in (3, 4, 5, 6) and reason == 0)
            or (c == 13 and op in (1, 3, 4) and reason in (1, 2))
            or (c == 5 and ((op == 3 and reason == 0) or (op == 4 and reason == 1)))
            or (c == 11 and ((op == 9 and reason == 205) or (op == 2 and reason == 208)))
            or (c == 6 and reason in (110, 111) and op in (3, 5, 6))
        )
        key = source_key(e) if is_source_observation else None
        if key:
            frame = frames[key]
            # These codes are the producer-declared observations, not inferred
            # equivalents: scheduler SELECT, renderer T completion, PQ execute/
            # completion, mailbox publication and Kodi's source-bearing presenter.
            if c == 1 and op == 2 and reason == 0:
                frame.setdefault("scheduler_current_ns", e["mono_ns"])
            elif c == 2 and op == 3 and reason == 0:
                frame.setdefault("video_execution_submit_ns", e["mono_ns"])
                frame.setdefault("video_execution_submit_status", e["result"])
            elif c == 2 and op == 4 and reason == 0:
                frame.setdefault("video_t_ready_ns", e["mono_ns"])
            elif c == 2 and op in (5, 6) and reason == 0:
                frame.setdefault("video_execution_nonaccept_ns", e["mono_ns"])
                frame.setdefault("video_execution_nonaccept_event", EVENTS.get(op, "unknown"))
            elif c == 13 and op == 1 and reason in (1, 2):
                frame.setdefault("composition_admission_ns", e["mono_ns"])
                frame.setdefault("composition_mode", "GUI_ONLY" if reason == 1 else "VIDEO_GUI")
            elif c == 13 and op == 3 and reason in (1, 2):
                frame.setdefault("composition_submit_ns", e["mono_ns"])
            elif c == 13 and op == 4 and reason in (1, 2):
                frame.setdefault("composition_complete_ns", e["mono_ns"])
            elif c == 5 and op == 3 and reason == 0:
                frame.setdefault("pq_output_submit_ns", e["mono_ns"])
            elif c == 5 and op == 4 and reason == 1:
                frame.setdefault("pq_output_complete_ns", e["mono_ns"])
            elif c == 11 and op == 9 and reason == 205:
                frame.setdefault("pq_publication_ns", e["mono_ns"])
            elif c == 11 and op == 2 and reason == 208:
                frame.setdefault("pq_selected_ns", e["mono_ns"])
                if f[11]:
                    selected_output_by_feedback[f[11]] = key
            elif c == 6 and reason in (110, 111) and op == 3:
                frame.setdefault("native_submit_ns", e["mono_ns"])
                feedback_id = f[10]
                if feedback_id:
                    submissions[feedback_id] = key
            elif c == 6 and reason in (110, 111) and op in (5, 6):
                frame.setdefault("presenter_nonaccept_ns", e["mono_ns"])
        # Callback and owner-thread consumption both carry the exact feedback ID.
        # Join PRESENTED status to the Kodi submit by that ID, never by proximity.
        if c == 6 and reason == 0 and op in (4, 5) and f[0]:
            feedback[f[0]] = {"result": e["result"], "mono_ns": e["mono_ns"]}

        # The source-bearing output selection occurs before ownership transfer;
        # the later submit record may intentionally have no source in older traces.
        if c == 6 and reason in (110, 111) and op == 3 and f[10] and not f[0]:
            selected_source = selected_output_by_feedback.get(f[10])
            if selected_source is not None:
                frames[selected_source].setdefault("native_submit_ns", e["mono_ns"])
                submissions[f[10]] = selected_source

    presented_sources = set()
    presented_source_counts = defaultdict(int)
    feedback_to_source = {}
    for feedback_id, record in feedback.items():
        key = submissions.get(feedback_id)
        if key is not None:
            feedback_to_source[feedback_id] = key
            if record["result"] == 0:  # NativePresentationFeedback::PRESENTED
                presented_sources.add(key)
                presented_source_counts[key] += 1
                frames[key].setdefault("presented_feedback_ns", record["mono_ns"])

    rows = []
    for key, stages in sorted(frames.items()):
        row = {"source_epoch": key[0], "source_sequence": key[1],
               "timeline_generation": key[2]}
        row.update(stages)
        intervals = (("scheduler_to_t_ns", "scheduler_current_ns", "video_t_ready_ns"),
                     ("video_execution_to_t_ready_ns", "video_execution_submit_ns",
                      "video_t_ready_ns"),
                     ("t_to_pq_submit_ns", "video_t_ready_ns", "pq_output_submit_ns"),
                     ("t_to_composition_admission_ns", "video_t_ready_ns",
                      "composition_admission_ns"),
                     ("composition_admission_to_submit_ns", "composition_admission_ns",
                      "composition_submit_ns"),
                     ("composition_submit_to_complete_ns", "composition_submit_ns",
                      "composition_complete_ns"),
                     ("composition_complete_to_pq_submit_ns", "composition_complete_ns",
                      "pq_output_submit_ns"),
                     ("present_lock_wait_ns", "submission_entry_ns",
                      "present_lock_acquired_ns"),
                     ("present_lock_held_submission_ns", "present_lock_acquired_ns",
                      "present_lock_release_boundary_ns"),
                     ("pre_lifecycle_lock_setup_ns", "present_lock_release_boundary_ns",
                      "renderer_lifecycle_lock_attempt_ns"),
                     ("renderer_lifecycle_lock_wait_ns", "renderer_lifecycle_lock_attempt_ns",
                      "renderer_lifecycle_lock_acquired_ns"),
                     ("renderer_lifecycle_lock_held_ns", "renderer_lifecycle_lock_acquired_ns",
                      "renderer_lifecycle_lock_released_ns"),
                     ("renderer_submit_call_ns", "renderer_submit_entered_ns",
                      "renderer_submit_returned_ns"),
                     ("post_lifecycle_lock_setup_ns", "renderer_lifecycle_lock_released_ns",
                      "present_lock_reacquire_attempt_ns"),
                     ("present_lock_reacquire_ns", "present_lock_reacquire_attempt_ns",
                      "present_lock_reacquired_ns"),
                     ("pq_submit_to_complete_ns", "pq_output_submit_ns",
                      "pq_output_complete_ns"),
                     ("completion_to_publication_ns", "pq_output_complete_ns",
                      "pq_publication_ns"),
                     ("publication_wait_ns", "pq_publication_ns", "pq_selected_ns"),
                     ("selection_to_native_submit_ns", "pq_selected_ns", "native_submit_ns"),
                     ("publication_to_native_submit_ns", "pq_publication_ns",
                      "native_submit_ns"),
                     ("pq_output_complete_to_native_submit_ns", "pq_output_complete_ns",
                      "native_submit_ns"),
                     ("native_submit_to_presented_ns", "native_submit_ns",
                      "presented_feedback_ns"))
        for output, start, end in intervals:
            row[output] = stages[end] - stages[start] if start in stages and end in stages else ""
            row[f"scheduler_advances_{output.removesuffix('_ns')}"] = (
                sum(start in stages and end in stages and
                    stages[start] < change_ns <= stages[end]
                    for change_ns, _ in scheduler_changes))
        row["physically_presented"] = key in presented_sources
        row["presented_feedback_count"] = presented_source_counts[key]
        row["native_feedback_ids"] = ";".join(
            str(fid) for fid, source in feedback_to_source.items() if source == key)
        rows.append(row)

    return rows, {"unique_scheduler_sources": sum("scheduler_current_ns" in r for r in rows),
                  "unique_video_t_sources": sum("video_t_ready_ns" in r for r in rows),
                  "unique_pq_output_sources": sum("pq_output_complete_ns" in r for r in rows),
                  "unique_native_submitted_sources": sum("native_submit_ns" in r for r in rows),
                  "unique_presented_video_sources": len(presented_sources),
                  "repeated_presentations_after_first": sum(
                      max(0, count - 1) for count in presented_source_counts.values()),
                  "source_joined_feedback_ids": len(feedback_to_source),
                  "feedback_ids_unmatched_to_source_submit": len(set(feedback) - set(submissions)),
                  "unmatched_events_are_not_inferred": True}


def build_render_manager_submission_timing(events):
    """Join AddVideoPicture lock/backend intervals by exact source and slot generation."""
    attempts = {}
    for event in events:
        facts = event["facts"]
        if (event["component"] != 1 or event["event"] != 12 or event["reason"] != 31 or
                not (facts[0] or facts[1] or facts[2])):
            continue
        stage_name = RENDER_MANAGER_SUBMISSION_STAGES.get(event["result"])
        if not stage_name:
            continue
        # The immutable work ticket is minted after the initial lock intervals.
        # Source S/I/G plus the reserved slot index/generation joins those early
        # observations to the ticket identity carried from stage 6 onward.
        key = (facts[0], facts[1], facts[2], facts[3], facts[4])
        row = attempts.setdefault(key, {
            "source_epoch": facts[0], "source_sequence": facts[1],
            "timeline_generation": facts[2], "slot_index": facts[3],
            "slot_generation": facts[4], "ticket_authority_generation": "",
            "ticket_identity": "", "ticket_conflict": False,
        })
        row.setdefault(stage_name, event["mono_ns"])
        if facts[5] or facts[6]:
            observed_ticket = (facts[5], facts[6])
            current_ticket = (row["ticket_authority_generation"], row["ticket_identity"])
            if current_ticket != ("", "") and current_ticket != observed_ticket:
                row["ticket_conflict"] = True
            else:
                row["ticket_authority_generation"], row["ticket_identity"] = observed_ticket

    intervals = (
        ("present_lock_wait_ns", "submission_entry_ns", "present_lock_acquired_ns"),
        ("present_lock_held_ns", "present_lock_acquired_ns",
         "present_lock_release_boundary_ns"),
        ("pre_lifecycle_lock_setup_ns", "present_lock_release_boundary_ns",
         "renderer_lifecycle_lock_attempt_ns"),
        ("renderer_lifecycle_lock_wait_ns", "renderer_lifecycle_lock_attempt_ns",
         "renderer_lifecycle_lock_acquired_ns"),
        ("renderer_lifecycle_lock_held_ns", "renderer_lifecycle_lock_acquired_ns",
         "renderer_lifecycle_lock_released_ns"),
        ("renderer_submit_call_ns", "renderer_submit_entered_ns",
         "renderer_submit_returned_ns"),
        ("post_lifecycle_lock_setup_ns", "renderer_lifecycle_lock_released_ns",
         "present_lock_reacquire_attempt_ns"),
        ("present_lock_reacquire_wait_ns", "present_lock_reacquire_attempt_ns",
         "present_lock_reacquired_ns"),
    )
    rows = []
    for _, row in sorted(attempts.items()):
        for output, start, end in intervals:
            row[output] = row[end] - row[start] if start in row and end in row else ""
        rows.append(row)
    return rows


def build_gpu_command_timing(events):
    """Join source/ticket GPU command links to queue submit and completion polls."""
    links = {}
    commands = {}
    composition_reconciliations = {}
    pq_reconciliations = {}
    for event in events:
        facts = event["facts"]
        component, operation, reason = event["component"], event["event"], event["reason"]
        if component == 13 and operation == 4 and reason in (1, 2):
            composition_reconciliations.setdefault(
                (tuple(facts[:3]), facts[10]), event["mono_ns"])
        elif component == 5 and operation == 4 and reason == 1 and facts[11]:
            pq_reconciliations.setdefault((facts[11], facts[10]), event["mono_ns"])
        link = None
        if component == 13 and operation == 12 and reason == 3:
            # Composition link: source, ticket authority/value, timeline token,
            # command instance, output target identity, execution context.
            link = {
                "stage": "VIDEO_GUI_COMPOSITION", "source_epoch": facts[0],
                "source_sequence": facts[1], "timeline_generation": facts[2],
                "ticket_authority_generation": facts[3], "ticket_identity": facts[4],
                "completion_timeline": facts[5], "command_instance": facts[6],
                "execution_context_generation": facts[11],
            }
            key = (facts[11], facts[6])
        elif (component == 5 and
              ((operation == 3 and reason == 0) or (operation == 4 and reason == 1)) and
              facts[9] and facts[11]):
            # PQ graph records carry the immutable ticket, completion token,
            # and exact command instance in their extended fact tuple.
            link = {
                "stage": "PQ_OUTPUT", "source_epoch": facts[0],
                "source_sequence": facts[1], "timeline_generation": facts[2],
                "ticket_authority_generation": facts[8], "ticket_identity": facts[9],
                "completion_timeline": facts[10], "command_instance": facts[11],
                "execution_context_generation": facts[7],
            }
            key = (facts[7], facts[11])
        if link:
            existing = links.get(key)
            if existing and any(existing.get(field) != link[field] for field in (
                    "source_epoch", "source_sequence", "timeline_generation",
                    "ticket_authority_generation", "ticket_identity", "completion_timeline")):
                existing["link_conflict"] = True
            else:
                links.setdefault(key, {**link, "link_conflict": False})

        if component != 4 or not facts[0]:
            continue
        command_key = (facts[3] if operation == 3 else facts[5], facts[0])
        record = commands.setdefault(command_key, {"command_instance": facts[0]})
        if operation == 3:  # VulkanCommandPool queue submit result
            record.update({"submit_ns": event["mono_ns"], "runtime_owner": facts[1],
                           "runtime_generation": facts[2], "execution_context_generation": facts[3],
                           "command_slot": facts[4], "queue_family": facts[5]})
        elif operation == 6 and reason == 2:  # exact Poll() returned PENDING
            record["last_pending_poll_ns"] = event["mono_ns"]
            record["pending_poll_count"] = record.get("pending_poll_count", 0) + 1
            record["completion_timeline"] = facts[3]
        elif operation == 4:  # exact Poll() returned COMPLETE
            record.update({"observed_complete_ns": event["mono_ns"],
                           "completion_timeline": facts[3],
                           "presentation_generation": facts[4],
                           "execution_context_generation": facts[5]})

    rows = []
    linked_commands = set()
    for key, link in links.items():
        command = commands.get(key, {})
        if not command:
            continue
        linked_commands.add(key)
        row = {**link, **command}
        submit_ns = row.get("submit_ns")
        complete_ns = row.get("observed_complete_ns")
        pending_ns = row.get("last_pending_poll_ns")
        row["token_matches_completion"] = (
            complete_ns is not None and
            row.get("completion_timeline") == link["completion_timeline"])
        row["submit_to_observed_completion_ns"] = (
            complete_ns - submit_ns if submit_ns is not None and complete_ns is not None else "")
        row["last_pending_to_observed_completion_ns"] = (
            complete_ns - pending_ns if pending_ns is not None and complete_ns is not None else "")

        reconcile_ns = (
            composition_reconciliations.get(
                ((link["source_epoch"], link["source_sequence"], link["timeline_generation"]),
                 link["completion_timeline"]))
            if link["stage"] == "VIDEO_GUI_COMPOSITION" else
            pq_reconciliations.get((link["command_instance"], link["completion_timeline"])))
        row["reconciled_ns"] = reconcile_ns if reconcile_ns is not None else ""
        row["observed_completion_to_reconcile_ns"] = (
            reconcile_ns - complete_ns if reconcile_ns is not None and complete_ns is not None else "")
        rows.append(row)

    rows.sort(key=lambda row: (row.get("submit_ns", 0), row["command_instance"]))
    return rows, {"linked_command_count": len(linked_commands),
                  "unlinked_submitted_command_count": sum(
                      "submit_ns" in command and key not in linked_commands
                      for key, command in commands.items())}


def _double_fact(value):
    return struct.unpack("<d", struct.pack("<Q", value))[0]


def build_scheduler_timing(events):
    """Join scheduler-clock snapshots to exact source T completion records."""
    t_ready = {}
    selections = []
    for event in events:
        facts = event["facts"]
        if event["component"] == 2 and event["event"] == 4 and event["reason"] == 0:
            t_ready.setdefault(tuple(facts[:3]), event["mono_ns"])
        elif (event["component"] == 1 and event["event"] == 2 and
              event["reason"] == 10):
            selections.append(event)

    rows = []
    for index, event in enumerate(selections):
        facts = event["facts"]
        source = tuple(facts[:3])
        selected_ns = event["mono_ns"]
        ready_ns = t_ready.get(source)
        following_ns = selections[index + 1]["mono_ns"] if index + 1 < len(selections) else None
        interval_end = ready_ns if ready_ns is not None else following_ns
        advanced_sources = set()
        if interval_end is not None:
            for later in selections[index + 1:]:
                if later["mono_ns"] > interval_end:
                    break
                advanced_sources.add(tuple(later["facts"][:3]))
        latest = event
        if ready_ns is not None:
            for later in selections[index + 1:]:
                if later["mono_ns"] > ready_ns:
                    break
                latest = later
        latest_source = tuple(latest["facts"][:3])
        same_timeline = latest_source[0] == source[0] and latest_source[2] == source[2]
        rows.append({
            "seq": event["seq"], "selected_mono_ns": selected_ns,
            "source_epoch": source[0], "source_sequence": source[1],
            "timeline_generation": source[2],
            "render_handle": f"{facts[3]}:{facts[4]}",
            "source_pts_clock_units": _double_fact(facts[5]),
            "clock_media_time_clock_units": _double_fact(facts[6]),
            "playback_speed": _double_fact(facts[7]),
            "frame_duration_clock_units": _double_fact(facts[8]),
            "paused": facts[9], "playback_state_generation": facts[10],
            "decision_type": event["result"], "decision_reason": facts[11],
            "t_ready_mono_ns": ready_ns or "",
            "t_ready_state": ("READY_BEFORE_SELECTION" if ready_ns <= selected_ns else
                              "COMPLETED_AFTER_SELECTION") if ready_ns is not None else
                             "NOT_OBSERVED",
            "scheduler_to_t_ns": max(0, ready_ns - selected_ns)
                                 if ready_ns is not None else "",
            "distinct_scheduler_sources_while_waiting": len(advanced_sources),
            "scheduler_source_at_t_ready": ":".join(map(str, latest_source))
                                           if ready_ns is not None else "",
            "scheduler_sequence_distance": (latest_source[1] - source[1]
                                            if ready_ns is not None and same_timeline else ""),
            "scheduler_timeline_matches": int(same_timeline) if ready_ns is not None else "",
        })
    return rows


def build_playback_control(events):
    """Report explicit user pause/play transitions separately from clock state."""
    rows = []
    for event in events:
        if event["component"] != 14 or event["event"] != 12:
            continue
        facts = event["facts"]
        speed_before = facts[2] - (1 << 64) if facts[2] >= (1 << 63) else facts[2]
        speed_after = facts[4] - (1 << 64) if facts[4] >= (1 << 63) else facts[4]
        rows.append({"seq": event["seq"], "mono_ns": event["mono_ns"],
                     "action_id": facts[0], "was_paused": facts[1],
                     "speed_before_micro": speed_before, "is_paused": facts[3],
                     "speed_after_micro": speed_after, "source": "explicit_user_action"})
    return rows


def build_playback_segments(events):
    """Merge explicit applied pause/play boundaries with scheduler observations.

    A control action establishes a state boundary but does not own a video frame. Source and
    media-clock fields therefore remain blank at that boundary until a scheduler snapshot
    independently observes them.
    """
    snapshots = [event for event in events
                 if event["component"] == 1 and event["event"] == 2 and
                 event["reason"] == 10]
    controls = [event for event in events
                if event["component"] == 14 and event["event"] == 12]
    segments = []
    current = None

    timeline = [(event["seq"], "scheduler", event) for event in snapshots]
    timeline += [(event["seq"], "control", event) for event in controls]
    timeline.sort(key=lambda item: item[0])

    def start(state, event, boundary, snapshot=None):
        row = {"state": state, "start_seq": event["seq"],
               "start_mono_ns": event["mono_ns"],
               "start_boundary": boundary, "start_source": "",
               "first_scheduler_source": "", "end_seq": event["seq"],
               "end_mono_ns": event["mono_ns"], "end_source": "",
               "scheduler_snapshot_count": 0, "start_media_clock_units": "",
               "end_media_clock_units": "", "playback_speed": "",
               "boundary": "capture_observation"}
        if snapshot:
            observe(row, snapshot)
        return row

    def observe(row, event):
        facts = event["facts"]
        source = ":".join(map(str, facts[:3]))
        if not row["first_scheduler_source"]:
            row["first_scheduler_source"] = source
            if row["start_boundary"] == "scheduler_snapshot":
                row["start_source"] = source
                row["start_media_clock_units"] = _double_fact(facts[6])
        row["end_seq"] = event["seq"]
        row["end_mono_ns"] = event["mono_ns"]
        row["end_source"] = source
        row["end_media_clock_units"] = _double_fact(facts[6])
        row["playback_speed"] = _double_fact(facts[7])
        row["scheduler_snapshot_count"] += 1

    def close(boundary, event):
        nonlocal current
        current["end_seq"] = event["seq"]
        current["end_mono_ns"] = event["mono_ns"]
        current["boundary"] = boundary
        segments.append(current)

    for _, kind, event in timeline:
        facts = event["facts"]
        next_state = ("paused" if facts[3] else "playing") if kind == "control" else (
            "paused" if facts[9] else "playing")
        if current is None:
            current = start(next_state, event,
                            "explicit_control" if kind == "control" else "scheduler_snapshot",
                            event if kind == "scheduler" else None)
            continue
        if kind == "control":
            # The action's applied state is an exact boundary. Do not attach a frame identity
            # from a different scheduler observation to the action itself.
            if next_state != current["state"]:
                close("explicit_control", event)
                current = start(next_state, event, "explicit_control")
            continue
        if next_state != current["state"]:
            close("first_scheduler_observation_of_state", event)
            current = start(next_state, event, "scheduler_snapshot", event)
        else:
            observe(current, event)
    if current is not None:
        current["boundary"] = "capture_end"
        segments.append(current)
    return segments


def build_latency_summary(rows):
    metrics = ("scheduler_to_t_ns", "video_execution_to_t_ready_ns",
               "t_to_composition_admission_ns",
               "composition_admission_to_submit_ns", "composition_submit_to_complete_ns",
               "composition_complete_to_pq_submit_ns",
               "pq_submit_to_complete_ns", "completion_to_publication_ns",
               "publication_wait_ns", "selection_to_native_submit_ns",
               "publication_to_native_submit_ns",
               "pq_output_complete_to_native_submit_ns", "native_submit_to_presented_ns")
    summary = []
    for metric in metrics:
        values = sorted(row[metric] for row in rows
                        if isinstance(row.get(metric), int))
        if not values:
            summary.append({"stage": metric, "samples": 0, "missing_sources": len(rows),
                            "min_ns": "", "p50_ns": "", "p90_ns": "",
                            "p99_ns": "", "max_ns": ""})
            continue

        def percentile(percent):
            return values[max(0, math.ceil(percent * len(values)) - 1)]

        summary.append({"stage": metric, "samples": len(values),
                        "missing_sources": len(rows) - len(values), "min_ns": values[0],
                        "p50_ns": percentile(0.50), "p90_ns": percentile(0.90),
                        "p99_ns": percentile(0.99), "max_ns": values[-1]})
    return summary


def build_video_producer_hot_path(events):
    """Pair source/ticket spans and attribute libplacebo queue locks only by exact overlap."""
    pending = defaultdict(list)
    rows = []
    queue_events = defaultdict(list)
    signal_tokens = defaultdict(list)
    signal_work_bindings = defaultdict(list)

    def trace_fields(facts):
        return {
            "source_epoch": facts[0], "source_sequence": facts[1],
            "timeline_generation": facts[2], "ticket_authority_generation": facts[3],
            "ticket_identity": facts[4], "slot_index": facts[5],
            "slot_generation": facts[6], "renderer_execution_generation": facts[7],
            "runtime_generation": facts[8], "execution_context_generation": facts[9],
            "target_generation": facts[10], "work_generation": facts[11],
        }

    for event in sorted(events, key=lambda item: (item["mono_ns"], item["seq"])):
        if event["component"] != 15:
            continue
        reason, operation, facts = event["reason"], event["event"], event["facts"]
        if operation in (13, 14):
            # Target/work generation may become known during a span; pair by the
            # immutable source, ticket, slot and runtime/context prefix.
            key = (event["thread"], reason, *facts[:10])
            if operation == 13:
                pending[key].append(event)
                continue
            if not pending[key]:
                continue
            start = pending[key].pop(0)
            start_facts = start["facts"]
            end_facts = facts
            end_identity = trace_fields(end_facts)
            rows.append({
                "record_type": "span", **end_identity,
                "stage": VIDEO_PRODUCER_STAGES.get(reason, f"UNKNOWN_{reason}"),
                "thread": event["thread"], "start_seq": start["seq"],
                "end_seq": event["seq"], "start_ns": start["mono_ns"],
                "end_ns": event["mono_ns"],
                "duration_ns": event["mono_ns"] - start["mono_ns"],
                "result": event["result"], "detail": "",
                "completion_token": "",
            })
        elif reason in (90, 91, 92, 93, 94):
            queue_events[(event["thread"], facts[0], facts[1], facts[2])].append(event)
        elif reason == 100 and operation == 12:
            identity = trace_fields(facts)
            rows.append({
                "record_type": "aggregate", **identity,
                "stage": "RENDERER_LOGGING_TOTAL", "thread": event["thread"],
                "start_seq": "", "end_seq": event["seq"], "start_ns": "",
                "end_ns": event["mono_ns"], "duration_ns": facts[11],
                "result": event["result"], "detail": "synchronous CLog formatting + sink time; result is call count",
                "completion_token": "",
            })
        elif reason == 31 and operation == 12:
            identity = trace_fields(facts)
            signal_tokens[(event["thread"], *facts[:11])].append(event)
            rows.append({
                "record_type": "identity", **identity,
                "stage": "LIBPLACEBO_SIGNAL_BOUND", "thread": event["thread"],
                "start_seq": "", "end_seq": event["seq"], "start_ns": "",
                "end_ns": event["mono_ns"], "duration_ns": "", "result": event["result"],
                "detail": "fact 11 is the timeline semaphore value, not work generation",
                "completion_token": facts[11],
            })
        elif reason == 35 and operation == 12:
            signal_work_bindings[(event["thread"], *facts[:11])].append(event)

    for key, token_events in signal_tokens.items():
        work_events = signal_work_bindings.get(key, [])
        for token_event, work_event in zip(token_events, work_events):
            identity = trace_fields(work_event["facts"])
            rows.append({
                "record_type": "signal_binding", **identity,
                "stage": "LIBPLACEBO_WORK_TO_TIMELINE_SIGNAL", "thread": key[0],
                "start_seq": work_event["seq"], "end_seq": token_event["seq"],
                "start_ns": work_event["mono_ns"], "end_ns": token_event["mono_ns"],
                "duration_ns": "", "result": token_event["result"],
                "detail": "exact renderer work generation paired with libplacebo signal; "
                          "internal Vulkan command instance is not exposed by libplacebo hooks",
                "completion_token": token_event["facts"][11],
            })

    # Queue callbacks have their own thread/queue identity. Their intervals are
    # source-attributed only when enclosed by a same-thread/context source span;
    # the nearest enclosing stage identifies the measured operation.
    def enclosing_source_span(thread, context_generation, start_ns, end_ns):
        matches = [span for span in rows if span["record_type"] == "span"
                   and span["thread"] == thread
                   and span["execution_context_generation"] == context_generation
                   and span["start_ns"] <= start_ns and end_ns <= span["end_ns"]]
        return min(matches, key=lambda span: span["duration_ns"]) if matches else None

    for queue_key, observations in queue_events.items():
        attempts = []
        acquired = []
        mutex_waits = []
        for event in observations:
            if event["reason"] == 93:
                mutex_waits.append(event)
            elif event["reason"] == 94:
                if mutex_waits:
                    begin = mutex_waits.pop(0)
                    exact = enclosing_source_span(queue_key[0], queue_key[1],
                                                  begin["mono_ns"], event["mono_ns"])
                    identity = ({key: exact[key] for key in (
                        "source_epoch", "source_sequence", "timeline_generation",
                        "ticket_authority_generation", "ticket_identity", "slot_index",
                        "slot_generation", "renderer_execution_generation",
                        "runtime_generation", "execution_context_generation",
                        "target_generation", "work_generation")} if exact else {
                            "source_epoch": 0, "source_sequence": 0, "timeline_generation": 0,
                            "ticket_authority_generation": 0, "ticket_identity": 0,
                            "slot_index": 0, "slot_generation": 0,
                            "renderer_execution_generation": 0, "runtime_generation": 0,
                            "execution_context_generation": queue_key[1],
                            "target_generation": 0, "work_generation": 0})
                    rows.append({
                        "record_type": "queue_mutex_wait", **identity,
                        "stage": "VULKAN_QUEUE_MUTEX_ACQUIRE_WAIT", "thread": queue_key[0],
                        "start_seq": begin["seq"], "end_seq": event["seq"],
                        "start_ns": begin["mono_ns"], "end_ns": event["mono_ns"],
                        "duration_ns": event["mono_ns"] - begin["mono_ns"],
                        "result": event["result"],
                        "detail": f"family={queue_key[2]} queue={queue_key[3]}; "
                                  f"source_join={exact['stage'] if exact else 'unjoined'}",
                        "completion_token": "",
                    })
            elif event["reason"] == 90:
                attempts.append(event)
            elif event["reason"] == 91:
                if attempts:
                    begin = attempts.pop(0)
                    acquired.append((begin, event))
                    exact = enclosing_source_span(queue_key[0], queue_key[1],
                                                  begin["mono_ns"], event["mono_ns"])
                identity = ({key: exact[key] for key in (
                    "source_epoch", "source_sequence", "timeline_generation",
                    "ticket_authority_generation", "ticket_identity", "slot_index",
                    "slot_generation", "renderer_execution_generation",
                    "runtime_generation", "execution_context_generation",
                    "target_generation", "work_generation")} if exact else {
                        "source_epoch": 0, "source_sequence": 0, "timeline_generation": 0,
                        "ticket_authority_generation": 0, "ticket_identity": 0,
                        "slot_index": 0, "slot_generation": 0,
                        "renderer_execution_generation": 0, "runtime_generation": 0,
                        "execution_context_generation": queue_key[1],
                        "target_generation": 0, "work_generation": 0})
                rows.append({
                        "record_type": "queue_wait",
                    **identity,
                        "stage": "VULKAN_QUEUE_LOCK_WAIT", "thread": queue_key[0],
                        "start_seq": begin["seq"], "end_seq": event["seq"],
                        "start_ns": begin["mono_ns"], "end_ns": event["mono_ns"],
                        "duration_ns": event["mono_ns"] - begin["mono_ns"],
                        "result": 1, "detail": f"family={queue_key[2]} queue={queue_key[3]}; "
                                  f"source_join={exact['stage'] if exact else 'unjoined'}",
                        "completion_token": "",
                    })
            elif event["reason"] == 92 and acquired:
                begin, lock_event = acquired.pop(0)
                end_ns = event["mono_ns"]
                exact = enclosing_source_span(queue_key[0], queue_key[1],
                                              begin["mono_ns"], end_ns)
                identity = ({key: exact[key] for key in (
                    "source_epoch", "source_sequence", "timeline_generation",
                    "ticket_authority_generation", "ticket_identity", "slot_index",
                    "slot_generation", "renderer_execution_generation",
                    "runtime_generation", "execution_context_generation",
                    "target_generation", "work_generation")} if exact else {
                        "source_epoch": 0, "source_sequence": 0, "timeline_generation": 0,
                        "ticket_authority_generation": 0, "ticket_identity": 0,
                        "slot_index": 0, "slot_generation": 0,
                        "renderer_execution_generation": 0, "runtime_generation": 0,
                        "execution_context_generation": queue_key[1],
                        "target_generation": 0, "work_generation": 0})
                rows.append({
                    "record_type": "queue_held",
                    **identity,
                    "stage": "VULKAN_QUEUE_LOCK_HELD", "thread": queue_key[0],
                    "start_seq": lock_event["seq"], "end_seq": event["seq"],
                    "start_ns": lock_event["mono_ns"], "end_ns": end_ns,
                    "duration_ns": end_ns - lock_event["mono_ns"], "result": 1,
                    "detail": f"family={queue_key[2]} queue={queue_key[3]}; "
                              f"source_join={exact['stage'] if exact else 'unjoined_or_ambiguous'}",
                    "completion_token": "",
                })

    return rows


def build_video_producer_stage_summary(rows):
    stages = defaultdict(list)
    for row in rows:
        if (isinstance(row.get("duration_ns"), int) and row.get("source_epoch") and
                row.get("ticket_identity")):
            stages[row["stage"]].append(row["duration_ns"])
    output = []
    for stage, durations in sorted(stages.items()):
        values = sorted(durations)

        def percentile(percent):
            return values[max(0, math.ceil(percent * len(values)) - 1)]

        output.append({"stage": stage, "samples": len(values), "min_ns": values[0],
                       "p50_ns": percentile(0.50), "p90_ns": percentile(0.90),
                       "p99_ns": percentile(0.99), "max_ns": values[-1]})
    return output


def build_video_producer_submission_reconciliation(submission_rows, producer_rows):
    """Compare exact source/ticket producer spans with RenderManager's outer call interval."""
    identity_fields = (
        "source_epoch", "source_sequence", "timeline_generation",
        "ticket_authority_generation", "ticket_identity", "slot_index", "slot_generation",
    )
    span_rows = [row for row in producer_rows if row.get("record_type") == "span"]
    aggregate_rows = [row for row in producer_rows if row.get("record_type") == "aggregate"]
    output = []

    def union_duration(intervals):
        merged = []
        for start, end in sorted(intervals):
            if not merged or start > merged[-1][1]:
                merged.append([start, end])
            else:
                merged[-1][1] = max(merged[-1][1], end)
        return sum(end - start for start, end in merged), merged

    for submission in submission_rows:
        start = submission.get("renderer_submit_entered_ns")
        end = submission.get("renderer_submit_returned_ns")
        if not isinstance(start, int) or not isinstance(end, int) or end < start:
            continue
        key = tuple(submission.get(field, "") for field in identity_fields)
        matching = [row for row in span_rows
                    if tuple(row.get(field, "") for field in identity_fields) == key]
        inside = [row for row in matching
                  if isinstance(row.get("start_ns"), int) and
                  isinstance(row.get("end_ns"), int) and
                  row["start_ns"] >= start and row["end_ns"] <= end]
        covered, merged = union_duration([(row["start_ns"], row["end_ns"]) for row in inside])
        graph_span = next((row for row in inside if row["stage"] == "RENDERER_GRAPH_SUBMIT"), None)
        stages = defaultdict(list)
        for row in inside:
            stages[row["stage"]].append(row["duration_ns"])
        logs = [row for row in aggregate_rows
                if tuple(row.get(field, "") for field in identity_fields) == key]
        log_ns = sum(row["duration_ns"] for row in logs)
        log_count = sum(row["result"] for row in logs)
        reserve = stages.get("TARGET_RECLAIM_AND_RESERVE", [])
        target_realize = [row for row in inside if row["stage"] == "TARGET_REALIZE"]
        target_realize_succeeded = any(row["result"] == 0 for row in target_realize)
        reserve_succeeded = any(row["result"] == 0
                                for row in inside
                                if row["stage"] == "TARGET_RECLAIM_AND_RESERVE")
        output.append({
            **{field: submission.get(field, "") for field in identity_fields},
            "renderer_execution_generation": submission.get("renderer_execution_generation", ""),
            "runtime_generation": submission.get("runtime_generation", ""),
            "execution_context_generation": submission.get("execution_context_generation", ""),
            "outer_submit_ns": end - start,
            "graph_submit_ns": graph_span["duration_ns"] if graph_span else "",
            "instrumented_union_ns": covered,
            "uncovered_outer_ns": max(0, end - start - covered),
            "uncovered_before_first_span_ns": merged[0][0] - start if merged else end - start,
            "uncovered_between_spans_ns": sum(max(0, right[0] - left[1])
                                               for left, right in zip(merged, merged[1:])),
            "uncovered_after_last_span_ns": end - merged[-1][1] if merged else 0,
            "target_resource_disposition": "CREATED" if target_realize_succeeded else
                                           "REUSED_EXISTING" if reserve_succeeded and
                                           not target_realize else
                                           "FAILED_OR_UNAVAILABLE" if reserve else "NOT_OBSERVED",
            "synchronous_log_count": log_count,
            "synchronous_log_ns": log_ns,
            "import_ns": sum(stages.get("DECODED_FRAME_IMPORT", [])),
            "target_reserve_ns": sum(reserve),
            "target_realize_ns": sum(stages.get("TARGET_REALIZE", [])),
            "semaphore_create_ns": sum(stages.get("TIMELINE_SEMAPHORE_CREATE", [])),
            "libplacebo_renderer_create_ns": sum(stages.get("LIBPLACEBO_RENDERER_CREATE", [])),
            "libplacebo_renderer_create_count": len(stages.get("LIBPLACEBO_RENDERER_CREATE", [])),
            "libplacebo_renderer_reuse_count": len(stages.get("LIBPLACEBO_RENDERER_REUSE", [])),
            "executor_source_target_params_ns": sum(stages.get("EXECUTOR_SOURCE_TARGET_PARAMS", [])),
            "render_mutex_wait_ns": sum(stages.get("RENDER_MUTEX_WAIT", [])),
            "pl_render_image_ns": sum(stages.get("PL_RENDER_IMAGE", [])),
            "pl_gpu_flush_ns": sum(stages.get("PL_GPU_FLUSH", [])),
            "span_count": len(inside),
        })
    return output


def analyze(trace, outdir):
    header, events = read_trace(trace)
    outdir.mkdir(parents=True, exist_ok=True)
    row_count_matches_header = len(events) == header.get("recorded")
    normalized = []
    frames = defaultdict(list)
    resources = defaultdict(list)
    output_slots = defaultdict(list)
    slot_sources = defaultdict(list)
    output_slot_observations = defaultdict(list)
    for e in events:
        name = dict(e)
        name["component_name"] = COMPONENTS.get(e["component"], "unknown")
        name["event_name"] = EVENTS.get(e["event"], "unknown")
        name["facts_text"] = ":".join(str(v) for v in e["facts"])
        if e["component"] == 13:
            name["composition_mode"] = ("GUI_ONLY" if e["reason"] == 1 else
                                         "VIDEO_GUI" if e["reason"] == 2 else "")
            name["composition_input_gate"] = COMPOSITION_INPUT_GATES.get(e["result"], "") \
                if e["event"] == 5 and e["reason"] == 0 else ""
            name["component_detail"] = name["composition_input_gate"] or name["composition_mode"]
        else:
            name["component_detail"] = ""
        normalized.append(name)
        f = e["facts"]
        if f[0] or f[1] or f[2]:
            frames[(f[0], f[1], f[2])].append(name)
        if e["component"] == 4:
            resources[(f[0], f[1], f[2], f[3])].append(name)
        if e["component"] == 11:
            if e["reason"] == 10:  # executor binds source S/I/T to an output slot
                slot_sources[(f[5], f[6], f[7], f[8])].append(
                    (f[0], f[1], f[2], f[3], f[4], f[9], f[10], e["seq"]))
            elif 1 <= e["reason"] <= 9:  # exact pool-slot lifecycle stage codes
                output_slots[(f[0], f[1], f[2], f[3])].append(name)
            elif e["reason"] == 202:  # output producer readiness/block state
                output_slot_observations[(f[3], f[4], f[5], f[6])].append(name)
            elif e["reason"] == 203:  # selected completed output rejected as stale
                output_slot_observations[(f[5], f[4], f[6], f[3])].append(name)
            elif e["reason"] == 204:  # incoming composed frame blocked by current slot owner
                output_slot_observations[(0, f[8], f[10], f[11])].append(name)
            elif e["reason"] in (201, 205, 206, 207, 209):
                output_slot_observations[(f[3], f[4], f[5], f[6])].append(name)

    write_csv(outdir / "timeline.csv", normalized,
              ["seq", "mono_ns", "thread", "component_name", "event_name",
               "result", "reason", "component_detail", "facts_text"])
    lifecycle = []
    for identity, records in sorted(frames.items()):
        lifecycle.append({"source_epoch": identity[0], "source_sequence": identity[1],
                          "timeline": identity[2], "events": len(records),
                          "first_seq": min(r["seq"] for r in records),
                          "last_seq": max(r["seq"] for r in records),
                          "stages": ";".join(f"{r['component_name']}:{r['event_name']}"
                                              for r in sorted(records, key=lambda x: x["seq"]))})
    write_csv(outdir / "frame_lifecycle.csv", lifecycle,
              ["source_epoch", "source_sequence", "timeline", "events", "first_seq",
               "last_seq", "stages"])

    resource_rows = []
    for identity, records in sorted(resources.items()):
        resource_rows.append({"recording_id": identity[0], "runtime_owner": identity[1],
                              "runtime_generation": identity[2], "context_generation": identity[3],
                              "event_count": len(records),
                              "events": ";".join(r["event_name"] for r in sorted(records,
                                                                              key=lambda x: x["seq"]))})
    write_csv(outdir / "resource_command_ownership.csv", resource_rows,
              ["recording_id", "runtime_owner", "runtime_generation", "context_generation",
               "event_count", "events"])

    output_slot_rows = []
    nonterminal_slots = []
    for identity, records in sorted(output_slots.items()):
        latest = max(records, key=lambda r: (r["mono_ns"], r["seq"]))
        f = latest["facts"]
        source = slot_sources.get(identity, [])
        latest_source = max(source, key=lambda row: row[7]) if source else None
        observations = (output_slot_observations.get(identity, []) +
                        output_slot_observations.get((0, identity[1], identity[2], identity[3]), []))
        readiness_rejections = [r for r in observations if r["reason"] == 203]
        producer_blocks = [r for r in observations if r["reason"] in (202, 204)]
        publications = [r for r in observations if r["reason"] == 205]
        selections = [r for r in observations if r["reason"] == 206]
        readiness = [r for r in observations if r["reason"] == 207]
        completion_observations = [r for r in observations if r["reason"] == 201]
        supersession_rejections = [r for r in observations if r["reason"] == 209]
        state_after = f[8]
        dependency = (f"completion timeline={f[9]} presentation_generation={f[10]}"
                      if state_after == 2 else
                      "acquired lease has not yet been submitted"
                      if state_after == 1 else
                      "GPU-complete target remains owned by publication/presentation consumer"
                      if state_after == 3 else
                      "contained resource; exact terminal release required"
                      if state_after == 4 else "none (FREE)")
        row = {"pool_generation": identity[0], "slot": identity[1],
               "slot_generation": identity[2], "target_generation": identity[3],
               "last_seq": latest["seq"], "last_event": latest["event_name"],
               "last_status": latest["result"], "state_before": f[7],
               "state_after": state_after, "owner": f[4], "runtime_generation": f[5],
               "context_generation": f[6], "completion_timeline": f[9],
               "completion_presentation_generation": f[10], "dependency": dependency,
               "source_epoch": latest_source[0] if latest_source else 0,
               "source_sequence": latest_source[1] if latest_source else 0,
               "source_timeline": latest_source[2] if latest_source else 0,
               "source_target_generation": latest_source[3] if latest_source else 0,
               "source_target_slot": latest_source[4] if latest_source else 0,
               "readiness_rejection_count": len(readiness_rejections),
               "last_readiness_rejection_seq": max(
                   (r["seq"] for r in readiness_rejections), default=0),
               "last_scheduler_current": (":").join(str(v) for v in
                                           max(readiness_rejections,
                                               key=lambda r: r["seq"])["facts"][7:10])
                   if readiness_rejections else "",
               "producer_block_count": len(producer_blocks),
               "last_producer_block_seq": max((r["seq"] for r in producer_blocks), default=0),
               "last_producer_block_reason": max(producer_blocks,
                                                  key=lambda r: r["seq"])["facts"][
                                                      7 if max(producer_blocks,
                                                               key=lambda r: r["seq"])["reason"] == 202
                                                      else 9]
                   if producer_blocks else "",
               "publication_count": len(publications),
               "last_publication_seq": max((r["seq"] for r in publications), default=0),
               "presentation_selection_count": len(selections),
               "last_selection_seq": max((r["seq"] for r in selections), default=0),
               "readiness_transition_count": len(readiness),
               "last_readiness_reason": max(readiness, key=lambda r: r["seq"])["facts"][10]
                   if readiness else "",
               "no_new_completion_count": len(completion_observations),
               "supersession_rejection_count": len(supersession_rejections),
               "last_supersession_rejection_seq": max(
                   (r["seq"] for r in supersession_rejections), default=0)}
        output_slot_rows.append(row)
        if state_after != 0:
            nonterminal_slots.append(row)
    write_csv(outdir / "output_slot_lifecycle.csv", output_slot_rows,
              ["pool_generation", "slot", "slot_generation", "target_generation",
               "last_seq", "last_event", "last_status", "state_before", "state_after",
               "owner", "runtime_generation", "context_generation", "completion_timeline",
               "completion_presentation_generation", "dependency", "source_epoch",
               "source_sequence", "source_timeline", "source_target_generation",
               "source_target_slot", "readiness_rejection_count",
               "last_readiness_rejection_seq", "last_scheduler_current",
               "producer_block_count", "last_producer_block_seq",
               "last_producer_block_reason", "publication_count", "last_publication_seq",
               "presentation_selection_count", "last_selection_seq",
               "readiness_transition_count", "last_readiness_reason",
               "no_new_completion_count", "supersession_rejection_count",
               "last_supersession_rejection_seq"])

    output_environment_rows = []
    output_environment_event_count = 0
    for e in events:
        if e["component"] != 12:
            continue
        output_environment_event_count += 1
        f = e["facts"]
        # Reasons 1-3 are stable-authority comparison records. Reason 4 is
        # RECIPE_REFRESH and stores a RecipeRefreshWaitReason in `result`, not
        # a StableOutputAuthorityDifference. Decoding that value through the
        # comparison table produced plausible but false labels (for example,
        # ACTIVATION_TRANSACTION_NOT_RETARGETABLE as ADAPTER_PREPARATION_PRESENCE).
        comparison_code = e["result"] if e["reason"] in (1, 2, 3) else ""
        row = {
            "seq": e["seq"], "mono_ns": e["mono_ns"], "stage": e["reason"],
            "event": EVENTS.get(e["event"], "unknown"),
            "first_difference_code": comparison_code,
            "first_difference": STABLE_OUTPUT_DIFFERENCES.get(comparison_code, "")
                if comparison_code != "" else "",
            "previous_source": f"{f[0]}:{f[1]}:{f[2]}" if e["reason"] == 1 else "",
            "candidate_source": f"{f[3]}:{f[4]}:{f[5]}" if e["reason"] == 1 else "",
            "previous_mailbox": f[6] if e["reason"] == 1 else "",
            "candidate_mailbox": f[7] if e["reason"] == 1 else "",
            "previous_target_generation": f[8] if e["reason"] == 1 else "",
            "candidate_target_generation": f[9] if e["reason"] == 1 else "",
            "recipe_revision": f[0] if e["reason"] in (4, 5) else "",
            "request_generation": f[1] if e["reason"] in (4, 5) else "",
            "requested_display_generation": f[2] if e["reason"] in (4, 5) else "",
            "requested_settings_generation": f[3] if e["reason"] in (4, 5) else "",
            "controller_state": f[4] if e["reason"] in (4, 5) else "",
            "active_runtime_generation": f[5] if e["reason"] in (4, 5) else "",
            "staged_recipe_revision": f[6] if e["reason"] in (4, 5) else "",
            "staged_owner": f[7] if e["reason"] in (4, 5) else "",
            "staged_generation": f[8] if e["reason"] in (4, 5) else "",
            "staged_state": f[9] if e["reason"] in (4, 5) else "",
            "staged_locally_quiescent": f[10] if e["reason"] in (4, 5) else "",
            "recipe_wait_reason": RECIPE_WAIT_REASONS.get(e["result"], "")
                if e["reason"] in (4, 5) else "",
            "wait_observation": ("START" if e["reason"] == 4 else
                                 "CHECKPOINT" if e["reason"] == 5 and e["event"] == 12 else
                                 "END" if e["reason"] == 5 and e["event"] == 4 else ""),
            "wait_repetitions": f[11] if e["reason"] == 5 else "",
            "facts": ":".join(str(value) for value in f),
            "repetition_count": 1, "last_seq": e["seq"], "last_mono_ns": e["mono_ns"]}
        signature = (row["stage"], row["event"], row["first_difference_code"], row["facts"])
        if output_environment_rows and signature == output_environment_rows[-1]["_signature"]:
            output_environment_rows[-1]["repetition_count"] += 1
            output_environment_rows[-1]["last_seq"] = e["seq"]
            output_environment_rows[-1]["last_mono_ns"] = e["mono_ns"]
        else:
            row["_signature"] = signature
            output_environment_rows.append(row)
    for row in output_environment_rows:
        row.pop("_signature", None)
    write_csv(outdir / "output_environment_timeline.csv", output_environment_rows,
              ["seq", "mono_ns", "stage", "event", "first_difference_code",
               "first_difference", "previous_source", "candidate_source",
               "previous_mailbox", "candidate_mailbox", "previous_target_generation",
               "candidate_target_generation", "recipe_revision", "request_generation",
               "requested_display_generation", "requested_settings_generation",
               "controller_state", "active_runtime_generation", "staged_recipe_revision",
               "staged_owner", "staged_generation", "staged_state",
               "staged_locally_quiescent", "recipe_wait_reason", "wait_observation",
               "wait_repetitions", "facts",
               "repetition_count", "last_seq", "last_mono_ns"])

    pipeline_rows, pipeline_summary = build_frame_pipeline(events)
    write_csv(outdir / "frame_pipeline.csv", pipeline_rows,
              ["source_epoch", "source_sequence", "timeline_generation",
               "scheduler_current_ns", "video_t_ready_ns", "pq_output_submit_ns",
               "video_execution_submit_ns", "video_execution_submit_status",
               "video_execution_nonaccept_ns", "video_execution_nonaccept_event",
               "pq_output_complete_ns", "pq_publication_ns", "native_submit_ns",
               "pq_selected_ns", "presenter_nonaccept_ns", "presented_feedback_ns",
               "composition_mode",
               "composition_admission_ns", "composition_submit_ns", "composition_complete_ns",
               "submission_entry_ns", "present_lock_acquired_ns",
               "present_lock_release_boundary_ns", "renderer_lifecycle_lock_attempt_ns",
               "renderer_lifecycle_lock_acquired_ns", "renderer_lifecycle_lock_released_ns",
               "renderer_submit_entered_ns", "renderer_submit_returned_ns",
               "present_lock_reacquire_attempt_ns", "present_lock_reacquired_ns",
               "present_lock_wait_ns", "present_lock_held_submission_ns",
               "pre_lifecycle_lock_setup_ns", "renderer_lifecycle_lock_wait_ns",
               "renderer_lifecycle_lock_held_ns", "renderer_submit_call_ns",
               "post_lifecycle_lock_setup_ns", "present_lock_reacquire_ns",
               "scheduler_to_t_ns", "t_to_composition_admission_ns",
               "video_execution_to_t_ready_ns",
               "composition_admission_to_submit_ns", "composition_submit_to_complete_ns",
               "t_to_pq_submit_ns",
               "pq_submit_to_complete_ns", "completion_to_publication_ns",
               "publication_wait_ns", "selection_to_native_submit_ns",
               "publication_to_native_submit_ns", "pq_output_complete_to_native_submit_ns",
               "native_submit_to_presented_ns",
               "scheduler_advances_scheduler_to_t",
               "scheduler_advances_video_execution_to_t_ready",
               "scheduler_advances_t_to_pq_submit",
               "scheduler_advances_t_to_composition_admission",
               "scheduler_advances_composition_admission_to_submit",
               "scheduler_advances_composition_submit_to_complete",
               "scheduler_advances_pq_submit_to_complete",
               "scheduler_advances_completion_to_publication",
               "scheduler_advances_publication_wait",
               "scheduler_advances_selection_to_native_submit",
               "scheduler_advances_publication_to_native_submit",
               "scheduler_advances_pq_output_complete_to_native_submit",
               "scheduler_advances_native_submit_to_presented", "physically_presented",
               "presented_feedback_count", "native_feedback_ids"])
    submission_timing_rows = build_render_manager_submission_timing(events)
    write_csv(outdir / "render_manager_submission_timing.csv", submission_timing_rows,
              ["source_epoch", "source_sequence", "timeline_generation", "slot_index",
               "slot_generation", "ticket_authority_generation", "ticket_identity",
               "ticket_conflict", "submission_entry_ns", "present_lock_acquired_ns",
               "present_lock_release_boundary_ns", "renderer_lifecycle_lock_attempt_ns",
               "renderer_lifecycle_lock_acquired_ns", "renderer_submit_entered_ns",
               "renderer_submit_returned_ns", "renderer_lifecycle_lock_released_ns",
               "present_lock_reacquire_attempt_ns", "present_lock_reacquired_ns",
               "present_lock_wait_ns", "present_lock_held_ns",
               "pre_lifecycle_lock_setup_ns", "renderer_lifecycle_lock_wait_ns",
               "renderer_lifecycle_lock_held_ns", "renderer_submit_call_ns",
               "post_lifecycle_lock_setup_ns", "present_lock_reacquire_wait_ns"])
    gpu_command_rows, gpu_command_summary = build_gpu_command_timing(events)
    write_csv(outdir / "gpu_command_timing.csv", gpu_command_rows,
              ["stage", "source_epoch", "source_sequence", "timeline_generation",
               "ticket_authority_generation", "ticket_identity", "completion_timeline",
               "command_instance", "execution_context_generation", "runtime_owner",
               "runtime_generation", "command_slot", "queue_family", "submit_ns",
               "last_pending_poll_ns", "pending_poll_count", "observed_complete_ns",
               "reconciled_ns", "submit_to_observed_completion_ns",
               "last_pending_to_observed_completion_ns",
               "observed_completion_to_reconcile_ns", "token_matches_completion",
               "link_conflict"])
    video_producer_rows = build_video_producer_hot_path(events)
    write_csv(outdir / "video_producer_hot_path.csv", video_producer_rows,
              ["record_type", "source_epoch", "source_sequence", "timeline_generation",
               "ticket_authority_generation", "ticket_identity", "slot_index",
               "slot_generation", "renderer_execution_generation", "runtime_generation",
               "execution_context_generation", "target_generation", "work_generation",
               "stage", "thread", "start_seq", "end_seq", "start_ns", "end_ns",
               "duration_ns", "result", "detail", "completion_token"])
    video_producer_summary = build_video_producer_stage_summary(video_producer_rows)
    write_csv(outdir / "video_producer_stage_summary.csv", video_producer_summary,
              ["stage", "samples", "min_ns", "p50_ns", "p90_ns", "p99_ns", "max_ns"])
    producer_submission_rows = build_video_producer_submission_reconciliation(
        submission_timing_rows, video_producer_rows)
    write_csv(outdir / "video_producer_submission_reconciliation.csv",
              producer_submission_rows,
              ["source_epoch", "source_sequence", "timeline_generation",
               "ticket_authority_generation", "ticket_identity", "slot_index", "slot_generation",
               "renderer_execution_generation", "runtime_generation",
               "execution_context_generation", "outer_submit_ns", "graph_submit_ns",
               "instrumented_union_ns", "uncovered_outer_ns",
               "uncovered_before_first_span_ns", "uncovered_between_spans_ns",
               "uncovered_after_last_span_ns", "target_resource_disposition",
               "synchronous_log_count", "synchronous_log_ns", "import_ns",
               "target_reserve_ns", "target_realize_ns", "semaphore_create_ns",
               "libplacebo_renderer_create_ns", "executor_source_target_params_ns",
               "render_mutex_wait_ns", "pl_render_image_ns", "pl_gpu_flush_ns",
               "span_count"])
    latency_summary = build_latency_summary(pipeline_rows)
    write_csv(outdir / "frame_stage_latency_summary.csv", latency_summary,
              ["stage", "samples", "missing_sources", "min_ns", "p50_ns", "p90_ns",
               "p99_ns", "max_ns"])

    scheduler_rows = build_scheduler_timing(events)
    write_csv(outdir / "scheduler_timing.csv", scheduler_rows,
              ["seq", "selected_mono_ns", "source_epoch", "source_sequence",
               "timeline_generation", "render_handle", "source_pts_clock_units",
               "clock_media_time_clock_units", "playback_speed", "frame_duration_clock_units",
               "paused", "playback_state_generation", "decision_type", "decision_reason",
               "t_ready_mono_ns", "t_ready_state", "scheduler_to_t_ns",
               "distinct_scheduler_sources_while_waiting", "scheduler_source_at_t_ready",
               "scheduler_sequence_distance", "scheduler_timeline_matches"])

    playback_control_rows = build_playback_control(events)
    write_csv(outdir / "playback_control.csv", playback_control_rows,
              ["seq", "mono_ns", "action_id", "was_paused", "speed_before_micro",
               "is_paused", "speed_after_micro", "source"])
    playback_segments = build_playback_segments(events)
    write_csv(outdir / "playback_segments.csv", playback_segments,
              ["state", "start_seq", "start_mono_ns", "start_boundary", "start_source",
               "first_scheduler_source", "end_seq",
               "end_mono_ns", "end_source", "scheduler_snapshot_count",
               "start_media_clock_units", "end_media_clock_units", "playback_speed",
               "boundary"])

    coordinator_rows = []
    for e in events:
        if e["component"] != 7:
            continue
        coordinator_rows.append({
            "seq": e["seq"], "mono_ns": e["mono_ns"], "event": EVENTS.get(e["event"], "unknown"),
            "result_code": e["result"], "result": COORDINATOR_RESULTS.get(e["result"], "UNKNOWN"),
            "operation_code": e["reason"] % 100 if e["reason"] >= 100 else e["reason"],
            "operation": COORDINATOR_OPERATIONS.get(
                e["reason"] % 100 if e["reason"] >= 100 else e["reason"], "UNKNOWN"),
            "detail_kind": "coordinator-record" if e["reason"] >= 200 else
                           "physical-target-and-pending-state" if e["reason"] >= 100 else
                           "correlation-and-owner",
            "facts": ":".join(str(v) for v in e["facts"])})
    write_csv(outdir / "output_coordinator_timeline.csv", coordinator_rows,
              ["seq", "mono_ns", "event", "result_code", "result", "operation_code",
               "operation", "detail_kind", "facts"])

    audio_rows = [e for e in normalized if e["component"] == 8]
    write_csv(outdir / "audio_clock_timeline.csv", audio_rows,
              ["seq", "mono_ns", "thread", "component_name", "event_name",
               "result", "reason", "facts_text"])

    failures = [e for e in normalized if e["event"] in (5, 6)]
    progress = [e for e in normalized if e["event"] in (3, 4)]
    report = {
        "schema": 1, "session": header.get("session"), "capacity": header.get("capacity"),
        "recorded": header.get("recorded"), "dropped": header.get("dropped"),
        "trace_complete": header.get("dropped", 0) == 0 and row_count_matches_header,
        "row_count_matches_header": row_count_matches_header,
        "ordering": "timeline sorted by source monotonic clock; seq is recorder reservation order",
        "event_count": len(events), "first_reject_or_defer": failures[0] if failures else None,
        "last_progress": progress[-1] if progress else None,
        "invariants": build_invariants(events),
        "last_nonterminal_output_slots": nonterminal_slots,
        "output_environment_event_count": output_environment_event_count,
        "output_environment_distinct_run_count": len(output_environment_rows),
        "output_environment_aggregated_repetitions":
            output_environment_event_count - len(output_environment_rows),
        "audio_clock_event_count": len(audio_rows),
        "frame_pipeline": pipeline_summary,
        "frame_pipeline_csv": "frame_pipeline.csv",
        "gpu_command_timing": gpu_command_summary,
        "gpu_command_timing_csv": "gpu_command_timing.csv",
        "video_producer_hot_path_csv": "video_producer_hot_path.csv",
        "video_producer_stage_summary_csv": "video_producer_stage_summary.csv",
        "video_producer_submission_reconciliation_csv":
            "video_producer_submission_reconciliation.csv",
        "video_producer_span_count": sum(row["record_type"] == "span"
                                          for row in video_producer_rows),
        "video_producer_unmatched_queue_lock_observations": sum(
            row["record_type"] in ("queue_wait", "queue_held", "queue_mutex_wait") and
            row["source_epoch"] == 0
            for row in video_producer_rows),
        "frame_stage_latency_summary_csv": "frame_stage_latency_summary.csv",
        "scheduler_decision_count": len(scheduler_rows),
        "scheduler_timing_csv": "scheduler_timing.csv",
        "limitations": [
            "Numeric facts are component-specific; see schema mapping in tools/vulkan-flight/README.md.",
            "Only instrumented call sites are observable; absence is not evidence that an uninstrumented stage did not run.",
            "No pixel readback or complete decoder packet lifecycle is included yet.",
            "Audio queue/sink and ActiveAE sync/flush are present, but authoritative device consumption, underrun detection and all master-clock decisions are not yet joined.",
            "The PQ output slot reports owner and exact completion token, but all queue semaphore edges and full cross-resource borrow graph are not modeled.",
            "A sidecar shared mapping preserves available fixed records after process abort; a torn slot, unpersisted header update, machine loss, or storage failure can still lose events and is reported as incomplete.",
            "GPU completion events timestamp the first VulkanCommandPool Poll that observes COMPLETE; the last recorded PENDING poll bounds (but does not hardware-timestamp) signal availability.",
            "Output-slot dependencies include producer completion tokens; cross-queue semaphore edges are not yet fully joined.",
            "Scheduler timing snapshots are available only for RENDER_MANAGER SELECT reason 10; legacy captures cannot provide scheduler-to-T latency or clock-state joins.",
            "Scheduler PTS and media-time values use DVD clock units; elapsed stage durations use the shared recorder monotonic clock.",
        ],
    }
    (outdir / "summary.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    (outdir / "producer_consumer_progression.csv").write_text(
        "seq,mono_ns,component,event,result,reason,facts\n" + "".join(
            f"{e['seq']},{e['mono_ns']},{e['component_name']},{e['event_name']},"
            f"{e['result']},{e['reason']},{e['facts_text']}\n" for e in normalized),
        encoding="utf-8")
    (outdir / "first_failures.csv").write_text(
        "seq,mono_ns,component,event,result,reason,component_detail,facts\n" + "".join(
            f"{e['seq']},{e['mono_ns']},{e['component_name']},{e['event_name']},"
            f"{e['result']},{e['reason']},{e['component_detail']},{e['facts_text']}\n"
            for e in failures),
        encoding="utf-8")
    # Keep the human-readable acceptance report deliberately evidence-bounded:
    # absent stages remain gaps, not inferred failures or successful handoffs.
    report_lines = [
        "# Vulkan flight analysis",
        "",
        f"- Capture session: `{header.get('session')}`",
        f"- Recorded events: {len(events):,} / attempted: {header.get('attempted', header.get('recorded')):,}",
        f"- Reported loss: {header.get('dropped', 0):,}",
        f"- Integrity: **{'complete' if report['trace_complete'] else 'incomplete'}**",
        f"- Event ordering: {report['ordering']}",
        f"- Scheduler decision snapshots: {len(scheduler_rows):,} (older captures may have none)",
        f"- Explicit user pause/play transitions: {len(playback_control_rows):,}",
        f"- Playback intervals (explicit applied controls + scheduler observations): {len(playback_segments):,}",
        "",
        "## Source-qualified progress",
        "",
        f"- Unique scheduler sources: {pipeline_summary['unique_scheduler_sources']}",
        f"- Unique video-T sources: {pipeline_summary['unique_video_t_sources']}",
        f"- Unique completed PQ-output sources: {pipeline_summary['unique_pq_output_sources']}",
        f"- Unique native-submitted sources: {pipeline_summary['unique_native_submitted_sources']}",
        f"- Unique sources joined to PRESENTED feedback: {pipeline_summary['unique_presented_video_sources']}",
        f"- Repeated same-source PRESENTED feedback after first: "
        f"{pipeline_summary['repeated_presentations_after_first']}",
        f"- Feedback IDs source-joined: {pipeline_summary['source_joined_feedback_ids']}; "
        f"unmatched: {pipeline_summary['feedback_ids_unmatched_to_source_submit']}",
        f"- Exact-source latency stages with samples: "
        f"{sum(row['samples'] > 0 for row in latency_summary)}/{len(latency_summary)}",
        f"- Source/ticket-linked Vulkan commands: {gpu_command_summary['linked_command_count']}; "
        f"unlinked submitted commands: {gpu_command_summary['unlinked_submitted_command_count']}",
        "",
        "`frame_pipeline.csv` joins only exact source-bearing events; blank stages mean the "
        "capture has no matching instrumented observation, not that the operation did not occur.",
        "RenderManager detail 31 records exact source/slot-reservation intervals and the minted "
        "ticket from renderer submission onward in `render_manager_submission_timing.csv`; lock "
        "attempt/acquire/release boundaries separate wait from held time. The recorder observations "
        "are diagnostic only and do not change authority.",
        "`video_producer_hot_path.csv` pairs monotonic spans by exact source/ticket, slot, runtime "
        "and execution context. `PL_RENDER_IMAGE` and `PL_GPU_FLUSH` are separate CPU-call "
        "durations; neither is a hardware GPU execution timestamp. Queue callback wait/held "
        "intervals receive a source identity only when an exact same-thread/context span encloses "
        "them. Queue mutex acquisition wait is measured inside `VulkanQueueAuthority::Acquire`; "
        "queue-lock held time is a separate interval through the matching unlock callback. "
        "`video_producer_submission_reconciliation.csv` joins these spans to the outer "
        "RenderManager `SubmitVideoPicture()` interval by exact source, ticket and slot, reports "
        "the union of observed span coverage and explicit uncovered time, and separates target "
        "realization from reuse. `RENDERER_LOGGING_TOTAL` sums synchronous CLog formatting and "
        "sink time inside that source/ticket-qualified call; its result field is the call count. "
        "`pl_gpu_flush()` is measured as a CPU API-call duration; neither its return nor the "
        "`pl_render_image()` duration is a hardware GPU execution timestamp. The libplacebo "
        "backend's internal queue-submit result is not exposed by these hooks; Vulkan timeline "
        "completion remains independently polled and recorded.",
        "Feedback is associated with a Kodi presenter attempt by exact feedback ID.",
        "`frame_stage_latency_summary.csv` reports nearest-rank min/p50/p90/p99/max only from exact-source joins; missing-source counts remain explicit.",
        "",
        "## Output-environment waits",
        "",
        f"- Raw observations: {output_environment_event_count:,}",
        f"- Adjacent identical runs: {len(output_environment_rows):,}",
        f"- Repeated observations represented by run counts: "
        f"{output_environment_event_count - len(output_environment_rows):,}",
        "- Recipe-wait result codes are decoded separately from stable-authority comparison fields.",
        "",
        "## Limits",
        "",
        *[f"- {item}" for item in report["limitations"]],
        "- Explicit user pause/play actions are separate from observed scheduler clock state; internal pauses are not attributed to a user action.",
        "- Playback-segment boundaries are first observed scheduler snapshots of a new state, not inferred action times.",
        "- Missing scheduler/clock decision inputs prevent cadence and scheduler-ahead latency claims.",
        "- Native submit and Wayland PRESENTED are separate; feedback without an exact ID join is not assigned to a source.",
    ]
    (outdir / "report.md").write_text("\n".join(report_lines) + "\n", encoding="utf-8")
    return report


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("trace", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    result = analyze(args.trace, args.out)
    print(json.dumps({k: result[k] for k in ("session", "event_count", "dropped", "trace_complete")},
                     indent=2))


if __name__ == "__main__":
    main()
