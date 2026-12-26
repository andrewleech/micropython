# Test discovery of characteristics by UUID.

from micropython import const
import time, machine, bluetooth

TIMEOUT_MS = 5000

_IRQ_CENTRAL_CONNECT = const(1)
_IRQ_CENTRAL_DISCONNECT = const(2)
_IRQ_PERIPHERAL_CONNECT = const(7)
_IRQ_PERIPHERAL_DISCONNECT = const(8)
_IRQ_GATTC_SERVICE_RESULT = const(9)
_IRQ_GATTC_SERVICE_DONE = const(10)
_IRQ_GATTC_CHARACTERISTIC_RESULT = const(11)
_IRQ_GATTC_CHARACTERISTIC_DONE = const(12)

SERVICE_UUID = bluetooth.UUID("A5A5A5A5-FFFF-9999-1111-5A5A5A5A5A5A")
UUID_16 = bluetooth.UUID(0xA501)
UUID_128 = bluetooth.UUID("A5A5A5A5-0001-9999-1111-5A5A5A5A5A5A")
UUID_SHARED = bluetooth.UUID("A5A5A5A5-0002-9999-1111-5A5A5A5A5A5A")
UUID_MISSING_16 = bluetooth.UUID(0xA502)
UUID_MISSING_128 = bluetooth.UUID("A5A5A5A5-0003-9999-1111-5A5A5A5A5A5A")

# The flags are different so that the two with the same UUID can be told apart.
SERVICE = (
    SERVICE_UUID,
    (
        (UUID_16, bluetooth.FLAG_READ | bluetooth.FLAG_NOTIFY),
        (UUID_SHARED, bluetooth.FLAG_READ),
        (UUID_128, bluetooth.FLAG_READ | bluetooth.FLAG_WRITE | bluetooth.FLAG_NOTIFY),
        (UUID_SHARED, bluetooth.FLAG_READ | bluetooth.FLAG_WRITE),
    ),
)
SERVICES = (SERVICE,)

waiting_events = {}
char_results = []
num_char_done = 0


def irq(event, data):
    global num_char_done
    if event == _IRQ_CENTRAL_CONNECT:
        print("_IRQ_CENTRAL_CONNECT")
    elif event == _IRQ_CENTRAL_DISCONNECT:
        print("_IRQ_CENTRAL_DISCONNECT")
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
    elif event == _IRQ_GATTC_CHARACTERISTIC_DONE:
        num_char_done += 1
        waiting_events[event] = data[1]

    if event not in waiting_events:
        waiting_events[event] = None


def wait_for_event(event, timeout_ms):
    t0 = time.ticks_ms()
    while time.ticks_diff(time.ticks_ms(), t0) < timeout_ms:
        if event in waiting_events:
            return waiting_events.pop(event)
        machine.idle()
    raise ValueError("Timeout waiting for {}".format(event))


def discover(name, *args):
    char_results.clear()
    ble.gattc_discover_characteristics(*args)
    status = wait_for_event(_IRQ_GATTC_CHARACTERISTIC_DONE, TIMEOUT_MS)
    print("discover {}: {} results, status {}".format(name, len(char_results), status))
    for _, _, properties, uuid in char_results:
        print(uuid, hex(properties))
    return list(char_results)


# Acting in peripheral role.
def instance0():
    multitest.globals(BDADDR=ble.config("mac"))
    ble.gatts_register_services(SERVICES)
    print("gap_advertise")
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    multitest.next()
    try:
        wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)
        wait_for_event(_IRQ_CENTRAL_DISCONNECT, 2 * TIMEOUT_MS)
    finally:
        ble.active(0)


# Acting in central role.
def instance1():
    multitest.next()
    try:
        print("gap_connect")
        ble.gap_connect(*BDADDR)
        conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)

        # Discover the service.
        ble.gattc_discover_services(conn_handle, SERVICE_UUID)
        wait_for_event(_IRQ_GATTC_SERVICE_DONE, TIMEOUT_MS)
        start_handle, end_handle = wait_for_event(_IRQ_GATTC_SERVICE_RESULT, TIMEOUT_MS)

        # Discover all characteristics.
        all_results = discover("all", conn_handle, start_handle, end_handle)

        # Discover by UUID. The handles must be the same as in the full discovery, also the
        # end handle, which comes from the next characteristic.
        for name, uuid in (
            ("16-bit", UUID_16),
            ("128-bit", UUID_128),
            ("shared", UUID_SHARED),
            ("missing 16-bit", UUID_MISSING_16),
            ("missing 128-bit", UUID_MISSING_128),
        ):
            results = discover(name, conn_handle, start_handle, end_handle, uuid)
            print("same handles:", results == [r for r in all_results if r[3] == uuid])

        print("gap_disconnect:", ble.gap_disconnect(conn_handle))
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)

        # There must be one event for each discovery.
        print("done events:", num_char_done)
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)
