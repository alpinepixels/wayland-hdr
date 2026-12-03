#!/usr/bin/env python3
"""Replay the opt-in Python flight sidecar; match LSan object addresses, not stack totals.

The capture is a diagnostic observation, not a graph of references. Allocation
origin is not retention ownership. A missing match is never a clean result.
"""
import argparse
from collections import Counter, defaultdict
import csv
import json
import mmap
import re
import struct
from pathlib import Path

HEADER = struct.Struct("<8s7Q")
RECORD = struct.Struct("<13Q24s")
NAMES = {i: n for start, words in [
    (1, "Alloc Calloc Free ReallocBegin ReallocEnd"),
    (10, "RuntimeBegin RuntimeReady RuntimeFinalizeBegin RuntimeFinalizeEnd"),
    (20, "ExecuteBegin InterpreterBegin InterpreterReady Reuse ExecuteEnd "
         "StopRequest StopActionBegin StopActionEnd StopAdmissionClosed "
         "RetireBegin RetireEnd Abandoned ThreadStateNew ThreadStateDelete "
         "GilWait GilAcquired GilRelease ThreadJoinBegin ThreadJoinEnd "
         "GCBefore GCAfter ModulesClearBegin ModulesClearEnd InterpreterEndBegin "
         "InterpreterEndEnd ThreadObservation Import Audit HookRegister HookUnregister "
         "HookClose NativeRegister NativeUnregister CallbackTarget WrapperCreate "
         "WrapperDestroy WrapperClear TypeCreate TypeReuse CallbackQueue CallbackDispatch "
         "CallbackCancel NativeCreate NativeDestroy NativeAcquire NativeRelease "
         "ModuleInitBegin ModuleInitEnd StopEscalate StopAdmissionSettled PreambleBegin PreambleEnd")
] for i, n in enumerate(words.split(), start)}
PHASES = "unknown runtime-init runtime-finalize execute interpreter-create script stop retire gc clear-modules interpreter-end thread-join".split()
MASK = (1 << 64) - 1


def address(encoded):
    return encoded ^ MASK if encoded else 0


