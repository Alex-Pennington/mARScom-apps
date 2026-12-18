"""Replace a disposable Phase 5 assembly with Apps-owned sources and check parity."""
from pathlib import Path
import shutil
import subprocess
import sys

root = Path(sys.argv[1]).resolve()
apps = Path(__file__).resolve().parents[1]
network = root/'mARScom-network'
contracts = root/'mARScom-contracts'
p, g = root/'pair/P', root/'pair/G'


def git(repo, *args):
    return subprocess.check_output(['git', '-C', repo, *args], text=True).strip()


def check(ok, message):
    if not ok:
        sys.exit(message)


check(not git(p, 'remote') and not git(g, 'remote'), 'Only use a remote-free scratch pair')
check(git(p, 'write-tree') == '924d9d750964df08468296f2496e8db4da81248a'
      and not git(p, 'ls-files', '--others', '--exclude-standard')
      and not git(p, 'diff', '--name-only'), 'Expected Phase 5 Phoenix assembly')
candidate = root/'apps-candidate'
previous = root/'phase5-appliance'
check(not previous.exists(), 'Choose a fresh verification directory')
subprocess.run([sys.executable, '-B', apps/'assemble.py', network, contracts, candidate], check=True)
host = p/'src/appliance-core'


def paths(base):
    return {item.relative_to(base) for item in base.rglob('*') if item.is_file()}


check(paths(candidate) == paths(host), 'Appliance file set changed')
for rel in sorted(paths(candidate)):
    expected = (host/rel).read_bytes()
    if rel.as_posix() == 'tests/test_capture_audio.cpp':
        expected = expected.replace(b'#include <cmath>', b'#include <algorithm>\n#include <cmath>', 1)
    check((candidate/rel).read_bytes() == expected, f'Host drift in {rel}')
    check((candidate/rel).stat().st_mode & 0o111 == (host/rel).stat().st_mode & 0o111,
          f'Executable mode changed in {rel}')

voice = apps/'voice'
for rel in sorted(paths(voice)):
    check((voice/rel).read_bytes() == (g/rel).read_bytes(), f'Voice drift in {rel}')
host.rename(previous)
candidate.rename(host)
for rel in sorted(paths(voice)):
    shutil.copy2(voice/rel, g/rel)
check(git(p, 'diff', '--name-only') == 'src/appliance-core/tests/test_capture_audio.cpp',
      'Unexpected host change')
subprocess.run([sys.executable, '-B', contracts/'check.py', g, p], check=True)
print(f'Apps verified against {len(paths(host))} host files and {len(paths(voice))} voice files')
