# Test byte counts and odd-length rejection for non-blocking 16-bit STM32 SPI.
# MOSI must be connected to MISO by the target wiring fixture.
# requires: async slice target-wiring

try:
    import asyncio
    from asyncio import core
    import errno
    import sys
    import select
    from machine import SPI
    from target_wiring import spi_loopback_args, spi_loopback_kwargs
except ImportError:
    print("SKIP")
    raise SystemExit

# The STM32 SPI repr reports the configured data size.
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


def wait_done():
    while True:
        try:
            assert spi.flush() is None
            return
        except OSError as er:
            if er.errno != errno.EAGAIN:
                raise er
        yield core._io_queue.queue_write(spi)


def wait_read_ready():
    yield core._io_queue.queue_read(spi)


async def wait_poll(poller):
    while not poller.poll(0):
        await asyncio.sleep_ms(1)


def invalid_length(call):
    try:
        call()
        raise AssertionError("odd byte count accepted")
    except OSError as er:
        assert er.errno == errno.EINVAL


async def main():
    src_parent = bytearray(b"!" + b"\x96\x35\x5a\xc3" * 128 + b"?")
    dst_parent = bytearray(b"!" + b"\x00" * 512 + b"?")
    tx = memoryview(src_parent)[1:-1]
    view = memoryview(dst_parent)[1:-1]
    assert spi.write_readinto(tx, view) == len(tx)
    await asyncio.wait_for_ms(wait_done(), 5000)
    assert view == tx, "16-bit SPI loopback failed: check MOSI-MISO jumper"
    assert dst_parent[0] == ord("!") and dst_parent[-1] == ord("?")
    view[:] = bytes(512)
    poller = select.poll()
    poller.register(spi, select.POLLOUT)
    small = bytearray(2)
    assert spi.write_readinto(b"\x96\x35", small) == 2
    await asyncio.wait_for_ms(wait_poll(poller), 5000)
    assert spi.flush() is None
    assert small == b"\x96\x35"
    poller.unregister(spi)
    print("16-bit duplex byte count and data")

    odd = bytearray(b"\x3c" * 3)
    invalid_length(lambda: spi.write(b"abc"))
    invalid_length(lambda: spi.read(3))
    invalid_length(lambda: spi.readinto(odd, 0xA6))
    assert odd == b"\x3c" * 3
    invalid_length(lambda: spi.write_readinto(b"abc", odd))
    assert odd == b"\x3c" * 3
    print("odd requests rejected")

    kick = bytearray(512)
    assert spi.readinto(kick, 0xA6) is None
    await asyncio.wait_for_ms(wait_read_ready(), 5000)
    invalid_length(lambda: spi.read(3))
    invalid_length(lambda: spi.readinto(odd, 0xA6))
    assert odd == b"\x3c" * 3
    capture = spi.read(512)
    assert capture == b"\xa6" * 512
    assert spi.readinto(view, 0x5A) is None
    await asyncio.wait_for_ms(wait_read_ready(), 5000)
    assert spi.readinto(view, 0x5A) == 512
    assert dst_parent == b"!" + b"\x5a" * 512 + b"?"
    print("odd harvest preserves capture")


try:
    asyncio.run(main())
finally:
    spi.deinit()
