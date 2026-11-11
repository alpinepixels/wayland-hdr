#!/usr/bin/env python3
"""Build a deterministic offline operation-by-backend qualification matrix.

This tool only summarizes supplied source, regression, execution, presentation
and visual evidence. It makes no runtime admission decision and never promotes
one evidence level into another.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
from typing import Any

from operation_signature import operation_signature, validate_descriptor


CATALOG_SCHEMA_VERSION = 1
MATRIX_SCHEMA_VERSION = 1
BACKEND_IDS = {
    "standalone-libplacebo-opengl+vaapi",
    "standalone-libplacebo-opengl+software",
    "vulkan+vulkan-video",
    "vulkan+vaapi",
    "vulkan+software",
}
LEVELS = ("SOURCE", "REGRESSION", "EXECUTION", "PRESENTATION", "VISUAL")
EVIDENCE_KEYS = {
    "schema_version", "operation_id", "operation_signature", "backend_id", "level", "reference", "test_id",
    "result", "source_identity", "decoder_epoch", "runtime_owner", "renderer_generation",
    "target_generation", "work_ticket", "output_target_identity", "output_submission",
    "execution_result", "feedback_id", "surface_generation", "presentation_result",
    "observation_reference", "method",
}


class MatrixInputError(ValueError):
    """Raised when catalog or evidence cannot support an honest matrix."""


def _source_identity_is_exact(value: Any) -> bool:
    return (isinstance(value, dict) and
            set(value) == {"epoch", "sequence", "timeline_generation"} and
            all(type(value[key]) is int and value[key] > 0 for key in value))


def _positive_integer(value: Any) -> bool:
    return type(value) is int and value > 0


def _nonempty_identity(value: Any) -> bool:
    return _positive_integer(value) or (isinstance(value, str) and bool(value.strip()))


def _has_exact_video_output_lineage(record: dict[str, Any]) -> bool:
    numeric = ("decoder_epoch", "runtime_owner", "renderer_generation", "target_generation",
               "work_ticket", "surface_generation")
    return (_source_identity_is_exact(record.get("source_identity")) and
            all(_positive_integer(record.get(key)) for key in numeric) and
            _nonempty_identity(record.get("output_target_identity")) and
            _nonempty_identity(record.get("output_submission")) and
            _nonempty_identity(record.get("feedback_id")) and
            record.get("presentation_result") == "PRESENTED")


def validate_evidence(record: dict[str, Any], operations: dict[str, dict[str, Any]],
                      backend_ids: set[str]) -> dict[str, Any]:
    if not isinstance(record, dict) or set(record) - EVIDENCE_KEYS:
        raise MatrixInputError("evidence: expected an object with known fields")
    if type(record.get("schema_version")) is not int or record.get("schema_version") != 1:
        raise MatrixInputError("evidence.schema_version: unsupported version")
    if not isinstance(record.get("operation_id"), str) or record.get("operation_id") not in operations:
        raise MatrixInputError("evidence.operation_id: unknown operation")
    if record.get("operation_signature") != operations[record["operation_id"]]["signature"]:
        raise MatrixInputError("evidence.operation_signature: does not match the current catalog operation")
    if not isinstance(record.get("backend_id"), str):
        raise MatrixInputError("evidence.backend_id: expected string")
    if record.get("backend_id") not in backend_ids:
        if record.get("backend_id") != "shared-contract":
            raise MatrixInputError("evidence.backend_id: unknown backend")
    level = record.get("level")
    if level not in LEVELS:
        raise MatrixInputError("evidence.level: unknown level")
    if not isinstance(record.get("reference"), str) or not record["reference"].strip():
        raise MatrixInputError("evidence.reference: required")

    if level == "SOURCE":
        return record
    if level == "REGRESSION":
        if not record.get("test_id") or record.get("result") != "PASS":
            raise MatrixInputError("REGRESSION evidence requires test_id and result=PASS")
        return record
    if record.get("backend_id") == "shared-contract":
        raise MatrixInputError("shared-contract evidence cannot claim runtime execution or presentation")
    if level == "EXECUTION":
        numeric = ("decoder_epoch", "runtime_owner", "renderer_generation", "target_generation",
                   "work_ticket")
        if (not _source_identity_is_exact(record.get("source_identity")) or
                any(not _positive_integer(record.get(key)) for key in numeric) or
                not _nonempty_identity(record.get("output_target_identity")) or
                record.get("execution_result") != "COMPLETED"):
            raise MatrixInputError("EXECUTION evidence requires exact source, runtime, ticket and target identities")
        return record
    if level == "PRESENTATION":
        if not _has_exact_video_output_lineage(record):
            raise MatrixInputError(
                "PRESENTATION evidence requires exact source, decoder, owner, renderer, work-ticket, "
                "target, submission, surface and matching PRESENTED identities")
        return record
    if (not isinstance(record.get("observation_reference"), str) or
            not record["observation_reference"].strip() or
            not isinstance(record.get("method"), str) or not record["method"].strip() or
            not _has_exact_video_output_lineage(record)):
        raise MatrixInputError(
            "VISUAL evidence requires an observation and the exact source-to-PRESENTED output lineage")
    return record


def validate_catalog(catalog: dict[str, Any]) -> tuple[dict[str, dict[str, Any]], list[dict[str, Any]], list[dict[str, Any]]]:
    if not isinstance(catalog, dict) or set(catalog) != {
        "schema_version", "backends", "operations", "source_families"
    }:
        raise MatrixInputError("catalog: invalid top-level schema")
    if type(catalog["schema_version"]) is not int or catalog["schema_version"] != CATALOG_SCHEMA_VERSION:
        raise MatrixInputError("catalog.schema_version: unsupported version")
    backends = catalog["backends"]
    if not isinstance(backends, list) or any(not isinstance(b, dict) for b in backends) or \
            {b.get("id") for b in backends} != BACKEND_IDS:
        raise MatrixInputError("catalog.backends: must contain the five defined combinations")
    if any(set(b) != {"id", "renderer", "decoder"} for b in backends):
        raise MatrixInputError("catalog.backends: malformed entry")
    operations: dict[str, dict[str, Any]] = {}
    if not isinstance(catalog["operations"], list):
        raise MatrixInputError("catalog.operations: expected list")
    for operation in catalog["operations"]:
        if not isinstance(operation, dict) or set(operation) != {
            "id", "label", "descriptor", "source_references", "backend_assessment"
        }:
            raise MatrixInputError("catalog.operations: malformed entry")
        operation_id = operation["id"]
        if not isinstance(operation_id, str) or operation_id in operations:
            raise MatrixInputError("catalog.operations: duplicate or invalid id")
        operation["descriptor"] = validate_descriptor(operation["descriptor"])
        operation["signature"] = operation_signature(operation["descriptor"])
        if not operation["source_references"] or not all(
            isinstance(ref, str) and ref.strip() for ref in operation["source_references"]
        ):
            raise MatrixInputError(f"operation {operation_id}: source references required")
        assessments = operation["backend_assessment"]
        if not isinstance(assessments, dict) or set(assessments) != BACKEND_IDS:
            raise MatrixInputError(f"operation {operation_id}: backend assessment set incomplete")
        for assessment in assessments.values():
            if set(assessment) != {"status", "references", "limitation"} or not isinstance(
                assessment["references"], list
            ):
                raise MatrixInputError(f"operation {operation_id}: malformed backend assessment")
            if assessment["status"] not in {
                "SOURCE_ROUTE_PRESENT_NOT_QUALIFIED",
                "SOURCE_PATH_PRESENT_NOT_QUALIFIED",
                "CONDITIONAL_ON_RENDERER_CAPABILITY_NOT_QUALIFIED",
                "BLOCKED_IN_VULKAN_R1", "NOT_ASSESSED", "NOT_MODELED"
            }:
                raise MatrixInputError(f"operation {operation_id}: unknown implementation status")
        operations[operation_id] = operation
    families = catalog["source_families"]
    if not isinstance(families, list):
        raise MatrixInputError("catalog.source_families: expected list")
    family_ids: set[str] = set()
    for family in families:
        if set(family) != {"id", "status", "operation_ids", "source_references", "playback_observations"}:
            raise MatrixInputError("catalog.source_families: malformed entry")
        if family["id"] in family_ids:
            raise MatrixInputError("catalog.source_families: duplicate id")
        family_ids.add(family["id"])
        if (not isinstance(family["operation_ids"], list) or
                not isinstance(family["source_references"], list) or
                not isinstance(family["playback_observations"], list)):
            raise MatrixInputError(f"family {family['id']}: malformed list field")
        if any(op not in operations for op in family["operation_ids"]):
            raise MatrixInputError(f"family {family['id']}: unknown operation")
        if family["status"] not in {"IMPLEMENTED", "PARTIALLY_IMPLEMENTED", "NOT_MODELED", "UNKNOWN"}:
            raise MatrixInputError(f"family {family['id']}: invalid status")
        if family["status"] == "NOT_MODELED" and family["operation_ids"]:
            raise MatrixInputError(f"family {family['id']}: unmodeled family cannot map operations")
    return operations, backends, families


def build_matrix(catalog: dict[str, Any], evidence: list[dict[str, Any]]) -> dict[str, Any]:
    operations, backends, families = validate_catalog(catalog)
    backend_ids = {backend["id"] for backend in backends} | {"shared-contract"}
    checked = [validate_evidence(item, operations, backend_ids) for item in evidence]
    family_by_operation: dict[str, list[dict[str, Any]]] = {key: [] for key in operations}
    for family in families:
        for operation_id in family["operation_ids"]:
            family_by_operation[operation_id].append(family)

    rows = []
    for operation_id in sorted(operations):
        operation = operations[operation_id]
        cells = {}
        for backend in sorted(backends, key=lambda item: item["id"]):
            backend_id = backend["id"]
            matching = [item for item in checked if item["operation_id"] == operation_id and
                        item["backend_id"] == backend_id]
            level_data = {}
            for level in LEVELS:
                selected = sorted(
                    (item for item in matching if item["level"] == level),
                    key=lambda item: json.dumps(item, sort_keys=True, separators=(",", ":")),
                )
                level_data[level] = {
                    "status": "ESTABLISHED" if selected else "NOT_ESTABLISHED",
                    "references": sorted({item["reference"] for item in selected}),
                    "records": selected,
                }
            assessment = operation["backend_assessment"][backend_id]
            cells[backend_id] = {
                "implementation_status": assessment["status"],
                "implementation_references": assessment["references"],
                "limitation": assessment["limitation"],
                "evidence_levels": level_data,
            }
        rows.append({
            "operation_id": operation_id,
            "label": operation["label"],
            "signature": operation["signature"],
            "descriptor": operation["descriptor"],
            "source_families": sorted(family["id"] for family in family_by_operation[operation_id]),
            "source_references": operation["source_references"],
            "shared_contract_evidence": {
                level: sorted(
                    (item for item in checked if item["operation_id"] == operation_id and
                     item["backend_id"] == "shared-contract" and item["level"] == level),
                    key=lambda item: json.dumps(item, sort_keys=True, separators=(",", ":")),
                )
                for level in ("SOURCE", "REGRESSION")
            },
            "backends": cells,
        })
    return {
        "schema_version": MATRIX_SCHEMA_VERSION,
        "evidence_policy": "Evidence levels are independent; no level is inferred from another.",
        "backends": sorted(backends, key=lambda item: item["id"]),
        "source_families": sorted(families, key=lambda item: item["id"]),
        "operations": rows,
    }


def markdown_matrix(matrix: dict[str, Any]) -> str:
    backends = [item["id"] for item in matrix["backends"]]
    header = "| Operation / representation | Signature | " + " | ".join(backends) + " |"
    separator = "|---|---|" + "|".join("---" for _ in backends) + "|"
    lines = ["# Stage 11 operation and backend evidence matrix", "",
             "Generated offline from the versioned operation catalog and supplied evidence.",
             "Evidence levels are independent. `NOT_ESTABLISHED` is not a pass or a failure.",
             "Playback observations are listed by source family and do not establish pixel correctness.", "",
             header, separator]
    for row in matrix["operations"]:
        cells = []
        for backend in backends:
            cell = row["backends"][backend]
            levels = ",".join(f"{level}={cell['evidence_levels'][level]['status']}"
                              for level in LEVELS)
            cells.append(f"{cell['implementation_status']}<br>{levels}")
        rep = row["descriptor"]["representation"]
        rep_text = ", ".join(f"{key}={value}" for key, value in rep.items())
        lines.append(f"| {row['operation_id']} — {rep_text} | `{row['signature']}` | " +
                     " | ".join(cells) + " |")
    lines += ["", "## Source-family observations", ""]
    for family in matrix["source_families"]:
        lines.append(f"- **{family['id']}** — {family['status']}; operations: " +
                     (", ".join(family["operation_ids"]) or "none") + ".")
        if family["playback_observations"]:
            for observation in family["playback_observations"]:
                lines.append(f"  - Operator-reported playback observation: {observation}")
        if family["source_references"]:
            lines.append("  - Source: " + "; ".join(family["source_references"]))
    lines.append("")
    return "\n".join(lines)


def _read_json(path: Path) -> Any:
    return json.loads(path.read_text(encoding="utf-8"))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("catalog", type=Path)
    parser.add_argument("--evidence", type=Path)
    parser.add_argument("--json-out", type=Path, required=True)
    parser.add_argument("--markdown-out", type=Path, required=True)
    args = parser.parse_args()
    try:
        catalog = _read_json(args.catalog)
        evidence = []
        if args.evidence:
            for line_number, line in enumerate(args.evidence.read_text(encoding="utf-8").splitlines(), 1):
                if line.strip():
                    try:
                        evidence.append(json.loads(line))
                    except json.JSONDecodeError as exc:
                        raise MatrixInputError(f"evidence line {line_number}: {exc}") from exc
        matrix = build_matrix(catalog, evidence)
    except (OSError, json.JSONDecodeError, MatrixInputError, ValueError) as exc:
        parser.error(str(exc))
    args.json_out.write_text(json.dumps(matrix, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    args.markdown_out.write_text(markdown_matrix(matrix), encoding="utf-8")
    print(f"operations={len(matrix['operations'])} source_families={len(matrix['source_families'])} "
          f"backends={len(matrix['backends'])} evidence_records={len(evidence)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
