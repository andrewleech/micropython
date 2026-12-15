# Test non-blocking SPI error paths on STM32 with MOSI connected to MISO.
# The target wiring fixture provides the loopback. Cases run with the bus idle
# or with a transfer in flight, using machine.disable_irq() where a case needs a
# context in which the driver cannot wait.
# requires: slice target-wiring

try:
    import errno
    import machine
    import select
    import sys
    import time
    from machine import SPI
    from target_wiring import spi_loopback_args, spi_loopback_kwargs
except ImportError:
    print("SKIP")
    raise SystemExit

# The error contract here is checked against the STM32 backend only.
if sys.platform != "pyboard" or "STM32" not in getattr(sys.implementation, "_machine", ""):
    print("SKIP")
    raise SystemExit


def open_spi(**kwargs):
    # STM32 may run faster than requested because its prescaler is limited to 256.
    kw = {"baudrate": 100000}
    kw.update(spi_loopback_kwargs)
    kw.update(kwargs)
    return SPI(*spi_loopback_args, **kw)


spi = open_spi()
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

# Choose a transfer that stays in flight for at least 100 ms at the real baud rate.
real_baudrate = int(str(spi).split("baudrate=")[1].split(",")[0])
size = 16384
if size * 8000 // real_baudrate < 100:
    size = min(131072, (real_baudrate // 40) & ~3)
wire_ms = size * 8000 // real_baudrate
try:
    tx = b"\x35\xca\x96\x69" * (size // 4)
    zeros = bytes(size)
    rx = bytearray(size)
except MemoryError:
    spi.deinit()
    print("SKIP")
    raise SystemExit

probe = b"\x00\xff\xa5\x5a\x96\x69"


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


def wait_done():
    wait_until(flushed, "transfer did not finish")


def start_xfer():
    rx[:] = zeros
    assert spi.write_readinto(tx, rx) == size


def check_loopback():
    # Blocking mode transfers complete inline and return None.
    received = bytearray(len(probe))
    assert spi.write_readinto(probe, received) is None
    assert received == probe, "SPI loopback failed: check MOSI-MISO jumper"


def expect_errno(call, err):
    try:
        call()
    except OSError as er:
        assert er.errno == err, er.errno
        return
    raise AssertionError("no error, expected errno %d" % err)


def expect_exc(call, exc):
    try:
        call()
    except exc:
        return
    raise AssertionError("no exception")


def irq_off(call):
    # Return (errno or 0, result) of call() run with IRQs disabled.
    state = machine.disable_irq()
    try:
        result = call()
        err = 0
    except OSError as er:
        result = None
        err = er.errno
    finally:
        machine.enable_irq(state)
    return err, result


def expect_closed():
    for call in (
        lambda: spi.write(b"x"),
        lambda: spi.read(1),
        lambda: spi.readinto(bytearray(1)),
        lambda: spi.write_readinto(b"x", bytearray(1)),
        spi.flush,
        spi.cancel_read,
        lambda: spi.setblocking(True),
        lambda: spi.setblocking(False),
        spi.irq,
    ):
        expect_errno(call, errno.EBADF)


spi.setblocking(True)
check_loopback()
spi.setblocking(False)

try:
    # deinit() aborts a transfer in flight instead of waiting for it. The bus,
    # DMA streams and object state are usable again after the object is reopened.
    poller = select.poll()
    poller.register(spi, select.POLLIN | select.POLLOUT)
    start_xfer()
    expect_errno(spi.flush, errno.EAGAIN)
    started = time.ticks_ms()
    assert spi.deinit() is None
    assert time.ticks_diff(time.ticks_ms(), started) < wire_ms // 2, "deinit waited for transfer"
    expect_closed()
    events = poller.poll(0)
    assert events and events[0][1] & 0x20  # MP_STREAM_POLL_NVAL is not exported
    poller.unregister(spi)
    spi = open_spi()
    check_loopback()
    spi.setblocking(False)
    start_xfer()
    wait_done()
    assert rx == tx
    print("deinit in flight")

    # close() is idempotent and discards an unread capture. A capture left behind
    # would make the reopen below fail with EBUSY.
    buf = bytearray(64)
    assert spi.readinto(buf, 0x5A) is None
    wait_until(lambda: ready(select.POLLIN), "capture did not complete")
    assert spi.close() is None
    assert spi.close() is None
    expect_closed()
    spi = open_spi()
    spi.setblocking(False)
    assert spi.readinto(buf, 0x33) is None
    wait_until(lambda: ready(select.POLLIN), "capture did not complete")
    assert spi.readinto(buf, 0x33) == len(buf)
    assert buf == b"\x33" * len(buf)
    print("close discards capture")

    # close() during a transfer in flight behaves like deinit().
    start_xfer()
    started = time.ticks_ms()
    assert spi.close() is None
    assert time.ticks_diff(time.ticks_ms(), started) < wire_ms // 2, "close waited for transfer"
    expect_closed()
    spi = open_spi()
    spi.setblocking(False)
    print("close in flight")

    # With IRQs disabled the driver cannot wait or start a transfer. An idle bus
    # reports EBUSY and stays idle.
    err, _ = irq_off(lambda: spi.write(b"x"))
    assert err == errno.EBUSY
    err, _ = irq_off(lambda: spi.read(2))
    assert err == errno.EBUSY
    err, _ = irq_off(lambda: spi.readinto(bytearray(2), 0x5A))
    assert err == errno.EBUSY
    err, _ = irq_off(lambda: spi.write_readinto(b"xy", bytearray(2)))
    assert err == errno.EBUSY
    assert spi.flush() is None
    assert ready(select.POLLIN) and ready(select.POLLOUT)
    assert spi.write(b"ok") == 2
    wait_done()
    print("irq disabled idle")

    # With a transfer in flight and IRQs disabled, a second transfer is refused
    # without error, and operations that must abort, wait or reconfigure report
    # EBUSY or EAGAIN. Nothing disturbs the transfer.
    start_xfer()
    err, result = irq_off(lambda: spi.write(b"x"))
    assert err == 0 and result is None
    err, result = irq_off(lambda: spi.readinto(bytearray(2), 0x5A))
    assert err == 0 and result is None
    err, _ = irq_off(spi.flush)
    assert err == errno.EAGAIN
    err, _ = irq_off(lambda: spi.setblocking(True))
    assert err == errno.EAGAIN
    err, _ = irq_off(spi.deinit)
    assert err == errno.EBUSY
    err, _ = irq_off(spi.close)
    assert err == errno.EBUSY
    err, _ = irq_off(spi.init)
    assert err == errno.EBUSY
    expect_errno(spi.flush, errno.EAGAIN)
    wait_done()
    assert rx == tx
    assert spi.flush() is None
    print("irq disabled busy")

    # cancel_read() only cancels a read capture; it leaves a write in flight alone.
    start_xfer()
    assert spi.cancel_read() is None
    expect_errno(spi.flush, errno.EAGAIN)
    wait_done()
    assert rx == tx
    assert spi.cancel_read() is None
    print("cancel_read keeps write")

    # init() waits for a transfer in flight to finish (it does not abort it) and
    # leaves the object in blocking mode.
    start_xfer()
    assert spi.init() is None
    assert rx == tx
    check_loopback()
    spi.setblocking(False)
    print("init waits for transfer")

    # init() refuses to discard an unread capture.
    buf = bytearray(64)
    assert spi.readinto(buf, 0x5A) is None
    wait_until(lambda: ready(select.POLLIN), "capture did not complete")
    expect_errno(spi.init, errno.EBUSY)
    dst = bytearray(64)
    assert spi.readinto(dst, 0x5A) == len(dst)
    assert dst == b"\x5a" * len(dst)
    assert spi.init() is None
    check_loopback()
    spi.setblocking(False)
    print("init blocked by capture")

    # Argument errors do not disturb the idle bus.
    expect_exc(lambda: spi.read(-1), ValueError)
    expect_exc(lambda: spi.write_readinto(b"abc", bytearray(2)), ValueError)
    expect_exc(lambda: spi.irq(handler=lambda dev: None, hard=True), ValueError)
    expect_exc(lambda: spi.irq(handler=lambda dev: None, trigger=2), ValueError)
    assert spi.write(b"") == 0
    assert spi.readinto(bytearray(0)) == 0
    assert spi.read(0) == b""
    assert spi.flush() is None
    assert ready(select.POLLIN) and ready(select.POLLOUT)
    print("argument errors")

    # 16-bit transfers must be a multiple of two bytes. The check comes before the
    # busy check and leaves no claim or capture behind.
    spi.close()
    spi = open_spi(bits=16)
    assert "bits=16" in repr(spi)
    spi.setblocking(False)
    odd = bytearray(3)
    for call in (
        lambda: spi.write(b"abc"),
        lambda: spi.read(3),
        lambda: spi.readinto(odd, 0xA6),
        lambda: spi.write_readinto(b"abc", odd),
    ):
        expect_errno(call, errno.EINVAL)
    assert odd == bytes(3)
    assert spi.flush() is None
    assert ready(select.POLLIN) and ready(select.POLLOUT)
    word = b"\x96\x35\xa5\xc3"
    small = bytearray(4)
    assert spi.write_readinto(word, small) == 4
    wait_done()
    assert small == word
    start_xfer()
    expect_errno(lambda: spi.write(b"abc"), errno.EINVAL)
    expect_errno(lambda: spi.readinto(odd, 0xA6), errno.EINVAL)
    assert spi.write(b"ab") is None
    wait_done()
    assert rx == tx
    print("16-bit odd lengths")
finally:
    spi.close()
