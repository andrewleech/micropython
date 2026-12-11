# Run with the unix coverage build configured for the generic select loop.
try:
    import select

    SelectSignalStream().wait_active
except (ImportError, NameError, AttributeError):
    print("SKIP")
    raise SystemExit

import _thread
import micropython
import time

# A scheduled callback that re-enters the same poller must not disturb the outer
# poll's own view of the signal counter. The callback signals the stream and runs a
# zero-timeout poll inside the same set; that inner poll consumes the raise. The
# outer poll's readiness snapshot is per invocation, so it still sees the movement
# the inner poll consumed and asks the stream itself.

s = SelectSignalStream()
p = select.poll()
p.register(s, select.POLLIN)
inner = []


def cb(_):
    s.signal(select.POLLIN)
    inner.append(bool(p.poll(0)))


# The producer thread signals through the stream API from a thread; the scheduled
# callback then runs on the main thread, inside the outer poll's callback pump.
def producer():
    while not s.wait_active():
        time.sleep_ms(1)
    micropython.schedule(cb, None)


_thread.start_new_thread(producer, ())
t = time.ticks_ms()
outer = p.poll(250)
elapsed_ms = time.ticks_diff(time.ticks_ms(), t)

# The inner poll ran during the outer wait and observed the raise it created.
assert inner == [True], inner
# The outer poll must report the stream ready from its own readiness snapshot,
# well before its 250 ms deadline. Without the per-invocation snapshot the inner
# poll's consumption of the raise hides it from the outer pass and the wait runs
# to the deadline.
assert outer == [(s, select.POLLIN)], outer
assert elapsed_ms < 100, elapsed_ms
# The stream stays ready afterwards.
assert bool(p.poll(0)), p.poll(0)
print("reentrancy ok")
