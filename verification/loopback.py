"""Repeat the 100-message loopback subset and compare trial outcomes and tails."""
import csv
import json
import os
from pathlib import Path
import sys

root, audit = (Path(p).resolve() for p in sys.argv[1:])
sys.path.insert(0, str(audit))
import pairs
import report

report.CONTRACTS = root/'contracts'
base = report.verify(audit/'baseline')
groups = {key: [] for key in base if key[0] in ('status', 'enqueue', 'inbox', 'frame_ack')}


def record(scenario, mode, trial, elapsed, ok, **extra):
    rows = groups[scenario, mode]
    expected = base[scenario, mode][len(rows)]
    values = dict(trial=trial, result='pass' if ok else 'fail', **extra)
    if not ok or any(expected[k] != value for k, value in values.items()):
        raise ValueError((scenario, mode, trial))
    rows.append(dict(duration_ms=round(elapsed*1000, 6), **values))


os.sched_setaffinity(0, sorted(os.sched_getaffinity(0))[:2])
pairs.phoenix(root, None, False, record, report.read(audit/'profile.json')['per_precedence'])
writer = csv.writer(sys.stdout, lineterminator='\n')
writer.writerow(['scenario', 'mode', 'passed', 'median_ms', 'p95_ms', 'trials_ms'])
for key, rows in sorted(groups.items()):
    if len(rows) != len(base[key]):
        raise ValueError(key)
    passed, _, median, p95, *_ = report.stats(rows)
    writer.writerow([*key, passed, median, p95, json.dumps([r['duration_ms'] for r in rows])])
