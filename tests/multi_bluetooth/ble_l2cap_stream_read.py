# Test reads, polling, timeouts and disconnect of the L2CAP stream interface.
#
# The peripheral (instance0) uses BLE.l2cap_channel(), the central uses the raw
# functions so it works with any stack.

from micropython import const
import time, machine, bluetooth, errno, select

if not hasattr(bluetooth.BLE, "l2cap_connect"):
    print("SKIP")
    raise SystemExit

TIMEOUT_MS = 5000

_IRQ_CENTRAL_CONNECT = const(1)
_IRQ_CENTRAL_DISCONNECT = const(2)
_IRQ_PERIPHERAL_CONNECT = const(7)
_IRQ_PERIPHERAL_DISCONNECT = const(8)
_IRQ_L2CAP_ACCEPT = const(22)
_IRQ_L2CAP_CONNECT = const(23)
_IRQ_L2CAP_DISCONNECT = const(24)
_IRQ_L2CAP_RECV = const(25)
_IRQ_L2CAP_SEND_READY = const(26)

_L2CAP_PSM = const(22)
_L2CAP_MTU = const(512)


waiting_events = {}


def irq(event, data):
    if event == _IRQ_CENTRAL_CONNECT:
        conn_handle, addr_type, addr = data
        waiting_events[event] = conn_handle
    elif event == _IRQ_PERIPHERAL_CONNECT:
        conn_handle, addr_type, addr = data
        waiting_events[event] = conn_handle
    elif event == _IRQ_L2CAP_ACCEPT:
        conn_handle, cid, psm, our_mtu, peer_mtu = data
        waiting_events[event] = (conn_handle, cid, psm)
    elif event == _IRQ_L2CAP_CONNECT:
        conn_handle, cid, psm, our_mtu, peer_mtu = data
        waiting_events[event] = (conn_handle, cid, psm, our_mtu, peer_mtu)
    elif event == _IRQ_L2CAP_DISCONNECT:
        conn_handle, cid, psm, status = data
        waiting_events[event] = (conn_handle, cid, psm, status)

    if event not in waiting_events:
        waiting_events[event] = None


def wait_for_event(event, timeout_ms):
    t0 = time.ticks_ms()
    while time.ticks_diff(time.ticks_ms(), t0) < timeout_ms:
        if event in waiting_events:
            return waiting_events.pop(event)
        machine.idle()
    raise ValueError("Timeout waiting for {}".format(event))


def data(n):
    return bytes(i * 7 & 0xFF for i in range(n))


def send_all(conn_handle, cid, buf):
    for i in range(0, len(buf), _L2CAP_MTU):
        waiting_events.pop(_IRQ_L2CAP_SEND_READY, None)
        if not ble.l2cap_send(conn_handle, cid, buf[i : i + _L2CAP_MTU]):
            wait_for_event(_IRQ_L2CAP_SEND_READY, TIMEOUT_MS)


# Acting in peripheral role, with the stream interface.
def instance0():
    multitest.globals(BDADDR=ble.config("mac"))
    if not hasattr(ble, "l2cap_channel"):
        print("SKIP")
        raise SystemExit

    ble.l2cap_listen(_L2CAP_PSM, _L2CAP_MTU)
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    multitest.next()
    try:
        wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)
        conn_handle, cid, psm, our_mtu, peer_mtu = wait_for_event(_IRQ_L2CAP_CONNECT, TIMEOUT_MS)
        chan = ble.l2cap_channel(conn_handle, cid)
        poll = select.poll()
        poll.register(chan, select.POLLIN)

        # Without data.
        print("poll", poll.poll(0))
        chan.setblocking(False)
        print("non-blocking read", chan.read(10))
        chan.settimeout(0.2)
        t0 = time.ticks_ms()
        try:
            chan.read(10)
        except OSError as er:
            print("timeout", er.errno == errno.ETIMEDOUT)
        print("time", 150 < time.ticks_diff(time.ticks_ms(), t0) < 1000)

        # A blocking read waits for data of more than one SDU.
        chan.setblocking(True)
        multitest.broadcast("send")
        print("read", chan.read(2000) == data(2000))

        # Wait with poll, then read what there is.
        multitest.broadcast("send")
        ev = poll.poll(TIMEOUT_MS)
        print("poll", len(ev), ev[0][1] == select.POLLIN)
        chan.setblocking(False)
        buf = bytearray(100)
        n = chan.readinto(buf)
        print("readinto", n, buf[:n] == data(20))

        # A non-blocking write sends what fits, at least one SDU here.
        n = chan.write(data(2000))
        print("non-blocking write", peer_mtu <= n <= 2000)
        multitest.broadcast("close")

        # The end of the stream.
        chan.setblocking(True)
        print("read", chan.read(10))
        try:
            chan.write(b"x")
        except OSError as er:
            print("write", er.errno == errno.ENOTCONN)
        chan.close()

        wait_for_event(_IRQ_CENTRAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


# Acting in central role, with the raw functions.
def instance1():
    multitest.next()
    try:
        ble.gap_connect(BDADDR[0], BDADDR[1], 2000, 7500, 7500)
        conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)
        ble.l2cap_connect(conn_handle, _L2CAP_PSM, _L2CAP_MTU)
        conn_handle, cid, psm, our_mtu, peer_mtu = wait_for_event(_IRQ_L2CAP_CONNECT, TIMEOUT_MS)

        multitest.wait("send")
        send_all(conn_handle, cid, data(2000))
        multitest.wait("send")
        send_all(conn_handle, cid, data(20))

        multitest.wait("close")
        buf = bytearray(_L2CAP_MTU)
        rx = b""
        t0 = time.ticks_ms()
        while len(rx) < our_mtu and time.ticks_diff(time.ticks_ms(), t0) < TIMEOUT_MS:
            rx += buf[: ble.l2cap_recvinto(conn_handle, cid, buf)]
            time.sleep_ms(10)
        print("received", len(rx) >= our_mtu and rx == data(2000)[: len(rx)])

        ble.l2cap_disconnect(conn_handle, cid)
        wait_for_event(_IRQ_L2CAP_DISCONNECT, TIMEOUT_MS)
        ble.gap_disconnect(conn_handle)
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)
