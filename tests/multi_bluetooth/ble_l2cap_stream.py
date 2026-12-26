# Test L2CAP stream interface (L2CAPChannel type).
#
# Exercises ble.l2cap_channel() factory and chan.write() (send_bulk)
# on the peripheral (instance0).  The central (instance1) uses the raw
# l2cap_recvinto API so the test works with any BLE backend as central.

from micropython import const
import time, machine, bluetooth, random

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

_TOTAL_BYTES = const(4096)
_RANDOM_SEED = 42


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


# Acting in peripheral role (sender, uses stream interface).
def instance0():
    multitest.globals(BDADDR=ble.config("mac"))
    # Check stream support on this device (instance0 only).
    if not hasattr(ble, "l2cap_channel"):
        print("SKIP")
        raise SystemExit

    ble.l2cap_listen(_L2CAP_PSM, _L2CAP_MTU)
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    multitest.next()
    try:
        conn_handle = wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)

        conn_handle, cid, psm = wait_for_event(_IRQ_L2CAP_ACCEPT, TIMEOUT_MS)
        conn_handle, cid, psm, our_mtu, peer_mtu = wait_for_event(_IRQ_L2CAP_CONNECT, TIMEOUT_MS)
        print("l2cap_connected")

        # Create stream channel object.
        chan = ble.l2cap_channel(conn_handle, cid)
        print("channel_created")

        # Build test data.
        random.seed(_RANDOM_SEED)
        tx_data = bytearray(_TOTAL_BYTES)
        for i in range(_TOTAL_BYTES):
            tx_data[i] = random.getrandbits(8)

        # Write entire buffer via stream interface (exercises send_bulk).
        written = chan.write(tx_data)
        print("write_complete", written)

        # Wait for the receiver to disconnect after receiving all data.
        wait_for_event(_IRQ_L2CAP_DISCONNECT, TIMEOUT_MS)
        print("l2cap_disconnected")

        wait_for_event(_IRQ_CENTRAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


# Acting in central role (receiver, uses raw API for backend compatibility).
def instance1():
    multitest.next()
    try:
        ble.gap_connect(BDADDR[0], BDADDR[1], 2000, 7500, 7500)
        conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)

        ble.l2cap_connect(conn_handle, _L2CAP_PSM, _L2CAP_MTU)
        conn_handle, cid, psm, our_mtu, peer_mtu = wait_for_event(_IRQ_L2CAP_CONNECT, TIMEOUT_MS)
        print("l2cap_connected")

        # Receive data via raw API.
        buf = bytearray(_L2CAP_MTU)
        rx_data = bytearray()
        while len(rx_data) < _TOTAL_BYTES:
            wait_for_event(_IRQ_L2CAP_RECV, TIMEOUT_MS)
            while True:
                n = ble.l2cap_recvinto(conn_handle, cid, buf)
                if n == 0:
                    break
                rx_data.extend(buf[:n])

        print("read_complete", len(rx_data))

        # Verify data integrity.
        random.seed(_RANDOM_SEED)
        correct = 0
        for i in range(len(rx_data)):
            if rx_data[i] == random.getrandbits(8):
                correct += 1
        print("data_verified", len(rx_data), correct)

        # Receiver initiates disconnect after all data received.
        ble.l2cap_disconnect(conn_handle, cid)
        wait_for_event(_IRQ_L2CAP_DISCONNECT, TIMEOUT_MS)

        # Disconnect GAP.
        ble.gap_disconnect(conn_handle)
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)
