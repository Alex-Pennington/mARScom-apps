from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'appliance/packaging'))
from cooperative import WorkBudget


class Checkpoints(unittest.TestCase):
    def test_boundary_and_late_resume(self):
        now = 0
        calls = []

        def sleep(seconds):
            nonlocal now
            calls.append(seconds)
            now += 2_000_000

        budget = WorkBudget(lambda: now, sleep)
        now += 349_999
        budget.checkpoint()
        self.assertEqual(calls, [])
        now += 1
        budget.checkpoint()
        budget.checkpoint()
        self.assertEqual(calls, [0.0001])
        now += 350_000
        budget.checkpoint()
        self.assertEqual(calls, [0.0001, 0.0001])


if __name__ == '__main__':
    unittest.main()
