# Test that every change that makes a non-blocking SPI or I2C stream ready wakes a
# blocked select.poll() or asyncio wait: completions, errors, the SPI deadline and
# aborts from a scheduled callback. With select event sources the poller asks the
# stream only after its signal, so a missing signal shows as a missed wake (a poll
# that times out after the stream became ready) or, for a wait in flight on a long
# transfer, as a wait that ends after completion (at the deadline or the timeout).
# The same checks pass with polling.
#
# The SPI deadline check stalls the transfer by clearing the eDMA request enables
# (DMA0 ERQ, i.MX RT105x). I2C uses an I2CTarget memory buffer on a second bus.
# requires: async slice target-wiring

try:
    import asyncio
    from asyncio import core
    import errno
    import machine
    import select
    import sys
    import time
    from machine import I2C, I2CTarget, SPI, Pin
    from target_wiring import (
        spi_loopback_args,
        spi_loopback_kwargs,
        i2c_nonblocking_controller_args,
        i2c_nonblocking_controller_kwargs,
        i2c_nonblocking_target_args,
        i2c_nonblocking_target_kwargs,
        i2c_nonblocking_pins,
    )
except ImportError:
    print("SKIP")
    raise SystemExit

if (
    "ARCH MIX" not in sys.implementation._machine
    or spi_loopback_args != (0,)
    or spi_loopback_kwargs
):
    print("SKIP")
    raise SystemExit

TRANSFERS = 5000
ERRORS = 200
SETS = 100
WAKE_TIMEOUT_MS = 250
INFLIGHT = 5
INFLIGHT_TIMEOUT_MS = 1000
LATE_US = 3000
EARLY_US = 2000
SPI_LONG = 16384
I2C_LONG = 240
SPI_BAUD = 4_000_000
SPI_LEN = 64
I2C_FREQ = 100_000
I2C_LEN = 8
ADDR = 0x42
I2C_SCL, I2C_SDA = i2c_nonblocking_pins
WRONG_ADDR = 0x2A
PATTERN = bytes(i ^ 0x5A for i in range(256))
DMA0_ERQ = 0x400E800C


def open_spi(baudrate=SPI_BAUD):
    spi = SPI(*spi_loopback_args, baudrate=baudrate, **spi_loopback_kwargs)
    spi.setblocking(False)
    return spi


def open_i2c():
    i2c = I2C(*i2c_nonblocking_controller_args, freq=I2C_FREQ, **i2c_nonblocking_controller_kwargs)
    i2c.setblocking(False)
    return i2c


try:
    spi = open_spi()
    i2c = open_i2c()
except (AttributeError, OSError):
    print("SKIP")
    raise SystemExit
target_mem = bytearray(PATTERN)
target = I2CTarget(
    *i2c_nonblocking_target_args, addr=ADDR, mem=target_mem, **i2c_nonblocking_target_kwargs
)

spi_tx = (bytes(range(SPI_LEN)), bytes(255 - i for i in range(SPI_LEN)))
spi_rx = bytearray(SPI_LEN)
i2c_rx = bytearray(I2C_LEN)


def spi_start(i):
    assert spi.write_readinto(spi_tx[i & 1], spi_rx) == SPI_LEN


def spi_finish(i):
    assert spi.flush() is None
    assert spi_rx == spi_tx[i & 1], "SPI loopback data: check the MOSI-MISO jumper"


def i2c_offset(i):
    return (i * I2C_LEN) % 0xE0


def i2c_start(i):
    assert i2c.readfrom_mem_into(ADDR, i2c_offset(i), i2c_rx) == I2C_LEN


def i2c_finish(i):
    assert i2c.flush() is None
    off = i2c_offset(i)
    assert i2c_rx == PATTERN[off : off + I2C_LEN], "I2C data: check wiring"


def i2c_nack_start(i):
    assert i2c.writeto(WRONG_ADDR, b"\x00") == 1


def i2c_nack_finish(i):
    try:
        i2c.flush()
    except OSError as er:
        assert er.errno == errno.ENODEV, er.errno
    else:
        raise AssertionError("no NACK reported")


# A poll that returns empty after WAKE_TIMEOUT_MS is a missed wake: every transfer
# here ends within a few milliseconds.
def wait_poll(poller):
    missed = 0
    while not poller.poll(WAKE_TIMEOUT_MS):
        missed += 1
        assert missed < 4, "stream never became ready"
    return missed


def poll_run(dev, start, finish, n):
    poller = select.poll()
    poller.register(dev, select.POLLOUT)
    missed = 0
    for i in range(n):
        start(i)
        missed += wait_poll(poller)
        finish(i)
    poller.unregister(dev)
    return missed


def wait_writable(dev):
    yield core._io_queue.queue_write(dev)


async def async_run(dev, start, finish, n):
    missed = 0
    for i in range(n):
        start(i)
        while True:
            try:
                await asyncio.wait_for_ms(wait_writable(dev), WAKE_TIMEOUT_MS)
                break
            except asyncio.TimeoutError:
                missed += 1
                assert missed < 4, "stream never became ready"
        finish(i)
    return missed


