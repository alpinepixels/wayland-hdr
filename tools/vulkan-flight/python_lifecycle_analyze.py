#!/usr/bin/env python3
"""Read KPYFL001 lifecycle-only mode. Batch timestamps are flush times, not wait times."""
import argparse
import csv
import gzip
import json
import mmap
import struct
from collections import Counter, defaultdict
from pathlib import Path

HEADER = struct.Struct('<8s7Q')
RECORD = struct.Struct('<13Q24s')
NA = (1 << 64) - 1
NAMES = {i: name for start, words in [
    (1, 'Alloc Calloc Free ReallocBegin ReallocEnd'),
    (10, 'RuntimeBegin RuntimeReady RuntimeFinalizeBegin RuntimeFinalizeEnd'),
    (20, 'ExecuteBegin InterpreterBegin InterpreterReady Reuse ExecuteEnd StopRequest '
         'StopActionBegin StopActionEnd StopAdmissionClosed RetireBegin RetireEnd '
         'Abandoned ThreadStateNew ThreadStateDelete GilWait GilAcquired GilRelease '
         'ThreadJoinBegin ThreadJoinEnd GCBefore GCAfter ModulesClearBegin ModulesClearEnd '
         'InterpreterEndBegin InterpreterEndEnd ThreadObservation Import Audit HookRegister '
         'HookUnregister HookClose NativeRegister NativeUnregister CallbackTarget WrapperCreate '
         'WrapperDestroy WrapperClear TypeCreate TypeReuse CallbackQueue CallbackDispatch '
         'CallbackCancel NativeCreate NativeDestroy NativeAcquire NativeRelease ModuleInitBegin '
         'ModuleInitEnd StopEscalate StopAdmissionSettled PreambleBegin PreambleEnd '
         'GilBatch GilCpuBatch GilSlow ApiBatch ApiCpuBatch ApiGilBatch')]
         for i, name in enumerate(words.split(), start)}
PAIRS = dict(zip('RuntimeBegin RuntimeFinalizeBegin ExecuteBegin InterpreterBegin RetireBegin GilWait ThreadJoinBegin GCBefore InterpreterEndBegin ModuleInitBegin StopActionBegin StopAdmissionClosed PreambleBegin'.split(),
                 'RuntimeReady RuntimeFinalizeEnd ExecuteEnd InterpreterReady RetireEnd GilAcquired ThreadJoinEnd GCAfter InterpreterEndEnd ModuleInitEnd StopActionEnd StopAdmissionSettled PreambleEnd'.split()))
END = {v:k for k,v in PAIRS.items()}
PHASES = 'unknown runtime-init runtime-finalize execute interpreter-create script stop retire gc clear-modules interpreter-end thread-join'.split()
REASONS = ['eligible', 'stopping', 'reuse-disabled', 'missing-invoker', 'invoker-ineligible', 'different-script', 'execution-in-progress']

