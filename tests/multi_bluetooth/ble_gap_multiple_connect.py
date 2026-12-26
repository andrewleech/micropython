# Test that connection handles stay valid when other devices connect and disconnect.
# Needs three devices: two peripherals and one central.

from micropython import const
import time, machine, bluetooth

if not hasattr(bluetooth, "BLE"):
    print("SKIP")
    raise SystemExit

TIMEOUT_MS = 8000

_IRQ_CENTRAL_CONNECT = const(1)
_IRQ_CENTRAL_DISCONNECT = const(2)
_IRQ_PERIPHERAL_CONNECT = const(7)
_IRQ_PERIPHERAL_DISCONNECT = const(8)
_IRQ_GATTC_CHARACTERISTIC_RESULT = const(11)
_IRQ_GATTC_CHARACTERISTIC_DONE = const(12)
_IRQ_GATTC_READ_RESULT = const(15)
_IRQ_GATTC_READ_DONE = const(16)

SERVICE_UUID = bluetooth.UUID("A5A5A5A5-FFFF-9999-1111-5A5A5A5A5A5A")
CHAR_UUID = bluetooth.UUID("00000000-1111-2222-3333-444444444444")
SERVICE = (SERVICE_UUID, ((CHAR_UUID, bluetooth.FLAG_READ),))

waiting_events = {}


def irq(event, data):
    if event in (_IRQ_CENTRAL_CONNECT, _IRQ_CENTRAL_DISCONNECT):
        waiting_events[event] = data[0]
    elif event in (_IRQ_PERIPHERAL_CONNECT, _IRQ_PERIPHERAL_DISCONNECT):
        waiting_events[event] = data[0]
    elif event == _IRQ_GATTC_CHARACTERISTIC_RESULT:
        if data[-1] == CHAR_UUID:
            waiting_events[event] = data[2]
        return
    elif event == _IRQ_GATTC_READ_RESULT:
        waiting_events[event] = (data[0], bytes(data[2]))
        return
    elif event in (_IRQ_GATTC_CHARACTERISTIC_DONE, _IRQ_GATTC_READ_DONE):
        waiting_events[event] = data[0]


def wait_for_event(event, timeout_ms):
    t0 = time.ticks_ms()
    while time.ticks_diff(time.ticks_ms(), t0) < timeout_ms:
        if event in waiting_events:
            return waiting_events.pop(event)
        machine.idle()
    raise ValueError("Timeout waiting for {}".format(event))


def connect(addr):
    ble.gap_connect(*addr)
    conn = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)
    ble.gattc_discover_characteristics(conn, 1, 65535)
    wait_for_event(_IRQ_GATTC_CHARACTERISTIC_DONE, TIMEOUT_MS)
    return conn, waiting_events.pop(_IRQ_GATTC_CHARACTERISTIC_RESULT)


def disconnect(conn):
    ble.gap_disconnect(conn)
    print("disconnected", wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS) == conn)


def read(conn, value_handle):
    ble.gattc_read(conn, value_handle)
    print("read done", wait_for_event(_IRQ_GATTC_READ_DONE, TIMEOUT_MS) == conn)
    from_conn, value = waiting_events.pop(_IRQ_GATTC_READ_RESULT)
    print("read", from_conn == conn, value)


def peripheral(value, connections):
    ((char_handle,),) = ble.gatts_register_services((SERVICE,))
    ble.gatts_write(char_handle, value)
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    multitest.next()
    for i in range(connections):
        # The central can use the other peripheral for some time before this one.
        wait_for_event(_IRQ_CENTRAL_CONNECT, 3 * TIMEOUT_MS)
        print("central connected")
        wait_for_event(_IRQ_CENTRAL_DISCONNECT, 3 * TIMEOUT_MS)
        print("central disconnected")
        if i + 1 < connections:
            ble.gap_advertise(20_000)


# First peripheral, connected twice.
def instance0():
    multitest.globals(ADDR1=ble.config("mac"))
    try:
        peripheral(b"first", 2)
    finally:
        ble.active(0)


# Second peripheral.
def instance1():
    multitest.globals(ADDR2=ble.config("mac"))
    try:
        peripheral(b"second", 1)
    finally:
        ble.active(0)


# Central.
def instance2():
    multitest.next()
    try:
        a = connect(ADDR1)
        read(*a)
        b = connect(ADDR2)
        print("different handles", a[0] != b[0])
        read(*a)
        read(*b)
        disconnect(a[0])
        read(*b)
        a = connect(ADDR1)
        print("different handles", a[0] != b[0])
        read(*b)
        read(*a)
        disconnect(b[0])
        read(*a)
        disconnect(a[0])
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)
