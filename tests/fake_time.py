"""A fake clock that only the test's own thread sees (#312).

unittest.mock.patch.object(module.time, "sleep", ...) replaces time.sleep for the whole process,
because module.time is the one shared time module. Every other thread then reads the fake too: a
thread an earlier test left running, sleeping in a loop, advanced a test's fake time, and exact
elapsed-time checks failed (10.15 != 10 in test_workbench_startup, 35.28 > 31 in
test_workbench_restart). fake_time patches the same functions, but only the thread that entered
it gets the fake; every other thread keeps the real clock.
"""

import contextlib
import threading
import time
from unittest.mock import patch

# One fake_time block at a time: patch.object saves and restores the module-global functions, so
# two overlapping blocks on different threads could restore each other's patches out of order.
# Re-entrant, so a block may nest inside another on the same thread.
_PATCHING = threading.RLock()


@contextlib.contextmanager
def fake_time(monotonic=None, perf_counter=None, sleep=None):
    """Within the block, this thread's time.monotonic(), time.perf_counter() and time.sleep()
    call the given fakes; a fake left as None keeps the real function."""
    owner = threading.current_thread()

    def only_here(name, fake):
        real = getattr(time, name)

        def choose(*args):
            return (fake if threading.current_thread() is owner else real)(*args)

        return patch.object(time, name, side_effect=choose)

    with _PATCHING, contextlib.ExitStack() as stack:
        for name, fake in (
            ("monotonic", monotonic),
            ("perf_counter", perf_counter),
            ("sleep", sleep),
        ):
            if fake is not None:
                stack.enter_context(only_here(name, fake))
        yield


class SleepingThread:
    """For regression tests: a thread sleeping in a loop, as a thread an earlier test left
    running does. Use as a context manager; it stops and joins on exit."""

    def __init__(self, interval=0.05):
        self._interval = interval
        self._stop = threading.Event()
        self._slept = threading.Condition()
        self._count = 0
        self._thread = threading.Thread(target=self._run, daemon=True)

    def _run(self):
        while not self._stop.is_set():
            time.sleep(self._interval)  # resolved per call: a patched time.sleep is used
            with self._slept:
                self._count += 1
                self._slept.notify_all()

    def __enter__(self):
        self._thread.start()
        return self

    def __exit__(self, *exc):
        self._stop.set()
        self._thread.join(5)
        return False

    def sleep_twice(self, timeout=5):
        """Returns once two more sleeps finished: the second began after this call, so inside a
        fake_time block it ran under the patch."""
        with self._slept:
            target = self._count + 2
            if not self._slept.wait_for(lambda: self._count >= target, timeout):
                raise AssertionError("the sleeping thread did not sleep")
