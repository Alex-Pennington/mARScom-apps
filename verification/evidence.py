"""Check the Phase 6 functional evidence and the Phase 5 executable identity."""
import csv
import hashlib
import json
import statistics
from pathlib import Path
import sys

here = Path(__file__).resolve().parent
root = Path(sys.argv[1]).resolve()


def require(ok, message):
    if not ok:
        sys.exit(message)


def read(path):
    return json.loads(path.read_text())


before = read(root/'mARScom-network/verification/results/manifest.json')
after = read(here/'results/manifest.json')
require(before['binaries'] == after['binaries'], 'Release binary hashes changed')
with (here/'native.csv').open() as stream:
    rows = list(csv.DictReader(stream))
names = {row['test'] for row in rows}
require(len(names) == len(rows) == 73 and all(row['result'] == 'pass' for row in rows),
        'Incomplete or failed native run')
require({'test_bbs_migrate', 'test_training', 'test_acp127_ops', 'test_inbox', 'test_forms',
         'test_core_api', 'test_web', 'layer_dependencies'} <= names, 'Missing application tests')
probe = read(here/'workflows.json')
require(probe['received'] == 4 and probe['duplicates'] == 0 and probe['invalid_refused'] == 2
        and not probe['machine_mode'] and len(set(probe['forms'])) == 21, 'Application drift')
expected = {str(size): hashlib.sha256(bytes((i*37+size) % 256 for i in range(size))).hexdigest()
            for size in (1, 64, 512, 1024)}
require(probe['acked_files'] == expected, 'File digests changed')
voice = (here/'voice.log').read_text()
require('Ran 58 tests' in voice and voice.rstrip().endswith('OK (skipped=2)')
        and voice.count("skipped 'needs GALE_MELPE_STREAM'") == 2, 'Unexpected voice result')
chain = (here/'codec2.log').read_text()
require(chain.rstrip().endswith('PASS') and chain.count('identical=True') == 6, 'Voice decode')
for mode in ('1200S', '1200L', '2400S'):
    for channel in ('clean', '10 dB'):
        require(f'{mode} {channel}: bit errors 0 of 24056' in chain, 'Missing voice replay')
print('Verified archive: 73 native passes, 4 file transfers, 56 voice passes, 2 MELPe skips, 6 Codec2 replays')
with (here/'loopback.csv').open() as stream:
    repeat = list(csv.DictReader(stream))
expected_keys = {(event, 'ACP127-'+p) for event in ('enqueue', 'inbox', 'frame_ack') for p in 'ZOPR'}
expected_keys.add(('status', 'loopback'))
require(len(repeat) == 13 and {(r['scenario'], r['mode']) for r in repeat} == expected_keys,
        'Missing loopback profile')
for row in repeat:
    values = sorted(json.loads(row['trials_ms']))
    count = 100 if row['scenario'] == 'status' else 25
    require(len(values) == int(row['passed']) == count and values[0] > 0 and
            round(statistics.median(values), 4) == float(row['median_ms']) and
            values[(95*count-1)//100] == float(row['p95_ms']), 'Stale loopback comparison')
print('Verified repeat timings for 13 loopback profiles')
