"""Shape an Apps checkout for one variant: prep.py APPS VARIANT. Test data only."""
import hashlib
import sys
from pathlib import Path

guide = Path(sys.argv[1]) / 'guide'
variant = sys.argv[2]
pages = sorted(guide.glob('*.page'))

ste = sorted((guide / 'ste').glob('*.page'))
if variant == 'no-ste':
    for card in ste:
        card.unlink()
    (guide / 'ste').rmdir()
if variant == 'some':
    for card in ste:
        if card.stem not in ('MAIN', 'START', 'MSG-INBOX', 'MSG-VIEW'):
            card.unlink()
    card = guide / 'ste' / 'MSG-VIEW.page'
    card.write_text('; EN_SHA256 ' + '0' * 64 + '\n' + card.read_text().split('\n', 1)[1])
lines = [l for p in pages for l in p.read_text().split('\n')]
left = sum(l.split(' ')[0] in ('KEY', 'HELP') for l in lines)
print(f'{variant}: {len(pages)} pages, {len(list(guide.glob("ste/*.page")))} STE cards, {left} KEY/HELP lines')
