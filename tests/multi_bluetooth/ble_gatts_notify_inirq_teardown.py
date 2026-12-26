# Test ble.active(0) from a disconnect callback that fires while gatts_notify()
# is blocked waiting for a buffer.  The teardown must wait until gatts_notify()
# has returned, and BLE must work again afterwards.

from micropython import const
import time, machine, bluetooth

TIMEOUT_MS = 5000

_IRQ_CENTRAL_CONNECT = const(1)
_IRQ_CENTRAL_DISCONNECT = const(2)
_IRQ_PERIPHERAL_CONNECT = const(7)
_IRQ_PERIPHERAL_DISCONNECT = const(8)

_FLAG_READ = const(0x0002)
_FLAG_NOTIFY = const(0x0010)

SERVICE_UUID = bluetooth.UUID("A5A5A5A5-FFFF-9999-1111-5A5A5A5A5A5A")
CHAR_UUID = bluetooth.UUID("00000000-1111-2222-3333-444444444444")
SERVICES = ((SERVICE_UUID, ((CHAR_UUID, _FLAG_READ | _FLAG_NOTIFY),)),)

waiting_events = {}
teardown_on_disconnect = False


def irq(event, data):
    if event in (_IRQ_CENTRAL_CONNECT, _IRQ_PERIPHERAL_CONNECT):
        waiting_events[event] = data[0]
    elif event in (_IRQ_CENTRAL_DISCONNECT, _IRQ_PERIPHERAL_DISCONNECT):
        waiting_events[event] = True
        if teardown_on_disconnect:
            ble.active(0)


def wait_for_event(event, timeout_ms):
    t0 = time.ticks_ms()
    while time.ticks_diff(time.ticks_ms(), t0) < timeout_ms:
        if event in waiting_events:
            return waiting_events.pop(event)
        machine.idle()
    raise ValueError("Timeout waiting for {}".format(event))


def start_peripheral():
    ble.active(1)
    ble.irq(irq)
    ((char_handle,),) = ble.gatts_register_services(SERVICES)
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    return char_handle


# Acting in peripheral role.
def instance0():
    global teardown_on_disconnect
    multitest.globals(BDADDR=ble.config("mac"))
    multitest.next()
    try:
        for i in range(3):
            teardown_on_disconnect = True
            char_handle = start_peripheral()
            multitest.broadcast(f"adv:{i}")
            conn_handle = wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)

            # Notify without pause so that the disconnect arrives while blocked.
            t0 = time.ticks_ms()
            while ble.active() and time.ticks_diff(time.ticks_ms(), t0) < TIMEOUT_MS:
                try:
                    ble.gatts_notify(conn_handle, char_handle, "x" * 20)
                except OSError:
                    pass
            print("inactive:", not ble.active())
            waiting_events.clear()

        # Check that a normal connection still works.
        teardown_on_disconnect = False
        start_peripheral()
        multitest.broadcast("adv:3")
        wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)
        wait_for_event(_IRQ_CENTRAL_DISCONNECT, TIMEOUT_MS)
        print("reconnect ok")
    finally:
        ble.active(0)


# Acting in central role.
def instance1():
    multitest.next()
    try:
        for i in range(4):
            multitest.wait(f"adv:{i}")
            ble.gap_connect(*BDADDR)
            conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)
            time.sleep_ms(500)
            print("gap_disconnect:", ble.gap_disconnect(conn_handle))
            wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)
