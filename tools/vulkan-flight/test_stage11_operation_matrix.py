#!/usr/bin/env python3
import copy
import unittest

from stage11_operation_matrix import (BACKEND_IDS, MatrixInputError, build_matrix,
                                      validate_evidence)
from test_operation_signature import descriptor, operation_signature

FEL_SIGNATURE = operation_signature(descriptor())
FEL_OPERATIONS = {"FEL_REQUIRED": {"signature": FEL_SIGNATURE}}


def catalog():
    return {
        "schema_version": 1,
        "backends": [
            {"id": item, "renderer": item.split("+", 1)[0],
             "decoder": item.split("+", 1)[-1]}
            for item in sorted(BACKEND_IDS)
        ],
        "operations": [{
            "id": "FEL_REQUIRED",
            "label": "Profile 7 residual reconstruction",
            "descriptor": descriptor(),
            "source_references": ["VideoColorPolicy::CanExecuteProfile7Fel"],
            "backend_assessment": {
                backend: {"status": "NOT_ASSESSED", "references": [],
                          "limitation": "No backend-specific evidence supplied"}
                for backend in BACKEND_IDS
            },
        }],
        "source_families": [{
            "id": "DV7_FEL",
            "status": "IMPLEMENTED",
            "operation_ids": ["FEL_REQUIRED"],
            "source_references": ["VideoColorPolicy.cpp"],
            "playback_observations": ["operator reports playback; not pixel qualification"],
        }],
    }


