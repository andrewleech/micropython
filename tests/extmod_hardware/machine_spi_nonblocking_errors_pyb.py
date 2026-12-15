# Test that pyb.SPI and machine.SPI share a bus safely on STM32 when machine.SPI
# has a non-blocking transfer in flight or a capture pending.
# MOSI must be connected to MISO by the target wiring fixture, and the loopback
# SPI id must be an integer so that pyb.SPI can address the same bus.
# requires: slice target-wiring

try:
    import errno
    import select
    import sys
    import time
    from machine import SPI
    from pyb import SPI as PybSPI
    from target_wiring import spi_loopback_args, spi_loopback_kwargs
except ImportError:
    print("SKIP")
    raise SystemExit

if sys.platform != "pyboard" or "STM32" not in getattr(sys.implementation, "_machine", ""):
    print("SKIP")
    raise SystemExit

if len(spi_loopback_args) != 1 or not isinstance(spi_loopback_args[0], int):
    print("SKIP")
    raise SystemExit

bus = spi_loopback_args[0]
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

size = 16384
try:
    tx = b"\x35\xca\x96\x69" * (size // 4)
    zeros = bytes(size)
    rx = bytearray(size)
except MemoryError:
    spi.deinit()
    print("SKIP")
    raise SystemExit

probe = b"\x00\xff\xa5\x5a\x96\x69"


def pyb_spi():
    return PybSPI(bus, PybSPI.CONTROLLER, baudrate=100000, polarity=0, phase=0)


def ready(mask):
    poller = select.poll()
    poller.register(spi, mask)
    events = poller.poll(0)
    return bool(events and events[0][1] & mask)


def wait_until(condition, what):
    start = time.ticks_ms()
    while not condition():
        assert time.ticks_diff(time.ticks_ms(), start) < 5000, what
        time.sleep_ms(1)


def flushed():
    try:
        assert spi.flush() is None
        return True
    except OSError as er:
        if er.errno != errno.EAGAIN:
            raise er
        return False


def start_xfer():
    rx[:] = zeros
    assert spi.write_readinto(tx, rx) == size


def expect_errno(call, err):
    try:
        call()
    except OSError as er:
        assert er.errno == err, er.errno
        return
    raise AssertionError("no error, expected errno %d" % err)


def check_blocking_loopback():
    received = bytearray(len(probe))
    assert spi.write_readinto(probe, received) is None
    assert received == probe, "SPI loopback failed: check MOSI-MISO jumper"


try:
    # Constructing pyb.SPI waits for the transfer in flight to finish and leaves
    # machine.SPI in blocking mode.
    start_xfer()
    legacy = pyb_spi()
    assert rx == tx
    check_blocking_loopback()
    assert legacy.send_recv(probe) == probe
    spi.setblocking(False)
    print("pyb.SPI waits for transfer")

    # A pending capture cannot be discarded by pyb.SPI initialisation.
    buf = bytearray(64)
    assert spi.readinto(buf, 0x5A) is None
    wait_until(lambda: ready(select.POLLIN), "capture did not complete")
    expect_errno(pyb_spi, errno.EBUSY)
    dst = bytearray(64)
    assert spi.readinto(dst, 0x5A) == len(dst)
    assert dst == b"\x5a" * len(dst)
    legacy = pyb_spi()
    check_blocking_loopback()
    spi.setblocking(False)
    print("pyb.SPI blocked by capture")

    # A blocking pyb.SPI transfer waits for a machine.SPI transfer in flight.
    start_xfer()
    assert legacy.send_recv(probe) == probe
    assert rx == tx
    assert flushed()
    assert spi.write(b"ok") == 2
    wait_until(flushed, "transfer did not finish")
    print("pyb.SPI transfer waits")
finally:
    spi.close()
