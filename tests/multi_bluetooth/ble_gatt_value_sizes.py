# Test characteristics where the value doesn't fit: writes that are longer than the buffer
# of the server, also in append mode, and a read of a value that is longer than the MTU.

from micropython import const
import time, machine, bluetooth

TIMEOUT_MS = 5000

_IRQ_CENTRAL_CONNECT = const(1)
_IRQ_CENTRAL_DISCONNECT = const(2)
_IRQ_GATTS_WRITE = const(3)
_IRQ_PERIPHERAL_CONNECT = const(7)
_IRQ_PERIPHERAL_DISCONNECT = const(8)
_IRQ_GATTC_CHARACTERISTIC_RESULT = const(11)
_IRQ_GATTC_CHARACTERISTIC_DONE = const(12)
_IRQ_GATTC_READ_RESULT = const(15)
_IRQ_GATTC_READ_DONE = const(16)
_IRQ_GATTC_WRITE_DONE = const(17)

SERVICE_UUID = bluetooth.UUID("A5A5A5A5-FFFF-9999-1111-5A5A5A5A5A5A")
CHAR_UUIDS = [bluetooth.UUID("A5A5A5A5-000{}-9999-1111-5A5A5A5A5A5A".format(i)) for i in range(3)]
CHAR_FLAGS = bluetooth.FLAG_READ | bluetooth.FLAG_WRITE
SERVICE = (SERVICE_UUID, tuple((uuid, CHAR_FLAGS) for uuid in CHAR_UUIDS))
SERVICES = (SERVICE,)

APPEND_LEN = 50
SHORT_LEN = 10
# Longer than any MTU.
LONG_VALUE = bytes(i & 0xFF for i in range(600))

waiting_events = {}
value_handles = {}
read_events = []


def irq(event, data):
    if event == _IRQ_GATTS_WRITE:
        waiting_events[event, data[1]] = None
        return
    elif event == _IRQ_GATTC_CHARACTERISTIC_RESULT:
        # conn_handle, end_handle, value_handle, properties, uuid = data
        value_handles[bluetooth.UUID(data[4])] = data[2]
        return
    elif event == _IRQ_GATTC_READ_RESULT:
        read_events.append(bytes(data[2]))
        return
    elif event in (_IRQ_GATTC_READ_DONE, _IRQ_GATTC_WRITE_DONE):
        read_events.append(data[2])
        waiting_events[event] = data[2]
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
    ((append, short, long),) = ble.gatts_register_services(SERVICES)
    ble.gatts_set_buffer(append, APPEND_LEN, True)
    ble.gatts_set_buffer(short, SHORT_LEN)
    ble.gatts_write(long, LONG_VALUE)
    multitest.globals(VALUE_HANDLES=[append, short, long])
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    multitest.next()
    try:
        wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)
        # The central writes this one last.
        wait_for_event((_IRQ_GATTS_WRITE, short), 2 * TIMEOUT_MS)
        waiting_events.clear()
        print("append", ble.gatts_read(append))
        print("append", ble.gatts_read(append))
        print("short", ble.gatts_read(short))
        # Reading a buffer in append mode makes room for new data.
        multitest.broadcast("checked")
        wait_for_event((_IRQ_GATTS_WRITE, append), TIMEOUT_MS)
        print("append", ble.gatts_read(append))
        wait_for_event(_IRQ_CENTRAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


# Acting in central role.
def instance1():
    multitest.next()
    try:
        ble.gap_connect(*BDADDR)
        conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)
        ble.gattc_discover_characteristics(conn_handle, 1, 65535)
        wait_for_event(_IRQ_GATTC_CHARACTERISTIC_DONE, TIMEOUT_MS)
        append, short, long = [value_handles[uuid] for uuid in CHAR_UUIDS]
        print("same handles as server:", [append, short, long] == VALUE_HANDLES)

        def write(value_handle, data):
            ble.gattc_write(conn_handle, value_handle, data, 1)
            return wait_for_event(_IRQ_GATTC_WRITE_DONE, TIMEOUT_MS)

        print("append", [write(append, b"0123456789abcde%05d" % i) for i in range(20)])
        print("short", write(short, b"0123456789abcdefghij"))
        multitest.wait("checked")
        print("append", write(append, b"new"))

        # There must be one result, with the start of the value, and then one done event.
        for i in range(2):
            read_events.clear()
            ble.gattc_read(conn_handle, long)
            wait_for_event(_IRQ_GATTC_READ_DONE, TIMEOUT_MS)
            time.sleep_ms(500)
            result, status = read_events
            is_part = 22 <= len(result) < len(LONG_VALUE)
            print("long", is_part, LONG_VALUE.startswith(result), status)

        ble.gap_disconnect(conn_handle)
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)
