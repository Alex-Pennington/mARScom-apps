"""Build an appliance source tree using only Apps, Network and Contracts."""
import json
from pathlib import Path
import shutil
import sys

apps = Path(__file__).resolve().parent
network, contracts, output = (Path(arg).resolve() for arg in sys.argv[1:])
output.mkdir(parents=True, exist_ok=False)


def install(source, relative):
    target = output/relative
    if target.exists():
        raise ValueError(f'Duplicate owner for {relative}')
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)


for source in (apps/'appliance').rglob('*'):
    if source.is_file() and not source.name.endswith('.cpp.in'):
        install(source, source.relative_to(apps/'appliance'))
for page in (apps/'guide').glob('*.page'):
    install(page, Path('guide')/page.name)
for page in (apps/'guide').glob('ste/*.page'):
    install(page, Path('guide/ste')/page.name)
for source, name in [('check_layers.py', 'tests/check_layers.py'),
                     ('v1/P.layers.json', 'tests/layers.json'),
                     ('v1/core-api.json', 'api/core-api.json'),
                     ('v1/guide-vectors.json', 'api/guide-vectors.json')]:
    install(contracts/source, name)
for item in (network/'verification/files.txt').read_text().splitlines():
    rel = item.removeprefix('host/')
    if rel in ('src/store.cpp', 'src/store.h', 'src/sqlite_stmt.h'):
        if rel.endswith('.h') and (network/item).read_bytes() != (output/rel).read_bytes():
            raise ValueError(f'Storage interface mismatch in {rel}')
        continue
    install(network/item, rel)

for name, sections in json.loads((network/'host/regions.json').read_text()).items():
    template = apps/'appliance/src'/(name+'.in')
    content = template.read_text()
    for _, _, key in sections:
        tag = '// @network '+key+'\n'
        if content.count(tag) != 1:
            raise ValueError(f'Expected one {tag} in {name}')
        content = content.replace(tag, (network/'host'/(key+'.inc')).read_text())
    if '// @network ' in content:
        raise ValueError(f'Unresolved network section in {name}')
    with (output/'src'/name).open('x') as stream:
        stream.write(content)
