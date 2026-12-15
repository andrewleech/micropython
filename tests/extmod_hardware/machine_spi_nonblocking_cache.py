# Test DMA cache coherency with MOSI connected to MISO.
# requires: slice target-wiring

try:
    import errno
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


try:
    for size in (
        1,
        15,
        31,
        32,
        33,
        63,
        64,
        65,
        127,
        128,
        129,
        191,
        192,
        193,
        223,
        224,
        225,
        255,
        256,
        257,
    ):
        for offset in (1, 2, 7, 15, 31, 32, 33):
            # Different offsets exercise both source and destination alignment.
            tx_offset = 34 - offset
            tx = bytearray(tx_offset + size + 34)
            rx = bytearray(offset + size + 34)
            tx_view = memoryview(tx)[tx_offset : tx_offset + size]
            rx_view = memoryview(rx)[offset : offset + size]
            for i in range(len(tx)):
                tx[i] = (i * 29 + size) & 0xFF
            for i in range(len(rx)):
                rx[i] = (i * 17 + 0x5A) & 0xFF

            assert spi.write_readinto(tx_view, rx_view) == size
            wait_done()

            for i in range(len(rx)):
                if offset <= i < offset + size:
                    expected = ((tx_offset + i - offset) * 29 + size) & 0xFF
                else:
                    expected = (i * 17 + 0x5A) & 0xFF
                assert rx[i] == expected, (size, offset, i, rx[i], expected)
    print("cache loopback")
finally:
    spi.deinit()
