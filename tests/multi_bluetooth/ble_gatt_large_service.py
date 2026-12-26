# Test a service with more than 32 attributes: discover, read, write and notify.

from micropython import const
import time, machine, bluetooth

TIMEOUT_MS = 5000

_IRQ_CENTRAL_CONNECT = const(1)
_IRQ_CENTRAL_DISCONNECT = const(2)
_IRQ_GATTS_WRITE = const(3)
_IRQ_PERIPHERAL_CONNECT = const(7)
_IRQ_PERIPHERAL_DISCONNECT = const(8)
_IRQ_GATTC_SERVICE_RESULT = const(9)
_IRQ_GATTC_SERVICE_DONE = const(10)
_IRQ_GATTC_CHARACTERISTIC_RESULT = const(11)
_IRQ_GATTC_CHARACTERISTIC_DONE = const(12)
_IRQ_GATTC_DESCRIPTOR_RESULT = const(13)
_IRQ_GATTC_DESCRIPTOR_DONE = const(14)
_IRQ_GATTC_READ_RESULT = const(15)
_IRQ_GATTC_READ_DONE = const(16)
_IRQ_GATTC_WRITE_DONE = const(17)
_IRQ_GATTC_NOTIFY = const(18)

_CCCD_UUID = bluetooth.UUID(const(0x2902))

# Each characteristic has 3 attributes: declaration, value and CCCD.
NUM_CHARS = 14

# The first, one with all its attributes after the first 32, and the last.
SUBSCRIBE = (0, 11, NUM_CHARS - 1)


# Use a mix of 16-bit and 128-bit UUIDs.
def char_uuid(i):
    if i % 2 == 0:
        return bluetooth.UUID(0xA500 + i)
    return bluetooth.UUID("A5A5A5A5-{:04x}-9999-1111-5A5A5A5A5A5A".format(i))


SERVICE_UUID = bluetooth.UUID("A5A5A5A5-FFFF-9999-1111-5A5A5A5A5A5A")
CHAR_UUIDS = [char_uuid(i) for i in range(NUM_CHARS)]
CHAR_FLAGS = bluetooth.FLAG_READ | bluetooth.FLAG_WRITE | bluetooth.FLAG_NOTIFY
SERVICE = (SERVICE_UUID, tuple((uuid, CHAR_FLAGS) for uuid in CHAR_UUIDS))
SERVICES = (SERVICE,)

waiting_events = {}
char_results = []
notifications = []


