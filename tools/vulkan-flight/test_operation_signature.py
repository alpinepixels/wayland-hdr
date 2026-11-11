#!/usr/bin/env python3
import copy
import unittest

from operation_signature import (OperationDescriptorError, associate_evidence,
                                 operation_signature, validate_descriptor)


def descriptor():
    return {
        "schema_version": 1,
        "processing": {
            "color_operation": "PROFILE7_FEL_RECONSTRUCTION",
            "dynamic_metadata": "PROCESS",
            "reshape": "REQUIRED",
            "fallback": "NONE",
            "reconstruction": "PROFILE7_FEL",
        },
        "contributors": {
            "rpu_binding": "EXACT_PRIMARY_PICTURE",
            "topology": ["BL_REQUIRED", "EL_REQUIRED", "RPU_REQUIRED"],
        },
        "representation": {
            "primary_layout": "BL_PLUS_EL_QUALIFIED",
            "secondary_layout": "FQ_VALIDATED_EL",
            "packing": "FQ_VALIDATED_IMPORT",
        },
        "field": {
            "scan": "ANY_SUPPORTED",
            "deinterlace": "NONE",
            "field_pair_required": False,
            "field_timestamps_required": False,
            "cadence": "SOURCE_PICTURE_RATE",
        },
        "output": {"encoding": "PQ_BT2020", "envelope_rule": "PQ_POLICY_ENVELOPE"},
        "required_capabilities": ["LIBPLACEBO_COLOR_PROCESSOR",
                                  "DOLBY_VISION_RPU_RESHAPE",
                                  "PROFILE7_RESIDUAL_RECONSTRUCTION"],
    }


class OperationSignatureTest(unittest.TestCase):
    def test_source_labels_and_runtime_identities_are_associated_not_signed(self):
        operation = descriptor()
        first = associate_evidence(operation, {
            "source_family": "DV7_FEL", "source_identity": {"epoch": 1, "sequence": 2,
                                                               "timeline_generation": 3},
            "runtime_owner": 7,
        })
        second = associate_evidence(operation, {
            "source_family": "equivalent-labelled-source", "source_identity": {
                "epoch": 8, "sequence": 91, "timeline_generation": 2},
            "runtime_owner": 45,
        })
        self.assertEqual(first["operation_signature"], second["operation_signature"])
        self.assertNotEqual(first["associated_evidence"], second["associated_evidence"])

    def test_material_operation_requirements_change_signature(self):
        original = descriptor()
        signature = operation_signature(original)
        changes = (
            ("contributors", "topology", ["BL_REQUIRED", "RPU_REQUIRED"]),
            ("representation", "packing", "MSB_ALIGNED_10_IN_16"),
            ("field", "deinterlace", "BOB"),
            ("output", "encoding", "HLG_BT2020"),
        )
        for section, key, value in changes:
            with self.subTest(section=section, key=key):
                changed = copy.deepcopy(original)
                changed[section][key] = value
                if section == "contributors":
                    changed["processing"]["reconstruction"] = "PROFILE7_MEL"
                    changed["processing"]["color_operation"] = "DOLBY_VISION_RESHAPE"
                    changed["required_capabilities"].remove("PROFILE7_RESIDUAL_RECONSTRUCTION")
                elif section == "field":
                    changed["field"]["scan"] = "INTERLACED"
                    changed["field"]["field_pair_required"] = True
                    changed["field"]["field_timestamps_required"] = True
                    changed["field"]["cadence"] = "FIELD_RATE"
                    changed["required_capabilities"].append("FIELD_BOB")
                self.assertNotEqual(signature, operation_signature(changed))

    def test_capability_requirement_changes_signature(self):
        first = descriptor()
        second = copy.deepcopy(first)
        second["required_capabilities"].append("PQ_OUTPUT")
        self.assertNotEqual(operation_signature(first), operation_signature(second))

    def test_equivalent_role_order_has_stable_signature(self):
        first = descriptor()
        second = copy.deepcopy(first)
        second["contributors"]["topology"].reverse()
        self.assertEqual(operation_signature(first), operation_signature(second))

    def test_missing_or_unapproved_fields_fail_closed(self):
        incomplete = descriptor()
        del incomplete["output"]["envelope_rule"]
        with self.assertRaises(OperationDescriptorError):
            validate_descriptor(incomplete)
        labelled = descriptor()
        labelled["source_format_label"] = "DV7 FEL"
        with self.assertRaises(OperationDescriptorError):
            validate_descriptor(labelled)

    def test_fel_cannot_omit_exact_required_contributors(self):
        invalid = descriptor()
        invalid["contributors"]["topology"].remove("EL_REQUIRED")
        with self.assertRaises(OperationDescriptorError):
            validate_descriptor(invalid)


if __name__ == "__main__":
    unittest.main()
