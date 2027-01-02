# SPDX-License-Identifier: GPL-3.0-or-later
"""What tests/test_gale_voice.py needs besides gale_voice itself: a temporary directory per
test, a stand-in for gale-tx, and the test for the real modem programs. It reads no message
core and builds none."""
import os
import shutil
import tempfile
import time
import unittest

FAKE_KHZ = 1234.5  # a made-up channel

# A stand-in for gale-tx (docs/gale-tx.md): its arguments, its JSON line, its exit status.
FAKE_GALE_TX = """#!{exe}
import json, sys
a = sys.argv[1:]
arg = lambda k: a[a.index(k) + 1]
with open(arg("--out") + ".argv", "w") as f:
    json.dump(a, f)
data = open(arg("--in"), "rb").read()
if b"REFUSE" in data:
    sys.stderr.write("gale-tx: the payload holds the 110A EOM bit pattern\\n")
    sys.exit(2)
with open(arg("--out"), "wb") as f:
    f.write(b"RIFF" + bytes(40))
print(json.dumps({{"out": arg("--out"), "mode": arg("--mode"), "bytes": len(data), "seconds": 1.0, "sha256": "0"}}))
"""


class Base(unittest.TestCase):
    """A fresh directory for each test, removed afterwards."""

    def setUp(self):
        self.d = tempfile.mkdtemp(prefix="gale_voice_")
        self.addCleanup(shutil.rmtree, self.d)
        self.now = time.time()

    def path(self, *p):
        q = os.path.join(self.d, *p)
        os.makedirs(os.path.dirname(q), exist_ok=True)
        return q

    def write(self, rel, text, mtime=None):
        p = self.path(rel)
        with open(p, "w") as f:
            f.write(text)
        if mtime is not None:
            os.utime(p, (mtime, mtime))
        return p


def modem_backends():
    """The real gale-tx backends and m110a_rx, where scripts/install_dev_modem.sh puts
    them or where GALE_M110A_TX_FILE, GALE_M110A_TX and GALE_M110A_RX point."""
    lib = os.path.expanduser("~/.local/lib/greybeard-ale")
    tx_file = os.environ.get("GALE_M110A_TX_FILE", os.path.join(lib, "m110a_tx_file"))
    rx = os.environ.get("GALE_M110A_RX", os.path.join(lib, "m110a-build", "bin", "m110a_rx"))
    ok = all(os.access(p, os.X_OK) for p in (tx_file, rx))
    try:
        import numpy  # noqa: F401
        import scipy  # noqa: F401
    except ImportError:
        ok = False
    return ok, tx_file, rx
