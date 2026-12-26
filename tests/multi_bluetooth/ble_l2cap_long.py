# Test an L2CAP transfer in each direction that is much larger than the receive
# buffers, read with a buffer that doesn't match the SDU size.  All data must
# arrive, in order.

from micropython import const
import time, machine, bluetooth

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
_IRQ_L2CAP_RECV = const(25)
_IRQ_L2CAP_SEND_READY = const(26)

_L2CAP_PSM = const(22)
_L2CAP_MTU = const(512)

_SDU_LEN = const(500)
_NUM_SDUS = const(50)

# The length is prime, so a lost SDU shifts the data.
PATTERN_LEN = 251
PATTERN = bytes(range(PATTERN_LEN)) * 3

waiting_events = {}


def irq(event, data):
    if event == _IRQ_L2CAP_ACCEPT:
        return 0
    # The data is only valid during the callback, so copy it.
    waiting_events[event] = list(data)


def wait_for_event(event, timeout_ms):
    t0 = time.ticks_ms()
    while time.ticks_diff(time.ticks_ms(), t0) < timeout_ms:
        if event in waiting_events:
            return waiting_events.pop(event)
        machine.idle()
    raise ValueError("Timeout waiting for {}".format(event))


def send_data(conn_handle, cid):
    for i in range(_NUM_SDUS):
        offset = i * _SDU_LEN % PATTERN_LEN
        waiting_events.pop(_IRQ_L2CAP_SEND_READY, None)
        if not ble.l2cap_send(conn_handle, cid, PATTERN[offset : offset + _SDU_LEN]):
            wait_for_event(_IRQ_L2CAP_SEND_READY, TIMEOUT_MS)


def recv_data(conn_handle, cid):
    buf = bytearray(300)
    received = 0
    errors = 0
    while received < _NUM_SDUS * _SDU_LEN:
        wait_for_event(_IRQ_L2CAP_RECV, TIMEOUT_MS)
        while True:
            n = ble.l2cap_recvinto(conn_handle, cid, buf)
            if n == 0:
                break
            offset = received % PATTERN_LEN
            if buf[:n] != PATTERN[offset : offset + n]:
                errors += 1
            received += n
    print("received", received, "errors", errors)


# Acting in peripheral role.
def instance0():
    multitest.globals(BDADDR=ble.config("mac"))
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    multitest.next()
    try:
        conn_handle = wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)[0]
        ble.l2cap_listen(_L2CAP_PSM, _L2CAP_MTU)
        multitest.broadcast("listening")
        cid = wait_for_event(_IRQ_L2CAP_CONNECT, TIMEOUT_MS)[1]
        recv_data(conn_handle, cid)
        send_data(conn_handle, cid)
        wait_for_event(_IRQ_CENTRAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


# Acting in central role.
def instance1():
    multitest.next()
    try:
        ble.gap_connect(*BDADDR)
        conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)[0]
        multitest.wait("listening")
        ble.l2cap_connect(conn_handle, _L2CAP_PSM, _L2CAP_MTU)
        cid = wait_for_event(_IRQ_L2CAP_CONNECT, TIMEOUT_MS)[1]
        send_data(conn_handle, cid)
        recv_data(conn_handle, cid)
        print("gap_disconnect:", ble.gap_disconnect(conn_handle))
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)
