# Run with the unix coverage build configured for the generic select loop.
try:
    import gc
    import io
    import micropython
    import select

    s = SelectSignalStream()
    s.on_wait
except (ImportError, AttributeError, NameError):
    print("SKIP")
    raise SystemExit

import _thread
import time

s = SelectSignalStream()
p = select.poll()
p.register(s, select.POLLIN)
started = _thread.allocate_lock()
started.acquire()
finished = _thread.allocate_lock()
finished.acquire()
observed = []


def signal_from_thread():
    started.release()
    active = s.wait_active()
    while not active:
        time.sleep_ms(1)
        active = s.wait_active()
    observed.append(active)
    time.sleep_ms(10)
    observed.append(s.wait_active())
    s.signal(select.POLLIN)
    finished.release()


_thread.start_new_thread(signal_from_thread, ())
started.acquire()
assert p.poll(10000) == [(s, select.POLLIN)]
finished.acquire()
assert observed == [True, True]
p.unregister(s)

s = SelectSignalStream()

p = select.poll()
p.register(s, select.POLLIN)
s.signal(select.POLLIN)
assert p.poll(0) == [(s, select.POLLIN)]
s.signal(0)
s.on_poll(select.POLLIN)
assert p.poll(1000) == [(s, select.POLLIN)]
s.signal(0)
s.on_wait(select.POLLIN)
assert p.poll(1000) == [(s, select.POLLIN)]
s.signal(0)
s.on_wait(0)
before = s.poll_count()
assert p.poll(10) == []
assert s.poll_count() - before <= 3

# A pure no-event wait must expire rather than return early or spin.
before = s.poll_count()
start = time.ticks_ms()
assert p.poll(20) == []
assert time.ticks_diff(time.ticks_ms(), start) >= 20
assert s.poll_count() - before <= 2

# The indefinite hook is woken by a signal injected at the wait boundary.
s.on_wait(select.POLLIN)
assert p.poll() == [(s, select.POLLIN)]
s.signal(0)

# A degraded wake claim must use bounded sweeps.
s.set_degraded(True)
s.on_poll(select.POLLIN)
assert p.poll(1000) == [(s, select.POLLIN)]
s.signal(0)
start = time.ticks_ms()
assert p.poll(10) == []
assert time.ticks_diff(time.ticks_ms(), start) >= 10
s.set_degraded(False)

# SOURCE_FD plus SOURCE_SIGNAL requires sweeping when only the fd changes.
fd_stream = SelectSignalStream(3)
fd_poll = select.poll()
fd_poll.register(fd_stream, select.POLLIN)
assert fd_poll.poll(1000) == [(fd_stream, select.POLLIN)]
fd_poll.unregister(fd_stream)
fd_stream.close()

# Each poll set retains its own observation and registration.
p2 = select.poll()
p2.register(s, select.POLLIN)
s.signal(select.POLLIN)
s.signal(select.POLLIN)
assert p.poll(0) == [(s, select.POLLIN)]
assert p2.poll(0) == [(s, select.POLLIN)]
p.unregister(s)
assert s.arm_count() == 1
s.signal(0)
s.on_wait(select.POLLIN)
assert p2.poll(1000) == [(s, select.POLLIN)]
p2.unregister(s)
assert s.arm_count() == 0

# An abandoned poll set does not leave a callback into collected poll storage.
p = select.poll()
p.register(s, select.POLLIN)
del p
gc.collect()
s.signal(select.POLLIN)
p = select.poll()
p.register(s, select.POLLIN)
assert p.poll(0) == [(s, select.POLLIN)]
p.unregister(s)


class Unsupported(io.IOBase):
    def __init__(self):
        self.count = 0

    def ioctl(self, op, arg):
        if op == 3:
            self.count += 1
            return 0
        return -1


# Unsupported-only sets use bounded sweeps until the timeout.
u = Unsupported()
probe = SelectSignalStream()
p = select.poll()
p.register(u, select.POLLIN)
probe.watch_wait()
start = time.ticks_ms()
assert p.poll(100) == []
assert time.ticks_diff(time.ticks_ms(), start) >= 100
assert probe.wait_timeout() == 1
assert u.count > 1
p.unregister(u)


class Delayed(Unsupported):
    def ioctl(self, op, arg):
        result = super().ioctl(op, arg)
        if op == 3 and self.count >= 2:
            return select.POLLIN
        return result


# Streams without a wake source can become ready between polling sweeps.
for timeout in (1000, None):
    u = Delayed()
    p = select.poll()
    p.register(u, select.POLLIN)
    assert p.poll(timeout) == [(u, select.POLLIN)]
    p.unregister(u)

u = Unsupported()
s = SelectSignalStream()
p = select.poll()
p.register(s, select.POLLIN)
p.register(u, select.POLLIN)
micropython.schedule(lambda _: s.signal(select.POLLIN), None)
assert p.poll(1000) == [(s, select.POLLIN)]
s.signal(0)
s.watch_wait()
assert p.poll(15) == []
assert s.wait_timeout() == 1
assert u.count > 1
assert s.poll_count() < u.count
p.unregister(s)
p.unregister(u)

# The temporary set used by select() unregisters on return.
s = SelectSignalStream()
s.set_ready(select.POLLIN)
assert select.select([s], [], [], 0) == ([s], [], [])
assert s.arm_count() == 0
print("generic select ok")
