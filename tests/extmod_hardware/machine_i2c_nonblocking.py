# Test non-blocking I2C using an I2CTarget memory buffer on a second bus.
# requires: async slice target-wiring

try:
    import asyncio
    from asyncio import core
    import errno
    import gc
    import select
    import time
    from machine import I2C, I2CTarget, Pin
    from target_wiring import (
        i2c_nonblocking_controller_args,
        i2c_nonblocking_controller_kwargs,
        i2c_nonblocking_target_args,
        i2c_nonblocking_target_kwargs,
        i2c_nonblocking_pins,
    )
except ImportError:
    print("SKIP")
    raise SystemExit


ADDR = 0x42
WRONG_ADDR = 0x2A
FREQ = 100000
SCRATCH = 0xF0
LONG = 240  # 240 bytes at 100 kHz stay on the wire for about 22 ms
PATTERN = bytes(i ^ 0x5A for i in range(256))
EXPECT = PATTERN[:LONG]
FINAL = b"AIO049-i2c-nb-OK"


def open_i2c():
    return I2C(*i2c_nonblocking_controller_args, freq=FREQ, **i2c_nonblocking_controller_kwargs)


def recover_bus():
    # A read aborted mid-byte can leave the target holding SDA low.
    scl = Pin(i2c_nonblocking_pins[0], Pin.OPEN_DRAIN, Pin.PULL_UP, value=1)
    sda = Pin(i2c_nonblocking_pins[1], Pin.OPEN_DRAIN, Pin.PULL_UP, value=1)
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


i2c = open_i2c()
try:
    i2c.setblocking(False)
except AttributeError:
    i2c.deinit()
    print("SKIP")
    raise SystemExit
except OSError as er:
    if er.errno != errno.EOPNOTSUPP:
        raise er
    i2c.deinit()
    print("SKIP")
    raise SystemExit
i2c.setblocking(True)
target_mem = bytearray(PATTERN)
target = I2CTarget(
    *i2c_nonblocking_target_args, addr=ADDR, mem=target_mem, **i2c_nonblocking_target_kwargs
)


def expect_errno(call, err):
    try:
        call()
    except OSError as er:
        assert er.errno == err, er.errno
        return
    raise AssertionError("no error, expected errno %d" % err)


def ready(mask):
    poller = select.poll()
    poller.register(i2c, select.POLLIN | select.POLLOUT)
    events = poller.poll(0)
    return bool(events and events[0][1] & mask)


def ready_both():
    # POLL_RD and POLL_WR mean the same thing for I2C.
    rd = ready(select.POLLIN)
    assert rd == ready(select.POLLOUT)
    return rd


def wait_ready():
    while not ready(select.POLLOUT):
        yield core._io_queue.queue_write(i2c)


def wait_done():
    while True:
        try:
            assert i2c.flush() is None
            return
        except OSError as er:
            if er.errno != errno.EAGAIN:
                raise er
        yield core._io_queue.queue_write(i2c)


async def done():
    await asyncio.wait_for_ms(wait_done(), 5000)


async def collect_error(err):
    await asyncio.wait_for_ms(wait_ready(), 5000)
    expect_errno(i2c.flush, err)
    assert i2c.flush() is None


async def read_mem(off, n):
    buf = bytearray(n)
    assert i2c.readfrom_mem_into(ADDR, off, buf) == n
    await done()
    return buf


async def read_check(off=0, n=8):
    assert await read_mem(off, n) == PATTERN[off : off + n]


irq_count = 0
irq_flag = False


def on_done(dev):
    global irq_count, irq_flag
    # Allocating here also checks that the callback runs as a soft IRQ.
    value = bytearray(1)
    irq_count += len(value)
    irq_flag = irq_flag or bool(dev.irq().flags() & I2C.IRQ_DONE)


def irq_reset():
    global irq_count, irq_flag
    irq_count = 0
    irq_flag = False


def blocking_checks():
    found = i2c.scan()
    assert ADDR in found, "I2C target 0x%02x not found: check wiring" % ADDR
    assert i2c.writeto(ADDR, b"") == 0
    assert i2c.writeto(ADDR, b"\x00", False) == 1
    assert i2c.readfrom(ADDR, 4) == PATTERN[:4]
    assert i2c.writeto(ADDR, b"\x00", False) == 1
    buf = bytearray(4)
    assert i2c.readfrom_into(ADDR, buf) is None
    assert buf == PATTERN[:4]
    assert i2c.readfrom_mem(ADDR, 8, 16) == PATTERN[8:24]
    buf = bytearray(16)
    assert i2c.readfrom_mem_into(ADDR, 8, buf) is None
    assert buf == PATTERN[8:24]
    assert i2c.writeto_mem(ADDR, SCRATCH, b"blocking-scratch") is None
    assert i2c.readfrom_mem(ADDR, SCRATCH, 16) == b"blocking-scratch"
    assert i2c.writevto(ADDR, [bytes([SCRATCH]), b"blk", b"vec"]) == 7
    assert i2c.readfrom_mem(ADDR, SCRATCH, 6) == b"blkvec"
    expect_errno(lambda: i2c.writeto(WRONG_ADDR, b"x"), errno.ENODEV)
    assert ready_both()
    assert i2c.flush() is None


