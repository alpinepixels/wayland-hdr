"""Offline joins for additive schema-4 GUI_APPLICATION records 82–105.

All identifiers are session-local. Dispatch acknowledges a reason range, GPU settlement
requires the complete token, and physical feedback requires an unambiguous submission.
"""
from bisect import bisect_right
from collections import Counter, defaultdict
import json
from pathlib import Path


def reconstruct(header, events, pipeline, percentiles, intervals=()):
    owners, issues, dispatches, gpu, tickets = {}, {}, {}, {}, {}
    deadlines, waits, locks, subtitles, operations = [], {}, [], [], []
    slots, actual_waits, gui_publications = defaultdict(list), {}, []
    cpu_starts, feedback, submitted = {}, {}, defaultdict(set)
    retirement_services, retirement_releases = [], []
    subtitle_publications, subtitle_compositions, gui_native_attempts = defaultdict(list), [], []
    gui_feedback = defaultdict(list)
    reasons, used = Counter(), Counter()
    gui_information, gui_maintenance, expression_chunks = [], [], {}
    application_latency_conditions = {}
    playback_persistence = {}
    database_operations = []

    def owner(i):
        return owners.setdefault(i, {"iteration": i, "progress": [], "operations": [],
                                     "tickets": set(), "dispatches": [], "hints": []})

    def ticket(key):
        return tickets.setdefault(key, {"identity": key, "iterations": set(), "spans": [],
                                        "submissions": []})

    for e in events:
        c, r, op, f = e["component"], e["reason"], e["event"], e["facts"]
        seq, t, thread = e["seq"], e["mono_ns"], e["thread"]
        if c == 6 and r == 0 and op in (4, 5) and f[0] and f[9] == 1:
            feedback[f[0]] = {"callback_ns": t, "presented": e["result"] == 0,
                              "presentation_ns": f[3] if f[8] else None,
                              "clock_id": f[7] if f[11] else None,
                              "recorder_clock_id": f[10]}
            gui_feedback[f[0]].append(feedback[f[0]])
        # Existing executor-bound GUI identity and accepted SDR/PQ native receipt.
        # A coordinator's pre-Execute observation is deliberately not sufficient.
        if c == 13 and r == 313 and op == 12 and f[7] and f[8] and f[10] and f[11]:
            subtitle_compositions.append({"identity": tuple(f[8:12]) + (f[7],),
                "ns": t, "iteration": f[0], "source": list(f[2:5]),
                "ticket": list(f[5:7]), "mode": f[1]})
        if c == 22 and r in (103, 104) and op == 3 and e["result"] == 1:
            if f[7] and f[9] and f[10] and f[11]:
                gui_native_attempts.append({"identity": tuple(f[7:12]), "ns": t,
                    "feedback_id": f[6], "route": "SDR" if r == 103 else "PQ",
                    "output": list(f[1:6])})
        if c != 21:
            continue
        reasons[r] += 1
        i = f[0]
        if r == 1 and op in (13, 14) and f[1]:
            o = owner(f[1])
            o["loop_begin_ns" if op == 13 else "loop_end_ns"] = t
        elif r == 82 and i:
            o = owner(i)
            if op == 13:
                o.update(start_ns=t, start_cpu=f[4], thread=thread, signal=f[3], observed=f[1])
            elif op == 14:
                o.update(end_ns=t, end_cpu=f[4], blocked_execution=bool(f[7]),
                         awaiting_release=bool(f[8]), awaiting_admission=bool(f[9]),
                         pending_callback=bool(f[10]), awaiting_feedback=bool(f[11]))
                if f[5]:
                    o["hints"].append("native_progress_reported")
        elif r == 40:
            issues[(f[4], f[1])] = {"seq": seq, "signal": f[4], "generation": f[1],
                "reason": e["result"], "subject": f[2], "issue_ns": f[3] or t,
                "issuer_thread": thread, "issuer_iteration": f[5], "gpu_registration": f[6],
                "dispatches": []}
        elif r == 83:
            d = dispatches.setdefault(f[5], {"id": f[5], "iteration": i, "signal": f[1],
                "before": f[2], "through": f[3], "mask": f[4], "issues": []})
            d["admit_ns" if op == 1 else "returned_ns"] = t
            if op == 1 and i:
                owner(i)["dispatches"].append(f[5])
        elif r == 75:
            waits.setdefault(i, []).append({"signal": f[9], "before": f[1], "after": f[2],
                                           "notified": bool(f[3]), "closed": bool(f[4]),
                                           "elapsed_ns": f[5], "bound_ns": f[6], "time_ns": t})
        elif r == 97:
            key = (i, f[1], f[3])
            row = actual_waits.setdefault(key, {"iteration": i, "signal": f[1],
                "before": f[2], "start_ns": f[3], "due_ns": f[4],
                "deferred_queue_tail": bool(f[5] & 1),
                "deferred_player_cache_level": bool(f[5] & 2), "exact_execution": bool(f[6])})
            if op == 1:
                row["admitted"] = True
                # Appended fields are zero in older recorder captures.
                row["native_media_hints"] = ({"retirement": f[8], "replenishment": f[9]}
                                             if f[7] else None)
                row["deferred_callback_identity"] = f[10]
                row["callback_feedback_identity"] = 0 if f[5] & (4 | 8) else f[11]
                if f[5] & 4:
                    row["feedback_continuation_generation"] = f[11]
                elif f[5] & 8:
                    row["video_admission_continuation_generation"] = f[11]
            elif op == 4:
                row.update(after=f[7], end_ns=f[8], notified=bool(f[9]), closed=bool(f[10]))
                # A nonzero appended result distinguishes prospective admission
                # from actual callback deferral. Older captures retain their
                # original admission-time completion semantics.
                if f[11]:
                    row["callback_continuation"] = f[11]
                    row["prospective_callback_identity"] = row.get("deferred_callback_identity", 0)
                    if f[11] != 3:
                        row["deferred_callback_identity"] = 0
        elif r == 96 and op == 4:
            key = tuple(f[1:6])
            row = {"iteration": i, "ns": t, "before": f[6], "after": f[7],
                   "queue": f[8], "retiring": f[9], "ticket": list(f[10:12])}
            slots[key].append(row)
            if i and f[6] != f[7]:
                owner(i)["progress"].append("slot_transition")
            if all(f[1:4]) and f[5] and all(f[10:12]):
                work_key = tuple(f[1:4]+f[10:12]+f[4:6])
                work = ticket(work_key)
                if i:
                    owner(i)["tickets"].add(work_key)
                    work["iterations"].add(i)
        elif r == 25 and op == 12:
            gui_publications.append({"iteration": f[1], "ns": t, "previous_generation": f[6],
                                     "generation": f[7], "pool": f[3], "target": f[5]})
        elif r == 103 and op == 4:
            key = tuple(f[1:6])
            if f[1] and f[3] and f[4] and f[5]:
                subtitle_publications[key].append({"identity": key, "ns": t,
                    "iteration": i, "image_generation": f[6], "execution_generation": f[9],
                    "stamp": list(f[7:9]) if e["result"] and f[7] else None,
                    "materialization_iteration": f[10]})
        elif r == 98 and op == 4:
            subtitles.append({"iteration": i, "reason": r, "result": e["result"],
                              "ns": t, "source": list(f[1:4]), "slot": list(f[4:6])})
        elif r == 84 and i:
            owner(i)["next_deadline_ns"] = f[2]
            # Zero is the legacy record: no base policy provenance was captured.
            code = e["result"] & 0x7fff
            causes = ("unknown", "reobserve", "exact_deadline", "superseded_deadline",
                      "admission_deadline_cap", "output_fallback", "producer_idle",
                      "due_presentation", "admission_idle", "retry_admission",
                      "retry_release", "retry_selection", "callback", "feedback",
                      "settled_gui", "exact_execution", "no_obligation")
            owner(i)["native_wait_base_reason"] = causes[code] if code < len(causes) else "unknown"
            owner(i)["native_wait_base_is_final_bound"] = bool(e["result"] & 0x8000) if code else None
            owner(i)["deadline_operands_ns"] = dict(zip(("selection", "release", "maintenance",
                "gui", "display_poll", "gui_refresh", "animation"), f[3:10]))
        elif r == 107 and op == 12:
            application_latency_conditions[f[0]] = {
                "identity": f[0], "iteration": f[1], "fallback_reason": f[2],
                "expression_length": f[3], "start_ns": f[4], "end_ns": f[5],
                "cpu_ns": f[6], "result": bool(f[7]), "chunks": {}, "invalid": False}
        elif r == 109 and op == 12:
            row = application_latency_conditions.setdefault(
                f[1], {"identity": f[1], "iteration": f[0], "context": f[2],
                       "expression_length": f[3], "chunks": {}, "invalid": False})
            offset, length = f[4], min(f[3], 256)
            payload = b"".join(v.to_bytes(8, "little") for v in f[5:11])[:min(48, length-offset)]
            if (row.get("iteration") != f[0] or row.get("expression_length") != f[3] or
                    not length or offset >= length or offset % 48 or offset in row["chunks"]):
                row["invalid"] = True
            else:
                row["chunks"][offset] = payload
                row["truncated"] = bool(f[11])
        elif r == 114 and op == 12:
            database_operations.append({"operation": f[0], "thread": thread, "sequence": seq,
                                        "start_ns": f[1], "end_ns": f[2],
                                        "wall_ns": max(0, f[2] - f[1]),
                                        "thread_cpu_ns": f[3], "detail": f[4]})
        elif r == 113:
            identity, phase = f[0], f[1]
            row = playback_persistence.setdefault(identity, {
                "identity": identity, "events": [], "invalid": False})
            if not identity:
                row["invalid"] = True
            row["events"].append({"phase": phase, "event": op, "result": e["result"],
                                  "sequence": seq, "thread": thread,
                                  "mono_ns": f[2], "thread_cpu_ns": f[3],
                                  "operation_start_ns": f[4],
                                  "operation_start_cpu_ns": f[5]})
        elif r == 105 and op == 12:
            kind = e["result"]
            if kind == 1:
                key = (thread, f[1])
                entry = expression_chunks.setdefault(key, {"iteration": i, "ns": t,
                    "context": f[2], "length": f[3], "chunks": {}, "invalid": False})
                offset, length = f[4], f[3]
                if (entry["iteration"], entry["context"], entry["length"]) != (i, f[2], length) or not length or offset >= length or offset % 56 or offset in entry["chunks"]:
                    entry["invalid"] = True
                else:
                    entry["chunks"][offset] = b"".join(v.to_bytes(8, "little") for v in f[5:12])[:min(56, length-offset)]
            elif kind in (2, 3, 4):
                gui_information.append({"iteration": i, "ns": t, "kind": ("label", "int", "bool")[kind-2],
                    "context": f[1], "info": f[2]})
            elif kind == 5:
                gui_information.append({"iteration": i, "ns": t, "kind": "dialog",
                    "window": f[1], "running": bool(f[2])})
            elif kind == 6:
                gui_maintenance.append({"iteration": i, "ns": t, "window": f[1],
                    "generation": f[2], "traversal_start_ns": f[3], "deadline_ns": f[4] or None,
                    "information_complete": bool(f[5]), "exact_deadline_ns": f[6] or None,
                    "animation_deadline_ns": f[7] or None, "requires_cadence": bool(f[8]),
                    "fallback_is_bound": not f[5] and f[4] == f[3] + 32_000_000})
        elif r in (90, 91):
            deadlines.append({"kind": "selection" if r == 90 else "release", "iteration": i,
                "dependency": list(f[2:12]), "due_ns": f[1], "time_ns": t, "event": op})
        elif r == 85:
            key = tuple(f[2:9])
            dep = gpu.setdefault(key, {"token": key, "observations": []})
            dep["observations"].append({"event": op, "consumer": e["result"],
                                        "registration": f[1], "iteration": i, "ns": t,
                                        "callback_generation": f[9] if e["result"] == 4 else None,
                                        "release_deadline_ns": f[9] if e["result"] == 5 else None})
            if op == 9 and i:
                owner(i)["progress"].append("gpu_resource_reconciled")
        elif r == 104 and op == 9:
            producer = tuple(f[2:9])
            consumer = (*producer[:5], f[9], 0)
            if all((producer[1], producer[4], producer[5], f[10], f[11])) and not producer[6] and f[9] > producer[5]:
                dep = gpu.setdefault(producer, {"token": producer, "observations": []})
                dep.setdefault("accepted_dependent_consumers", []).append({"token": consumer,
                    "owner": f[10], "runtime": f[11], "iteration": i, "ns": t})
                gpu.setdefault(consumer, {"token": consumer, "observations": []})
        elif r in (99, 102):
            key = tuple(f[2:9])
            dep = gpu.setdefault(key, {"token": key, "observations": []})
            if r == 99:
                dep.setdefault("commands", []).append({"event": op, "stage": e["result"],
                    "recording": f[1], "owner": f[9], "runtime": f[10], "iteration": i, "ns": t})
                # Terminal command-pool reconciliation, not physical GPU completion time.
                if op == 4 and i:
                    owner(i)["progress"].append("command_slot_reconciled")
            elif op == 4:
                dep.setdefault("continuations", []).append({"result": e["result"],
                    "iteration": i, "ns": t, "owner": f[9], "runtime": f[10]})
                if i and e["result"] == 2:
                    owner(i)["progress"].append("gpu_downstream_pending")
        elif r == 100 and op == 4:
            row = {"iteration": i, "ns": t, "outcome": e["result"], "retiring_at_entry": f[4],
                   "queued_at_entry": f[5], "configuration_pending": bool(f[6]),
                   "lock_acquisition_ns": f[2]-f[1] if 0 < f[1] <= f[2] else None,
                   "lock_hold_ns": f[3]-f[2] if 0 < f[2] <= f[3] else None}
            retirement_services.append(row)
        elif r == 101 and op == 4:
            row = {"iteration": i, "ns": t, "source_slot": list(f[1:6]),
                   "ticket": list(f[8:10]), "status": e["result"],
                   "elapsed_ns": f[7]-f[6] if 0 < f[6] <= f[7] else None}
            retirement_releases.append(row)
            # Backend RELEASED is distinct from terminal RenderManager slot reuse.
        elif r == 93:
            row = {"iteration": i, "operation": f[1], "returned": bool(e["result"]),
                   "elapsed_ns": f[3]-f[2]}
            operations.append(row)
            if i:
                owner(i)["operations"].append(row)
                if f[1] == 6 and e["result"]:
                    owner(i)["hints"].append("selection_deadline_consumed")
        elif r in (86, 95):
            locks.append({"iteration": i, "site": "selection" if r == 86 else "target_authority",
                          "request_ns": f[2], "acquisition_ns": f[3]-f[2], "hold_ns": f[4]-f[3],
                          "queue_before": f[5] if r == 86 else None,
                          "queue_after": f[6] if r == 86 else None})
        elif r in (87, 88, 89):
            subtitles.append({"iteration": i, "reason": r, "result": e["result"],
                              "ns": t, "facts": list(f[1:7])})
        elif r in (92, 94):
            key = tuple(f[1:8])
            if not all(key[:5]):
                continue
            work = ticket(key)
            if i:
                owner(i)["tickets"].add(key)
                work["iterations"].add(i)
            if r == 92:
                work["submissions"].append({"ns": t, "feedback_id": f[11], "target": f[10],
                                            "runtime_owner": f[8], "runtime_generation": f[9]})
                if f[11]:
                    submitted[f[11]].add(key)
                if i:
                    owner(i)["progress"].append("native_submission")
            elif op == 13:
                cpu_starts[(key, thread, e["result"])] = (t, f[8])
            elif op == 14:
                start = cpu_starts.pop((key, thread, e["result"]), None)
                if start and start[0] <= t:
                    work["spans"].append({"stage": e["result"], "elapsed_ns": t-start[0],
                        "cpu_ns": f[8]-start[1] if 0 < start[1] <= f[8] else None})
        else:
            continue
        used[r] += 1

    # Notifications are recorded after notify_all. Recorder order need not match generation.
    streams = defaultdict(list)
    for signal, gen in issues:
        streams[(signal, issues[signal, gen]["reason"])].append(gen)
    for stream in streams.values():
        stream.sort()
    for d in dispatches.values():
        for (signal, reason), gens in streams.items():
            if d["signal"] != signal or not d["mask"] & (1 << reason):
                continue
            for gen in gens[bisect_right(gens, d["before"]):bisect_right(gens, d["through"])]:
                issue = issues[signal, gen]
                issue["dispatches"].append(d["id"])
                d["issues"].append(gen)
    for issue in issues.values():
        matches = [dispatches[x] for x in issue["dispatches"] if "admit_ns" in dispatches[x]]
        first = min(matches, key=lambda x: x["admit_ns"], default=None)
        issue["first_dispatch_latency_ns"] = (first["admit_ns"]-issue["issue_ns"]
            if first and first["admit_ns"] >= issue["issue_ns"] else None)
        issue["consumed_during_issuing_iteration"] = bool(first and issue["issuer_iteration"] and
            first["iteration"] == issue["issuer_iteration"])
        issue["coalesced"] = any(len(d["issues"]) > 1 for d in matches)
        issue["callback_returned"] = any("returned_ns" in d for d in matches)
    # Match actual waits by the sampled signal generation; a notification inside the
    # generation range is a candidate, not necessarily the cause of the return.
    signal_streams = defaultdict(list)
    for signal, gen in issues:
        signal_streams[signal].append(gen)
    for stream in signal_streams.values():
        stream.sort()
    actual_by_iteration = defaultdict(list)
    for row in actual_waits.values():
        actual_by_iteration[row["iteration"]].append(row)
        if "end_ns" not in row or not row.get("admitted"):
            row["outcome"] = "incomplete"
            continue
        row["outcome"] = ("closed" if row["closed"] else "notification" if row["notified"]
                          else "deadline_expired")
        if row["outcome"] == "deadline_expired":
            row["expiry_offset_ns"] = row["end_ns"] - row["due_ns"]
        stream = signal_streams[row["signal"]]
        row["candidate_generations"] = stream[bisect_right(stream, row["before"]):
                                              bisect_right(stream, row["after"])]
        # Keep the full generation range for coverage; exclude only reasons that
        # the actual wait predicate could not use to return. Do not infer settlement.
        hints = row.get("native_media_hints") or {}
        callback_candidates = [g for g in row["candidate_generations"]
                               if issues[row["signal"], g]["reason"] == 5]
        deferred_callback = (callback_candidates[0]
            if row.get("deferred_callback_identity") and len(callback_candidates) == 1
            and len(row["candidate_generations"]) == row["after"] - row["before"]
            and issues[row["signal"], callback_candidates[0]]["subject"] ==
                row["deferred_callback_identity"] else None)
        row["deferred_callback_generation"] = deferred_callback
        feedback_cursor = row.get("feedback_continuation_generation", 0)
        feedback_issue = issues.get((row["signal"], feedback_cursor))
        # The second wait carries a consumed reason generation, not a new global
        # snapshot. Verify the exact dispatch returned before the second wait.
        feedback_dispatch = (feedback_cursor if feedback_issue and feedback_issue["reason"] == 9
            and feedback_cursor in row["candidate_generations"]
            and len(row["candidate_generations"]) == row["after"] - row["before"]
            and any(dispatches[d]["mask"] == (1 << 9)
                    and dispatches[d]["iteration"] == row["iteration"]
                    and dispatches[d]["through"] == feedback_cursor
                    and dispatches[d].get("returned_ns", row["start_ns"] + 1) <= row["start_ns"]
                    for d in feedback_issue["dispatches"]) else None)
        row["reconciled_feedback_generation"] = feedback_dispatch
        # Only the carried admission with all three ordinary consumers returned
        # is reconciled. A later admission or an incomplete dispatch stays eligible.
        admission_cursor = row.get("video_admission_continuation_generation", 0)
        admission_issue = issues.get((row["signal"], admission_cursor))
        admission_dispatch = None
        if (admission_issue and admission_issue["reason"] == 10
                and admission_cursor in row["candidate_generations"]
                and len(row["candidate_generations"]) == row["after"] - row["before"]):
            masks = {dispatches[d]["mask"] for d in admission_issue["dispatches"]
                     if dispatches[d]["iteration"] == row["iteration"]
                     and dispatches[d]["through"] == admission_cursor
                     and dispatches[d].get("returned_ns", row["start_ns"] + 1) <= row["start_ns"]}
            # configuration: admission only; preparation: admission and replenishment;
            # retirement: the existing multi-reason mask includes renderer retirement.
            if ((1 << 10) in masks and ((1 << 10) | (1 << 11)) in masks
                    and any(mask & (1 << 16) for mask in masks)):
                admission_dispatch = admission_cursor
        row["reconciled_video_admission_generation"] = admission_dispatch
        def eligible(g):
            reason = issues[row["signal"], g]["reason"]
            if reason == 11:
                return not row["deferred_queue_tail"] and g > hints.get("replenishment", 0)
            if reason == 16:
                return g > hints.get("retirement", 0)
            if reason == 18:
                return not row["deferred_player_cache_level"]
            if reason == 5:
                return g != deferred_callback
            if reason == 9:
                return g != feedback_dispatch
            if reason == 10:
                return g != admission_dispatch
            return True
        row["wake_eligible_generations"] = [g for g in row["candidate_generations"] if eligible(g)]
        row["wake_eligible_reasons"] = sorted({issues[row["signal"], g]["reason"]
                                               for g in row["wake_eligible_generations"]})
        row["candidate_reasons"] = sorted({issues[row["signal"], g]["reason"]
                                          for g in row["candidate_generations"]})
        row["generation_range_complete"] = (row["after"] >= row["before"] and
                                             len(row["candidate_generations"]) ==
                                             row["after"] - row["before"])
    # A completion token can outlive the observer registration. Match full token and
    # registration, not timeline value alone; never guess a command stage.
    registration_tokens = defaultdict(set)
    for key, dep in gpu.items():
        for obs in dep["observations"]:
            if obs["event"] == 4 and obs["registration"]:
                registration_tokens[obs["registration"]].add(key)
        submitted_commands = [c for c in dep.get("commands", []) if c["event"] == 3]
        dep["stage"] = (submitted_commands[0]["stage"] if len(submitted_commands) == 1 else None)
        dep["command_submission_ns"] = (submitted_commands[0]["ns"] if len(submitted_commands) == 1 else None)
    for issue in issues.values():
        keys = registration_tokens.get(issue["gpu_registration"], set())
        if len(keys) == 1:
            key = next(iter(keys))
            issue["gpu_token"] = key
            issue["gpu_command_stage"] = gpu[key]["stage"]
    # One owner CPU interval can cover several frames and unrelated work. Keep it once.
    by_source = {(r["source_epoch"], r["source_sequence"], r["timeline_generation"]): r
                 for r in pipeline}
    for key, work in tickets.items():
        work["iterations"] = sorted(work["iterations"])
        work["source_stages"] = by_source.get(key[:3], {})
        work["slot_transitions"] = slots.get(key[:3]+key[5:7], [])
        work["slot_residence_ns"] = [{"state": a["after"], "duration_ns": b["ns"]-a["ns"]}
            for a, b in zip(work["slot_transitions"], work["slot_transitions"][1:])
            if a["after"] == b["before"] and a["ns"] <= b["ns"]]
        for s in work["submissions"]:
            s["feedback"] = feedback.get(s["feedback_id"]) if len(submitted[s["feedback_id"]]) == 1 else None
    # Join only the immutable generation-qualified GUI identity, never nearby timestamps
    # or a frame's latest subtitle state. Reused content legitimately has many receipts.
    feedback_uses = Counter(a["feedback_id"] for a in gui_native_attempts if a["feedback_id"])
    def publication_for(row):
        candidates = subtitle_publications.get(row["identity"], [])
        return candidates[0] if len(candidates) == 1 and candidates[0]["ns"] <= row["ns"] else None
    for row in subtitle_compositions + gui_native_attempts:
        publication = publication_for(row)
        row["publication_ns"] = publication["ns"] if publication else None
        row["stamp"] = publication["stamp"] if publication else None
        row["publication_match"] = publication is not None
    for row in gui_native_attempts:
        fid = row["feedback_id"]
        matches = gui_feedback.get(fid, [])
        fb = matches[0] if fid and feedback_uses[fid] == 1 and len(matches) == 1 else None
        row["feedback"] = fb if fb and fb["callback_ns"] >= row["ns"] else None
        fb = row["feedback"]
        row["publication_to_present_ns"] = None
        if (fb and fb["presented"] and fb["clock_id"] is not None and
                fb["clock_id"] == fb["recorder_clock_id"] and
                fb["presentation_ns"] is not None and row["publication_ns"] is not None and
                fb["presentation_ns"] >= row["publication_ns"]):
            row["publication_to_present_ns"] = fb["presentation_ns"] - row["publication_ns"]
    classifications = Counter()
    ordered = sorted(owners.values(), key=lambda o: o.get("loop_begin_ns", o.get("start_ns", 0)))
    previous = {}
    for o in ordered:
        i = o["iteration"]
        o["tickets"] = sorted(o["tickets"])
        o["waits"] = waits.get(i, [])
        o["absolute_waits"] = actual_by_iteration.get(i, [])
        cpu_a, cpu_b = o.pop("start_cpu", 0), o.pop("end_cpu", 0)
        o["cpu_ns"] = cpu_b-cpu_a if 0 < cpu_a <= cpu_b else None
        o["active_elapsed_ns"] = (o["end_ns"]-o["start_ns"]
            if "start_ns" in o and "end_ns" in o else None)
        o["classification"] = ("unknown" if o["active_elapsed_ns"] is None else
            "progress_witnessed" if o["progress"] else "no_progress_witnessed")
        classifications[o["classification"]] += 1
        prev = previous.get(o.get("thread"))
        wait = prev["waits"][-1] if prev and prev["waits"] else None
        o["activation"] = ("closed" if wait["closed"] else "notification" if wait["notified"]
                           else "timeout") if wait and wait["signal"] == o.get("signal") else "unknown"
        previous[o.get("thread")] = o
    arms, last_arm = Counter(), {}
    for d in deadlines:
        key = (d["kind"], tuple(d["dependency"]))
        prev = last_arm.get(key)
        if d["event"] == 1:
            d["repeated_same_deadline"] = prev == d["due_ns"]
            d["replaced_unsettled_deadline"] = prev is not None and prev != d["due_ns"]
            last_arm[key] = d["due_ns"]
        elif d["event"] in (2, 7, 8):
            d["matched_arm"] = prev == d["due_ns"]
            if d["matched_arm"]:
                del last_arm[key]
            if d["event"] == 2:
                d["service_offset_ns"] = d["time_ns"] - d["due_ns"]
        arms[(d["kind"], d["event"])] += 1
    duration = (events[-1]["mono_ns"]-events[0]["mono_ns"])/1e9 if len(events)>1 else 0
    intervals = sorted(intervals)
    for entry in expression_chunks.values():
        chunks = entry.pop("chunks")
        length = entry.pop("length")
        # Check complete coverage without allocating from an untrusted length.
        complete = (not entry.pop("invalid") and sum(map(len, chunks.values())) == length
                    and all(offset == index * 56 for index, offset in enumerate(sorted(chunks))))
        entry.update(kind="expression", complete=complete,
                     expression=b"".join(chunks[k] for k in sorted(chunks)).decode("utf-8", "replace")
                     if complete else None)
        gui_information.append(entry)
    def maintenance_summary(start, end):
        arms = [a for a in gui_maintenance if start <= a["ns"] < end]
        fallback = {a["iteration"] for a in arms if a["fallback_is_bound"]}
        blockers = Counter()
        for row in gui_information:
            if row["iteration"] not in fallback or not start <= row["ns"] < end:
                continue
            kind = row["kind"]
            if kind == "expression":
                key = (kind, row["context"], row["expression"] if row["complete"] else "<incomplete expression>")
            elif kind == "dialog":
                key = (kind, row["window"], row["running"])
            else:
                key = (kind, row["context"], row["info"])
            blockers[key] += 1
        return {"arms": len(arms), "fallback_bound_arms": sum(a["fallback_is_bound"] for a in arms),
                "blockers_on_fallback_arms": [{"identity": list(k), "reads": v} for k, v in blockers.most_common()]}
    phase = {}
    for j, (start, name) in enumerate(intervals):
        end = intervals[j+1][0] if j+1 < len(intervals) else (events[-1]["mono_ns"]+1 if events else start)
        group = [o for o in ordered if start <= o.get("start_ns", -1) < end]
        phase[name] = {"duration_ns": end-start, "iterations": len(group),
            "gui_maintenance": maintenance_summary(start, end),
            "iteration_cpu_ns": percentiles([o["cpu_ns"] for o in group if o["cpu_ns"] is not None]),
            "subtitle_events": sum(start <= s["ns"] < end for s in subtitles),
            "gui_native_receipts": sum(start <= a["ns"] < end for a in gui_native_attempts),
            "gui_receipts_with_subtitle_stamp": sum(start <= a["ns"] < end and a["stamp"] is not None
                for a in gui_native_attempts),
            "gui_receipts_with_feedback": sum(start <= a["ns"] < end and a["feedback"] is not None
                for a in gui_native_attempts),
            "gui_publication_to_present_ns": percentiles([a["publication_to_present_ns"]
                for a in gui_native_attempts if start <= a["ns"] < end and
                a["publication_to_present_ns"] is not None]),
            "classifications": dict(Counter(o["classification"] for o in group)),
            "activations": dict(Counter(o["activation"] for o in group)),
            "owner_cpu_total_ns": sum(o["cpu_ns"] for o in group if o["cpu_ns"] is not None),
            "retirement_outcomes": dict(Counter(s["outcome"] for s in retirement_services
                if start <= s["ns"] < end)),
            "gpu_notification_stages": dict(Counter(str(s.get("gpu_command_stage", "unknown"))
                for s in issues.values() if s["gpu_registration"] and start <= s["issue_ns"] < end)),
            "lock_acquisition_ns": percentiles([l["acquisition_ns"] for l in locks if start<=l["request_ns"]<end]),
            "deadline_service_offset_ns": percentiles([d["service_offset_ns"] for d in deadlines
                if "service_offset_ns" in d and start<=d["time_ns"]<end])}
    for row in playback_persistence.values():
        by_key = {(item["phase"], item["event"]): item for item in row["events"]}
        key_counts = Counter((item["phase"], item["event"]) for item in row["events"])
        # FlightEvent::ADMIT=1, SPAN_BEGIN=13, SPAN_END=14, COMPLETE=4.
        submit = by_key.get((1, 1))
        begin = by_key.get((2, 13))
        end = by_key.get((2, 14))
        complete = by_key.get((3, 4))
        required = ((1, 1), (2, 13), (2, 14), (3, 4))
        if any(key_counts[key] > 1 for key in required):
            row["invalid"] = True
        if all(key_counts[key] == 1 for key in required):
            if not (submit["mono_ns"] <= begin["mono_ns"] <= end["mono_ns"] <= complete["mono_ns"]):
                row["invalid"] = True
            if begin["thread"] != end["thread"] or begin["thread"] != complete["thread"]:
                row["invalid"] = True
            if end["result"] != complete["result"]:
                row["invalid"] = True
        row["complete"] = not row["invalid"] and all(key_counts[key] == 1 for key in required)
        if row["complete"]:
            row["queue_residence_ns"] = max(0, begin["mono_ns"] - submit["mono_ns"])
            row["execution_wall_ns"] = max(0, end["mono_ns"] - begin["mono_ns"])
            row["execution_thread_cpu_ns"] = max(
                0, end["thread_cpu_ns"] - begin["thread_cpu_ns"])
            row["persisted"] = bool(complete["result"])
    for row in application_latency_conditions.values():
        captured_length = min(row.get("expression_length", 0), 256)
        expected_offsets = range(0, captured_length, 48)
        row["expression_complete"] = (not row["invalid"] and captured_length > 0 and
                                       all(offset in row["chunks"] for offset in expected_offsets))
        if row["expression_complete"]:
            row["expression"] = b"".join(row["chunks"][offset] for offset in expected_offsets).decode(
                "utf-8", errors="replace")
        row.pop("chunks", None)
    loss = {k: header.get(k) for k in ("selected","recorded","overwritten","uncommitted","write_failures")}
    return {"session": header.get("session"), "retention": loss, "events_read": len(events),
        "complete_retention": all(loss[k]==0 for k in ("overwritten","uncommitted","write_failures"))
                              and loss["recorded"] == len(events) == loss["selected"],
        "iteration_count": len(owners), "classifications": dict(classifications),
        "rates_per_second": {k:v/duration for k,v in classifications.items()} if duration else {},
        "owner_cpu_ns": percentiles([o["cpu_ns"] for o in ordered if o["cpu_ns"] is not None]),
        "notification_latency_ns": percentiles([x["first_dispatch_latency_ns"] for x in issues.values()
                                               if x["first_dispatch_latency_ns"] is not None]),
        "unknown_notification_service": sum(not x["dispatches"] for x in issues.values()),
        "owner_iterations": ordered,"notifications":list(issues.values()), "dispatches":list(dispatches.values()),
        "deadlines":deadlines,"gpu_dependencies":list(gpu.values()),"frames":list(tickets.values()),
        "unmatched_frame_cpu_begins":len(cpu_starts),"lock_samples":locks,"subtitle_events":subtitles,
        "phase_comparisons":phase,
        "absolute_waits": list(actual_waits.values()),
        "slot_lifecycles": [{"identity": key, "transitions": rows} for key, rows in slots.items()],
        "gui_publications":gui_publications,
        "gui_information_dependencies": gui_information, "gui_maintenance_arms": gui_maintenance,
        "application_latency_conditions": list(application_latency_conditions.values()),
        "playback_persistence": list(playback_persistence.values()),
        "database_operations": database_operations,
        "subtitle_publications": [p for rows in subtitle_publications.values() for p in rows],
        "subtitle_composition_admissions": subtitle_compositions,
        "subtitle_native_receipts": gui_native_attempts,
        "subtitle_receipt_coverage": {
            "receipts": len(gui_native_attempts),
            "publication_matches": sum(a["publication_match"] for a in gui_native_attempts),
            "known_stamps": sum(a["stamp"] is not None for a in gui_native_attempts),
            "feedback_matches": sum(a["feedback"] is not None for a in gui_native_attempts)},
        "retirement_services": retirement_services, "retirement_releases": retirement_releases,
        "retirement_service_outcomes": dict(Counter(s["outcome"] for s in retirement_services)),
        "gpu_notification_stages": dict(Counter(str(s.get("gpu_command_stage", "unknown"))
            for s in issues.values() if s["gpu_registration"])),
        "deadline_unsettled_at_end": len(last_arm),
        "deadline_terminal_without_matching_arm": sum(d.get("matched_arm") is False for d in deadlines),
        "coverage": {"paired_active_spans": sum(o["active_elapsed_ns"] is not None for o in ordered),
                     "owner_cpu_samples": sum(o["cpu_ns"] is not None for o in ordered),
                     "paired_absolute_waits": sum(w.get("outcome") != "incomplete" for w in actual_waits.values()),
                     "unpaired_absolute_waits": sum(w.get("outcome") == "incomplete" for w in actual_waits.values())}, "ranked_service_time_ns":Counter({op:sum(row["elapsed_ns"]
            for row in operations if row["operation"]==op) for op in {r["operation"] for r in operations}}).most_common(),
        "event_reconciliation":{"gui_reason_counts": dict(reasons),"consumed_by_reason":dict(used)},
        "limitations":["An acknowledged generation may serve multiple consumers. Callback return alone does not establish settlement.",
                       "Owner CPU is charged once. Ticket-local CPU spans cover measured operations only.",
                       "Elapsed minus CPU includes blocking and OS scheduling. Neither alone proves a redundant activation.",
                       "Wait generation ranges contain candidate notifications, not proven causal wakes; qualified queue-tail and exact callback wake deferrals can be excluded by policy.",
                       "Slot residence is measured only between matching recorded state transitions. Subtitle and GUI iteration overlap is not causal proof.",
                       "Subtitle stamp is semantic provenance, not proof of visible glyphs. Composition admission is not completion; native receipts carry the actual GUI identity. Publication-to-present age includes retained reuse and is not cue lateness."]}


def write_report(outdir, report):
    path = Path(outdir)
    path.mkdir(parents=True, exist_ok=True)
    (path/"native-causality.json").write_text(json.dumps(report, separators=(",",":"))+"\n")
    (path/"native-causality.txt").write_text(
        f"Owner iterations {report['iteration_count']}\nClassifications {report['classifications']}\n"
        f"Rates per second {report['rates_per_second']}\nComplete retention {report['complete_retention']}\n"
        f"Notifications without dispatch evidence {report['unknown_notification_service']}\n"
        f"Frame tickets {len(report['frames'])}\nPer-phase measurements {report['phase_comparisons']}\n"
        f"Retirement service outcomes {report['retirement_service_outcomes']}\n"
        f"GPU notification stages {report['gpu_notification_stages']}\n"
        f"Subtitle receipt coverage {report['subtitle_receipt_coverage']}\n"
        + "\n".join(report["limitations"])+"\n")
