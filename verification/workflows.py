"""Probe a disposable loopback pair. No operator data, radio or persistent DB."""
import base64
import hashlib
import json
from pathlib import Path
import sys
import time

root, audit = (Path(p).resolve() for p in sys.argv[1:])
sys.path.insert(0, str(audit))
import pairs


def check(condition, description):
    if not condition:
        raise RuntimeError(description)


def call(port, cmd, **fields):
    result = pairs.call(port, cmd=cmd, **fields)
    check(result.get('ok'), (cmd, result.get('error')))
    return result


def release(port):
    """Each start of the core is in EMCON (the core's docs/api.md, "emcon"): release it with
    the two steps, the question and then the yes."""
    asked = call(port, 'emcon', on='N')
    check(asked.get('released') is False and asked.get('emcon_cause') == 'restart', ('emcon question', asked))
    done = call(port, 'emcon', on='N', prepare_id=asked['prepare_id'], confirm='Y')
    check(done.get('emcon') is False, ('still in EMCON', done))


def transfer(a, size):
    payload = bytes((i*37 + size) % 256 for i in range(size))
    request = dict(pairs.request, cmd='send_file', prec='R', file_name='probe.bin',
                   file_b64=base64.b64encode(payload).decode('ascii'))
    sent = call(a, **request)
    until = time.monotonic()+10
    while time.monotonic() < until:
        incoming = pairs.call(a+1, cmd='get_file', id=sent['id'])
        outgoing = call(a, 'get', id=sent['id'])['messages'][0]
        if incoming.get('ok') and outgoing['state'] == 'acked':
            check(incoming['size'] == size and incoming['name'] == request['file_name'], 'metadata')
            check(base64.b64decode(incoming['file_b64'], validate=True) == payload, 'payload')
            return hashlib.sha256(payload).hexdigest()
        time.sleep(.02)
    raise TimeoutError(f'{size} bytes did not arrive and ACK')


with pairs.stations(root, None, False) as a:
    for port in (a, a+1):
        release(port)
    forms = sorted(f['id'] for f in call(a, 'form_list')['forms'])
    check(forms and len(forms) == len(set(forms)), 'form identifiers')
    for form in forms:
        call(a, 'form_get', form=form)
    bbs = call(a, 'bbs_get')
    check(not bbs['machine_mode'], 'machine mode on by default')
    initial = call(a+1, 'activity_counters')
    check(initial['received_session'] == 0, 'nonempty session')
    for bad in ('', 'not valid base64!'):
        failed = pairs.call(a, **dict(pairs.request, cmd='send_file', prec='R',
                                      file_name='bad.bin', file_b64=bad))
        check(failed.get('ok') is False, 'accepted invalid file')
    files = {size: transfer(a, size) for size in (1, 64, 512, 1024)}
    final = call(a+1, 'activity_counters')
    check(final['received_session'] == len(files) and final['duplicates_session'] == 0,
          ('session accounting', final))
    print(json.dumps(dict(forms=forms, machine_mode=bbs['machine_mode'], invalid_refused=2,
                          acked_files=files, received=final['received_session'],
                          duplicates=final['duplicates_session']), sort_keys=True, indent=2))
