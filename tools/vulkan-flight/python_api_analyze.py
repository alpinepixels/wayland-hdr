#!/usr/bin/env python3
"""Aggregate generated SWIG API scopes; full names come from the exact generated wrappers."""
import argparse
from collections import Counter, defaultdict
import csv
import json
import mmap
import re
from pathlib import Path
from python_lifecycle_analyze import HEADER, RECORD, analyze

def api_id(name):
    value = 14695981039346656037
    for c in name.encode('ascii'):
        value = ((value ^ c) * 1099511628211) & ((1 << 64) - 1)
    return value

def dictionary(generated):
    ids = {}
    inventory = {}
    for p in sorted(generated.glob('AddonModule*.i.cpp')):
        text = p.read_text()
        entries = re.findall(r'ApiId\("([A-Za-z0-9_.]+)"\)', text)
        wrappers = re.findall(r'(?m)^SWIGINTERN (?:PyObject \*|int )(_wrap_\w+)\([^\n]*\) \{', text)
        module = p.name.removeprefix('AddonModule').split('.')[0].lower()
        if not wrappers or Counter(entries) != Counter(f'{module}.{w}' for w in wrappers):
            raise ValueError(f'wrapper coverage mismatch: {p}')
        inventory[module] = len(entries)
        for name in entries:
            if '__SWIG_' in name:
                continue
            ident = api_id(name)
            if not ident or ident in ids:
                raise ValueError(f'duplicate API ID: {name}')
            ids[ident] = name
    if not ids:
        raise ValueError('no generated API dictionary')
    return ids, inventory