def irq(event, data):
    if event == _IRQ_CENTRAL_CONNECT:
        print("_IRQ_CENTRAL_CONNECT")
    elif event == _IRQ_CENTRAL_DISCONNECT:
        print("_IRQ_CENTRAL_DISCONNECT")
    elif event == _IRQ_GATTS_WRITE:
        waiting_events[event, data[1]] = None
        return
    elif event == _IRQ_PERIPHERAL_CONNECT:
        print("_IRQ_PERIPHERAL_CONNECT")
        waiting_events[event] = data[0]
    elif event == _IRQ_PERIPHERAL_DISCONNECT:
        print("_IRQ_PERIPHERAL_DISCONNECT")
    elif event == _IRQ_GATTC_SERVICE_RESULT:
        # conn_handle, start_handle, end_handle, uuid = data
        waiting_events[event] = (data[1], data[2])
    elif event == _IRQ_GATTC_CHARACTERISTIC_RESULT:
        # conn_handle, end_handle, value_handle, properties, uuid = data
        char_results.append((data[2], data[1], data[3], bluetooth.UUID(data[4])))
        return
    elif event == _IRQ_GATTC_DESCRIPTOR_RESULT:
        # conn_handle, dsc_handle, uuid = data
        if data[2] == _CCCD_UUID:
            waiting_events[event] = data[1]
        return
    elif event == _IRQ_GATTC_READ_RESULT:
        waiting_events[event] = bytes(data[2])
    elif event in (_IRQ_GATTC_READ_DONE, _IRQ_GATTC_WRITE_DONE):
        waiting_events[event] = data[2]
    elif event == _IRQ_GATTC_NOTIFY:
        notifications.append((data[1], bytes(data[2])))
        return

    if event not in waiting_events:
        waiting_events[event] = None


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
    (handles,) = ble.gatts_register_services(SERVICES)
    print("registered:", len(handles), len(set(handles)))
    for i, handle in enumerate(handles):
        ble.gatts_write(handle, "periph{}".format(i))
    print("gap_advertise")
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    multitest.next()
    try:
        wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)

        # The central writes to each characteristic in turn.
        for i, handle in enumerate(handles):
            wait_for_event((_IRQ_GATTS_WRITE, handle), 2 * TIMEOUT_MS)
            print("written:", i, ble.gatts_read(handle))

        # Another write is the sign that the central has subscribed. Update all of them, only
        # the subscribed ones should be sent.
        wait_for_event((_IRQ_GATTS_WRITE, handles[0]), TIMEOUT_MS)
        for i, handle in enumerate(handles):
            ble.gatts_write(handle, "notify{}".format(i), True)

        wait_for_event(_IRQ_CENTRAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


# Acting in central role.
def instance1():
    multitest.next()
    try:
        print("gap_connect")
        ble.gap_connect(*BDADDR)
        conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)

        # Discover the service and all its characteristics.
        ble.gattc_discover_services(conn_handle, SERVICE_UUID)
        wait_for_event(_IRQ_GATTC_SERVICE_DONE, TIMEOUT_MS)
        start_handle, end_handle = wait_for_event(_IRQ_GATTC_SERVICE_RESULT, TIMEOUT_MS)
        ble.gattc_discover_characteristics(conn_handle, start_handle, end_handle)
        wait_for_event(_IRQ_GATTC_CHARACTERISTIC_DONE, TIMEOUT_MS)
        print("discovered:", len(char_results))
        for _, _, properties, uuid in char_results:
            print(uuid, hex(properties))

        # Read and write each characteristic.
        for i, (value_handle, _, _, _) in enumerate(char_results):
            ble.gattc_read(conn_handle, value_handle)
            status = wait_for_event(_IRQ_GATTC_READ_DONE, TIMEOUT_MS)
            print("read:", i, status, wait_for_event(_IRQ_GATTC_READ_RESULT, TIMEOUT_MS))
            ble.gattc_write(conn_handle, value_handle, "central{}".format(i), 1)
            print("write:", i, wait_for_event(_IRQ_GATTC_WRITE_DONE, TIMEOUT_MS))

        # Subscribe to some of the characteristics.
        for i in SUBSCRIBE:
            value_handle, end_handle, _, _ = char_results[i]
            ble.gattc_discover_descriptors(conn_handle, value_handle, end_handle)
            wait_for_event(_IRQ_GATTC_DESCRIPTOR_DONE, TIMEOUT_MS)
            cccd_handle = wait_for_event(_IRQ_GATTC_DESCRIPTOR_RESULT, TIMEOUT_MS)
            ble.gattc_write(conn_handle, cccd_handle, b"\x01\x00", 1)
            print("subscribe:", i, wait_for_event(_IRQ_GATTC_WRITE_DONE, TIMEOUT_MS))
        ble.gattc_write(conn_handle, char_results[0][0], "subscribed", 1)
        wait_for_event(_IRQ_GATTC_WRITE_DONE, TIMEOUT_MS)

        # Wait for a notification from each of those.
        t0 = time.ticks_ms()
        while len(notifications) < len(SUBSCRIBE):
            if time.ticks_diff(time.ticks_ms(), t0) > TIMEOUT_MS:
                print("Timeout waiting for notifications")
                break
            machine.idle()

        print("gap_disconnect:", ble.gap_disconnect(conn_handle))
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)

        value_handles = [result[0] for result in char_results]
        for value_handle, value in sorted(notifications):
            print("notified:", value_handles.index(value_handle), value)
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)
