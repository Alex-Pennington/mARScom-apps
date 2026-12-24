"""Shape an Apps checkout for one variant: prep.py APPS VARIANT. Test data only."""
import hashlib
import sys
from pathlib import Path

guide = Path(sys.argv[1]) / 'guide'
variant = sys.argv[2]
pages = sorted(guide.glob('*.page'))

if variant in ('nokeys', 'nokeys-all'):
    for page in pages:
        out, in_block = [], False
        for line in page.read_text().split('\n'):
            if not in_block and line.split(' ')[0] in ('KEY', 'HELP'):
                continue
            if line.startswith('BEGIN_'):
                in_block = True
            elif line == 'END':
                in_block = False
            out.append(line)
        page.write_text('\n'.join(out))


def card(page, mark=None):
    english = page.read_bytes()
    text = english.decode().replace('\nTITLE ', '\nTITLE STE ', 1)
    target = guide / 'ste' / page.name
    target.parent.mkdir(exist_ok=True)
    target.write_text('; EN_SHA256 %s\n%s' % (mark or hashlib.sha256(english).hexdigest(), text))


if variant == 'some':
    for name in ('MAIN', 'START', 'MSG-INBOX'):
        card(guide / (name + '.page'))
    card(guide / 'MSG-VIEW.page', '0' * 64)
if variant in ('all', 'nokeys-all'):
    for page in pages:
        card(page)
left = sum(l.split(' ')[0] in ('KEY', 'HELP') for p in pages for l in p.read_text().split('\n'))
print(f'{variant}: {len(pages)} pages, {len(list(guide.glob("ste/*.page")))} STE cards, {left} KEY/HELP lines')
