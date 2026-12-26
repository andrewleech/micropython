# Test BLE GAP pairing with passkey entry, and read an authenticated characteristic.
from micropython import const
import random, sys, time, machine, bluetooth

if not hasattr(bluetooth.BLE, "gap_pair"):
    print("SKIP")
    raise SystemExit

TIMEOUT_MS = 4000
# Passkey entry takes 20 round trips, but stay below the 10s limit of run-multitests.py.
PAIR_TIMEOUT_MS = 8000

_IRQ_CENTRAL_CONNECT = const(1)
_IRQ_CENTRAL_DISCONNECT = const(2)
_IRQ_GATTS_READ_REQUEST = const(4)
_IRQ_PERIPHERAL_CONNECT = const(7)
_IRQ_PERIPHERAL_DISCONNECT = const(8)
_IRQ_GATTC_CHARACTERISTIC_RESULT = const(11)
_IRQ_GATTC_CHARACTERISTIC_DONE = const(12)
_IRQ_GATTC_READ_RESULT = const(15)
_IRQ_GATTC_READ_DONE = const(16)
_IRQ_ENCRYPTION_UPDATE = const(28)
_IRQ_PASSKEY_ACTION = const(31)

_FLAG_READ = const(0x0002)
_FLAG_READ_AUTHENTICATED = const(0x0400)

_IO_CAPABILITY_DISPLAY_ONLY = const(0)
_IO_CAPABILITY_KEYBOARD_ONLY = const(2)
_IO_CAPABILITY_NO_INPUT_OUTPUT = const(3)

SERVICE_UUID = bluetooth.UUID("A5A5A5A5-FFFF-9999-1111-5A5A5A5A5A5A")
CHAR_UUID = bluetooth.UUID("00000000-1111-2222-3333-444444444444")
CHAR = (CHAR_UUID, _FLAG_READ | _FLAG_READ_AUTHENTICATED)
SERVICE = (SERVICE_UUID, (CHAR,))

waiting_events = {}


# Events that follow the traffic of the other instance are printed after waiting for them,
# to keep the order of the output fixed.
def irq(event, data):
    if event == _IRQ_CENTRAL_CONNECT:
        print("_IRQ_CENTRAL_CONNECT")
        waiting_events[event] = data[0]
    elif event == _IRQ_PERIPHERAL_CONNECT:
        print("_IRQ_PERIPHERAL_CONNECT")
        waiting_events[event] = data[0]
    elif event == _IRQ_GATTC_CHARACTERISTIC_RESULT:
        if data[-1] == CHAR_UUID:
            print("_IRQ_GATTC_CHARACTERISTIC_RESULT", data[-1])
            waiting_events[event] = data[2]
        else:
            return
    elif event == _IRQ_GATTC_CHARACTERISTIC_DONE:
        print("_IRQ_GATTC_CHARACTERISTIC_DONE")
    elif event == _IRQ_GATTC_READ_RESULT:
        print("_IRQ_GATTC_READ_RESULT", bytes(data[-1]))
    elif event == _IRQ_GATTC_READ_DONE:
        waiting_events[event] = data[2] == 0
    elif event == _IRQ_ENCRYPTION_UPDATE:
        waiting_events[event] = data[1], data[2], data[3]
    elif event == _IRQ_PASSKEY_ACTION:
        print("_IRQ_PASSKEY_ACTION", data[1])
        waiting_events[event] = data[1], data[2]

    if event not in waiting_events:
        waiting_events[event] = None


def wait_for_event(event, timeout_ms):
    t0 = time.ticks_ms()
    while time.ticks_diff(time.ticks_ms(), t0) < timeout_ms:
        if event in waiting_events:
            return waiting_events.pop(event)
        machine.idle()
    raise ValueError("Timeout waiting for {}".format(event))


# multitest.wait() only matches a fixed message, so read the broadcast directly.
def receive_passkey():
    prefix = "BROADCAST passkey "
    while True:
        line = sys.stdin.readline().rstrip()
        if line.startswith(prefix):
            return int(line[len(prefix) :])