def report(name, n, missed):
    print(name, n, "missed", missed)


# Long transfers, so that the wait is in flight when the stream becomes ready: SPI 16 KB
# at 4 MHz (about 41 ms), I2C 240-byte memory read at 100 kHz (about 22 ms). The short
# transfers above can finish before the first poll pass asks the stream.
spi_long_tx = bytes((i * 7) & 0xFF for i in range(SPI_LONG))
spi_long_rx = bytearray(SPI_LONG)
i2c_long_rx = bytearray(I2C_LONG)


def spi_long_start(i):
    assert spi.write_readinto(spi_long_tx, spi_long_rx) == SPI_LONG


def spi_long_finish(i):
    assert spi.flush() is None
    assert spi_long_rx == spi_long_tx


def i2c_long_start(i):
    assert i2c.readfrom_mem_into(ADDR, 0, i2c_long_rx) == I2C_LONG


def i2c_long_finish(i):
    assert i2c.flush() is None
    assert i2c_long_rx == PATTERN[:I2C_LONG]


def reap(dev):
    while True:
        try:
            dev.flush()
            return
        except OSError as er:
            if er.errno != errno.EAGAIN:
                raise er


# Time from the start call to completion, found by spinning on flush() without select.
def completion_us(dev, start, finish):
    best = None
    for i in range(3):
        t0 = time.ticks_us()
        start(i)
        reap(dev)
        t = time.ticks_diff(time.ticks_us(), t0)
        finish(i)
        best = t if best is None else min(best, t)
    return best


# A wait must end at completion: not before it (readiness reported early) and not after
# it (the stream asked only on a later signal, the deadline or the timeout).
def classify(elapsed, done_us, counts):
    if elapsed is None or elapsed > done_us + LATE_US:
        counts[0] += 1
    elif elapsed < done_us - EARLY_US:
        counts[1] += 1


def inflight_poll(name, dev, start, finish):
    done_us = completion_us(dev, start, finish)
    poller = select.poll()
    poller.register(dev, select.POLLOUT)
    counts = [0, 0]
    for i in range(INFLIGHT):
        t0 = time.ticks_us()
        start(i)
        res = poller.poll(INFLIGHT_TIMEOUT_MS)
        classify(time.ticks_diff(time.ticks_us(), t0) if res else None, done_us, counts)
        reap(dev)
        finish(i)
    poller.unregister(dev)
    print(name, "poll in-flight", INFLIGHT, "late", counts[0], "early", counts[1])
    return counts == [0, 0]


async def inflight_async(name, dev, start, finish):
    done_us = completion_us(dev, start, finish)
    counts = [0, 0]
    for i in range(INFLIGHT):
        t0 = time.ticks_us()
        start(i)
        try:
            await asyncio.wait_for_ms(wait_writable(dev), INFLIGHT_TIMEOUT_MS)
            elapsed = time.ticks_diff(time.ticks_us(), t0)
        except asyncio.TimeoutError:
            elapsed = None
        classify(elapsed, done_us, counts)
        reap(dev)
        finish(i)
    print(name, "asyncio in-flight", INFLIGHT, "late", counts[0], "early", counts[1])
    return counts == [0, 0]


async def inflight_async_all():
    ok = await inflight_async("spi", spi, spi_long_start, spi_long_finish)
    return await inflight_async("i2c", i2c, i2c_long_start, i2c_long_finish) and ok


def inflight_all():
    ok = inflight_poll("spi", spi, spi_long_start, spi_long_finish)
    ok = inflight_poll("i2c", i2c, i2c_long_start, i2c_long_finish) and ok
    ok = asyncio.run(inflight_async_all()) and ok
    assert ok, "a wait did not end at completion"


# A second poll set registers (re-arm) or unregisters the stream from a scheduled
# callback while this set waits on a long transfer; the stream must stay armed for
# the set still waiting, so the wait must still end at completion.
def shared_run(name, dev, start, finish, n):
    done_us = completion_us(dev, start, finish)
    keep = select.poll()
    keep.register(dev, select.POLLOUT)
    counts = [0, 0]
    in_flight = 0
    cb_us = [0]

    for i in range(n):
        other = select.poll()
        if not i & 1:
            other.register(dev, select.POLLOUT)

        def change(t, i=i, other=other):
            if i & 1:
                other.register(dev, select.POLLOUT)
            else:
                other.unregister(dev)
            cb_us[0] = time.ticks_us()

        cb_us[0] = 0
        t0 = time.ticks_us()
        timer = machine.Timer(-1, mode=machine.Timer.ONE_SHOT, period=3, callback=change)
        start(i)
        res = keep.poll(INFLIGHT_TIMEOUT_MS)
        t1 = time.ticks_us()
        timer.deinit()
        classify(time.ticks_diff(t1, t0) if res else None, done_us, counts)
        if cb_us[0] and time.ticks_diff(t1, cb_us[0]) > 0:
            in_flight += 1
        if i & 1 and cb_us[0]:
            other.unregister(dev)
        reap(dev)
        finish(i)
    keep.unregister(dev)
    assert in_flight == n, "callback ran outside the wait %d times" % (n - in_flight)
    print(name, "shared", n, "late", counts[0], "early", counts[1])
    assert counts == [0, 0]


