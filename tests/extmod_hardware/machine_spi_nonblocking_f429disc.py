# Test non-blocking SPI5 against the STM32F429DISC onboard gyroscope.
# The board connects PF7/PF8/PF9 to SCK/MISO/MOSI and PC1 to the sensor CS.
# No external loopback wiring is required. The gyro must be present and powered.
# requires: async

try:
    import asyncio
    from asyncio import core
    import errno
    import sys
    import time
    from machine import Pin, SPI
except ImportError:
    print("SKIP")
    raise SystemExit

if getattr(sys.implementation, "_build", "") != "STM32F429DISC":
    print("SKIP")
    raise SystemExit

cs = Pin("C1", Pin.OUT, value=1)
# Gyroscope SPI uses mode 3. The STM32 prescaler may limit the baud rate.
spi = SPI(5, baudrate=100000, polarity=1, phase=1)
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


def wait_done():
    while True:
        try:
            assert spi.flush() is None
            return
        except OSError as er:
            if er.errno != errno.EAGAIN:
                raise er
        yield core._io_queue.queue_write(spi)


async def main():
    # Bit 7 selects a read, with auto-increment disabled for WHO_AM_I (0x0f).
    # Keep CS asserted for the whole transfer and ignore bytes after the ID.
    tx = bytearray(4096)
    tx[0] = 0x8F
    rx = bytearray(len(tx))
    ticks = 0
    running = True

    async def counter():
        nonlocal ticks
        while running:
            ticks += 1
            await asyncio.sleep_ms(1)

    counter_task = asyncio.create_task(counter())
    cs.value(0)
    try:
        started = time.ticks_ms()
        assert spi.write_readinto(tx, rx) == len(tx)
        await asyncio.wait_for_ms(wait_done(), 5000)
        elapsed = time.ticks_diff(time.ticks_ms(), started)
    finally:
        cs.value(1)
        running = False
    await counter_task
    assert elapsed > 10 and ticks >= elapsed // 4
    assert rx[1] in (0xD3, 0xD4, 0xD5), "unexpected gyroscope WHO_AM_I"
    print("gyroscope WHO_AM_I and scheduler progress")


try:
    asyncio.run(main())
finally:
    cs.value(1)
    spi.deinit()
