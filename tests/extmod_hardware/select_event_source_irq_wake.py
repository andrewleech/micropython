# Measure hard-IRQ to wake latency through a select SOURCE_SIGNAL stream on mimxrt and
# check that no wakes are missed, with deadline controls. The output is PASS, or the
# measurements and FAIL.
#
# The timer source needs no wiring. If target_wiring defines event_source_pin, an
# external square wave on that pin is also used as a source that is not in phase with
# SysTick. That alone does not show that any raise landed between the waiter's last
# readiness check and its sleep; this test does not count such cases.
#
# A wake is late if it took over LATE_US. The poll and asyncio trials fail on any late
# wake. In the nested trial the outer wake waits for the inner poll, so its late count is
# reported only; that trial fails instead if the outer poll does not return within
# LATE_US of an inner poll during which its IRQ landed.
# requires: slice
try:
    import asyncio
    import gc
    import io
    import machine
    import micropython
    import select
    import sys
    import time
    from array import array
except ImportError:
    print("SKIP")
    raise SystemExit

if sys.platform != "mimxrt":
    print("SKIP")
    raise SystemExit

try:
    from target_wiring import event_source_pin
except (ImportError, AttributeError):
    event_source_pin = None

# The expected output is only PASS. Measurements are kept and printed on failure; set
# VERBOSE to print them as they are produced.
VERBOSE = False
lines = []


def log(*args):
    if VERBOSE:
        print(*args)
    else:
        lines.append(args)


EVENTS = 10000
TIMER_PERIOD_MS = 2
WAKE_TIMEOUT_MS = 250
LATE_US = 500
MP_STREAM_POLL = 3

# A collection of a large heap pauses for milliseconds (about 5 ms for 32 MB on the Arch
# Mix), which would read as late or coalesced wakes. Each trial starts from a collected
# heap and, where the heap is large enough, runs with automatic collection held off.
GC_HOLD = gc.mem_free() > 8_000_000

micropython.alloc_emergency_exception_buf(128)
flag = asyncio.ThreadSafeFlag()
other_flag = asyncio.ThreadSafeFlag()
irq_count = 0
irq_time = array("I", [0])
latency = array("H", bytes(2 * EVENTS))


def irq(_):
    global irq_count
    irq_time[0] = time.ticks_us()
    irq_count += 1
    flag.set()


def other_irq(_):
    global irq_count
    irq_count += 1
    other_flag.set()


class TimerSource:
    name = "timer"

    def __init__(self, period=TIMER_PERIOD_MS):
        self.period = period

    def start(self, callback=irq, period=None, mode=machine.Timer.PERIODIC):
        period = period or self.period
        self.timer = machine.Timer(-1, mode=mode, period=period, callback=callback, hard=True)

    def stop(self):
        self.timer.deinit()


class PinSource:
    name = "pin"

    def __init__(self, pin):
        self.pin = machine.Pin(pin, machine.Pin.IN)

    def start(self):
        self.pin.irq(irq, machine.Pin.IRQ_RISING, hard=True)

    def stop(self):
        self.pin.irq(None)


# A never-ready stream without a wake source. Registered next to the flag it forces the
# bounded-sweep path, and its POLL count is the number of readiness sweeps.
class SweepCounter(io.IOBase):
    def __init__(self):
        self.sweeps = 0

    def ioctl(self, req, arg):
        if req == MP_STREAM_POLL:
            self.sweeps += 1
        return 0


# Read the IRQ count and stamp, and clear the flag, with no IRQ in between. Retries rather
# than masking interrupts: a scheduled callback can run inside a masked section, and a
# poll in that callback would then sleep in WFE with nothing able to wake it.
def snapshot(clear):
    while True:
        count = irq_count
        stamp = irq_time[0]
        now = time.ticks_us()
        if clear:
            flag.clear()
        if irq_count == count:
            return count, stamp, now


def reset_counts():
    global irq_count
    flag.clear()
    irq_count = 0


def gc_hold():
    gc.collect()
    if GC_HOLD:
        gc.disable()


