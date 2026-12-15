# Test 16-bit SPI DMA across the STM32 halfword-count boundary.
# MOSI must be connected to MISO by the target wiring fixture.
# requires: async target-wiring

try:
    import asyncio
    from asyncio import core
    import errno
    import gc
    import sys
    from machine import SPI
    from target_wiring import spi_loopback_args, spi_loopback_kwargs
except ImportError:
    print("SKIP")
    raise SystemExit

if sys.platform != "pyboard" or "STM32" not in getattr(sys.implementation, "_machine", ""):
    print("SKIP")
    raise SystemExit
try:
    spi = SPI(*spi_loopback_args, baudrate=100000, bits=16, **spi_loopback_kwargs)
except ValueError:
    print("SKIP")
    raise SystemExit
if "bits=16" not in repr(spi):
    spi.deinit()
    print("SKIP")
    raise SystemExit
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

# Exceed both 65534 bytes and the 65535-halfword DMA item limit.
size = 131072
try:
    tx = b"\x96\x35\x5a\xc3" * (size // 4)
    gc.collect()
    rx = bytearray(size)
except MemoryError:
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
    assert spi.write_readinto(tx, rx) == size
    await asyncio.wait_for_ms(wait_done(), 30000)
    assert rx == tx, "16-bit SPI loopback failed: check MOSI-MISO jumper"
    print("16-bit multi-chunk byte count and data")


try:
    asyncio.run(main())
finally:
    spi.deinit()
