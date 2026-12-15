# Test scheduler progress during a multi-chunk non-blocking SPI transfer.
# MOSI must be connected to MISO by the target wiring fixture.
# requires: async target-wiring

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

size = 65536 + 16
try:
    tx = b"\x96\x69\xa5\x5a" * (size // 4)
    gc.collect()
    rx = bytearray(size)
except MemoryError:
    spi.deinit()
    print("SKIP")
    raise SystemExit


def ready(poller, mask):
    events = poller.poll(0)
    return bool(events and events[0][1] & mask)


def wait_done():
    while True:
        try:
            assert spi.flush() is None
            return
        except OSError as er:
            if er.errno != errno.EAGAIN:
                raise er
        yield core._io_queue.queue_write(spi)


irq_count = 0
irq_flag = False


def on_done(dev):
    global irq_count, irq_flag
    value = bytearray(1)
    irq_count += len(value)
    irq_flag = irq_flag or bool(dev.irq().flags() & SPI.IRQ_DONE)


async def main():
    poller = select.poll()
    poller.register(spi, select.POLLIN | select.POLLOUT)
    assert ready(poller, select.POLLIN)
    assert ready(poller, select.POLLOUT)
    spi.irq(on_done, trigger=SPI.IRQ_DONE)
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
    assert elapsed > 100 and ticks >= elapsed // 4
    assert rx == tx, "SPI loopback failed: check MOSI-MISO jumper"
    assert ready(poller, select.POLLIN)
    assert ready(poller, select.POLLOUT)
    await asyncio.sleep_ms(10)
    assert irq_count == 1 and irq_flag
    spi.irq(None)
    poller.unregister(spi)
    print("multi-chunk dma progress, poll, callback")


try:
    asyncio.run(main())
finally:
    spi.deinit()
