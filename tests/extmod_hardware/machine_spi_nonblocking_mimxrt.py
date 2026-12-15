# Test non-blocking MIMXRT SPI frame sizes with MOSI connected to MISO.
# requires: slice target-wiring

try:
    import errno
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
        assert time.ticks_diff(time.ticks_ms(), start) < 5000, "SPI transfer timed out"


def invalid_length(call):
    try:
        call()
    except OSError as er:
        assert er.errno == errno.EINVAL
    else:
        raise AssertionError("non-frame-aligned byte count accepted")


try:
    for bits in (8, 16, 32):
        spi.setblocking(True)
        spi.init(bits=bits)
        spi.setblocking(False)
        frame = bits // 8
        for size in tuple(range(1, frame)) + tuple(range(frame + 1, 2 * frame)):
            src = bytes(range(size))
            dst = bytearray(b"\xa5" * size)
            invalid_length(lambda: spi.write(src))
            invalid_length(lambda: spi.read(size))
            invalid_length(lambda: spi.readinto(dst))
            invalid_length(lambda: spi.write_readinto(src, dst))
            assert dst == b"\xa5" * size
            assert spi.flush() is None
        for size in (frame, frame * 3, 64, 132):
            tx = bytes((i * 29 + bits) & 0xFF for i in range(size))
            rx = bytearray(size)
            assert spi.write_readinto(tx, rx) == size
            wait_done()
            assert rx == tx, (bits, size)
        if bits > 8:
            for offset in (1, 2, 3, 16, 17):
                parent = bytearray(b"\xa5" * (offset + len(tx) + 32))
                view = memoryview(parent)[offset : offset + len(tx)]
                assert spi.write_readinto(tx, view) == len(tx)
                wait_done()
                assert view == tx, (bits, offset)
                assert all(b == 0xA5 for b in parent[:offset])
                assert all(b == 0xA5 for b in parent[offset + len(tx) :])
        print(bits, "bit frames")
finally:
    spi.deinit()