def analyse(path, reports, out, trim=False):
    out.mkdir(parents=True, exist_ok=True)
    live = {}
    pending = {}
    states = {}
    interpreter_owners = {}
    interpreter_states = defaultdict(set)
    labels = {}
    stats = Counter()
    events = Counter()
    by_invoker = defaultdict(Counter)
    runtime = []
    gil_wait = {}
    gil_metrics = defaultdict(Counter)
    imports = Counter()
    registrations = {}
    wrappers = set()
    callbacks = set()
    retired = set()
    begun = set()
    faults = []
    with path.open("rb") as source, mmap.mmap(source.fileno(), 0, access=mmap.ACCESS_READ) as mm:
        if len(mm) < HEADER.size:
            raise ValueError("incomplete sidecar header")
        magic, version, stride, capacity, attempted, pid, flags, _ = HEADER.unpack_from(mm)
        if magic != b"KPYFL001" or version != 1 or stride != RECORD.size:
            raise ValueError("unsupported sidecar")
        available = (len(mm) - HEADER.size) // stride
        count = min(capacity, attempted, available)
        with (out / "lifecycle.csv").open("w", newline="") as fp:
            writer = csv.writer(fp)
            writer.writerow("sequence ns event invoker phase thread state interpreter a b size aux label".split())
            for i in range(count):
                row = RECORD.unpack_from(mm, HEADER.size + i * stride)
                seq, ns, event, owner, state, interp, phase, domain, a, b, size, aux, tid, label = row
                if seq != i + 1:
                    stats["uncommitted"] += 1
                    continue
                name = NAMES.get(event, f"unknown-{event}")
                events[name] += 1
                label = label.rstrip(b"\0").decode("utf-8", "replace")
                if name == "ThreadObservation":
                    if state and interp:
                        # A later observation replaces an address's earlier mapping.
                        previous = states.get(state)
                        if previous and previous != interp:
                            interpreter_states[previous].discard(state)
                        states[state] = interp
                        interpreter_states[interp].add(state)
                interp = interp or states.get(state, 0)
                if name == "InterpreterReady" and interp > 1 and owner:
                    interpreter_owners[interp] = owner
                inferred_owner = owner or interpreter_owners.get(interp, 0)
                origin = {
                    "sequence": seq, "ns": ns, "domain": domain,
                    "owner": inferred_owner, "owner_basis": "scope" if owner else (
                        "observed-state" if inferred_owner else "unknown"),
                    "state": state, "interpreter": interp, "phase": phase,
                    "thread": tid, "bytes": size,
                }
                key = (domain, a)
                if event in (1, 2):
                    if a:
                        if key in live:
                            stats["allocation_collision"] += 1
                        live[key] = origin
                    else:
                        stats["allocation_failure"] += 1
                    continue
                if event == 3:
                    if live.pop(key, None) is None:
                        stats["unmatched_free"] += 1
                    continue
                if event == 4:
                    pending[seq] = (key, live.pop(key, None) if a else None)
                    continue
                if event == 5:
                    old = pending.pop(aux, None)
                    if old is None:
                        stats["unmatched_realloc_end"] += 1
                    if b:
                        new = (domain, b)
                        if new in live:
                            stats["allocation_collision"] += 1
                        if old and old[1]:
                            origin["previous_origin"] = old[1].get("previous_origin", old[1]["sequence"])
                            origin["original_owner"] = old[1].get("original_owner", old[1]["owner"])
                        live[new] = origin
                    elif old and old[1]:
                        if old[0] in live:
                            stats["failed_realloc_collision"] += 1
                        else:
                            live[old[0]] = old[1]
                    continue
                if owner:
                    by_invoker[owner][name] += 1
                if name == "ExecuteBegin":
                    labels[owner] = label
                if name in ("RuntimeBegin", "RuntimeReady", "RuntimeFinalizeBegin", "RuntimeFinalizeEnd"):
                    runtime.append(name)
                if name == "InterpreterReady":
                    begun.add(owner)
                if name == "InterpreterEndEnd":
                    old_interp = states.get(a, 0)
                    for state_id in interpreter_states.pop(old_interp, set()):
                        states.pop(state_id, None)
                    if old_interp:
                        interpreter_owners.pop(old_interp, None)
                    retired.add(owner)
                if name == "ThreadStateDelete":
                    old_interp = states.pop(a, 0)
                    interpreter_states[old_interp].discard(a)
                if name == "GilWait":
                    gil_wait[(tid, a or state)] = ns
                if name == "GilAcquired":
                    start = gil_wait.pop((tid, a or state), None)
                    if start is not None and ns >= start:
                        metrics = gil_metrics[inferred_owner]
                        metrics["count"] += 1
                        metrics["total_ns"] += ns - start
                        metrics["max_ns"] = max(metrics["max_ns"], ns - start)
                if name == "Import":
                    imports[(inferred_owner, label)] += 1
                if name == "NativeRegister":
                    registrations[(b, a)] = size
                if name == "NativeUnregister":
                    if size:
                        registrations[(b, a)] = size
                    else:
                        registrations.pop((b, a), None)
                if name == "WrapperCreate":
                    wrappers.add(a)
                if name == "WrapperDestroy":
                    wrappers.discard(a)
                if name == "CallbackQueue":
                    callbacks.add(a)
                if name == "CallbackDispatch" or (name == "CallbackCancel" and aux == 1):
                    callbacks.discard(a)
                writer.writerow((seq, ns, name, inferred_owner - 1 if inferred_owner else "",
                                 PHASES[phase] if phase < len(PHASES) else phase, tid,
                                 hex(address(state)), interp - 1 if interp else "",
                                 a, b, size, aux, label))
    if trim:
        # Caller must guarantee application exit. Never truncate active mapping.
        with path.open("r+b") as fp:
            fp.truncate(HEADER.size + count * stride)

    stats["overflow"] = max(0, attempted - capacity)
    stats["missing_records"] = max(0, min(attempted, capacity) - available)
    stats["pending_realloc"] = len(pending)
    flags_ok = flags & 29 == 29  # installed + all three domains still wrapped
    complete = (flags_ok and runtime == ["RuntimeBegin", "RuntimeReady", "RuntimeFinalizeBegin", "RuntimeFinalizeEnd"]
                and not any(stats[k] for k in ("overflow", "missing_records", "uncommitted",
                                               "allocation_collision", "failed_realloc_collision",
                                               "unmatched_realloc_end", "pending_realloc")))
    # Report domain observations separately: nested allocator domains can refer
    # to the same underlying allocation. Never add them as unique process bytes.
    retained = defaultdict(Counter)
    by_addr = defaultdict(list)
    for (domain, encoded), origin in live.items():
        group = retained[(domain, origin["owner"], origin["phase"])]
        group["count"] += 1
        group["requested_bytes"] += origin["bytes"]
        by_addr[address(encoded)].append(origin)

    ls_objects = []
    summaries = []
    address_errors = []
    block = 0
    # LSan report_objects=1 prints address and size under each direct/indirect group.
    object_line = re.compile(r"^\s*(0x[0-9a-fA-F]+)\s+\((\d+)\s+bytes?\)\s*$")
    for report in reports:
        with report.open(errors="replace") as fp:
            for line in fp:
                if re.match(r"^(Direct|Indirect) leak of ", line):
                    block += 1
                m = object_line.match(line)
                if m:
                    ls_objects.append((int(m[1], 16), int(m[2]), report.name, block))
                m = re.search(r"SUMMARY: (?:AddressSanitizer|LeakSanitizer): (\d+) byte\(s\) leaked in (\d+) allocation\(s\)", line)
                if m:
                    summaries.append([int(m[1]), int(m[2])])
                if "ERROR: AddressSanitizer:" in line:
                    address_errors.append(line.strip())
    matches = Counter()
    leak_by_owner = defaultdict(Counter)
    with (out / "lsan-objects.csv").open("w", newline="") as fp:
        writer = csv.writer(fp)
        writer.writerow("address lsan_bytes report stack_group status candidates".split())
        for addr, size, report, block in ls_objects:
            candidates = by_addr.get(addr, [])
            if len(candidates) == 1:
                status = "exact_address"
                owner = candidates[0]["owner"]
                group = leak_by_owner[owner]
                group["objects"] += 1
                group["lsan_bytes"] += size
            elif candidates:
                status = "ambiguous_domains"
            else:
                status = "no_exact_address"
            matches[status + "_objects"] += 1
            matches[status + "_bytes"] += size
            writer.writerow((hex(addr), size, report, block, status,
                             json.dumps(candidates, separators=(",", ":"))))
    data = {
        "format": 1, "pid": pid, "attempted": attempted, "records": count,
        "allocator_flags": flags, "all_domains_verified": flags_ok,
        "audit_hook_installed": bool(flags & 2), "complete_replay": complete,
        "limitations": [
            "Allocation origin is not retaining reference ownership.",
            "Unattached threads and thread states not observed yet may have unknown origins.",
            "State mapping is observational; unknown thread-state destruction or reuse may limit attribution.",
            "Nested allocator domains can describe overlapping extents.",
            "No exact match does not exclude CPython arena or direct system allocator leakage.",
            "GIL timings include only instrumented Kodi-controlled boundaries.",
            "Labels are bounded to 24 bytes; use invocation ID and Kodi log for full names.",
        ],
        "runtime": runtime, "events": dict(events), "replay_diagnostics": dict(stats),
        "invokers": [{"id": k-1, "label": labels.get(k, ""),
                      "events": dict(v), "gil": dict(gil_metrics[k])}
                     for k, v in sorted(by_invoker.items())],
        "interpreters_started_without_observed_end": sorted(x-1 for x in begun-retired if x),
        "outstanding_observations": {"registrations": len(registrations),
                                     "wrappers": len(wrappers), "queued_callbacks": len(callbacks)},
        "domain_retained": [{"domain": d, "invoker": o-1 if o else None,
                             "phase": p, **v} for (d, o, p), v in sorted(retained.items())],
        "imports": [{"invoker": o-1 if o else None, "module": name, "events": n}
                    for (o, name), n in imports.most_common()],
        "lsan_summary": summaries, "lsan_address_errors": address_errors,
        "lsan_listed_objects": len(ls_objects), "lsan_listed_bytes": sum(x[1] for x in ls_objects),
        "lsan_matches": dict(matches),
        "exact_address_origin_totals": [{"invoker": o-1 if o else None,
                                         "label": labels.get(o, ""), **v}
                                        for o, v in sorted(leak_by_owner.items())],
    }
    (out / "summary.json").write_text(json.dumps(data, indent=2) + "\n")
    print(json.dumps({k: data[k] for k in ("complete_replay", "all_domains_verified",
                                           "replay_diagnostics", "lsan_summary",
                                           "lsan_matches", "exact_address_origin_totals")}, indent=2))
    return data


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("trace", type=Path)
    p.add_argument("--report", type=Path, action="append", default=[])
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--trim", action="store_true", help="only after traced process has exited")
    args = p.parse_args()
    result = analyse(args.trace, args.report, args.output, args.trim)
    return 0 if result["complete_replay"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
