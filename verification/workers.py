"""Test the actual transport with a synthetic handler and disposable sockets."""
from contextlib import ExitStack
from pathlib import Path
import select
import socket
import subprocess
import sys
import tempfile
import time
import unittest


class Workers(unittest.TestCase):
    def test_lifecycle(self):
        with socket.socket() as probe:
            probe.bind(('127.0.0.1',0))
            address = probe.getsockname()
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'fixture'
            subprocess.run(['c++','-std=c++17','-pthread','-I',root/'P/src/appliance-core/src',
                            Path(__file__).with_name('worker_fixture.cpp'),root/'bP/libpna_ale.a',
                            '-l:libsqlite3.so.0','-lcrypto','-lz','-lexpat','-ldl','-o',exe], check=True)
            with subprocess.Popen([exe,str(address[1])],stdin=subprocess.PIPE,stdout=subprocess.PIPE) as proc:
                try:
                    self.exercise(proc,address)
                finally:
                    if proc.poll() is None:
                        proc.kill()

    def exercise(self,proc,address):
        sessions, workers = set(),set()

        def connect():
            return socket.create_connection(address,timeout=3)

        def identify(s):
            s.sendall(b'first\nsecond\n')
            with s.makefile('rb') as f:
                key,worker,msg = f.readline().split()
                self.assertNotEqual(key,b'0')
                self.assertNotIn(key,sessions)
                sessions.add(key)
                workers.add(worker)
                self.assertEqual(msg,b'first')
                self.assertEqual(f.readline().split(),[key,worker,b'second'])

        for cycle in range(2):
            self.assertTrue(select.select([proc.stdout],[],[],4)[0])
            self.assertEqual(proc.stdout.readline(), b'ready\n')
            workers.clear()
            for _ in range(128):
                with connect() as s:
                    identify(s)
                    s.sendall(b'partial')
            self.assertLessEqual(len(workers),8)
            with connect() as s:
                s.sendall(b'throw\n')
                self.assertEqual(s.recv(1),b'')
            with ExitStack() as stack:
                active = [stack.enter_context(connect()) for _ in range(8)]
                for s in active:
                    identify(s)
                self.assertEqual(len(workers),8)
                queued = [stack.enter_context(connect()) for _ in range(16)]
                with connect() as extra:
                    self.assertEqual(extra.recv(1),b'')
                active[0].close()
                identify(queued[0])
                active[1].sendall(b'large\n')
                time.sleep(.05)
                proc.stdin.write(b'stop\n')
                proc.stdin.flush()
                if cycle:
                    self.assertEqual(proc.wait(timeout=4),0)


if __name__ == '__main__':
    root = Path(sys.argv.pop()).resolve()
    unittest.main()
