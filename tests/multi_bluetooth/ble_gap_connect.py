# Test BLE GAP connect/disconnect

from micropython import const
import time, machine, bluetooth

TIMEOUT_MS = 4000

_IRQ_CENTRAL_CONNECT = const(1)
_IRQ_CENTRAL_DISCONNECT = const(2)
_IRQ_PERIPHERAL_CONNECT = const(7)
_IRQ_PERIPHERAL_DISCONNECT = const(8)

waiting_events = {}


def irq(event, data):
    if event == _IRQ_CENTRAL_CONNECT:
        print("_IRQ_CENTRAL_CONNECT")
        waiting_events[event] = data[0]
    elif event == _IRQ_CENTRAL_DISCONNECT:
        print("_IRQ_CENTRAL_DISCONNECT")
    elif event == _IRQ_PERIPHERAL_CONNECT:
        print("_IRQ_PERIPHERAL_CONNECT")
        waiting_events[event] = data[0]
    elif event == _IRQ_PERIPHERAL_DISCONNECT:
        print("_IRQ_PERIPHERAL_DISCONNECT")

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
    print("gap_advertise")
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    multitest.next()
    try:
        # Wait for central to connect, then wait for it to disconnect.
        wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)
        wait_for_event(_IRQ_CENTRAL_DISCONNECT, TIMEOUT_MS)

        # Start advertising again.
        print("gap_advertise")
        ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")

        # Wait for central to connect, then disconnect it. Give the central a
        # moment to complete connection establishment first: a peripheral that
        # disconnects within a few milliseconds of the connect event can leave a
        # host central's stack mid-setup (its connect() then hangs).
        conn_handle = wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)
        time.sleep_ms(800)
        print("gap_disconnect:", ble.gap_disconnect(conn_handle))
        wait_for_event(_IRQ_CENTRAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


# Acting in central role.
def instance1():
    multitest.next()
    try:
        # Connect to peripheral and then disconnect.
        print("gap_connect")
        ble.gap_connect(*BDADDR)
        conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)
        print("gap_disconnect:", ble.gap_disconnect(conn_handle))
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)

        # Connect to peripheral and then let the peripheral disconnect us.
        # Extra scan timeout allows for the peripheral to receive the disconnect
        # event and start advertising again.
        print("gap_connect")
        ble.gap_connect(BDADDR[0], BDADDR[1], 5000)
        wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)


# Host-side central role (bleak on this Linux host). Mirrors instance1()'s
# output so the same .exp validates either central. Requires a .exp file when
# run with -t host, since the cpython/unix truth instances cannot run bleak.
def host_instance():
    multitest.next()
    try:
        addr = bdaddr_to_bleak(BDADDR)

        # Connect to peripheral and then disconnect. Mirrors instance1(): the
        # central-initiated connect fires _IRQ_PERIPHERAL_CONNECT, and the
        # local gap_disconnect() tears it down firing _IRQ_PERIPHERAL_DISCONNECT.
        multitest.print("gap_connect")
        ble.connect_sync(addr)
        multitest.print("_IRQ_PERIPHERAL_CONNECT")
        multitest.print("gap_disconnect:", ble.disconnect_sync())
        multitest.print("_IRQ_PERIPHERAL_DISCONNECT")

        # Connect to peripheral and then let the peripheral disconnect us.
        multitest.print("gap_connect")
        ble.connect_sync(addr)
        multitest.print("_IRQ_PERIPHERAL_CONNECT")
        ble.wait_disconnected_sync(timeout=4.0)
        multitest.print("_IRQ_PERIPHERAL_DISCONNECT")
    finally:
        ble.disconnect_sync()
