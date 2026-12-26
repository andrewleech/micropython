# Test BLE bond persistence across BLE deinit/init cycles.
#
# Phase 1: pair and bond, storing secrets in a Python dict.
# Phase 2: deactivate BLE, reactivate, reconnect; encryption should resume
#          using stored keys (no re-pairing).
#
# This exercises mp_bluetooth_zephyr_load_keys() on Zephyr BLE and
# NimBLE's equivalent ble_secret_store_read() path.
#
# The IRQ handler must be set before ble.active(1) so that
# _IRQ_GET_SECRET callbacks from the load path can reach Python.

from micropython import const
import time, machine, bluetooth

if not hasattr(bluetooth.BLE, "gap_pair"):
    print("SKIP")
    raise SystemExit

TIMEOUT_MS = 5000

_IRQ_CENTRAL_CONNECT = const(1)
_IRQ_CENTRAL_DISCONNECT = const(2)
_IRQ_GATTS_READ_REQUEST = const(4)
_IRQ_PERIPHERAL_CONNECT = const(7)
_IRQ_PERIPHERAL_DISCONNECT = const(8)
_IRQ_GATTC_CHARACTERISTIC_RESULT = const(11)
_IRQ_GATTC_CHARACTERISTIC_DONE = const(12)
_IRQ_GATTC_READ_RESULT = const(15)
_IRQ_ENCRYPTION_UPDATE = const(28)
_IRQ_GET_SECRET = const(29)
_IRQ_SET_SECRET = const(30)

_FLAG_READ = const(0x0002)
_FLAG_READ_ENCRYPTED = const(0x0200)

SERVICE_UUID = bluetooth.UUID("A5A5A5A5-FFFF-9999-1111-5A5A5A5A5A5A")
CHAR_UUID = bluetooth.UUID("00000000-1111-2222-3333-444444444444")
CHAR = (CHAR_UUID, _FLAG_READ | _FLAG_READ_ENCRYPTED)
SERVICE = (SERVICE_UUID, (CHAR,))

waiting_events = {}
secrets = {}


