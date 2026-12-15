# Test the non-blocking SPI stream protocol with the simulated SPILoop device.
# requires: slice
try:
    from spi_loop import SPILoop, SPINoStream
except ImportError:
    print("SKIP")
    raise SystemExit

import errno
import select
import gc

# Blocking transfers complete inline and do not leave the object busy.
blocking = SPILoop()
print("blocking_write", blocking.write(b"abc"))
buf = bytearray(3)
print("blocking_read", blocking.readinto(buf), bytes(buf))
print("blocking_poll", blocking.ioctl(3, 4))
print("blocking_flush", blocking.ioctl(1, 0))

try:
    blocking.write(bytes(65))
    print("oversize", "no error")
except ValueError:
    print("oversize", "ValueError")
blocking.close()

switch = SPILoop()
switch.setblocking(False)
print("switch_write", switch.write(b"xy"))
try:
    switch.setblocking(True)
    print("switch_busy", "no error")
except OSError as er:
    print("switch_busy", "EAGAIN" if er.errno == errno.EAGAIN else er.errno)
print("switch_still_busy", switch.write(b"z"))
switch._complete()
switch.setblocking(True)
print("switch_blocking_write", switch.write(b"z"))
print("switch_blocking_flush", switch.ioctl(1, 0))
switch.setblocking(False)
print("switch_nonblocking_write", switch.write(b"z"))
print("switch_nonblocking_busy", switch.write(b"z"))
switch._complete()
switch.close()

# POLL_RD signals that a read can start or a completed capture can be harvested.
rx = SPILoop()
rx.setblocking(False)
count = rx.xfer_count()
print("rx_initial", rx.ioctl(3, 1))
print("rx_initial_transfers", rx.xfer_count() - count)
print("rx_write", rx.write(b"abc"))
print("rx_write_busy", rx.ioctl(3, 1))
rx._complete()
print("rx_after_write", rx.ioctl(3, 1))
print("rx_kick", rx.readinto(bytearray(3)))
print("rx_busy", rx.ioctl(3, 1))
rx._complete()
print("rx_complete", rx.ioctl(3, 1))
try:
    rx.setblocking(True)
    print("switch_rx_ready", "no error")
except OSError as er:
    print("switch_rx_ready", "EAGAIN" if er.errno == errno.EAGAIN else er.errno)
count = rx.xfer_count()
buf = bytearray(5)
print("rx_harvest", rx.readinto(buf), bytes(buf))
print("rx_harvest_transfers", rx.xfer_count() - count)
print("rx_after_harvest", rx.ioctl(3, 1))
print("rx_after_harvest_write", rx.write(b"x"))
rx._complete()
rx.close()

# A smaller harvest keeps the tail readable without another transfer.
tail = SPILoop()
tail.setblocking(False)
tail.write(b"abcde")
tail._complete()
print("tail_kick", tail.readinto(bytearray(5)))
tail._complete()
count = tail.xfer_count()
buf = bytearray(2)
print("tail_first", tail.readinto(buf), bytes(buf))
print("tail_poll", tail.ioctl(3, 1))
buf = bytearray(3)
print("tail_rest", tail.readinto(buf), bytes(buf))
print("tail_transfers", tail.xfer_count() - count)
print("tail_drained", tail.ioctl(3, 1))
tail.close()

# A read attempted during a write does not start a capture. After the write
# completes, POLL_RD signals that a retry can start one.
pending = SPILoop()
pending.setblocking(False)
pending.write(b"ab")
count = pending.xfer_count()
buf = bytearray(2)
print("read_during_write", pending.readinto(buf))
print("read_during_write_transfers", pending.xfer_count() - count)
pending._complete()
print("read_after_write_poll", pending.ioctl(3, 5))
print("read_after_write_retry", pending.readinto(buf))
pending._complete()
print("read_after_write_ready", pending.ioctl(3, 1))
print("read_after_write_result", pending.readinto(buf), bytes(buf))
pending.close()

# Closing aborts an in-flight transfer or discards an unread capture.
for state in ("write_busy", "read_busy", "ready"):
    closed = SPILoop()
    closed.setblocking(False)
    closed.write(b"ab")
    if state != "write_busy":
        closed._complete()
        closed.readinto(bytearray(2))
        if state == "ready":
            closed._complete()
    closed.close()
    closed.close()
    print("closed", state)
    print("closed_poll", closed.ioctl(3, 5))
    for op in (
        lambda: closed.readinto(bytearray(2)),
        lambda: closed.write(b"x"),
        lambda: closed.setblocking(True),
        lambda: closed._complete(),
    ):
        try:
            op()
            print("closed_op", "no error")
        except OSError as er:
            print("closed_op", "EBADF" if er.errno == errno.EBADF else er.errno)

