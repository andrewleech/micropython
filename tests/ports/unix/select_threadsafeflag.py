# Test native ThreadSafeFlag registration and wakeups.
try:
    import gc
    import errno
    import micropython
    import time
    import select
    import _thread
    import _asyncio

    _asyncio._ThreadSafeFlag
    SelectSignalStream
except (ImportError, AttributeError, NameError):
    print("SKIP")
    raise SystemExit

IDLE_POLL_COUNT_MAX = 5

# An armed flag accepts the same pair and rejects different pairs without allocation.
probe = SelectSignalStream()
flag = _asyncio._ThreadSafeFlag()
register_source = probe.register_source
fresh = _asyncio._ThreadSafeFlag()
allocation_failed = False
micropython.heap_lock()
try:
    try:
        register_source(fresh, 0)
    except MemoryError:
        allocation_failed = True
finally:
    micropython.heap_unlock()
print("threadsafeflag unarmed allocation", "ok" if allocation_failed else "FAIL")
first = register_source(flag, 0)
micropython.heap_lock()
try:
    same = register_source(flag, 0)
    other_callback = register_source(flag, 1)
    other_context = register_source(flag, 2)
finally:
    micropython.heap_unlock()
if first == 0 and same == 0 and other_callback == errno.EBUSY and other_context == errno.EBUSY:
    print("threadsafeflag callback pairs ok")
else:
    print("threadsafeflag callback pairs FAIL:", first, same, other_callback, other_context)

# A rejected callback pair must use periodic polling even if its callback cannot wake us.
flag = _asyncio._ThreadSafeFlag()
assert register_source(flag, 3) == 0
p = select.poll()
p.register(probe, select.POLLIN)
p.register(flag, select.POLLIN)


def set_unbacked(flag):
    time.sleep_ms(30)
    flag.set()


_thread.start_new_thread(set_unbacked, (flag,))
t0 = time.ticks_ms()
ready = p.poll(1000)
dt = time.ticks_diff(time.ticks_ms(), t0)
if ready and ready[0][0] is flag and dt < 500:
    print("threadsafeflag callback mismatch fallback ok")
else:
    print("threadsafeflag callback mismatch fallback FAIL:", ready, dt)

probe = SelectSignalStream()
flag = _asyncio._ThreadSafeFlag()
p = select.poll()
p.register(probe, select.POLLIN)
p.register(flag, select.POLLIN)
p.poll(80)
pc = probe.poll_count()
p.unregister(flag)
p.unregister(probe)
if pc <= IDLE_POLL_COUNT_MAX:
    print("threadsafeflag declares signal source ok")
else:
    print("threadsafeflag declares signal source FAIL:", pc)


def set_after(flag, ms):
    time.sleep_ms(ms)
    flag.set()


def check_wake(flag, collect):
    probe = SelectSignalStream()
    poller = select.poll()
    poller.register(probe, select.POLLIN)
    poller.register(flag, select.POLLIN)
    if collect:
        gc.collect()
    _thread.start_new_thread(set_after, (flag, 50))
    t0 = time.ticks_ms()
    ready = poller.poll(2000)
    dt = time.ticks_diff(time.ticks_ms(), t0)
    return bool(ready) and dt < 500 and probe.poll_count() <= IDLE_POLL_COUNT_MAX


print(
    "threadsafeflag cross thread wake",
    "ok" if check_wake(_asyncio._ThreadSafeFlag(), False) else "FAIL",
)


def race_register(flag, gate, done, results):
    try:
        gate.acquire()
        gate.release()
        poller = select.poll()
        poller.register(flag, select.POLLIN)
        results.append(bool(poller.poll(1000)))
    finally:
        done.release()


def race_set(flag, gate, done):
    try:
        gate.acquire()
        gate.release()
        for _ in range(32):
            flag.set()
            flag.is_set()
            flag.clear()
        flag.set()
    finally:
        done.release()


race_ok = True
for _ in range(50):
    flag = _asyncio._ThreadSafeFlag()
    gate = _thread.allocate_lock()
    register_done = _thread.allocate_lock()
    set_done = _thread.allocate_lock()
    gate.acquire()
    register_done.acquire()
    set_done.acquire()
    results = []
    _thread.start_new_thread(race_register, (flag, gate, register_done, results))
    _thread.start_new_thread(race_set, (flag, gate, set_done))
    gate.release()
    poller = select.poll()
    poller.register(flag, select.POLLIN)
    t0 = time.ticks_ms()
    ready = bool(poller.poll(1000))
    elapsed = time.ticks_diff(time.ticks_ms(), t0)
    register_done.acquire()
    set_done.acquire()
    if not ready or elapsed >= 500 or results != [True] or not flag.is_set():
        race_ok = False

print("threadsafeflag registration race", "ok" if race_ok else "FAIL")
print(
    "threadsafeflag wake after gc",
    "ok" if check_wake(_asyncio._ThreadSafeFlag(), True) else "FAIL",
)