# A scheduled callback aborts the transfer while poll() waits; no completion follows.
def abort_run(name, dev, start, abort, wire_ms):
    poller = select.poll()
    poller.register(dev, select.POLLOUT)
    timer = machine.Timer(-1, mode=machine.Timer.ONE_SHOT, period=5, callback=lambda t: abort())
    t0 = time.ticks_ms()
    start()
    res = poller.poll(WAKE_TIMEOUT_MS)
    elapsed = time.ticks_diff(time.ticks_ms(), t0)
    timer.deinit()
    poller.unregister(dev)
    assert res, name + " abort did not wake the poll"
    assert elapsed < wire_ms, (name, elapsed)
    print(name, "abort wakes poll")


def spi_deadline():
    # 1024 bytes at 100 kHz with the default inter-frame gap: about 103 ms on the wire,
    # so the driver deadline is about 306 ms after the start.
    global spi
    spi = open_spi(100_000)
    tx = bytes(1024)
    rx = bytearray(1024)
    poller = select.poll()
    poller.register(spi, select.POLLOUT)
    erq = machine.mem32[DMA0_ERQ]
    t0 = time.ticks_ms()
    assert spi.write_readinto(tx, rx) == 1024
    machine.mem32[DMA0_ERQ] = 0
    res = poller.poll(3000)
    elapsed = time.ticks_diff(time.ticks_ms(), t0)
    assert res, "deadline did not wake the poll"
    assert 250 <= elapsed <= 600, elapsed
    try:
        spi.flush()
    except OSError as er:
        assert er.errno == errno.ETIMEDOUT, er.errno
    else:
        raise AssertionError("stalled transfer reported no error")
    machine.mem32[DMA0_ERQ] = erq
    poller.unregister(spi)
    spi = open_spi()
    print("spi deadline wakes poll")


def spi_abort():
    global spi
    spi = open_spi(100_000)
    tx = bytes(1024)
    rx = bytearray(1024)
    abort_run("spi", spi, lambda: spi.write_readinto(tx, rx), spi.deinit, 100)
    spi = open_spi()


def i2c_abort():
    global i2c
    rx = bytearray(240)  # about 22 ms on the wire at 100 kHz
    abort_run("i2c", i2c, lambda: i2c.readfrom_mem_into(ADDR, 0, rx), i2c.deinit, 20)
    # The read was cut off mid-byte, so the target may hold SDA low. Clock it out with
    # nine SCL pulses (it sees a NACK) and send a STOP.
    scl = Pin(I2C_SCL, Pin.OPEN_DRAIN, Pin.PULL_UP, value=1)
    sda = Pin(I2C_SDA, Pin.OPEN_DRAIN, Pin.PULL_UP, value=1)
    for _ in range(9):
        scl(0)
        time.sleep_us(10)
        scl(1)
        time.sleep_us(10)
    scl(0)
    sda(0)
    time.sleep_us(10)
    scl(1)
    time.sleep_us(10)
    sda(1)
    i2c = I2C(*i2c_nonblocking_controller_args, freq=I2C_FREQ, **i2c_nonblocking_controller_kwargs)
    assert ADDR in i2c.scan()
    i2c.setblocking(False)


async def async_main():
    report("spi asyncio", TRANSFERS, await async_run(spi, spi_start, spi_finish, TRANSFERS))
    report("i2c asyncio", TRANSFERS, await async_run(i2c, i2c_start, i2c_finish, TRANSFERS))
    report(
        "i2c nack asyncio", ERRORS, await async_run(i2c, i2c_nack_start, i2c_nack_finish, ERRORS)
    )


try:
    inflight_all()
    report("spi poll", TRANSFERS, poll_run(spi, spi_start, spi_finish, TRANSFERS))
    report("i2c poll", TRANSFERS, poll_run(i2c, i2c_start, i2c_finish, TRANSFERS))
    report("i2c nack poll", ERRORS, poll_run(i2c, i2c_nack_start, i2c_nack_finish, ERRORS))
    asyncio.run(async_main())
    shared_run("spi", spi, spi_long_start, spi_long_finish, SETS)
    shared_run("i2c", i2c, i2c_long_start, i2c_long_finish, SETS)
    spi_deadline()
    spi_abort()
    i2c_abort()
    report("spi poll after", 100, poll_run(spi, spi_start, spi_finish, 100))
    report("i2c poll after", 100, poll_run(i2c, i2c_start, i2c_finish, 100))
finally:
    spi.deinit()
    i2c.deinit()
    target.deinit()