blocking_checks()
print("blocking scan")


async def counter():
    global ticks
    while running:
        ticks += 1
        await asyncio.sleep_ms(1)


ticks = 0
running = False


def start_read_dropped():
    # The only reference to the receive buffer is dropped on return.
    buf = bytearray(LONG)
    assert i2c.readfrom_mem_into(ADDR, 0, buf) == LONG


def start_write_dropped():
    # Writes the register file with its own contents, so a corrupted source shows.
    buf = bytearray(b"\x00" + PATTERN)
    assert i2c.writeto(ADDR, buf) == len(PATTERN) + 1


async def main():
    global i2c, running, ticks
    i2c.setblocking(False)
    i2c.irq(on_done, trigger=I2C.IRQ_DONE)
    assert ready_both()
    assert i2c.flush() is None
    print("poll idle")

    # Another task must run while the transaction is on the wire. A blocking
    # implementation returns from the start call only after the transaction, so
    # the bus is not busy when the start returns and the heartbeat does not run.
    buf = bytearray(LONG)
    irq_reset()
    running = True
    counter_task = asyncio.create_task(counter())
    await asyncio.sleep_ms(3)
    ticks = 0
    started = time.ticks_ms()
    started_us = time.ticks_us()
    assert i2c.readfrom_mem_into(ADDR, 0, buf) == LONG
    start_us = time.ticks_diff(time.ticks_us(), started_us)
    assert start_us < 5000, "start call took %d us" % start_us
    assert not ready_both(), "transaction already finished when the start call returned"
    try:
        i2c.flush()
        raise AssertionError("flush did not report EAGAIN")
    except OSError as er:
        assert er.errno == errno.EAGAIN
    try:
        i2c.setblocking(True)
        raise AssertionError("mode switch accepted during transaction")
    except OSError as er:
        assert er.errno == errno.EAGAIN
    # A second start while one is in flight returns None and starts nothing.
    assert i2c.writeto(ADDR, b"x") is None
    assert i2c.writeto(ADDR, b"") is None
    assert i2c.writevto(ADDR, [b"x", b"y"]) is None
    assert i2c.readfrom_into(ADDR, bytearray(1)) is None
    assert i2c.readfrom_mem_into(ADDR, 0, bytearray(1)) is None
    assert i2c.writeto_mem(ADDR, SCRATCH, b"x") is None
    assert not ready_both()
    await done()
    elapsed = time.ticks_diff(time.ticks_ms(), started)
    running = False
    await counter_task
    assert elapsed > 10 and ticks >= elapsed // 4, (elapsed, ticks)
    assert buf == EXPECT
    assert ready_both()
    await asyncio.sleep_ms(10)
    assert irq_count == 1 and irq_flag
    print("start, poll, liveness")
    print("second start refused")

    # Each write form returns the payload length and finishes with POLL ready.
    assert i2c.writeto(ADDR, b"") == 0
    await done()
    assert i2c.writeto(ADDR, bytes([SCRATCH]) + b"nbwrite1") == 9
    await done()
    assert await read_mem(SCRATCH, 8) == b"nbwrite1"
    assert i2c.writeto_mem(ADDR, SCRATCH, b"mem-wr!!") == 8
    await done()
    assert await read_mem(SCRATCH, 8) == b"mem-wr!!"
    assert i2c.writevto(ADDR, [bytes([SCRATCH]), b"vec", b"-tor"]) == 8
    await done()
    assert await read_mem(SCRATCH, 7) == b"vec-tor"
    print("write forms")

    # Each read form returns the length. stop=False holds the bus, then the
    # next call uses a repeated START.
    assert i2c.writeto(ADDR, b"\x00", False) == 1
    await done()
    buf = bytearray(16)
    assert i2c.readfrom_into(ADDR, buf) == 16
    await done()
    assert buf == PATTERN[:16]
    await read_check(0x20, 32)
    print("read forms")

    # Calls that would block or have no caller buffer to own are refused.
    expect_errno(lambda: i2c.readfrom(ADDR, 4), errno.EOPNOTSUPP)
    expect_errno(lambda: i2c.readfrom_mem(ADDR, 0, 4), errno.EOPNOTSUPP)
    expect_errno(i2c.scan, errno.EOPNOTSUPP)
    assert ready_both()
    print("non-blocking refusals")

    # An address NACK is reported by flush() once; the bus is released and the
    # next transaction succeeds.
    bad_starts = (
        (lambda: i2c.writeto(WRONG_ADDR, b"\x00\x01"), 2),
        (lambda: i2c.writeto(WRONG_ADDR, b""), 0),
        (lambda: i2c.writevto(WRONG_ADDR, [b"\x00", b"\x01"]), 2),
        (lambda: i2c.readfrom_into(WRONG_ADDR, bytearray(4)), 4),
        (lambda: i2c.readfrom_mem_into(WRONG_ADDR, 0, bytearray(4)), 4),
        (lambda: i2c.writeto_mem(WRONG_ADDR, 0, b"\x01\x02"), 2),
    )
    for start, length in bad_starts:
        irq_reset()
        assert start() == length
        await collect_error(errno.ENODEV)
        assert ready_both()
        await asyncio.sleep_ms(10)
        assert irq_count == 1 and irq_flag
        await read_check()
    print("address NACK flush")

    # An unreported error makes the next start raise it and start nothing.
    before = await read_mem(SCRATCH, 8)
    for start, length in bad_starts[:2] + bad_starts[3:5]:
        irq_reset()
        assert start() == length
        await asyncio.wait_for_ms(wait_ready(), 5000)
        expect_errno(lambda: i2c.writeto(ADDR, bytes([SCRATCH]) + b"NOT SENT"), errno.ENODEV)
        assert ready_both()
        assert i2c.flush() is None
        await asyncio.sleep_ms(10)
        assert irq_count == 1 and irq_flag, irq_count
        assert await read_mem(SCRATCH, 8) == before
        assert i2c.writeto(ADDR, b"") == 0
        await done()
    print("address NACK next call")

    # One IRQ per completed transaction.
    irq_reset()
    for _ in range(5):
        await read_check()
        await asyncio.sleep_ms(1)
    await asyncio.sleep_ms(20)
    assert irq_count == 5 and irq_flag, irq_count
    print("irq once per completion")

    # Buffers are retained by the driver after the caller dropped them.
    for start in (start_read_dropped, start_write_dropped):
        poison = []
        gc.collect()
        t = time.ticks_ms()
        start()
        gc.collect()
        gc_ms = time.ticks_diff(time.ticks_ms(), t)
        assert not ready_both() or gc_ms >= 10, "transaction ended before gc.collect"
        for _ in range(8):
            gc.collect()
            poison.append(bytearray(b"\xee" * LONG))
            await asyncio.sleep_ms(1)
        await done()
        assert all(p == b"\xee" * LONG for p in poison)
        assert await read_mem(0, LONG) == EXPECT
        del poison
    print("gc stress")

    # deinit() aborts a transaction in flight; the bus is usable again through
    # a new object, and the aborted transaction never reports.
    irq_reset()
    buf = bytearray(LONG)
    assert i2c.readfrom_mem_into(ADDR, 0, buf) == LONG
    i2c.deinit()
    await asyncio.sleep_ms(50)
    assert irq_count == 0
    recover_bus()
    i2c = open_i2c()
    assert ADDR in i2c.scan()
    assert i2c.readfrom_mem(ADDR, 0, 16) == PATTERN[:16]
    i2c.setblocking(False)
    await read_check(0, LONG)
    print("deinit in flight")

    # A new object for the same peripheral also aborts a transaction in flight
    # and starts in blocking mode.
    buf = bytearray(LONG)
    assert i2c.readfrom_mem_into(ADDR, 0, buf) == LONG
    i2c = open_i2c()
    assert ready_both()
    recover_bus()
    i2c = open_i2c()
    assert ADDR in i2c.scan()
    assert i2c.readfrom_mem(ADDR, 0, 16) == PATTERN[:16]
    print("constructor in flight")

    # The mode switch works in both directions and blocking mode is unchanged.
    i2c.setblocking(False)
    i2c.irq(on_done, trigger=I2C.IRQ_DONE)
    await read_check()
    i2c.irq(None)
    i2c.setblocking(True)
    assert i2c.flush() is None
    assert ready_both()
    blocking_checks()
    assert i2c.writeto_mem(ADDR, SCRATCH, FINAL) is None
    assert i2c.readfrom_mem(ADDR, SCRATCH, 16) == FINAL
    print("blocking mode restored")


try:
    asyncio.run(main())
finally:
    i2c.deinit()
    target.deinit()