def display_passkey(conn_handle):
    action, passkey = wait_for_event(_IRQ_PASSKEY_ACTION, PAIR_TIMEOUT_MS)
    if not passkey:
        # NimBLE takes the passkey from the application, Zephyr puts its own in the event.
        passkey = 100_000 + random.getrandbits(19)
    ble.gap_passkey(conn_handle, action, passkey)
    multitest.broadcast("passkey {}".format(passkey))


def start(io):
    ble.config(io=io, mitm=True, le_secure=True, bond=False)
    ble.active(1)
    ble.gap_unpair()  # Clear stale bonds/CCC from persistent storage
    ble.irq(irq)


def stop():
    ble.active(0)
    # The setting outlives a soft reset, and other tests rely on the default.
    ble.config(io=_IO_CAPABILITY_NO_INPUT_OUTPUT)


def read_characteristic(conn_handle, value_handle):
    print("gattc_read")
    ble.gattc_read(conn_handle, value_handle)
    print("read allowed:", wait_for_event(_IRQ_GATTC_READ_DONE, TIMEOUT_MS))


# Acting in peripheral role.
def instance0():
    start(_IO_CAPABILITY_DISPLAY_ONLY)
    multitest.globals(BDADDR=ble.config("mac"))
    ((char_handle,),) = ble.gatts_register_services((SERVICE,))
    ble.gatts_write(char_handle, "authenticated")
    print("gap_advertise")
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    multitest.next()
    try:
        # Wait for central to connect.
        conn_handle = wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)

        # Show the passkey to the central.
        display_passkey(conn_handle)

        # Wait for pairing event.
        print("_IRQ_ENCRYPTION_UPDATE", *wait_for_event(_IRQ_ENCRYPTION_UPDATE, PAIR_TIMEOUT_MS))

        # Wait for GATTS read request.
        wait_for_event(_IRQ_GATTS_READ_REQUEST, TIMEOUT_MS)
        print("_IRQ_GATTS_READ_REQUEST")

        # Wait for central to disconnect.
        wait_for_event(_IRQ_CENTRAL_DISCONNECT, TIMEOUT_MS)
        print("_IRQ_CENTRAL_DISCONNECT")
    finally:
        stop()


# Acting in central role.
def instance1():
    start(_IO_CAPABILITY_KEYBOARD_ONLY)
    multitest.next()
    try:
        # Connect to peripheral.
        print("gap_connect")
        ble.gap_connect(*BDADDR)
        conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)

        # Discover characteristics (before pairing, doesn't need to be authenticated).
        ble.gattc_discover_characteristics(conn_handle, 1, 65535)
        value_handle = wait_for_event(_IRQ_GATTC_CHARACTERISTIC_RESULT, TIMEOUT_MS)
        wait_for_event(_IRQ_GATTC_CHARACTERISTIC_DONE, TIMEOUT_MS)

        # The link is not authenticated yet, so the read must fail.
        read_characteristic(conn_handle, value_handle)

        # Pair with the peripheral.
        print("gap_pair")
        ble.gap_pair(conn_handle)

        # Enter the passkey that the peripheral shows.
        action, _ = wait_for_event(_IRQ_PASSKEY_ACTION, PAIR_TIMEOUT_MS)
        passkey = receive_passkey()
        print("gap_passkey")
        ble.gap_passkey(conn_handle, action, passkey)

        # Wait for the pairing event.
        print("_IRQ_ENCRYPTION_UPDATE", *wait_for_event(_IRQ_ENCRYPTION_UPDATE, PAIR_TIMEOUT_MS))

        # Read the peripheral's characteristic, should be authenticated.
        read_characteristic(conn_handle, value_handle)

        # Disconnect from the peripheral.
        print("gap_disconnect:", ble.gap_disconnect(conn_handle))
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)
        print("_IRQ_PERIPHERAL_DISCONNECT")
    finally:
        stop()


ble = bluetooth.BLE()