# Repeated close through either interface must not disturb a reused slot.
for first in ("method", "ioctl"):
    old = SPILoop()
    if first == "method":
        print("first_close", first, old.close())
    else:
        print("first_close", first, old.ioctl(4, 0))
        print("second_ioctl_close", old.ioctl(4, 0))
        old.close()
    live = SPILoop()
    live.setblocking(False)
    payload = bytearray(b"survive")
    print("live_write", live.write(payload))
    del payload
    print("closed_ioctl_again", old.ioctl(4, 0))
    old.close()
    gc.collect()
    junk = [bytearray(b"changed") for _ in range(20)]
    gc.collect()
    live._complete()
    print("live_read_kick", live.read(7))
    print("closed_ioctl_rx", old.ioctl(4, 0))
    gc.collect()
    live._complete()
    print("live_read", live.read(7))
    live.close()

# Non-stream SPI protocols must be rejected by stream consumers.
nospi = SPINoStream()
poller = select.poll()
try:
    poller.register(nospi, select.POLLIN)
    print("nostream_register", "no error")
except OSError:
    print("nostream_register", "OSError")


spi = SPILoop()
spi.setblocking(False)

# Direct (no asyncio) exercise of the not-ready -> EAGAIN -> poll-retry ->
# ready edge: MP_STREAM_POLL is request code 3, MP_STREAM_POLL_WR is 4,
# MP_STREAM_FLUSH is request code 1. _complete() simulates an independent ISR
# completion event; POLL and FLUSH never complete a transfer themselves, only
# observe it.
print("w1", spi.write(b"abc"))  # idle: whole buffer accepted
print("w2", spi.write(b"de"))  # busy: EAGAIN -> None
print("poll1", spi.ioctl(3, 4))  # busy: read-only POLL reports not ready
spi._complete()  # simulate the ISR
print("poll2", spi.ioctl(3, 4))  # idle: POLLOUT
print("w3", spi.write(b"de"))  # idle again: accepted, busy again

# FLUSH-while-busy must not complete or block on the transfer (decision
# note); it raises EAGAIN instead.
try:
    spi.ioctl(1, 0)
    flush_busy_result = "completed"
except OSError as er:
    flush_busy_result = "EAGAIN" if er.errno == errno.EAGAIN else er.errno
print("flush_busy", flush_busy_result)
spi._complete()  # settle w3
print("flush_idle", spi.ioctl(1, 0))  # idle: FLUSH returns 0
spi.close()

# Dropped transfer buffers remain valid until completion.
rooted = SPILoop()
rooted.setblocking(False)
source = bytearray(b"rooted")
print("root_write", rooted.write(source))
del source
gc.collect()
rooted._complete()
print("root_read_kick", rooted.readinto(bytearray(6)))
gc.collect()
rooted._complete()
gc.collect()
print("root_read", rooted.read(6))

# Views can be used for a write and for a read.
parent = bytearray(b"_view_")
print("view_write", rooted.write(memoryview(parent)[1:5]))
rooted._complete()
target = bytearray(b"......")
view = memoryview(target)[1:5]
print("view_read_kick", rooted.readinto(view))
rooted._complete()
print("view_read", rooted.readinto(view), bytes(target))

# A sliced view of a live parent can receive a duplex transfer.
print("duplex_view", rooted.write_readinto(b"abcd", view))
gc.collect()
rooted._complete()
print("duplex_view_result", bytes(target))
destination = bytearray(4)
print("duplex_start", rooted.write_readinto(bytearray(b"dupx"), destination))
gc.collect()
rooted._complete()
print("duplex_result", bytes(destination))
rooted.close()

# Cancel an active capture, an unread capture, and a read during a write.
cancel = SPILoop()
cancel.setblocking(False)
cancel.write(b"abc")
cancel._complete()
print("cancel_kick", cancel.readinto(bytearray(3)))
print("cancel_active", cancel.cancel_read(), cancel.ioctl(3, 5))
print("cancel_retry", cancel.readinto(bytearray(3)))
cancel._complete()
print("cancel_ready", cancel.cancel_read(), cancel.ioctl(3, 5))
print("cancel_write", cancel.write(b"xyz"))
print("cancel_during_write", cancel.cancel_read(), cancel.ioctl(3, 5))
cancel._complete()
print("cancel_write_done", cancel.ioctl(3, 5))
cancel.close()