def summary(mode, source, n, target, missed, timeouts, sweeps, check_late=True):
    values = sorted(latency[:n])
    late = sum(1 for v in values if v > LATE_US)
    if n:
        dist = (
            values[0],
            values[n // 2],
            values[n * 90 // 100],
            values[n * 99 // 100],
            values[n * 999 // 1000],
            values[-1],
        )
    else:
        dist = None
    log(
        mode,
        source.name,
        "irqs",
        irq_count,
        "wakes",
        n,
        "missed",
        missed,
        "timeouts",
        timeouts,
        "late",
        late,
        "sweeps",
        sweeps,
        "latency_us_min_p50_p90_p99_p999_max",
        dist,
    )
    return missed == 0 and timeouts == 0 and n == target and (late == 0 or not check_late)


def wait_loop(source, target, wait, after=None):
    reset_counts()
    gc_hold()
    n = 0
    missed = 0
    timeouts = 0
    previous = 0
    source.start()
    try:
        while n < target:
            if not wait():
                timeouts += 1
                break
            current, stamp, now = snapshot(True)
            missed += max(0, current - previous - 1)
            previous = current
            latency[n] = min(time.ticks_diff(now, stamp), 0xFFFF)
            if after:
                after(stamp, now)
            n += 1
    finally:
        source.stop()
        gc.enable()
    return n, missed, timeouts


def poll_trial(source, swept):
    poller = select.poll()
    poller.register(flag, select.POLLIN)
    counter = None
    if swept:
        counter = SweepCounter()
        poller.register(counter, select.POLLIN)
    n, missed, timeouts = wait_loop(source, EVENTS, lambda: poller.poll(WAKE_TIMEOUT_MS))
    mode = "poll_swept" if swept else "poll"
    return summary(mode, source, n, EVENTS, missed, timeouts, counter and counter.sweeps)


# Nested polls: a scheduled callback runs its own poll, on a separate poller, inside the
# outer wait. When the outer flag's IRQ lands during that inner poll, the outer poll must
# return within LATE_US of the inner poll returning. Re-entry into the same poller is not
# covered.
def nested_trial(source, target):
    inner_flag = asyncio.ThreadSafeFlag()
    inner = select.poll()
    inner.register(inner_flag, select.POLLIN)
    inner_polls = [0]
    span = array("I", [0, 0])  # ticks_us at the start and end of the latest inner poll
    during = [0, 0, 0]  # IRQs during an inner poll, late outer returns, worst gap in us

    def soft_callback(_):
        span[0] = time.ticks_us()
        inner.poll(2)
        span[1] = time.ticks_us()
        inner_polls[0] += 1

    def after(stamp, now):
        start = span[0]
        end = span[1]
        if time.ticks_diff(end, start) >= 0 and time.ticks_diff(stamp, start) >= 0:
            if time.ticks_diff(end, stamp) > 0:
                gap = time.ticks_diff(now, end)
                during[0] += 1
                if gap > LATE_US:
                    during[1] += 1
                during[2] = max(during[2], gap)

    poller = select.poll()
    poller.register(flag, select.POLLIN)
    soft = machine.Timer(-1, mode=machine.Timer.PERIODIC, period=3, callback=soft_callback)
    try:
        n, missed, timeouts = wait_loop(
            source, target, lambda: poller.poll(WAKE_TIMEOUT_MS), after
        )
    finally:
        soft.deinit()
    log(
        "nested",
        "inner_polls",
        inner_polls[0],
        "irqs_during_inner",
        during[0],
        "late_after_inner",
        during[1],
        "max_after_inner_us",
        during[2],
    )
    ok = summary("poll_nested", source, n, target, missed, timeouts, None, False)
    return ok and during[0] > 0 and during[1] == 0


async def async_trial(source):
    reset_counts()
    gc_hold()
    n = 0
    missed = 0
    timeouts = 0
    previous = 0
    source.start()
    try:
        while n < EVENTS:
            try:
                await asyncio.wait_for_ms(flag.wait(), WAKE_TIMEOUT_MS)
            except asyncio.TimeoutError:
                timeouts += 1
                break
            current, stamp, now = snapshot(False)
            missed += max(0, current - previous - 1)
            previous = current
            latency[n] = min(time.ticks_diff(now, stamp), 0xFFFF)
            n += 1
    finally:
        source.stop()
        gc.enable()
    return summary("asyncio", source, n, EVENTS, missed, timeouts, None)


# A blocked wait ends on the event, not at its deadline. The soft timer counts SysTick
# milliseconds, which are not in phase with ticks_ms, so the event may read one tick early.
def control_blocked_wake():
    reset_counts()
    poller = select.poll()
    poller.register(flag, select.POLLIN)
    source = TimerSource()
    t0 = time.ticks_ms()
    source.start(period=100, mode=machine.Timer.ONE_SHOT)
    try:
        res = poller.poll(2000)
        elapsed = time.ticks_diff(time.ticks_ms(), t0)
        _, stamp, now = snapshot(True)
    finally:
        source.stop()
    wake_us = time.ticks_diff(now, stamp)
    ok = len(res) == 1 and irq_count == 1 and 99 <= elapsed <= 101 and wake_us <= LATE_US
    log(
        "control_blocked_wake",
        "elapsed_ms",
        elapsed,
        "irqs",
        irq_count,
        "ready",
        len(res),
        "latency_us",
        wake_us,
        "ok",
        ok,
    )
    return ok


# No source raises: each wait returns empty at its deadline. Deadlines are in whole
# ticks_ms, so the elapsed time may read one tick long.
def control_timeouts():
    reset_counts()
    poller = select.poll()
    poller.register(flag, select.POLLIN)
    ok = True
    for timeout in (0, 1, 2, 5, 20, 100, 500):
        worst = 0
        for _ in range(5):
            t0 = time.ticks_ms()
            res = poller.poll(timeout)
            elapsed = time.ticks_diff(time.ticks_ms(), t0)
            worst = max(worst, elapsed - timeout)
            ok = ok and not res and timeout <= elapsed <= timeout + 1
        log("control_no_event", "timeout_ms", timeout, "worst_overshoot_ms", worst)
    ok = ok and not flag.is_set() and irq_count == 0
    log("control_no_event", "ok", ok)
    return ok


# Another SOURCE_SIGNAL stream raises throughout, so the signal count moves and the
# waiter re-asks its own entry, which must stay not ready until the deadline.
def control_other_source():
    reset_counts()
    other_flag.clear()
    other = select.poll()
    other.register(other_flag, select.POLLIN)  # arms other_flag's wake callback
    poller = select.poll()
    poller.register(flag, select.POLLIN)
    source = TimerSource()
    t0 = time.ticks_ms()
    source.start(callback=other_irq, period=1)
    try:
        res = poller.poll(300)
        elapsed = time.ticks_diff(time.ticks_ms(), t0)
    finally:
        source.stop()
    other.unregister(other_flag)
    ok = not res and 300 <= elapsed <= 301 and irq_count >= 250 and not flag.is_set()
    log(
        "control_other_source",
        "elapsed_ms",
        elapsed,
        "other_irqs",
        irq_count,
        "ready",
        len(res),
        "ok",
        ok,
    )
    return ok


async def control_async_timeout():
    reset_counts()
    t0 = time.ticks_ms()
    timed_out = False
    try:
        await asyncio.wait_for_ms(flag.wait(), 100)
    except asyncio.TimeoutError:
        timed_out = True
    elapsed = time.ticks_diff(time.ticks_ms(), t0)
    ok = timed_out and 100 <= elapsed <= 102
    log("control_async_timeout", "elapsed_ms", elapsed, "timed_out", timed_out, "ok", ok)
    return ok


async def main():
    passed = control_blocked_wake()
    passed = control_timeouts() and passed
    passed = control_other_source() and passed
    passed = await control_async_timeout() and passed
    sources = [TimerSource()]
    if event_source_pin is not None:
        sources.append(PinSource(event_source_pin))
    for source in sources:
        passed = poll_trial(source, False) and passed
        passed = poll_trial(source, True) and passed
        passed = await async_trial(source) and passed
    # The outer IRQ period is longer than the inner polls can block the outer loop (up to
    # three queued 2 ms polls, and one more from Python before the counters are read), so
    # two IRQs do not land in one blocked stretch and read as a missed wake.
    passed = nested_trial(TimerSource(11), 1000) and passed
    return passed


try:
    import _asyncio

    native = isinstance(flag, _asyncio._ThreadSafeFlag)
except (ImportError, AttributeError):
    native = False
log("machine", sys.implementation._machine)
log("version", sys.version, sys.implementation.version)
log(
    "native_flag", native, "events", EVENTS, "timer_period_ms", TIMER_PERIOD_MS, "gc_hold", GC_HOLD
)
log("event_source_pin", event_source_pin)
log("cpu_hz", machine.freq())
log("systick_ctrl_load", hex(machine.mem32[0xE000E010]), hex(machine.mem32[0xE000E014]))
if asyncio.run(main()):
    print("PASS")
else:
    # Show the measurements to see why.
    for args in lines:
        print(*args)
    print("FAIL")
