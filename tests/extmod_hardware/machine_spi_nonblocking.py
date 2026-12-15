# Test non-blocking SPI with MOSI connected to MISO by the target wiring fixture.
# The blocking loopback check fails if the jumper is missing or the bus is in use.
# requires: async slice target-wiring

try:
    import asyncio
    from asyncio import core
    import errno
    import gc
    import select
    import time
    from machine import SPI
    from target_wiring import spi_loopback_args, spi_loopback_kwargs
except ImportError:
    print("SKIP")
    raise SystemExit

# STM32 may run faster than requested because its prescaler is limited to 256.
spi = SPI(*spi_loopback_args, baudrate=100000, **spi_loopback_kwargs)
try:
    spi.setblocking(False)
except AttributeError:
    spi.deinit()
    print("SKIP")
    raise SystemExit
except OSError as er:
    if er.errno != errno.EOPNOTSUPP:
        raise er
    spi.deinit()
    print("SKIP")
    raise SystemExit

closed = False

spi.setblocking(True)
probe = b"\x00\xff\xa5\x5a\x96\x69"
received = bytearray(len(probe))
assert spi.write_readinto(probe, received) is None
assert received == probe, "SPI loopback failed: check MOSI-MISO jumper"
print("blocking loopback")
spi.setblocking(False)


