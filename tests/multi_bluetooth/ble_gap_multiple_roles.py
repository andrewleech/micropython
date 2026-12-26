# Test a device that is a peripheral and a central at the same time: it is connected to by
# one device while it tries to connect to another. Then use both connections at once.

from micropython import const
import time, machine, bluetooth, errno

TIMEOUT_MS = 5000

_IRQ_CENTRAL_CONNECT = const(1)
_IRQ_CENTRAL_DISCONNECT = const(2)
_IRQ_GATTS_WRITE = const(3)
_IRQ_PERIPHERAL_CONNECT = const(7)
_IRQ_PERIPHERAL_DISCONNECT = const(8)
_IRQ_GATTC_CHARACTERISTIC_RESULT = const(11)
_IRQ_GATTC_CHARACTERISTIC_DONE = const(12)
_IRQ_GATTC_READ_RESULT = const(15)
_IRQ_GATTC_WRITE_DONE = const(17)

UUID = bluetooth.UUID("A5A5A5A5-FFFF-9999-1111-5A5A5A5A5A5A")
SERVICES = ((UUID, ((UUID, bluetooth.FLAG_READ | bluetooth.FLAG_WRITE),)),)
ADV_DATA = b"\x02\x01\x06\x04\xffMPY"

waiting_events = {}


def irq(event, data):
    if event in (_IRQ_CENTRAL_CONNECT, _IRQ_PERIPHERAL_CONNECT):
        waiting_events[event] = (data[0], bytes(data[2]))
    elif event in (_IRQ_CENTRAL_DISCONNECT, _IRQ_PERIPHERAL_DISCONNECT):
        waiting_events[event] = data[0]
    elif event == _IRQ_GATTS_WRITE:
        waiting_events[event] = ble.gatts_read(data[1])
    elif event == _IRQ_GATTC_CHARACTERISTIC_RESULT:
        # conn_handle, end_handle, value_handle, properties, uuid = data
        if data[4] == UUID:
            waiting_events[event] = data[2]
    elif event == _IRQ_GATTC_CHARACTERISTIC_DONE:
        waiting_events[event] = None
    elif event == _IRQ_GATTC_READ_RESULT:
        waiting_events[event, data[0]] = bytes(data[2])
    elif event == _IRQ_GATTC_WRITE_DONE:
        waiting_events[event, data[0]] = data[2]


def wait_for_event(event, timeout_ms=TIMEOUT_MS):
    t0 = time.ticks_ms()
    while time.ticks_diff(time.ticks_ms(), t0) < timeout_ms:
        if event in waiting_events:
            return waiting_events.pop(event)
        machine.idle()
    raise ValueError("Timeout waiting for {}".format(event))


def register_services(value):
    ((handle,),) = ble.gatts_register_services(SERVICES)
    ble.gatts_write(handle, value)


def discover(conn_handle):
    ble.gattc_discover_characteristics(conn_handle, 1, 65535)
    wait_for_event(_IRQ_GATTC_CHARACTERISTIC_DONE)
    return wait_for_event(_IRQ_GATTC_CHARACTERISTIC_RESULT)


# Peripheral.
def instance0():
    multitest.globals(ADDR0=ble.config("mac"))
    register_services("from peripheral")
    multitest.next()
    try:
        multitest.wait("central connected")
        ble.gap_advertise(20_000, ADV_DATA)
        wait_for_event(_IRQ_CENTRAL_CONNECT)
        print("connected")
        print("written", wait_for_event(_IRQ_GATTS_WRITE))
        wait_for_event(_IRQ_CENTRAL_DISCONNECT)
    finally:
        ble.active(0)


# Has both roles.
def instance1():
    multitest.globals(ADDR1=ble.config("mac"))
    register_services("both")
    multitest.next()
    try:
        # Cancelling a connection must not affect the advertising that was started after it.
        ble.gap_connect(*ADDR0)
        ble.gap_advertise(20_000, ADV_DATA)
        ble.gap_connect(None)
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT)
        print("cancelled")

        # The other peripheral doesn't advertise yet.
        ble.gap_connect(ADDR0[0], ADDR0[1], 10_000)
        multitest.broadcast("connecting")
        central, addr = wait_for_event(_IRQ_CENTRAL_CONNECT)
        print("central connected", addr != ADDR0[1])
        multitest.broadcast("central connected")
        peripheral, addr = wait_for_event(_IRQ_PERIPHERAL_CONNECT)
        print("peripheral connected", addr == ADDR0[1])
        print("different handles", central != peripheral)

        # The services can't change now.
        try:
            register_services("changed")
        except OSError as er:
            print("register EBUSY:", er.errno == errno.EBUSY)

        # Read from and write to both at the same time.
        value_handles = {}
        for conn_handle in (central, peripheral):
            value_handles[conn_handle] = discover(conn_handle)
        for conn_handle, value_handle in value_handles.items():
            ble.gattc_read(conn_handle, value_handle)
        print("central", wait_for_event((_IRQ_GATTC_READ_RESULT, central)))
        print("peripheral", wait_for_event((_IRQ_GATTC_READ_RESULT, peripheral)))
        ble.gattc_write(central, value_handles[central], "to central", 1)
        ble.gattc_write(peripheral, value_handles[peripheral], "to peripheral", 1)
        print("write", wait_for_event((_IRQ_GATTC_WRITE_DONE, central)))
        print("write", wait_for_event((_IRQ_GATTC_WRITE_DONE, peripheral)))

        print("gap_disconnect", ble.gap_disconnect(central))
        print("central disconnected", wait_for_event(_IRQ_CENTRAL_DISCONNECT) == central)
        print("gap_disconnect", ble.gap_disconnect(central))
        print("gap_disconnect", ble.gap_disconnect(peripheral))
        print("peripheral disconnected", wait_for_event(_IRQ_PERIPHERAL_DISCONNECT) == peripheral)

        register_services("changed")
        print("registered")
    finally:
        ble.active(0)


# Central.
def instance2():
    register_services("from central")
    multitest.next()
    try:
        multitest.wait("connecting")
        ble.gap_connect(*ADDR1)
        conn_handle, _ = wait_for_event(_IRQ_PERIPHERAL_CONNECT)
        print("connected")
        ble.gattc_read(conn_handle, discover(conn_handle))
        print(wait_for_event((_IRQ_GATTC_READ_RESULT, conn_handle)))
        print("written", wait_for_event(_IRQ_GATTS_WRITE))
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT)
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)
