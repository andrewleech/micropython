# Test MIMXRT SPI frames across the 32736-byte DMA segment boundary.
# MOSI must be connected to MISO by the target wiring fixture.
# requires: target-wiring

try:
    import errno
    import gc
    import sys
    import time
    from machine import SPI
    from target_wiring import spi_loopback_args, spi_loopback_kwargs
except ImportError:
    print("SKIP")
    raise SystemExit

if sys.platform != "mimxrt":
    print("SKIP")
    raise SystemExit

size = 32832
try:
    gc.collect()
    tx = bytes((i * 29 + (i >> 8)) & 0xFF for i in range(size))
    rx = bytearray(size)
except MemoryError:
    print("SKIP")
    raise SystemExit

spi = SPI(*spi_loopback_args, baudrate=100000, **spi_loopback_kwargs)
try:
    spi.setblocking(False)
except AttributeError:
    spi.deinit()
    print("SKIP")
    raise SystemExit
except OSError as er:
    spi.deinit()
    if er.errno != errno.EOPNOTSUPP:
        raise er
    print("SKIP")
    raise SystemExit


def wait_done():
    start = time.ticks_ms()
    while True:
        try:
            assert spi.flush() is None
            return
        except OSError as er:
            if er.errno != errno.EAGAIN:
                raise er
        assert time.ticks_diff(time.ticks_ms(), start) < 10000, "SPI transfer timed out"


try:
    for bits in (8, 16, 32):
        spi.setblocking(True)
        spi.init(bits=bits)
        spi.setblocking(False)
        for i in range(size):
            rx[i] = 0
        assert spi.write_readinto(tx, rx) == size
        wait_done()
        assert rx == tx, (bits, "SPI loopback failed")
        print(bits, "bit segmented transfer")
finally:
    spi.deinit()
