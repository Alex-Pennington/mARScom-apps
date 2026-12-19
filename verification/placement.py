from pathlib import Path
import os
import subprocess
import sys
import unittest

plan = Path(__file__).resolve().parents[1]/'appliance/packaging/cpu-plan.py'


class Placement(unittest.TestCase):
    def launch(self,front,back,role):
        return subprocess.run([sys.executable, plan,'--foreground',front,'--background',back,
                               role,'--',sys.executable,'-c','import os;print(sorted(os.sched_getaffinity(0)))'],
                              capture_output=True,text=True)

    def test_launch(self):
        before = os.sched_getaffinity(0)
        a,b = sorted(before)[:2]
        for role,cpu in [('foreground',a),('background',b)]:
            result = self.launch(str(a),str(b),role)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertEqual(result.stdout.strip(),str([cpu]))
        self.assertEqual(os.sched_getaffinity(0),before)

    def test_batch_only_lowers_background_priority(self):
        cpu = str(min(os.sched_getaffinity(0)))
        before = os.sched_getscheduler(0), os.nice(0)
        for role in ('foreground','background'):
            result = subprocess.run([sys.executable, plan, '--foreground', cpu, '--background', cpu,
                                     '--batch',role,'--',sys.executable,'-c',
                                     'import os; print(os.sched_getscheduler(0),os.nice(0))'],
                                    capture_output=True,text=True)
            if role == 'foreground':
                self.assertEqual(result.returncode,2)
            else:
                self.assertEqual(result.returncode,0,result.stderr)
                self.assertEqual(list(map(int,result.stdout.split())),[os.SCHED_BATCH,max(before[1],10)])
        self.assertEqual((os.sched_getscheduler(0),os.nice(0)),before)

    def test_deferrable_only(self):
        before = os.sched_getscheduler(0)
        cpu = str(min(os.sched_getaffinity(0)))
        for flags in (['--idle','background'], ['--idle','foreground'], ['--idle','--batch','background']):
            r = subprocess.run([sys.executable,plan,'--foreground',cpu,'--background',cpu,*flags,
                                '--',sys.executable,'-c','import os;print(os.sched_getscheduler(0))'],
                               capture_output=True,text=True)
            if flags==['--idle','background']:
                self.assertEqual(r.returncode,0,r.stderr)
                self.assertEqual(int(r.stdout),os.SCHED_IDLE)
            else:
                self.assertEqual(r.returncode,2)
        self.assertEqual(os.sched_getscheduler(0),before)

    def test_refuse(self):
        for bad in ('0','-1','','2,2','1,','99999999'):
            result = self.launch('0',bad,'background')
            self.assertEqual(result.returncode,2)
            self.assertFalse(result.stdout)


if __name__=='__main__':
    unittest.main()
