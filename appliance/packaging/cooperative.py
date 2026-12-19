"""Optional checkpoints for deferrable CPU work outside locks and transactions."""
import time


class WorkBudget:
    """Give runnable peers a turn after 350 microseconds of wall time.

    Call between short, interruptible work units. This is a minimum pause,
    not a deadline. Each interval starts when sleep returns.
    """
    def __init__(self, clock=time.monotonic_ns, sleep=time.sleep):
        self.clock = clock
        self.sleep = sleep
        self.next_pause = clock() + 350_000

    def checkpoint(self):
        if self.clock() >= self.next_pause:
            self.sleep(0.0001)
            self.next_pause = self.clock() + 350_000