def irq(event, data):
    if event == _IRQ_CENTRAL_CONNECT:
        print("_IRQ_CENTRAL_CONNECT")
        waiting_events[event] = data[0]
    elif event == _IRQ_CENTRAL_DISCONNECT:
        print("_IRQ_CENTRAL_DISCONNECT")
    elif event == _IRQ_GATTS_READ_REQUEST:
        # Don't print here - print after wait_for_event to ensure consistent ordering
        pass
    elif event == _IRQ_PERIPHERAL_CONNECT:
        print("_IRQ_PERIPHERAL_CONNECT")
        waiting_events[event] = data[0]
    elif event == _IRQ_PERIPHERAL_DISCONNECT:
        print("_IRQ_PERIPHERAL_DISCONNECT")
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
    elif event == _IRQ_ENCRYPTION_UPDATE:
        print("_IRQ_ENCRYPTION_UPDATE", data[1], data[2], data[3])
    elif event == _IRQ_SET_SECRET:
        sec_type, key, value = data
        key = (sec_type, bytes(key))
        if value is None:
            if key not in secrets:
                return False
            del secrets[key]
        else:
            secrets[key] = bytes(value)
        return True
    elif event == _IRQ_GET_SECRET:
        sec_type, index, key = data
        if key is None:
            # Enumerate by index.
            i = 0
            for (t, _key), value in secrets.items():
                if t == sec_type:
                    if i == index:
                        return value
                    i += 1
            return None
        else:
            return secrets.get((sec_type, bytes(key)), None)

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
    ((char_handle,),) = ble.gatts_register_services((SERVICE,))
    ble.gatts_write(char_handle, "encrypted")
    print("gap_advertise")
    ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")
    multitest.next()
    try:
        # --- Phase 1: Initial pairing ---

        wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)
        wait_for_event(_IRQ_ENCRYPTION_UPDATE, TIMEOUT_MS)
        wait_for_event(_IRQ_GATTS_READ_REQUEST, TIMEOUT_MS)
        print("_IRQ_GATTS_READ_REQUEST")
        wait_for_event(_IRQ_CENTRAL_DISCONNECT, TIMEOUT_MS)

        print("secrets_stored:", len(secrets) > 0)

        # --- Phase 2: Reconnect with stored bond ---

        # Deactivate and reactivate BLE.
        # The IRQ handler persists, so _IRQ_GET_SECRET will reach Python
        # during mp_bluetooth_zephyr_load_keys() on the next ble.active(1).
        ble.active(0)
        time.sleep_ms(500)
        waiting_events.clear()
        ble.active(1)
        ble.config(mitm=True, le_secure=True, bond=True)
        ((char_handle,),) = ble.gatts_register_services((SERVICE,))
        ble.gatts_write(char_handle, "encrypted_phase2")

        multitest.broadcast("phase2_ready")
        multitest.wait("phase2_ready")

        print("gap_advertise")
        ble.gap_advertise(20_000, b"\x02\x01\x06\x04\xffMPY")

        wait_for_event(_IRQ_CENTRAL_CONNECT, TIMEOUT_MS)
        # Should auto-encrypt using stored bond, no _IRQ_SET_SECRET expected.
        wait_for_event(_IRQ_ENCRYPTION_UPDATE, TIMEOUT_MS)
        wait_for_event(_IRQ_GATTS_READ_REQUEST, TIMEOUT_MS)
        print("_IRQ_GATTS_READ_REQUEST")
        wait_for_event(_IRQ_CENTRAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


# Acting in central role.
def instance1():
    multitest.next()
    try:
        # --- Phase 1: Connect, pair, read, disconnect ---

        print("gap_connect")
        ble.gap_connect(*BDADDR)
        conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)

        ble.gattc_discover_characteristics(conn_handle, 1, 65535)
        value_handle = wait_for_event(_IRQ_GATTC_CHARACTERISTIC_RESULT, TIMEOUT_MS)
        wait_for_event(_IRQ_GATTC_CHARACTERISTIC_DONE, TIMEOUT_MS)

        print("gap_pair")
        ble.gap_pair(conn_handle)
        wait_for_event(_IRQ_ENCRYPTION_UPDATE, TIMEOUT_MS)

        print("gattc_read")
        ble.gattc_read(conn_handle, value_handle)
        wait_for_event(_IRQ_GATTC_READ_RESULT, TIMEOUT_MS)

        print("gap_disconnect:", ble.gap_disconnect(conn_handle))
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)

        print("secrets_stored:", len(secrets) > 0)

        # --- Phase 2: Reconnect using stored bond ---

        ble.active(0)
        time.sleep_ms(500)
        waiting_events.clear()
        ble.active(1)
        ble.config(mitm=True, le_secure=True, bond=True)

        multitest.broadcast("phase2_ready")
        multitest.wait("phase2_ready")

        print("gap_connect")
        ble.gap_connect(*BDADDR)
        conn_handle = wait_for_event(_IRQ_PERIPHERAL_CONNECT, TIMEOUT_MS)

        # Re-pair triggers encryption with stored keys (not full SMP pairing).
        print("gap_pair")
        ble.gap_pair(conn_handle)
        wait_for_event(_IRQ_ENCRYPTION_UPDATE, TIMEOUT_MS)

        ble.gattc_discover_characteristics(conn_handle, 1, 65535)
        value_handle = wait_for_event(_IRQ_GATTC_CHARACTERISTIC_RESULT, TIMEOUT_MS)
        wait_for_event(_IRQ_GATTC_CHARACTERISTIC_DONE, TIMEOUT_MS)

        print("gattc_read")
        ble.gattc_read(conn_handle, value_handle)
        wait_for_event(_IRQ_GATTC_READ_RESULT, TIMEOUT_MS)

        print("gap_disconnect:", ble.gap_disconnect(conn_handle))
        wait_for_event(_IRQ_PERIPHERAL_DISCONNECT, TIMEOUT_MS)
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.irq(irq)
ble.config(mitm=True, le_secure=True, bond=True)
ble.active(1)
ble.gap_unpair()
