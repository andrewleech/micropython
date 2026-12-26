# Test two connect-disconnect cycles where the central always disconnects.

from micropython import const
import machine
import bluetooth
import time

TIMEOUT_MS = 10000

_IRQ_CENTRAL_CONNECT = const(1)
_IRQ_CENTRAL_DISCONNECT = const(2)
_IRQ_PERIPHERAL_CONNECT = const(7)
_IRQ_PERIPHERAL_DISCONNECT = const(8)

waiting_events = {}


def irq(event, data):
    # `data` is only valid during this callback, so copy the values.
    if event in waiting_events:
        if event == _IRQ_CENTRAL_CONNECT or event == _IRQ_PERIPHERAL_CONNECT:
            waiting_events[event] = (data[0], data[1], bytes(data[2]))
        elif event == _IRQ_CENTRAL_DISCONNECT or event == _IRQ_PERIPHERAL_DISCONNECT:
            waiting_events[event] = (data[0], data[1], bytes(data[2]))
        else:
            waiting_events[event] = data


def wait_for_event(event, timeout_ms=TIMEOUT_MS):
    waiting_events[event] = None
    t0 = time.ticks_ms()
    while waiting_events[event] is None:
        if time.ticks_diff(time.ticks_ms(), t0) > timeout_ms:
            raise ValueError("Timeout waiting for {}".format(event))
        machine.idle()
    result = waiting_events.pop(event)
    return result


ble = bluetooth.BLE()
ble.irq(irq)
ble.active(1)


def instance0():
    # Peripheral: advertise, wait for connect/disconnect, repeat.
    multitest.globals(BDADDR=ble.config("mac"))
    multitest.next()
    for cycle in range(2):
        print("gap_advertise cycle", cycle)
        ble.gap_advertise(20_000, b"\x02\x01\x06\x04\x09GAP")
        wait_for_event(_IRQ_CENTRAL_CONNECT)
        print("_IRQ_CENTRAL_CONNECT")
        # Wait for central to disconnect
        wait_for_event(_IRQ_CENTRAL_DISCONNECT)
        print("_IRQ_CENTRAL_DISCONNECT")
    ble.active(0)


def instance1():
    # Central: scan, connect, disconnect (locally), repeat.
    multitest.next()
    for cycle in range(2):
        print("gap_connect cycle", cycle)
        ble.gap_connect(BDADDR[0], BDADDR[1], 2000)
        conn_handle, _, _ = wait_for_event(_IRQ_PERIPHERAL_CONNECT)
        print("_IRQ_PERIPHERAL_CONNECT")
        # Small delay for post-connect procedures to settle
        time.sleep_ms(500)
        # Central disconnects using the actual connection handle.
        ble.gap_disconnect(conn_handle)
        print("gap_disconnect: True")
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT)
        print("_IRQ_PERIPHERAL_DISCONNECT")
    ble.active(0)
