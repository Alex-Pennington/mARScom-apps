"""Check the launcher without modifying the calling process."""
import os
from pathlib import Path
import subprocess
import sys

tool = Path(sys.argv[1]).resolve()
def launch(*prefix):
    return subprocess.run([*prefix, tool, sys.executable, '-c',
        'import os;print(os.sched_getscheduler(0),os.nice(0),sorted(os.sched_getaffinity(0)))'],
        capture_output=True, text=True)

before = os.sched_getscheduler(0), os.nice(0), sorted(os.sched_getaffinity(0))
for policy, prefix, nice in [(os.SCHED_OTHER, [], before[1]),
                             (os.SCHED_BATCH, ['nice','-n','10','chrt','-b','0'], min(19,before[1]+10))]:
    r = launch(*prefix)
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == f'{policy} {nice} {before[2]}'
r = launch('chrt','-i','0')
assert r.returncode == 2 and not r.stdout
assert subprocess.run([tool], capture_output=True).returncode == 2
assert before == (os.sched_getscheduler(0), os.nice(0), sorted(os.sched_getaffinity(0)))
