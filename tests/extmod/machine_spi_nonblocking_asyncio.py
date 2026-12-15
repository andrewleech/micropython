# Exercise asyncio.Stream with the simulated SPILoop device.
# requires: async
try:
    from spi_loop import SPILoop
    import asyncio
except ImportError:
    print("SKIP")
    raise SystemExit

if not hasattr(asyncio, "StreamReader") or not hasattr(asyncio, "StreamWriter"):
    print("SKIP")
    raise SystemExit

import errno
import gc

spi = SPILoop()
spi.setblocking(False)


async def _completer(spi, delay_ms):
    await asyncio.sleep_ms(delay_ms)
    spi._complete()


async def wait_for_capture(spi, count):
    while spi.xfer_count() == count:
        await asyncio.sleep_ms(1)


async def read_until_closed(stream):
    try:
        await stream.readinto(bytearray(1))
        return "no error"
    except OSError as er:
        return "EBADF" if er.errno == errno.EBADF else er.errno


async def other_task():
    await asyncio.sleep_ms(5)
    return "ran"


async def main():
    s = asyncio.StreamWriter(spi)
    n0 = spi.xfer_count()
    s.write(b"hello")
    await s.drain()
    print("count_hello", spi.xfer_count() - n0)

    n1 = spi.xfer_count()
    s.write(b"world")
    print("count_buffered", spi.xfer_count() - n1)
    asyncio.create_task(_completer(spi, 2))
    await s.drain()
    print("count_world", spi.xfer_count() - n1)

    # A reader queued during a write starts its capture after write completion.
    n2 = spi.xfer_count()
    reader = asyncio.create_task(asyncio.StreamReader(spi).read(5))
    await asyncio.sleep_ms(2)
    print("read_write_busy", spi.xfer_count() - n2, spi.ioctl(3, 1))
    spi._complete()
    await asyncio.wait_for_ms(wait_for_capture(spi, n2), 1000)
    print("read_capture_busy", spi.xfer_count() - n2, spi.ioctl(3, 1))
    spi._complete()
    print("read", await asyncio.wait_for_ms(reader, 100))
    print("read_transfers", spi.xfer_count() - n2)

    # An idle reader must start its own capture without an explicit kick.
    n3 = spi.xfer_count()
    reader = asyncio.create_task(asyncio.StreamReader(spi).readexactly(5))
    await asyncio.wait_for_ms(wait_for_capture(spi, n3), 1000)
    print("readexactly_busy", spi.xfer_count() - n3, spi.ioctl(3, 1))
    spi._complete()
    print("readexactly", await asyncio.wait_for_ms(reader, 100))
    print("readexactly_transfers", spi.xfer_count() - n3)

    # readinto must wait after the initial read starts a capture.
    n4 = spi.xfer_count()
    buf = bytearray(5)
    reader = asyncio.create_task(asyncio.StreamReader(spi).readinto(buf))
    await asyncio.wait_for_ms(wait_for_capture(spi, n4), 1000)
    print("readinto_busy", reader.done(), spi.xfer_count() - n4, spi.ioctl(3, 1))
    spi._complete()
    print("readinto", await asyncio.wait_for_ms(reader, 100), bytes(buf))
    print("readinto_transfers", spi.xfer_count() - n4)

    s.close()
    await s.wait_closed()
    print("stream_closed")

    # The reader waits in the scheduler's poller when the stream is closed.
    closing = SPILoop()
    closing.setblocking(False)
    closing.write(b"x")
    reader = asyncio.create_task(read_until_closed(asyncio.StreamReader(closing)))
    other = asyncio.create_task(other_task())
    await asyncio.sleep_ms(2)
    closing.close()
    print("closed_reader", await asyncio.wait_for_ms(reader, 100))
    print("other_task", await other)

    # Closing after a read kick also wakes the waiting reader.
    closing = SPILoop()
    closing.setblocking(False)
    reader = asyncio.create_task(read_until_closed(asyncio.StreamReader(closing)))
    await asyncio.wait_for_ms(wait_for_capture(closing, 0), 1000)
    print("closing_read_busy", reader.done(), closing.xfer_count(), closing.ioctl(3, 1))
    closing.close()
    print("closed_pending_reader", await asyncio.wait_for_ms(reader, 100))

    # Cancelling the task leaves its capture under SPI control until cancelled.
    cancelling = SPILoop()
    cancelling.setblocking(False)
    reader = asyncio.create_task(asyncio.StreamReader(cancelling).read(3))
    await asyncio.wait_for_ms(wait_for_capture(cancelling, 0), 1000)
    reader.cancel()
    try:
        await reader
        print("reader_cancel", "no error")
    except asyncio.CancelledError:
        print("reader_cancel", "CancelledError")
    print("capture_before_cancel", cancelling.ioctl(3, 5))
    cancelling.cancel_read()
    print("capture_after_cancel", cancelling.ioctl(3, 5))
    cancelling.close()

    # Repeated close must not clear a callback in a reused slot.
    old = SPILoop()
    old.close()
    callback_spi = SPILoop()
    callback_spi.setblocking(False)
    callbacks = []

    def on_done(dev):
        callbacks.append((dev is callback_spi, dev.irq().flags()))

    callback_spi.irq(handler=on_done, trigger=callback_spi.IRQ_DONE)
    del on_done
    print("callback_old_close", old.ioctl(4, 0))
    gc.collect()
    callback_spi.write(b"irq")
    callback_spi._complete()
    await asyncio.sleep_ms(1)
    print("callback", callbacks)
    print("callback_flags_cleared", callback_spi.irq().flags())
    callback_spi.close()


asyncio.run(main())
print("done")
