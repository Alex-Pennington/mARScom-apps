"""The CLI must ask again on the same socket, never replay a stale reply."""
import json
from pathlib import Path
import socket
import subprocess
import sys
import unittest

cli = Path(sys.argv.pop())/'bP/appliance-cli'


class Status(unittest.TestCase):
    def test_bounds(self):
        for value in ('0','-1','1001','3x','9999999999999'):
            self.assertEqual(subprocess.run([cli,'status','--count',value],capture_output=True).returncode,2)

    def test_same_socket(self):
        self.exercise([b'{"ok":true,"queued":1}\n', b'{"ok":true,"queued":2}\n'],0)

    def test_disconnect(self):
        self.exercise([b'{"ok":true}'],1)

    def test_refusal(self):
        self.exercise([b'{"ok":false}\n'],1)

    def exercise(self,replies,expected):
        with socket.socket() as listener:
            listener.bind(('127.0.0.1',0))
            listener.listen()
            listener.settimeout(3)
            with subprocess.Popen([cli,'--port',str(listener.getsockname()[1]),'status','--count','2'],
                                  stdout=subprocess.PIPE,stderr=subprocess.PIPE) as proc:
                conn,_ = listener.accept()
                with conn, conn.makefile('rb') as reader:
                    conn.settimeout(3)
                    for reply in replies:
                        self.assertEqual(json.loads(reader.readline()),{'cmd':'status'})
                        conn.sendall(reply)
                out,_ = proc.communicate(timeout=4)
                self.assertEqual(proc.returncode,expected)
                self.assertEqual(out,b''.join(x for x in replies if x.endswith(b'\n')))


if __name__=='__main__':
    unittest.main()
