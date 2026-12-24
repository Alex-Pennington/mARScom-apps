"""Ask a real appliance-core for every built-in page: smoke.py VARIANT PAGES."""
import json
import socket
import sys

variant, total = sys.argv[1], int(sys.argv[2])


def ask(**request):
    with socket.create_connection(('127.0.0.1', 4110), timeout=30) as s:
        s.sendall((json.dumps(request) + '\n').encode())
        data = b''
        while not data.endswith(b'\n'):
            more = s.recv(65536)
            if not more:
                break
            data += more
    return json.loads(data)


rows = [r for r in ask(cmd='guide_list', language='ste')['pages'] if r['kind'] not in ('form', 'type')]
ste = sum(r['language'] == 'ste' for r in rows)
stale = sorted(r['id'] for r in rows if r['stale'])
want = {'some': (3, ['MSG-VIEW']), 'all': (total, []), 'nokeys-all': (total, [])}.get(variant, (0, []))
print(f'{variant}: {len(rows)} written pages, {ste} served in STE, stale {stale}')
assert len(rows) == total and (ste, stale) == want, (len(rows), ste, stale, want)
keys_blocks = keyed = helped = 0
for row in rows:
    for language in ('en', 'ste'):
        reply = ask(cmd='guide_get', id=row['id'], language=language)
        page = reply['page']
        assert reply['ok'] and page['title'] in page['lines'], row['id']
        keys_blocks += 'Keys:' in page['lines']
        keyed += bool(page['keys'])
        helped += bool(page['help'])
print(f'{variant}: replies with a Keys block {keys_blocks}, with keys {keyed}, with help {helped}')
assert keys_blocks == 0
assert not ask(cmd='guide_get', id='MAIN', language='fr')['ok']
show = ask(cmd='guide_help', screen='MSG-INBOX')
print('--- MSG-INBOX help=%r keys=%d; lines:' % (show['page']['help'], len(show['page']['keys'])))
print('\n'.join(show['page']['lines']))
