#!/usr/bin/env python3
"""Versioned, source-label-independent signatures for qualified operations.

The allowlist is intentionally strict: source names, decoder names, frame IDs,
runtime generations and other observations belong in associated evidence, not
in the operation identity.
"""

from __future__ import annotations

import hashlib
import json
from typing import Any


SCHEMA_VERSION = 1

_ENUMS = {
    "color_operation": {
        "DIRECT", "STATIC_COLOR_TRANSFORM", "HDR_TO_SDR", "HDR_TO_PQ",
        "HLG_TO_SDR", "HLG_TO_PQ", "DOLBY_VISION_RESHAPE",
        "PROFILE7_FEL_RECONSTRUCTION", "NATIVE_OUTPUT", "FIELD_REALIZATION",
    },
    "dynamic_metadata": {"NONE", "PROCESS", "RETAIN_ONLY", "NATIVE_OUTPUT"},
    "reshape": {"NONE", "REQUIRED", "OPTIONAL_APPLY", "OPTIONAL_SKIP"},
    "fallback": {"NONE", "STATIC_HDR10", "COMPATIBLE_DV_BASE", "HDR10_BASE", "HLG_BASE"},
    "reconstruction": {"NONE", "PROFILE7_MEL", "PROFILE7_FEL", "COMPATIBLE_BASE"},
    "rpu_binding": {"NONE", "EXACT_PRIMARY_PICTURE"},
    "primary_layout": {
        "FQ_VALIDATED_SOURCE", "HDR10_COMPATIBLE_P010", "BL_PLUS_EL_QUALIFIED",
        "INTERLACED_SOURCE", "NATIVE_SURFACE",
    },
    "secondary_layout": {"NONE", "FQ_VALIDATED_EL", "OPTIONAL_FQ_VALIDATED_EL"},
    "packing": {"FQ_VALIDATED_IMPORT", "MSB_ALIGNED_10_IN_16", "NATIVE_SURFACE"},
    "scan": {"PROGRESSIVE", "INTERLACED", "ANY_SUPPORTED"},
    "deinterlace": {"NONE", "BLEND", "BOB", "BACKEND_SELECTED"},
    "cadence": {"SOURCE_PICTURE_RATE", "FIELD_RATE", "BACKEND_SELECTED", "UNKNOWN"},
    "output_encoding": {"SDR_BT709", "PQ_BT2020", "HLG_BT2020", "NATIVE_DOLBY_VISION",
                        "SOURCE_PRESERVED"},
    "envelope_rule": {
        "SDR_POLICY_ENVELOPE", "PQ_POLICY_ENVELOPE", "HLG_POLICY_ENVELOPE",
        "NATIVE_OUTPUT_NO_INTERMEDIATE", "SOURCE_ENVELOPE_PRESERVED",
    },
}

_CAPABILITIES = {
    "LIBPLACEBO_COLOR_PROCESSOR", "DOLBY_VISION_RPU_RESHAPE",
    "PROFILE7_RESIDUAL_RECONSTRUCTION", "PQ_OUTPUT", "HLG_OUTPUT",
    "NATIVE_DOLBY_VISION_OUTPUT", "HDR10_PLUS_PROCESSING", "FIELD_BLEND", "FIELD_BOB",
}
_TOP_LEVEL = {
    "schema_version", "processing", "contributors", "representation", "field",
    "output", "required_capabilities",
}
_SECTION_KEYS = {
    "processing": {"color_operation", "dynamic_metadata", "reshape", "fallback", "reconstruction"},
    "contributors": {"rpu_binding", "topology"},
    "representation": {"primary_layout", "secondary_layout", "packing"},
    "field": {"scan", "deinterlace", "field_pair_required", "field_timestamps_required", "cadence"},
    "output": {"encoding", "envelope_rule"},
}


class OperationDescriptorError(ValueError):
    """Raised when an operation descriptor is incomplete or ambiguous."""


def _exact_keys(value: Any, keys: set[str], path: str) -> dict[str, Any]:
    if not isinstance(value, dict):
        raise OperationDescriptorError(f"{path}: expected object")
    actual = set(value)
    if actual != keys:
        missing = sorted(keys - actual)
        extra = sorted(actual - keys)
        raise OperationDescriptorError(f"{path}: missing={missing} extra={extra}")
    return value