def start_tx(rx, size):
    tx = bytearray(b"\x35\xca" * (size // 2))
    assert spi.write_readinto(tx, rx) == size


def start_rx(size):
    buf = bytearray(size)
    assert spi.readinto(buf, 0x5A) is None


def wait_done():
    while True:
        try:
            assert spi.flush() is None
            return
        except OSError as er:
            if er.errno != errno.EAGAIN:
                raise er
        yield core._io_queue.queue_write(spi)


def readinto(buf, fill=0):
    try:
        while True:
            yield core._io_queue.queue_read(spi)
            n = spi.readinto(buf, fill)
            if n is not None:
                return n
    except BaseException as er:
        spi.cancel_read()
        raise er


def ready(poller, mask):
    events = poller.poll(0)
    return bool(events and events[0][1] & mask)


irq_count = 0
irq_flag = False


def on_done(dev):
    global irq_count, irq_flag
    # Allocating here also checks that the callback runs as a soft IRQ.
    value = bytearray(1)
    irq_count += len(value)
    irq_flag = irq_flag or bool(dev.irq().flags() & SPI.IRQ_DONE)


async def main():
    global irq_count, irq_flag, closed
    poller = select.poll()
    poller.register(spi, select.POLLIN | select.POLLOUT)
    assert ready(poller, select.POLLIN)
    assert ready(poller, select.POLLOUT)
    spi.irq(on_done, trigger=SPI.IRQ_DONE)

    # Prove another task runs during DMA on boards with smaller heaps too.
    size = 8192
    tx = b"\x96\x69\xa5\x5a" * (size // 4)
    rx = bytearray(size)
    ticks = 0
    running = True

    async def counter():
        nonlocal ticks
        while running:
            ticks += 1
            await asyncio.sleep_ms(1)

    counter_task = asyncio.create_task(counter())
    started = time.ticks_ms()
    assert spi.write_readinto(tx, rx) == size
    assert spi.write(b"x") is None
    assert not ready(poller, select.POLLIN)
    assert not ready(poller, select.POLLOUT)
    try:
        spi.flush()
        raise AssertionError("flush did not report EAGAIN")
    except OSError as er:
        assert er.errno == errno.EAGAIN
    try:
        spi.setblocking(True)
        raise AssertionError("mode switch accepted during transfer")
    except OSError as er:
        assert er.errno == errno.EAGAIN
    await asyncio.wait_for_ms(wait_done(), 15000)
    elapsed = time.ticks_diff(time.ticks_ms(), started)
    running = False
    await counter_task
    assert elapsed > 10 and ticks >= elapsed // 4
    assert rx == tx
    assert ready(poller, select.POLLIN)
    assert ready(poller, select.POLLOUT)
    await asyncio.sleep_ms(10)
    assert irq_count == 1 and irq_flag
    print("dma progress, poll, callback")
    del tx, rx
    gc.collect()

    # The driver must retain TX after its last Python reference is dropped.
    size = 4096
    rx = bytearray(size)
    irq_count = 0
    irq_flag = False
    start_tx(rx, size)
    assert not ready(poller, select.POLLOUT)
    for _ in range(8):
        gc.collect()
        poison = bytearray(b"\xee" * size)
        del poison
        await asyncio.sleep_ms(1)
    await asyncio.wait_for_ms(wait_done(), 5000)
    assert rx == b"\x35\xca" * (size // 2)
    await asyncio.sleep_ms(10)
    assert irq_count == 1 and irq_flag
    print("tx retained")
    del rx
    gc.collect()

    # The RX kick buffer must survive until its capture is harvested.
    start_rx(size)
    for _ in range(8):
        gc.collect()
        poison = bytearray(b"\xee" * size)
        del poison
        await asyncio.sleep_ms(1)

    async def wait_read_ready():
        while not ready(poller, select.POLLIN):
            await asyncio.sleep_ms(1)

    await asyncio.wait_for_ms(wait_read_ready(), 5000)
    assert spi.flush() is None
    for _ in range(8):
        gc.collect()
        poison = bytearray(b"\xee" * size)
        del poison
    try:
        spi.setblocking(True)
        raise AssertionError("mode switch accepted with capture pending")
    except OSError as er:
        assert er.errno == errno.EAGAIN
    dst = bytearray(size)
    assert await asyncio.wait_for_ms(readinto(dst, 0x5A), 5000) == size
    assert dst == b"\x5a" * size
    print("rx retained")

    # The timeout cancels an active kick before the buffer is reused.
    buf = bytearray(size)
    try:
        await asyncio.wait_for_ms(readinto(buf, 0x96), 10)
        raise AssertionError("read did not time out")
    except asyncio.TimeoutError:
        pass
    buf[:] = b"\x3c" * size
    await asyncio.sleep_ms(20)
    assert buf == b"\x3c" * size
    tx = b"\x96\x69\xa5\x5a" * (size // 4)
    assert spi.write_readinto(tx, buf) == size
    await asyncio.wait_for_ms(wait_done(), 5000)
    assert buf == tx
    print("cancel and reuse")

    # These check the Stream API path; full-duplex checks establish wire integrity.
    stream = asyncio.StreamReader(spi)
    assert await asyncio.wait_for_ms(stream.read(32), 5000) == bytes(32)
    assert await asyncio.wait_for_ms(stream.readexactly(32), 5000) == bytes(32)
    print("async stream reads")

    # Both waiter slots must make progress when RX and TX share a controller.
    def writer():
        while spi.write(b"abcdefgh") is None:
            yield core._io_queue.queue_write(spi)
        yield from wait_done()

    reader_buf = bytearray(32)
    reader = asyncio.create_task(readinto(reader_buf, 0x42))
    writing = asyncio.create_task(writer())
    assert await asyncio.wait_for_ms(reader, 5000) == 32
    assert reader_buf == b"\x42" * 32
    await asyncio.wait_for_ms(writing, 5000)
    print("reader writer progress")

    spi.irq(None)
    spi.setblocking(True)
    assert spi.flush() is None
    assert ready(poller, select.POLLIN)
    assert ready(poller, select.POLLOUT)
    received = bytearray(len(probe))
    assert spi.write_readinto(probe, received) is None
    assert received == probe
    print("blocking mode restored")
    spi.close()
    closed = True
    # MP_STREAM_POLL_NVAL is not exported by the select module.
    assert ready(poller, 0x20)
    for op in (lambda: spi.write(b"x"), lambda: spi.readinto(bytearray(1)), spi.flush):
        try:
            op()
            raise AssertionError("closed SPI operation succeeded")
        except OSError as er:
            assert er.errno == errno.EBADF
    print("closed SPI")
    poller.unregister(spi)


try:
    asyncio.run(main())
finally:
    if not closed:
        spi.deinit()
