# Test connecting an L2CAP channel again after it was disconnected, also from the handler of
# the disconnect event, a rejected connection, and a disconnect during a blocking write.

from micropython import const
import errno, time, machine, bluetooth

if not hasattr(bluetooth.BLE, "l2cap_channel"):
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

_L2CAP_PSM = const(22)
_L2CAP_MTU = const(512)

NUM_CONNECTS = 5

waiting_events = {}
connect_errno = None
accept_result = 1


def irq(event, data):
    global connect_errno, accept_result
    if event == _IRQ_L2CAP_ACCEPT:
        # Reject the first connection.
        result, accept_result = accept_result, 0
        return result
    elif event == _IRQ_L2CAP_CONNECT:
        waiting_events[event] = data[1]
        return
    elif event == _IRQ_L2CAP_DISCONNECT:
        if connect_errno is not None:
            # The previous channel is still in use.
            try:
                ble.l2cap_connect(data[0], _L2CAP_PSM, _L2CAP_MTU)
                connect_errno = 0
            except OSError as er:
                connect_errno = er.errno
        waiting_events[event] = data[3]
        return
    waiting_events[event] = data[0]


def wait_for_event(event, timeout_ms):
    t0 = time.ticks_ms()
    while time.ticks_diff(time.ticks_ms(), t0) < timeout_ms:
        if event in waiting_events:
            return waiting_events.pop(event)
        machine.idle()
    raise ValueError("Timeout waiting for {}".format(event))


# Acting in peripheral role.
def instance0():
    multitest.globals(BDADDR=ble.config("mac"))
    ble.l2cap_listen(_L2CAP_PSM, _L2CAP_MTU)
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    multitest.next()
    try:
        conn_handle = wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)
        buf = bytearray(_L2CAP_MTU)
        for i in range(NUM_CONNECTS):
            cid = wait_for_event(_IRQ_L2CAP_CONNECT, TIMEOUT_MS)
            wait_for_event(_IRQ_L2CAP_RECV, TIMEOUT_MS)
            n = ble.l2cap_recvinto(conn_handle, cid, buf)
            print("received", bytes(buf[:n]))
            multitest.broadcast("received")
            wait_for_event(_IRQ_L2CAP_DISCONNECT, TIMEOUT_MS)

        # Only receive a part of what the central writes, so that it has to wait.
        cid = wait_for_event(_IRQ_L2CAP_CONNECT, TIMEOUT_MS)
        wait_for_event(_IRQ_L2CAP_RECV, TIMEOUT_MS)
        time.sleep_ms(500)
        ble.l2cap_disconnect(conn_handle, cid)
        wait_for_event(_IRQ_L2CAP_DISCONNECT, TIMEOUT_MS)
        wait_for_event(_IRQ_CENTRAL_DISCONNECT, 2 * TIMEOUT_MS)
    finally:
        ble.active(0)


# Acting in central role.
def instance1():
    global connect_errno
    multitest.next()
    try:
        ble.gap_connect(*BDADDR)
        conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)
        ble.l2cap_connect(conn_handle, _L2CAP_PSM, _L2CAP_MTU)
        print("rejected:", wait_for_event(_IRQ_L2CAP_DISCONNECT, TIMEOUT_MS) != 0)

        for i in range(NUM_CONNECTS):
            ble.l2cap_connect(conn_handle, _L2CAP_PSM, _L2CAP_MTU)
            cid = wait_for_event(_IRQ_L2CAP_CONNECT, TIMEOUT_MS)
            ble.l2cap_send(conn_handle, cid, "channel{}".format(i))
            multitest.wait("received")
            connect_errno = 0
            ble.l2cap_disconnect(conn_handle, cid)
            print("disconnected:", wait_for_event(_IRQ_L2CAP_DISCONNECT, TIMEOUT_MS))
            print("connect in handler EALREADY:", connect_errno == errno.EALREADY)
            connect_errno = None

        ble.l2cap_connect(conn_handle, _L2CAP_PSM, _L2CAP_MTU)
        cid = wait_for_event(_IRQ_L2CAP_CONNECT, TIMEOUT_MS)
        chan = ble.l2cap_channel(conn_handle, cid)
        t0 = time.ticks_ms()
        try:
            n = chan.write(bytes(40_000))
        except OSError:
            n = 0
        print("write incomplete:", n < 40_000)
        print("write ended:", time.ticks_diff(time.ticks_ms(), t0) < TIMEOUT_MS)
        wait_for_event(_IRQ_L2CAP_DISCONNECT, TIMEOUT_MS)

        ble.gap_disconnect(conn_handle)
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)
