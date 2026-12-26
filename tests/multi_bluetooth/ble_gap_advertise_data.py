# Test the advertising data: reuse of the previous data, invalid data, and that starting
# to advertise many times doesn't use up memory.

from micropython import const
import gc, time, machine, bluetooth

_IRQ_SCAN_RESULT = const(5)

SCAN_MS = 1000

# The start of all the advertising data, to recognise this device.
MAGIC = b"\x02\x01\x06\x18\xffMPYadv"
ADV_DATA = MAGIC + bytes(range(17))

# The last element is longer than the data that is left.
INVALID_ADV_DATA = MAGIC[:3] + b"\x1b\xffMPYadv"

adv_data = set()


def irq(event, data):
    if event == _IRQ_SCAN_RESULT:
        # addr_type, addr, adv_type, rssi, adv_data = data
        if b"MPYadv" in bytes(data[4]):
            adv_data.add(bytes(data[4]))


# Overwrite memory that isn't used any more.
def use_free_memory():
    gc.collect()
    return [bytes([i]) * 40 for i in range(200)]


def advertise_and_stop():
    ble.gap_advertise(20_000, bytearray(ADV_DATA))
    ble.gap_advertise(None)


# Let the scanner see what is advertised now.
def advertise(name):
    multitest.broadcast(name)
    multitest.wait(name + " scanned")


# Acting in broadcaster role.
def instance0():
    multitest.next()
    try:
        advertise_and_stop()
        junk = use_free_memory()
        ble.gap_advertise(20_000)
        advertise("reuse")

        # Some stacks send this as it is, others don't allow it.
        try:
            ble.gap_advertise(20_000, INVALID_ADV_DATA)
        except OSError:
            pass
        advertise("invalid")

        ble.gap_advertise(20_000, ADV_DATA)
        ble.active(0)
        ble.active(1)
        junk = use_free_memory()
        ble.gap_advertise(20_000)
        advertise("restart")

        junk = None
        gc.collect()
        before = gc.mem_alloc()
        for i in range(200):
            ble.gap_advertise(20_000, ADV_DATA[:-1] + bytes([i]))
        gc.collect()
        print("memory grows:", gc.mem_alloc() - before > 1000)
        advertise("repeated")
    finally:
        ble.active(0)


# Acting in observer role.
def instance1():
    multitest.next()
    try:
        for name in ("reuse", "invalid", "restart", "repeated"):
            multitest.wait(name)
            time.sleep_ms(100)
            adv_data.clear()
            ble.gap_scan(SCAN_MS, 30_000, 30_000)
            time.sleep_ms(SCAN_MS + 100)
            if name == "invalid":
                print(name, adv_data <= {INVALID_ADV_DATA})
            else:
                print(name, sorted(adv_data))
            multitest.broadcast(name + " scanned")
    finally:
        ble.active(0)


ble = bluetooth.BLE()
ble.active(1)
ble.irq(irq)
