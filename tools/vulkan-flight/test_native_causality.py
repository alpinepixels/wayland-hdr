"""Synthetic evidence: exact joins, incomplete records, and dispatch versus settlement."""
import unittest

from analyze import _percentiles
from native_causality import reconstruct


def event(t, reason, op, facts, result=0, thread=1, component=21):
    return dict(seq=t, mono_ns=t, thread=thread, component=component, reason=reason,
                event=op, result=result, facts=list(facts) + [0] * (12-len(facts)))


def report(*rows, overwritten=0):
    rows = sorted(rows, key=lambda e: (e['mono_ns'], e['seq']))
    return reconstruct(dict(session=1, selected=len(rows)+overwritten, recorded=len(rows),
                            overwritten=overwritten, uncommitted=0, write_failures=0),
                       rows, [], _percentiles)


class NativeCausalityTest(unittest.TestCase):
    def test_playback_persistence_records_join_by_exact_operation_identity(self):
        rows = [
            event(1, 113, 1, [700, 1, 10, 4, 0, 0], 1),
            event(2, 113, 13, [700, 2, 20, 5, 20, 5]),
            event(3, 113, 14, [700, 2, 80, 15, 20, 5], 1),
            event(4, 113, 4, [700, 3, 81, 15, 20, 5], 1),
        ]
        decoded = report(*rows)["playback_persistence"]
        self.assertEqual(len(decoded), 1)
        self.assertEqual(decoded[0]["identity"], 700)
        self.assertEqual([r["phase"] for r in decoded[0]["events"]], [1, 2, 2, 3])
        self.assertEqual(decoded[0]["events"][-2]["operation_start_ns"], 20)
        self.assertEqual(decoded[0]["queue_residence_ns"], 10)
        self.assertEqual(decoded[0]["execution_wall_ns"], 60)
        self.assertEqual(decoded[0]["execution_thread_cpu_ns"], 10)
        self.assertTrue(decoded[0]["persisted"])

    def test_database_busy_wait_is_a_separate_completed_thread_interval(self):
        row = report(event(100, 114, 12, [2, 10, 100000010, 1000, 3], thread=7))[
            "database_operations"][0]
        self.assertEqual(row["operation"], 2)
        self.assertEqual(row["thread"], 7)
        self.assertEqual(row["wall_ns"], 100000000)
        self.assertEqual(row["thread_cpu_ns"], 1000)
        self.assertEqual(row["detail"], 3)

    def test_playback_persistence_does_not_accept_submit_and_defer_as_completion(self):
        rows = [event(1, 113, 3, [700, 1, 10, 4, 0, 0], 1),
                event(2, 113, 13, [700, 2, 20, 5, 20, 5]),
                event(3, 113, 14, [700, 2, 80, 15, 20, 5], 1),
                event(4, 113, 6, [700, 3, 81, 15, 20, 5], 1)]
        row = report(*rows)["playback_persistence"][0]
        self.assertFalse(row["complete"])
        self.assertNotIn("persisted", row)

    def test_application_latency_condition_chunks_join_by_exact_span_identity(self):
        expression = b"System.Platform.Linux" * 8
        fallback = event(1, 107, 12, [44, 3, 2, len(expression), 100, 200, 8, 1], 1)
        rows = [fallback]
        for offset in range(0, len(expression), 48):
            payload = expression[offset:offset + 48].ljust(48, b"\0")
            rows.append(event(2 + offset, 109, 12,
                              [3, 44, 0, len(expression), offset] +
                              [int.from_bytes(payload[i:i + 8], "little")
                               for i in range(0, 48, 8)] + [0], 1))
        row = report(*rows)["application_latency_conditions"][0]
        self.assertEqual(row["identity"], 44)
        self.assertEqual(row["expression"], expression.decode())
        self.assertTrue(row["expression_complete"])

        mismatched = report(fallback, event(2, 109, 12,
            [3, 45, 0, len(expression), 0] + [0] * 7, 1))
        self.assertEqual(len(mismatched["application_latency_conditions"]), 2)
        self.assertFalse(next(x for x in mismatched["application_latency_conditions"]
                              if x["identity"] == 44)["expression_complete"])

    def test_application_latency_expression_truncation_is_explicit(self):
        expression = b"x" * 300
        rows = [event(1, 107, 12, [9, 4, 1, len(expression), 10, 20, 3, 0], 1)]
        for offset in range(0, 256, 48):
            payload = expression[offset:min(offset + 48, 256)].ljust(48, b"\0")
            rows.append(event(2 + offset, 109, 12,
                              [4, 9, 0, len(expression), offset] +
                              [int.from_bytes(payload[i:i + 8], "little")
                               for i in range(0, 48, 8)] + [1], 1))
        row = report(*rows)["application_latency_conditions"][0]
        self.assertTrue(row["expression_complete"])
        self.assertTrue(row["truncated"])
        self.assertEqual(len(row["expression"]), 256)

    def test_gui_maintenance_expression_chunks_and_fallback_identity(self):
        expr = b"player.caching + " + b"window.isactive(fullscreenvideo)" * 3
        chunks = []
        for offset in range(0, len(expr), 56):
            payload = expr[offset:offset+56].ljust(56, b"\0")
            chunks.append(event(10+offset,105,12,[1,9,12005,len(expr),offset] +
                [int.from_bytes(payload[i:i+8],"little") for i in range(0,56,8)],1))
        arm = event(200,105,12,[1,12005,3,5,32000005,0,0,0,0],6)
        dialog = event(190,105,12,[1,10138,0],5)
        r = report(*chunks, dialog, arm)
        self.assertEqual(r["gui_information_dependencies"][-1]["expression"], expr.decode())
        self.assertTrue(r["gui_maintenance_arms"][0]["fallback_is_bound"])
        self.assertFalse(r["gui_information_dependencies"][0]["running"])
        r = report(chunks[0], arm)
        self.assertFalse(r["gui_information_dependencies"][0]["complete"])
        self.assertIsNone(r["gui_information_dependencies"][0]["expression"])
        r = report(*chunks, event(200,105,12,[1,12005,3,5,1000,0,1000,0,0],6))
        self.assertFalse(r["gui_maintenance_arms"][0]["fallback_is_bound"])
        rows = sorted([*chunks, dialog, arm], key=lambda e: e["mono_ns"])
        r = reconstruct(dict(session=1, selected=len(rows), recorded=len(rows),
                             overwritten=0, uncommitted=0, write_failures=0),
                        rows, [], _percentiles, [(0,"plain")])
        summary = r["phase_comparisons"]["plain"]["gui_maintenance"]
        self.assertEqual(summary["fallback_bound_arms"], 1)
        self.assertEqual(len(summary["blockers_on_fallback_arms"]), 2)

    def test_accepted_gpu_chain_does_not_imply_completion(self):
        producer = [2,3,4,5,6,7,0]
        r = report(event(10,82,13,[1,0,0,2,5]),
                   event(11,104,9,[1,0,*producer,8,10,11]),
                   event(12,104,9,[1,0,*producer,6,10,11]),
                   event(15,82,14,[1,0,0,2,8,1]))
        a,b = r['gpu_dependencies']
        self.assertEqual(a['accepted_dependent_consumers'][0]['token'],b['token'])
        self.assertEqual(len(a['accepted_dependent_consumers']),1)
        self.assertEqual(a['observations'],[])
        self.assertEqual(b['observations'],[])
        self.assertEqual(r['classifications'], {'no_progress_witnessed': 1})

    def test_copy_callback_deferral_is_not_gpu_completion(self):
        token = [2,3,4,5,6,7,8]
        r = report(event(10,82,13,[1,0,0,2,5]),
                   event(11,85,6,[1,0,*token,47],4),
                   event(15,82,14,[1,0,0,2,8,1]))
        dep = r['gpu_dependencies'][0]
        self.assertEqual(dep['observations'][0]['callback_generation'],47)
        self.assertEqual(dep['observations'][0]['registration'],0)
        self.assertEqual(r['classifications'], {'no_progress_witnessed': 1})

    def test_release_deadline_deferral_is_not_gpu_completion(self):
        token = [2,3,4,5,6,7,0]
        r = report(event(10,82,13,[1,0,0,2,5]),
                   event(11,85,6,[1,0,*token,47],5),
                   event(15,82,14,[1,0,0,2,8,1]))
        dep = r['gpu_dependencies'][0]
        observation = dep['observations'][0]
        self.assertEqual(observation['release_deadline_ns'],47)
        self.assertIsNone(observation['callback_generation'])
        self.assertEqual(r['classifications'], {'no_progress_witnessed': 1})

    def test_callback_return_is_not_progress(self):
        r = report(event(10,82,13,[1,0,0,2,5]),
                   event(11,40,12,[0,1,8,11,2,1],16),
                   event(12,83,1,[1,2,0,1,1<<16,9]),
                   event(13,83,4,[1,2,0,1,1<<16,9]),
                   event(14,93,4,[1,6,12,14],1),
                   event(15,82,14,[1,0,0,2,8,1]))
        self.assertEqual(r['classifications'], {'no_progress_witnessed': 1})
        self.assertTrue(r['notifications'][0]['consumed_during_issuing_iteration'])
        self.assertTrue(r['notifications'][0]['callback_returned'])
        self.assertEqual(r['owner_iterations'][0]['cpu_ns'],3)

    def test_exact_wait_candidates_do_not_imply_cause(self):
        r = report(event(10,97,1,[1,2,0,10,30,1,0]),
                   event(20,40,12,[0,1,8,20,2],11),
                   event(31,97,4,[1,2,0,10,30,1,0,1,31,0,0]))
        w = r['absolute_waits'][0]
        self.assertEqual(w['outcome'],'deadline_expired')
        self.assertEqual(w['candidate_reasons'],[11])
        self.assertEqual(w['expiry_offset_ns'],1)
        self.assertTrue(w['generation_range_complete'])

    def test_native_media_wait_excludes_only_reconciled_hints(self):
        r = report(event(10,97,1,[1,2,0,10,30,0,0,1,2,3]),
                   event(11,40,12,[0,1,0,11,2],16),
                   event(12,40,12,[1,2,0,12,2],12),
                   event(13,40,12,[2,3,0,13,2],11),
                   event(14,40,12,[3,4,0,14,2],16),
                   event(15,97,4,[1,2,0,10,30,0,0,4,15,1,0]))
        w = r["absolute_waits"][0]
        self.assertEqual(w["candidate_generations"], [1,2,3,4])
        self.assertEqual(w["wake_eligible_generations"], [2,4])
        self.assertEqual(w["wake_eligible_reasons"], [12,16])
        self.assertTrue(w["generation_range_complete"])

    def test_cache_level_deferral_is_independent_of_queue_tail(self):
        for mask in (0, 1, 2, 3):
            r = report(event(10,97,1,[1,2,0,10,30,mask,0,1,0,0]),
                       event(11,40,12,[0,1,0,11,2],18),
                       event(12,40,12,[1,2,0,12,2],11),
                       event(13,40,12,[2,3,0,13,2],2),
                       event(14,97,4,[1,2,0,10,30,mask,0,3,14,1,0]))
            w = r['absolute_waits'][0]
            self.assertEqual(w['candidate_generations'], [1,2,3])
            self.assertEqual(w['deferred_queue_tail'], bool(mask & 1))
            self.assertEqual(w['deferred_player_cache_level'], bool(mask & 2))
            self.assertEqual(w['wake_eligible_reasons'],
                             sorted([2] + ([] if mask & 1 else [11]) +
                                    ([] if mask & 2 else [18])))

    def test_exact_callback_wait_deferral_preserves_feedback_and_generation_coverage(self):
        r = report(event(10,97,1,[1,2,0,10,30,1,0,1,0,0,47,90]),
                   event(11,40,12,[0,1,47,11,2],5),
                   event(12,40,12,[1,2,7,12,2],11),
                   event(13,40,12,[2,3,90,13,2],9),
                   event(14,97,4,[1,2,0,10,30,1,0,3,14,1,0]))
        w = r["absolute_waits"][0]
        self.assertEqual(w["candidate_generations"], [1,2,3])
        self.assertEqual(w["wake_eligible_reasons"], [9])
        self.assertEqual(w["deferred_callback_generation"], 1)
        self.assertEqual(w["callback_feedback_identity"], 90)
        self.assertTrue(w["generation_range_complete"])

    def test_prospective_callback_admission_requires_actual_completion_probe_result(self):
        arm = event(10,97,1,[1,2,0,10,30,1,0,1,0,0,47,90])
        callback = event(11,40,12,[0,1,47,11,2],5)
        feedback = event(13,40,12,[1,2,90,13,2],9)
        for outcome in (1, 2, 3):
            r = report(arm, callback, feedback,
                       event(14,97,4,[1,2,0,10,30,1,0,2,14,1,0,outcome]))
            w = r["absolute_waits"][0]
            self.assertEqual(w["prospective_callback_identity"], 47)
            self.assertEqual(w["callback_continuation"], outcome)
            self.assertEqual(w["wake_eligible_reasons"], [9] if outcome == 3 else [5,9])
            self.assertEqual(w["deferred_callback_generation"], 1 if outcome == 3 else None)

    def test_feedback_continuation_requires_exact_completed_dispatch_and_keeps_later_feedback(self):
        callback = event(11,40,12,[0,1,47,11,2],5)
        feedback = event(12,40,12,[1,2,90,12,2],9)
        admit = event(13,83,1,[1,2,0,2,1 << 9,55])
        complete = event(14,83,4,[1,2,0,2,1 << 9,55])
        wait = event(15,97,1,[1,2,0,15,30,5,0,1,0,0,47,2])
        later = event(16,40,12,[2,3,91,16,2],9)
        end = event(17,97,4,[1,2,0,15,30,5,0,3,17,1,0,3])
        for completed in (False, True):
            r = report(callback, feedback, admit, *([complete] if completed else []), wait, later, end)
            w = r["absolute_waits"][0]
            self.assertEqual(w["candidate_generations"], [1,2,3])
            self.assertEqual(w["reconciled_feedback_generation"], 2 if completed else None)
            self.assertEqual(w["wake_eligible_generations"], [3] if completed else [2,3])
            self.assertEqual(w["callback_feedback_identity"], 0)

    def test_video_admission_continuation_requires_three_consumers_and_keeps_later_wake(self):
        admission = event(11,40,12,[0,1,6,11,2],10)
        masks = [1 << 10, (1 << 10) | (1 << 11), (1 << 10) | (1 << 16)]
        for missing in (None, 0, 1, 2):
            dispatched = []
            for i, mask in enumerate(masks):
                dispatched.append(event(12+i*2,83,1,[1,2,0,1,mask,55+i]))
                if i != missing:
                    dispatched.append(event(13+i*2,83,4,[1,2,0,1,mask,55+i]))
            wait = event(20,97,1,[1,2,0,20,30,8,0,1,0,0,0,1])
            later = event(21,40,12,[1,2,7,21,2],10)
            end = event(22,97,4,[1,2,0,20,30,8,0,2,22,1,0,1])
            w = report(admission, *dispatched, wait, later, end)["absolute_waits"][0]
            self.assertEqual(w["candidate_generations"], [1,2])
            self.assertEqual(w["reconciled_video_admission_generation"], 1 if missing is None else None)
            self.assertEqual(w["wake_eligible_generations"], [2] if missing is None else [1,2])
            self.assertEqual(w["callback_feedback_identity"], 0)

    def test_exact_callback_wait_does_not_exclude_foreign_repeated_or_incomplete_evidence(self):
        arm = event(10,97,1,[1,2,0,10,30,0,0,1,0,0,47,90])
        for notifications, after in (([event(11,40,12,[0,1,48,11,2],5)],1),
                ([event(11,40,12,[0,1,48,11,2],5),event(12,40,12,[1,2,47,12,2],5)],2),
                ([event(12,40,12,[1,2,47,12,2],5)],2)):
            r = report(arm, *notifications, event(14,97,4,[1,2,0,10,30,0,0,after,14,1,0]))
            w = r["absolute_waits"][0]
            self.assertIsNone(w["deferred_callback_generation"])
            self.assertEqual(w["wake_eligible_reasons"], [5])

    def test_native_wait_policy_preserves_legacy_unknown_and_outer_bounds(self):
        r = report(event(10,84,12,[1,0,30],0),
                   event(11,84,12,[2,0,31],0x8000 | 11),
                   event(12,84,12,[3,0,32],6))
        by_id = {o['iteration']:o for o in r['owner_iterations']}
        self.assertEqual(by_id[1]['native_wait_base_reason'], 'unknown')
        self.assertIsNone(by_id[1]['native_wait_base_is_final_bound'])
        self.assertEqual(by_id[2]['native_wait_base_reason'], 'retry_selection')
        self.assertTrue(by_id[2]['native_wait_base_is_final_bound'])
        self.assertEqual(by_id[3]['native_wait_base_reason'], 'producer_idle')
        self.assertFalse(by_id[3]['native_wait_base_is_final_bound'])

    def test_slot_residence_and_generation_qualified_ticket(self):
        r = report(event(10,82,13,[1,0,0,2,5]),
                   event(11,96,4,[1,1,2,3,0,4,2,3,1,0,7,8]),
                   event(12,96,4,[1,1,2,3,0,4,3,4,0,0,7,8]),
                   event(13,82,14,[1,0,0,2,9]),
                   event(20,96,4,[0,1,2,3,0,5,2,3,1,0,7,9]))
        self.assertEqual(r['classifications'],{'progress_witnessed':1})
        self.assertEqual(len(r['frames']),2)
        f = next(f for f in r['frames'] if f['identity'][-1]==4)
        self.assertEqual(f['slot_residence_ns'],[{'state':3,'duration_ns':1}])
        self.assertEqual(f['iterations'],[1])

    def test_partial_capture_stays_unknown(self):
        r=report(event(10,82,14,[1,0,0,2,5,1]),
                 event(11,97,1,[1,2,0,11,30]),overwritten=1)
        self.assertEqual(r['classifications'],{'unknown':1})
        self.assertFalse(r['complete_retention'])
        self.assertEqual(r['coverage']['unpaired_absolute_waits'],1)

    def test_distinct_signal_and_unobserved_generations(self):
        r=report(event(10,40,12,[0,1,0,10,2],12),
                 event(11,40,12,[0,1,0,11,3],12),
                 event(12,83,1,[1,2,0,1,1<<12,9]),
                 event(13,83,4,[1,2,0,1,1<<12,9]))
        self.assertEqual(r['unknown_notification_service'],1)
        self.assertEqual(r['notifications'][1]['dispatches'],[])

    def test_subtitle_and_gui_overlap_not_progress_proof(self):
        r=report(event(10,82,13,[1,0,0,2,5]),
                 event(11,98,4,[1,1,2,3,0,4],1),
                 event(12,25,12,[8,1,0,1,0,2,3,4]),
                 event(13,82,14,[1,0,0,2,9]))
        self.assertEqual(len(r['subtitle_events']),1)
        self.assertEqual(len(r['gui_publications']),1)
        self.assertEqual(r['classifications'],{'no_progress_witnessed':1})


    def test_gpu_command_stage_exact_registration(self):
        token = [7, 8, 0, 0, 9, 10, 11]
        other = [7, 8, 0, 0, 99, 10, 11]
        r = report(event(1,99,3,[1,42]+token+[5,6],6),
                   event(2,99,3,[1,43]+other+[5,6],8),
                   event(3,85,4,[0,50]+token),
                   event(4,40,12,[0,1,10,4,2,0,50],3),
                   event(5,82,13,[2,1,0,2,5]),
                   event(6,99,4,[2,42]+token+[5,6],6),
                   event(7,102,4,[2,0]+token+[5,6],1),
                   event(8,82,14,[2,1,0,2,10]))
        self.assertEqual(r['notifications'][0]['gpu_command_stage'], 6)
        self.assertEqual(r['gpu_notification_stages'], {'6': 1})
        self.assertEqual(r['owner_iterations'][-1]['progress'], ['command_slot_reconciled'])

    def test_retirement_attempt_distinct_from_slot_release(self):
        r = report(event(1,82,13,[1,0,0,2,5]),
                   event(2,100,4,[1,1],0),
                   event(3,101,4,[1,1,2,3,0,4,2,3,7,8],2),
                   event(4,100,4,[1,1,2,4,1,2],2),
                   event(5,82,14,[1,0,0,2,10]))
        self.assertEqual(r['retirement_service_outcomes'], {0: 1, 2: 1})
        self.assertEqual(r['retirement_services'][1]['lock_hold_ns'], 2)
        self.assertEqual(r['classifications'], {'no_progress_witnessed': 1})

    def test_deadline_terminal_consumes_exact_arm(self):
        r = report(event(1,90,1,[1,10,3,4]),
                   event(2,90,7,[1,10,3,4]),
                   event(3,90,1,[1,20,3,4]),
                   event(4,90,8,[1,10,3,4]),
                   event(5,90,2,[1,20,3,4]),
                   event(6,90,1,[1,20,3,4]))
        self.assertEqual(r['deadline_terminal_without_matching_arm'], 1)
        self.assertEqual(r['deadline_unsettled_at_end'], 1)
        self.assertFalse(r['deadlines'][-1]['repeated_same_deadline'])


    def test_subtitle_exact_publication_to_native_feedback(self):
        r = report(event(10,103,4,[1,7,0,9,11,13,15,17,0,19],1),
                   event(11,313,12,[1,2,3,4,5,6,7,13,7,0,9,11],component=13),
                   event(12,103,3,[0,1,0,2,3,4,21,7,0,9,11,13],1,component=22),
                   event(20,0,4,[21,0,0,18,0,0,0,1,1,1,1,1],component=6))
        self.assertEqual(r['subtitle_composition_admissions'][0]['stamp'], [17,0])
        receipt = r['subtitle_native_receipts'][0]
        self.assertEqual(receipt['stamp'], [17,0])
        self.assertEqual(receipt['publication_to_present_ns'], 8)
        self.assertEqual(r['subtitle_receipt_coverage']['feedback_matches'], 1)

    def test_subtitle_generation_mismatch_and_clock_mismatch(self):
        r = report(event(10,103,4,[1,7,0,9,11,13,15,17,1,19],1),
                   event(11,103,3,[0,1,0,2,3,4,21,7,0,10,11,13],1,component=22),
                   event(12,104,3,[0,1,0,2,3,4,22,7,0,9,11,13],1,component=22),
                   event(20,0,4,[22,0,0,18,0,0,0,2,1,1,1,1],component=6))
        a,b = r['subtitle_native_receipts']
        self.assertFalse(a['publication_match'])
        self.assertTrue(b['publication_match'])
        self.assertIsNone(b['publication_to_present_ns'])

    def test_subtitle_ambiguous_feedback_and_publication_stay_unknown(self):
        r = report(event(10,103,4,[1,7,0,9,11,13,15,17,1],1),
                   event(11,103,4,[1,7,0,9,11,13,15,18,1],1),
                   event(12,103,3,[0,1,0,2,3,4,21,7,0,9,11,13],1,component=22),
                   event(13,103,3,[0,1,0,2,3,4,21,7,0,9,11,13],1,component=22),
                   event(20,0,4,[21,0,0,18,0,0,0,1,1,1,1,1],component=6))
        self.assertTrue(all(not a['publication_match'] and a['feedback'] is None
                            for a in r['subtitle_native_receipts']))


if __name__ == '__main__':
    unittest.main()