def analyze(path, out, trim=False):
    out.mkdir(parents=True, exist_ok=True)
    counts, problems, decisions = Counter(), Counter(), Counter()
    labels, states, owners = {}, {}, {}
    groups = defaultdict(set)
    batches = defaultdict(Counter)
    pending = defaultdict(list)
    runtime = []
    start_ns = end_ns = None
    with path.open('rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as mm:
        if len(mm) < HEADER.size:
            raise ValueError('short header')
        magic, version, stride, capacity, attempted, pid, flags, _ = HEADER.unpack_from(mm)
        if (magic, version, stride) != (b'KPYFL001', 1, RECORD.size) or flags & 32 == 0:
            raise ValueError('not a lifecycle-only sidecar')
        available = (len(mm)-HEADER.size)//stride
        count = min(capacity, attempted, available)
        with gzip.open(out/'events.csv.gz', 'wt', newline='') as ef, (out/'timings.csv').open('w', newline='') as tf, (out/'slow-gil.csv').open('w', newline='') as sf:
            ew, tw, sw = csv.writer(ef), csv.writer(tf), csv.writer(sf)
            ew.writerow('sequence ns event owner interpreter phase thread state domain a b size aux label'.split())
            tw.writerow('operation begin_ns end_ns wall_ms thread_cpu_ms owner interpreter phase thread aux label'.split())
            sw.writerow('start_ns end_ns wall_ms sampled_cpu_ms owner interpreter phase thread state'.split())
            for i in range(count):
                seq, ns, event, owner, state, interp, phase, domain, a, b, size, aux, tid, raw_label = RECORD.unpack_from(mm, HEADER.size+i*stride)
                if seq != i+1:
                    problems['uncommitted'] += 1
                    continue
                name = NAMES.get(event, f'unknown-{event}')
                label = raw_label.rstrip(b'\0').decode('utf-8', 'replace')
                counts[name] += 1
                start_ns = ns if start_ns is None else min(start_ns, ns)
                end_ns = ns if end_ns is None else max(end_ns, ns)
                if name == 'ThreadObservation' and state and interp:
                    groups[states.get(state,0)].discard(state)
                    states[state] = interp
                    groups[interp].add(state)
                interp = interp or (states.get(a,0) if name in ('InterpreterReady','InterpreterEndBegin','InterpreterEndEnd','GilBatch','GilCpuBatch','GilSlow','GilWait','GilAcquired') else 0) or states.get(state,0)
                if name == 'ExecuteBegin' and owner:
                    labels[owner] = label
                if name == 'InterpreterReady' and interp > 1 and owner:
                    owners[interp] = owner
                inferred = owner or owners.get(interp,0)
                phase_label = PHASES[phase] if phase < len(PHASES) else str(phase)
                ew.writerow([seq,ns,name,inferred,interp,phase_label,tid,hex(state),domain,hex(a),hex(b),size,aux,label])
                if name.startswith('Runtime'):
                    runtime.append(name)
                if name == 'Audit' and label in ('manager-handle-check','manager-invoker-check'):
                    decisions[REASONS[aux] if aux < len(REASONS) else f'unknown-{aux}'] += 1
                key = (inferred,interp,phase_label,tid,label)
                if name == 'GilBatch':
                    g = batches[key]; g['acquisitions'] += size; g['releases'] += domain
                    g['wait_ns'] += aux; g['max_wait_ns'] = max(g['max_wait_ns'],b)
                    if size > 256 or domain > 256 or b > aux:
                        problems['invalid_batch'] += 1
                elif name == 'GilCpuBatch':
                    g = batches[key]; g['cpu_samples'] += size; g['sampled_wait_ns'] += b; g['sampled_cpu_ns'] += aux
                elif name == 'GilSlow':
                    sw.writerow([aux,ns,b/1e6,'' if domain == NA else domain/1e6,inferred,interp,phase_label,tid,hex(a)])
                    # The wait is also in GilBatch; do not add it twice.
                elif name in PAIRS or name in END:
                    begin = name if name in PAIRS else END[name]
                    if label == 'unmatched-detail':
                        problems['unmatched_detail'] += 1
                        continue
                    discriminator = a if begin in ('GilWait','ThreadJoinBegin','InterpreterEndBegin') else label if begin == 'ModuleInitBegin' else 0
                    pk = (begin,owner,tid,discriminator)
                    if name in PAIRS:
                        pending[pk].append((ns,domain,inferred,interp,phase_label,label))
                    elif pending[pk]:
                        t,c,o,j,p,l = pending[pk].pop()
                        if ns < t:
                            problems['negative_interval'] += 1
                        else:
                            cpu = (domain-c)/1e6 if c != NA and domain != NA and domain >= c else ''
                            tw.writerow([begin,t,ns,(ns-t)/1e6,cpu,o or inferred,j or interp,p,tid,aux,l])
                    else:
                        problems['unmatched_end:'+name] += 1
                if name == 'ThreadStateDelete':
                    groups[states.pop(a,0)].discard(a)
                if name == 'InterpreterEndEnd' and interp > 1:
                    for s in groups.pop(interp,set()):
                        states.pop(s,None)
                    owners.pop(interp,None)
    problems['overflow'] = max(0,attempted-capacity)
    problems['missing'] = max(0,min(attempted,capacity)-available)
    if flags not in (34, 98):
        problems['unexpected_flags'] += 1
    if any(counts[NAMES[i]] for i in range(1,6)):
        problems['unexpected_allocator_events'] += 1
    expected_runtime = ['RuntimeBegin','RuntimeReady','RuntimeFinalizeBegin','RuntimeFinalizeEnd']
    total = Counter()
    rows = []
    for (owner,interp,phase,tid,label), vals in sorted(batches.items()):
        rows.append(dict(owner=owner,addon=labels.get(owner,''),interpreter=interp,phase=phase,thread=tid,boundary=label,**vals))
        total.update({k:v for k,v in vals.items() if k != 'max_wait_ns'})
        total['max_wait_ns'] = max(total['max_wait_ns'],vals['max_wait_ns'])
    unresolved = Counter(k[0] for k,v in pending.items() for _ in v)
    # Valid transport is separate from the completeness of semantic pair matching.
    complete = (runtime == expected_runtime and not any(problems[k] for k in ('overflow','missing','uncommitted','unexpected_flags','unexpected_allocator_events','invalid_batch')))
    summary = dict(complete_capture=complete,pid=pid,flags=flags,records=count,attempted=attempted,capacity=capacity,captured_seconds=(end_ns-start_ns)/1e9 if start_ns is not None else 0,events=dict(counts),problems=dict(problems),unmatched_begins=dict(unresolved),runtime=runtime,reuse_decisions=dict(decisions),gil_detail_totals=dict(total),gil_detail_by_group=rows,labels=labels,limitations=['Owner and interpreter IDs are encoded as ID+1; zero means unknown.','Batch timestamps are flush times; exceptional waits have an explicit start and duration.','CPU samples are deterministic 1-in-64 per producer, not exclusive CPython lock-holder time.','Sparse Mark GIL intervals are separate in timings.csv; do not count slow waits twice.','Audit import events are observations, not exclusive import durations.','No allocator hooks or leak measurement in this mode.','Transport completeness does not prove semantic attribution or absence of late events.'])
    (out/'summary.json').write_text(json.dumps(summary,indent=2)+'\n')
    if trim:
        with path.open('r+b') as f:
            f.truncate(HEADER.size+count*stride)
    return summary

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('trace',type=Path); p.add_argument('--output',required=True,type=Path)
    p.add_argument('--trim',action='store_true',help='only after Kodi process exit')
    args=p.parse_args(); s=analyze(args.trace,args.output,args.trim)
    print(json.dumps({k:v for k,v in s.items() if k!='gil_detail_by_group'},indent=2))
    return 0 if s['complete_capture'] else 2

if __name__=='__main__':
    raise SystemExit(main())