def report(trace, out, ids, lifecycle):
    totals = defaultdict(Counter)
    pending = {}
    problems = Counter()
    names = lifecycle['labels']
    with trace.open('rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as mm:
        magic, ver, stride, cap, attempted, pid, flags, _ = HEADER.unpack_from(mm)
        if flags != 98:
            raise ValueError('not API-enabled lifecycle capture')
        owners = {}
        states = {}
        for i in range(min(cap, attempted, (len(mm)-HEADER.size)//stride)):
            seq, ns, ev, owner, state, interp, phase, domain, a, b, size, aux, tid, label = RECORD.unpack_from(mm, HEADER.size+i*stride)
            if seq != i+1:
                continue
            if ev == 45 and state and interp:
                states[state] = interp
            if ev == 22 and owner:
                ident = interp or states.get(a,0) or states.get(state,0)
                if ident > 1:
                    owners[ident] = owner
            if ev not in (75,76,77):
                continue
            if a not in ids:
                problems['unknown_api_id'] += 1
            nested = domain & 1
            key = (owner, interp, phase, tid, a, nested)
            if ev == 75:
                if key in pending:
                    problems['duplicate_batch'] += 1
                pending[key] = [size, aux, b, None]
            elif ev == 76:
                if key not in pending or pending[key][3] is not None:
                    problems['unmatched_cpu_batch'] += 1
                    continue
                pending[key][3] = (size, aux, b, domain >> 1)
            else:
                row = pending.pop(key, None)
                if row is None or row[3] is None:
                    problems['unmatched_gil_batch'] += 1
                    continue
                calls, wall, maximum, sample = row
                samples, cpu, samplewall, errors = sample
                if not calls or samples > calls or errors > calls or maximum > wall:
                    problems['invalid_batch'] += 1
                # Interpreter IDs are process-unique; retain mapping after retirement.
                inferred = owner or owners.get(interp, 0)
                vals = totals[(inferred, interp, a, nested)]
                vals.update(dict(calls=calls, inclusive_wall_ns=wall,
                                 cpu_samples=samples, sampled_cpu_ns=cpu,
                                 sampled_wall_ns=samplewall, python_error_observations=errors,
                                 gil_acquires=size, gil_releases=b, gil_wait_ns=aux))
                vals['max_wall_ns'] = max(vals['max_wall_ns'], maximum)
    problems['unfinished_batches'] = len(pending)
    columns = ['calls','inclusive_wall_ns','max_wall_ns','cpu_samples','sampled_cpu_ns',
               'sampled_wall_ns','python_error_observations','gil_acquires','gil_releases','gil_wait_ns']
    rows = []
    combined = defaultdict(Counter)
    for (owner, interp, ident, nested), vals in totals.items():
        row = dict(api=ids.get(ident, f'unknown-{ident}'), api_id=str(ident),
                   owner=owner, addon=names.get(owner, names.get(str(owner),'')),
                   interpreter=interp, nested=bool(nested))
        row.update({k:vals[k] for k in columns})
        rows.append(row)
        dest = combined[(ident, nested)]
        dest.update({k:vals[k] for k in columns if k != 'max_wall_ns'})
        dest['max_wall_ns'] = max(dest['max_wall_ns'],vals['max_wall_ns'])
    rows.sort(key=lambda x:x['calls'],reverse=True)
    with (out/'api-by-owner.csv').open('w',newline='') as f:
        w = csv.DictWriter(f,fieldnames=['api','api_id','owner','addon','interpreter','nested']+columns)
        w.writeheader(); w.writerows(rows)
    ranked=[]
    for (ident,nested), vals in combined.items():
        d=dict(api=ids.get(ident,f'unknown-{ident}'),nested=bool(nested),**{k:vals[k] for k in columns})
        d['estimated_inclusive_cpu_ns'] = (vals['sampled_cpu_ns']*vals['calls']/vals['cpu_samples']
                                         if vals['cpu_samples'] else None)
        ranked.append(d)
    ranked.sort(key=lambda r:r['calls'],reverse=True)
    assigned = sum(r['gil_acquires'] for r in rows)
    released = sum(r['gil_releases'] for r in rows)
    gil = lifecycle['gil_detail_totals']
    total = gil.get('acquisitions',0)
    total_rel = gil.get('releases',0)
    if assigned > total or released > total_rel:
        problems['overattributed_gil'] += 1
    complete = lifecycle['complete_capture'] and not any(problems.values())
    result=dict(complete_api_capture=complete,problems=dict(problems),
                wrapper_calls=sum(r['calls'] for r in rows),
                root_calls=sum(r['calls'] for r in rows if not r['nested']),
                nested_calls=sum(r['calls'] for r in rows if r['nested']),
                gil_acquisitions=total,attributed_gil_acquisitions=assigned,
                unattributed_gil_acquisitions=total-assigned,
                gil_releases=total_rel,attributed_gil_releases=released,
                ranked=ranked,
                limitations=['Wrapper timing includes argument and result conversion, native work and waiting.',
                'Nested real wrapper calls are separate; inclusive times overlap. Do not sum inclusive CPU or wall across nested calls.',
                'Only the existing frequent Detail GIL boundary is attributed. Sparse Mark intervals remain separate.',
                'CPU samples are deterministic per method/thread/owner, not exact CPU totals; small samples may be biased.',
                'Python error observations are not an exhaustive outcome classification.',
                'Not all Kodi native APIs or director callbacks enter generated SWIG wrappers.'])
    (out/'api-summary.json').write_text(json.dumps(result,indent=2)+'\n')
    return result

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('trace',type=Path)
    p.add_argument('--output',type=Path,required=True)
    p.add_argument('--generated',type=Path,required=True)
    p.add_argument('--trim',action='store_true')
    args=p.parse_args()
    args.output.mkdir(parents=True,exist_ok=True)
    ids, inventory=dictionary(args.generated)
    (args.output/'api-dictionary.json').write_text(json.dumps(dict(inventory=inventory,ids=ids),indent=2)+'\n')
    life=analyze(args.trace,args.output,args.trim)
    result=report(args.trace,args.output,ids,life)
    print(json.dumps({k:v for k,v in result.items() if k!='ranked'},indent=2))
    for row in result['ranked'][:25]:
        print(f"{row['calls']:10d} calls  {row['gil_acquires']:10d} GIL  {row['api']}")
    return 0 if result['complete_api_capture'] else 2

if __name__=='__main__':
    raise SystemExit(main())