class Stage11OperationMatrixTest(unittest.TestCase):
    def test_empty_evidence_stays_explicitly_unqualified(self):
        matrix = build_matrix(catalog(), [])
        row = matrix["operations"][0]
        for backend in BACKEND_IDS:
            levels = row["backends"][backend]["evidence_levels"]
            self.assertTrue(all(levels[level]["status"] == "NOT_ESTABLISHED"
                                for level in ("SOURCE", "REGRESSION", "EXECUTION",
                                              "PRESENTATION", "VISUAL")))
        self.assertIn("operator reports playback", matrix["source_families"][0]
                      ["playback_observations"][0])

    def test_execution_does_not_promote_to_presentation_or_visual(self):
        backend = sorted(BACKEND_IDS)[0]
        record = {
            "schema_version": 1, "operation_id": "FEL_REQUIRED", "backend_id": backend,
            "operation_signature": FEL_SIGNATURE,
            "level": "EXECUTION", "reference": "flight:source-bound-render",
            "source_identity": {"epoch": 2, "sequence": 10, "timeline_generation": 4},
            "decoder_epoch": 8, "runtime_owner": 5, "renderer_generation": 9,
            "target_generation": 12, "work_ticket": 31,
            "output_target_identity": "target-12", "execution_result": "COMPLETED",
        }
        matrix = build_matrix(catalog(), [record])
        levels = matrix["operations"][0]["backends"][backend]["evidence_levels"]
        self.assertEqual(levels["EXECUTION"]["status"], "ESTABLISHED")
        self.assertEqual(levels["PRESENTATION"]["status"], "NOT_ESTABLISHED")
        self.assertEqual(levels["VISUAL"]["status"], "NOT_ESTABLISHED")

    def test_presentation_requires_exact_presented_feedback(self):
        valid = {
            "schema_version": 1, "operation_id": "FEL_REQUIRED",
            "operation_signature": FEL_SIGNATURE,
            "backend_id": sorted(BACKEND_IDS)[0], "level": "PRESENTATION",
            "reference": "flight:presentation-record",
            "source_identity": {"epoch": 2, "sequence": 10, "timeline_generation": 4},
            "decoder_epoch": 8, "runtime_owner": 5, "renderer_generation": 9,
            "work_ticket": 31,
            "output_submission": 42, "feedback_id": 77, "output_target_identity": "target-12",
            "surface_generation": 3,
            "target_generation": 12, "presentation_result": "PRESENTED",
        }
        self.assertEqual(validate_evidence(valid, FEL_OPERATIONS, BACKEND_IDS), valid)
        invalid = copy.deepcopy(valid)
        invalid["presentation_result"] = "DISCARDED"
        with self.assertRaises(MatrixInputError):
            validate_evidence(invalid, FEL_OPERATIONS, BACKEND_IDS)
        invalid = copy.deepcopy(valid)
        invalid["feedback_id"] = 0
        with self.assertRaises(MatrixInputError):
            validate_evidence(invalid, FEL_OPERATIONS, BACKEND_IDS)
        invalid = copy.deepcopy(valid)
        del invalid["work_ticket"]
        with self.assertRaises(MatrixInputError):
            validate_evidence(invalid, FEL_OPERATIONS, BACKEND_IDS)

    def test_visual_requires_the_same_exact_presented_lineage(self):
        valid = {
            "schema_version": 1, "operation_id": "FEL_REQUIRED",
            "operation_signature": FEL_SIGNATURE,
            "backend_id": sorted(BACKEND_IDS)[0], "level": "VISUAL",
            "reference": "flight:visual-result",
            "source_identity": {"epoch": 2, "sequence": 10, "timeline_generation": 4},
            "decoder_epoch": 8, "runtime_owner": 5, "renderer_generation": 9,
            "work_ticket": 31, "target_generation": 12,
            "output_target_identity": "target-12", "output_submission": 42,
            "surface_generation": 3, "feedback_id": 77,
            "presentation_result": "PRESENTED",
            "observation_reference": "operator:flight-42-frame-77",
            "method": "direct display observation",
        }
        self.assertEqual(validate_evidence(valid, FEL_OPERATIONS, BACKEND_IDS), valid)
        invalid = copy.deepcopy(valid)
        invalid["presentation_result"] = "DISCARDED"
        with self.assertRaises(MatrixInputError):
            validate_evidence(invalid, FEL_OPERATIONS, BACKEND_IDS)

    def test_execution_requires_exact_identities(self):
        invalid = {
            "schema_version": 1, "operation_id": "FEL_REQUIRED",
            "operation_signature": FEL_SIGNATURE,
            "backend_id": sorted(BACKEND_IDS)[0], "level": "EXECUTION",
            "reference": "missing-ticket",
            "source_identity": {"epoch": 2, "sequence": 10, "timeline_generation": 4},
            "decoder_epoch": 8, "runtime_owner": 5, "renderer_generation": 9,
            "target_generation": 12, "output_target_identity": "target-12",
            "execution_result": "COMPLETED",
        }
        with self.assertRaises(MatrixInputError):
            validate_evidence(invalid, FEL_OPERATIONS, BACKEND_IDS)

    def test_visual_requires_an_explicit_observation(self):
        invalid = {
            "schema_version": 1, "operation_id": "FEL_REQUIRED",
            "operation_signature": FEL_SIGNATURE,
            "backend_id": sorted(BACKEND_IDS)[0], "level": "VISUAL",
            "reference": "event-nearby-in-time",
            "source_identity": {"epoch": 2, "sequence": 10, "timeline_generation": 4},
        }
        with self.assertRaises(MatrixInputError):
            validate_evidence(invalid, FEL_OPERATIONS, BACKEND_IDS)

    def test_unknown_identity_fields_do_not_get_silently_ignored(self):
        invalid = {
            "schema_version": 1, "operation_id": "FEL_REQUIRED",
            "operation_signature": FEL_SIGNATURE,
            "backend_id": "shared-contract", "level": "REGRESSION",
            "reference": "test-log", "test_id": "TestName", "result": "PASS",
            "runtime_generation": 9,
        }
        with self.assertRaises(MatrixInputError):
            validate_evidence(invalid, FEL_OPERATIONS, BACKEND_IDS)

    def test_evidence_cannot_attach_to_a_changed_operation_signature(self):
        record = {
            "schema_version": 1, "operation_id": "FEL_REQUIRED",
            "operation_signature": FEL_SIGNATURE, "backend_id": "shared-contract",
            "level": "SOURCE", "reference": "source-contract:fel",
        }
        changed = catalog()
        changed["operations"][0]["descriptor"]["representation"]["packing"] = (
            "MSB_ALIGNED_10_IN_16")
        with self.assertRaises(MatrixInputError):
            build_matrix(changed, [record])

    def test_unmodelled_family_cannot_claim_operation(self):
        invalid = catalog()
        invalid["source_families"][0]["status"] = "NOT_MODELED"
        with self.assertRaises(MatrixInputError):
            build_matrix(invalid, [])


if __name__ == "__main__":
    unittest.main()
