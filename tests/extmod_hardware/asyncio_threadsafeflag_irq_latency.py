# Measure hard-IRQ to ThreadSafeFlag wake latency on STM32, without external wiring.
# The output is PASS, or the measurements and FAIL.
try:
    import asyncio
    import machine
    import micropython
    import pyb
    import select
    import sys
    import time
    from array import array
except ImportError:
    print("SKIP")
    raise SystemExit

if sys.platform != "pyboard" or "STM32" not in getattr(sys.implementation, "_machine", ""):
    print("SKIP")
    raise SystemExit

# The expected output is only PASS. Measurements are kept and printed on failure; set
# VERBOSE to print them as they are produced.
VERBOSE = False
lines = []


def log(*args):
    if VERBOSE:
        print(*args)
    else:
        lines.append(args)


micropython.alloc_emergency_exception_buf(128)
flag = asyncio.ThreadSafeFlag()
irq_count = 0
irq_time = array("I", [0])


def timer_irq(timer):
    global irq_count
    irq_time[0] = time.ticks_us()
    irq_count += 1
    flag.set()


def snapshot(clear):
    state = machine.disable_irq()
    try:
        count = irq_count
        stamp = irq_time[0]
        now = time.ticks_us()
        if clear:
            flag.clear()
    finally:
        machine.enable_irq(state)
    return count, stamp, now


def summary(mode, period_us, samples, missed, timeouts):
    values = sorted(samples)
    n = len(values)
    if n:
        log(
            mode,
            "period_us",
            period_us,
            "irqs",
            irq_count,
            "wakes",
            n,
            "missed",
            missed,
            "timeouts",
            timeouts,
            "latency_us_min_median_p99",
            values[0],
            values[n // 2],
            values[(n * 99 + 99) // 100 - 1],
        )
    else:
        log(
            mode,
            "period_us",
            period_us,
            "irqs",
            irq_count,
            "wakes",
            0,
            "missed",
            missed,
            "timeouts",
            timeouts,
            "latency_us_min_median_p99",
            None,
            None,
            None,
        )


def poll_trial(freq, target):
    global irq_count
    flag.clear()
    irq_count = 0
    samples = []
    missed = 0
    timeouts = 0
    previous = 0
    poller = select.poll()
    poller.register(flag, select.POLLIN)
    timer = pyb.Timer(4, freq=freq, hard=True, callback=timer_irq)
    try:
        while previous < target:
            events = poller.poll(250)
            if not events:
                timeouts += 1
                break
            current, stamp, now = snapshot(True)
            missed += max(0, current - previous - 1)
            previous = current
            samples.append(time.ticks_diff(now, stamp))
    finally:
        timer.deinit()
        poller.unregister(flag)
    missed += max(0, irq_count - previous)
    summary("poll", 1000000 // freq, samples, missed, timeouts)
    return missed == 0 and timeouts == 0 and len(samples) == target


async def async_trial(freq, target):
    global irq_count
    flag.clear()
    irq_count = 0
    samples = []
    missed = 0
    timeouts = 0
    previous = 0
    timer = pyb.Timer(4, freq=freq, hard=True, callback=timer_irq)
    try:
        while previous < target:
            try:
                await asyncio.wait_for_ms(flag.wait(), 250)
            except asyncio.TimeoutError:
                timeouts += 1
                break
            current, stamp, now = snapshot(False)
            missed += max(0, current - previous - 1)
            previous = current
            samples.append(time.ticks_diff(now, stamp))
    finally:
        timer.deinit()
    missed += max(0, irq_count - previous)
    summary("asyncio", 1000000 // freq, samples, missed, timeouts)
    return missed == 0 and timeouts == 0 and len(samples) == target


async def main():
    passed = True
    for freq in (500, 200, 100):
        passed = poll_trial(freq, 200) and passed
        passed = await async_trial(freq, 200) and passed
    return passed


log("machine", sys.implementation._machine)
log("flag_type", type(flag))
try:
    import _asyncio

    log("native_flag", isinstance(flag, _asyncio._ThreadSafeFlag))
except (ImportError, AttributeError):
    log("native_flag", False)
log("clocks", machine.freq())
log("systick_ctrl_load", hex(machine.mem32[0xE000E010]), hex(machine.mem32[0xE000E014]))
if asyncio.run(main()):
    print("PASS")
else:
    # Show the measurements to see why.
    for args in lines:
        print(*args)
    print("FAIL")
