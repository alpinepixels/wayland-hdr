#!/usr/bin/env python3
"""Parse FS8Q runtime qualification records and fail closed on contradictions."""

import argparse
import json
import re
import sys
from collections import defaultdict

PREFIX = "FS8Q "
REQUIRED = {"version", "event", "session", "sample", "stage", "outcome", "identity", "handle", "renderer_generation"}
STAGES = ["UNOBSERVED", "DECODER_CAPABLE", "DECODED", "IMPORTABLE", "RENDER_QUALIFIED", "RUNTIME_QUALIFIED", "OUTPUT_CHARACTERIZED"]

def parse(path):
    records = []
    errors = []
    with open(path, encoding="utf-8") as source:
        for number, line in enumerate(source, 1):
            if PREFIX not in line:
                continue
            payload = line[line.index(PREFIX) + len(PREFIX):].strip()
            fields = dict(token.split("=", 1) for token in payload.split() if "=" in token)
            missing = REQUIRED - fields.keys()
            if missing or fields.get("version") != "1" or fields.get("stage") not in STAGES:
                errors.append(f"line {number}: malformed FS8Q record (missing={sorted(missing)})")
                continue
            fields["line"] = number
            records.append(fields)

    grouped = defaultdict(list)
    for record in records:
        grouped[(record["session"], record["sample"])].append(record)

    for key, entries in grouped.items():
        renderer_generations = [int(x["renderer_generation"]) for x in entries if x["renderer_generation"].isdigit()]
        if renderer_generations != sorted(renderer_generations):
            errors.append(f"{key}: renderer generation regressed after replacement")
        by_lifetime = defaultdict(list)
        for record in entries:
            by_lifetime[(record["identity"], record["handle"], record["renderer_generation"])].append(record)
        for lifetime, same in by_lifetime.items():
            importers = {x.get("imported_kind") for x in same if "imported_kind" in x}
            if len(importers) > 1:
                errors.append(f"{key}: importer changed without a new lifetime {lifetime}")
            layouts = {(x.get("imported_layout"), x.get("imported_size"), x.get("imported_depth"), x.get("imported_planes")) for x in same if "imported_layout" in x}
            if len(layouts) > 1:
                errors.append(f"{key}: incompatible imported layouts in lifetime {lifetime}")
            if any(x.get("outcome") == "FAIL" and x.get("failure", "").startswith("import") for x in same) and any("imported_kind" in x and x.get("stage") != "UNOBSERVED" for x in same):
                errors.append(f"{key}: failed import also published as successful final import")
            if any(x.get("physical_depth") not in (None, "UNKNOWN_NOT_OBSERVABLE") for x in same):
                errors.append(f"{key}: physical-link depth claimed known")
        for previous, current in zip(entries, entries[1:]):
            if STAGES.index(current["stage"]) > STAGES.index(previous["stage"]) + 1:
                errors.append(f"{key}: stage skipped from {previous['stage']} to {current['stage']}")
    return records, errors

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("log")
    args = parser.parse_args()
    records, errors = parse(args.log)
    report = {"records": len(records), "groups": {}, "contradictions": errors}
    for record in records:
        report["groups"].setdefault(f"{record['session']}/{record['sample']}", []).append(record)
    print(json.dumps(report, indent=2, sort_keys=True))
    if errors:
        return 2
    return 0

if __name__ == "__main__":
    sys.exit(main())
