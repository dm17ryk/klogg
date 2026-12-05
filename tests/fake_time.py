"""A fake clock that only the test's own thread sees (#312).

unittest.mock.patch.object(module.time, "sleep", ...) replaces time.sleep for the whole process,
because module.time is the one shared time module. Every other thread then reads the fake too: a
daemon thread an earlier test left polling with time.sleep(0.05) advanced a test's fake time, and
an exact elapsed-time check failed (10.15 != 10). fake_time patches the same functions, but only
the thread that entered it gets the fake; every other thread keeps the real clock.
"""

import contextlib
import threading
import time
from unittest.mock import patch


@contextlib.contextmanager
def fake_time(monotonic=None, sleep=None):
    """Within the block, this thread's time.monotonic() and time.sleep() call the given fakes."""
    owner = threading.current_thread()
    real_monotonic, real_sleep = time.monotonic, time.sleep

    def fake_monotonic():
        if threading.current_thread() is owner:
            return monotonic()
        return real_monotonic()

    def fake_sleep(delay):
        if threading.current_thread() is owner:
            sleep(delay)
        else:
            real_sleep(delay)

    with contextlib.ExitStack() as stack:
        if monotonic is not None:
            stack.enter_context(patch.object(time, "monotonic", side_effect=fake_monotonic))
        if sleep is not None:
            stack.enter_context(patch.object(time, "sleep", side_effect=fake_sleep))
        yield