def validate_descriptor(descriptor: dict[str, Any]) -> dict[str, Any]:
    """Validate and return a canonical descriptor with stable list ordering."""
    root = _exact_keys(descriptor, _TOP_LEVEL, "descriptor")
    if type(root["schema_version"]) is not int or root["schema_version"] != SCHEMA_VERSION:
        raise OperationDescriptorError("descriptor.schema_version: unsupported version")

    result: dict[str, Any] = {"schema_version": SCHEMA_VERSION}
    for section, keys in _SECTION_KEYS.items():
        obj = _exact_keys(root[section], keys, f"descriptor.{section}")
        normalized = dict(obj)
        for key, allowed in _ENUMS.items():
            if key in obj and (not isinstance(obj[key], str) or obj[key] not in allowed):
                raise OperationDescriptorError(f"descriptor.{section}.{key}: unsupported value")
        if section == "field":
            for key in ("field_pair_required", "field_timestamps_required"):
                if type(obj[key]) is not bool:
                    raise OperationDescriptorError(f"descriptor.field.{key}: expected boolean")
            if obj["field_timestamps_required"] and not obj["field_pair_required"]:
                raise OperationDescriptorError("descriptor.field: timestamps require a field pair")
        if section == "contributors":
            topology = obj["topology"]
            if not isinstance(topology, list) or any(
                not isinstance(item, str) or item not in {
                    "PRIMARY_REQUIRED", "BL_REQUIRED", "EL_REQUIRED", "EL_OPTIONAL",
                    "RPU_REQUIRED"
                }
                for item in topology
            ):
                raise OperationDescriptorError("descriptor.contributors.topology: invalid topology")
            if len(topology) != len(set(topology)):
                raise OperationDescriptorError("descriptor.contributors.topology: duplicate role")
            normalized["topology"] = sorted(topology)
            if "RPU_REQUIRED" in topology and obj["rpu_binding"] != "EXACT_PRIMARY_PICTURE":
                raise OperationDescriptorError("descriptor.contributors: required RPU must bind exact primary")
            if "RPU_REQUIRED" not in topology and obj["rpu_binding"] != "NONE":
                raise OperationDescriptorError("descriptor.contributors: unrequired RPU binding")
            if "EL_REQUIRED" in topology and "EL_OPTIONAL" in topology:
                raise OperationDescriptorError("descriptor.contributors: EL cannot be both required and optional")
        result[section] = normalized

    capabilities = root["required_capabilities"]
    if not isinstance(capabilities, list) or any(
        not isinstance(item, str) or item not in _CAPABILITIES for item in capabilities
    ):
        raise OperationDescriptorError("descriptor.required_capabilities: unsupported capability")
    if len(capabilities) != len(set(capabilities)):
        raise OperationDescriptorError("descriptor.required_capabilities: duplicates")
    result["required_capabilities"] = sorted(capabilities)

    processing = result["processing"]
    topology = result["contributors"]["topology"]
    if processing["reconstruction"] == "PROFILE7_FEL":
        required = {"BL_REQUIRED", "EL_REQUIRED", "RPU_REQUIRED"}
        if not required.issubset(topology) or "PROFILE7_RESIDUAL_RECONSTRUCTION" not in capabilities:
            raise OperationDescriptorError("descriptor: FEL requires BL, EL, exact RPU and residual capability")
    if processing["reconstruction"] == "PROFILE7_MEL":
        required = {"BL_REQUIRED", "RPU_REQUIRED"}
        if (not required.issubset(topology) or "EL_REQUIRED" in topology or
                result["contributors"]["rpu_binding"] != "EXACT_PRIMARY_PICTURE" or
                "PROFILE7_RESIDUAL_RECONSTRUCTION" in capabilities):
            raise OperationDescriptorError("descriptor: MEL requires BL and exact RPU without residual execution")
    if processing["reconstruction"] == "COMPATIBLE_BASE" and "EL_REQUIRED" in topology:
        raise OperationDescriptorError("descriptor: compatible base cannot require EL reconstruction")
    if processing["reconstruction"] == "COMPATIBLE_BASE" and "RPU_REQUIRED" in topology:
        raise OperationDescriptorError("descriptor: compatible base cannot require RPU processing")
    if result["field"]["scan"] == "PROGRESSIVE" and (
        result["field"]["field_pair_required"] or result["field"]["field_timestamps_required"]
    ):
        raise OperationDescriptorError("descriptor.field: progressive operation cannot require field payload")
    field = result["field"]
    if field["scan"] == "INTERLACED" and field["deinterlace"] != "NONE" and \
            not field["field_pair_required"]:
        raise OperationDescriptorError("descriptor.field: interlaced realization requires an exact pair")
    if field["deinterlace"] == "BOB" and (
        not field["field_timestamps_required"] or "FIELD_BOB" not in capabilities
    ):
        raise OperationDescriptorError("descriptor.field: bob requires field timestamps and FIELD_BOB capability")
    if field["deinterlace"] == "BLEND" and "FIELD_BLEND" not in capabilities:
        raise OperationDescriptorError("descriptor.field: blend requires FIELD_BLEND capability")
    return result


def operation_signature(descriptor: dict[str, Any]) -> str:
    """Return a `fqop-v1:` SHA-256 over operation requirements only."""
    canonical = json.dumps(validate_descriptor(descriptor), sort_keys=True,
                           separators=(",", ":"), ensure_ascii=True)
    return "fqop-v1:" + hashlib.sha256(canonical.encode("utf-8")).hexdigest()


def associate_evidence(descriptor: dict[str, Any], evidence: dict[str, Any]) -> dict[str, Any]:
    """Keep identities and provenance adjacent to, but outside, the signature."""
    if not isinstance(evidence, dict):
        raise OperationDescriptorError("associated_evidence: expected object")
    return {"operation_signature": operation_signature(descriptor),
            "associated_evidence": evidence}
