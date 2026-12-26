# Test aioble pairing with bond persistence across BLE deinit/init cycle.
#
# Phase 1: pair and bond via aioble, read encrypted characteristic.
# Phase 2: deactivate BLE, reactivate with stored secrets, reconnect;
#          encryption should resume using stored bond keys.
#
# Exercises the aioble security module's JSON-based secret persistence
# and mp_bluetooth_zephyr_load_keys() on Zephyr BLE.

try:
    import asyncio
    import bluetooth
    import os
    import time
    import aioble
    import aioble.security
    import aioble.client
except ImportError:
    print("SKIP")
    raise SystemExit

if not hasattr(bluetooth.BLE, "gap_pair"):
    print("SKIP")
    raise SystemExit

TIMEOUT_MS = 10000

SERVICE_UUID = bluetooth.UUID("A5A5A5A5-FFFF-9999-1111-5A5A5A5A5A5A")
CHAR_UUID = bluetooth.UUID("00000000-1111-2222-3333-444444444444")

_FLAG_READ = 0x0002
_FLAG_READ_ENCRYPTED = 0x0200

CHAR_DEF = (CHAR_UUID, _FLAG_READ | _FLAG_READ_ENCRYPTED)
SERVICE_DEF = (SERVICE_UUID, (CHAR_DEF,))

# Clear stale secrets from previous runs.
try:
    os.remove("ble_secrets.json")
except OSError:
    pass


# Acting in peripheral role.
def instance0():
    aioble.core.ensure_active()
    multitest.globals(BDADDR=aioble.core.ble.config("mac"))
    aioble.core.ble.config(mitm=True, le_secure=True, bond=True)
    aioble.core.ble.gap_unpair()
    multitest.next()

    async def _run():
        ble = aioble.core.ble

        # Register encrypted-read service via low-level API
        # (aioble doesn't expose _FLAG_READ_ENCRYPTED).
        ((char_handle,),) = ble.gatts_register_services((SERVICE_DEF,))
        ble.gatts_write(char_handle, b"encrypted")

        # --- Phase 1: Initial pairing ---
        print("phase1_advertise")
        connection = await aioble.advertise(
            100_000,
            services=[SERVICE_UUID],
            timeout_ms=TIMEOUT_MS,
        )
        print("phase1_connected")

        try:
            await connection.disconnected(timeout_ms=TIMEOUT_MS)
        except asyncio.TimeoutError:
            pass
        print("phase1_disconnected")
        print("encrypted:", int(connection.encrypted))
        print("bonded:", int(connection.bonded))
        print("secrets_stored:", len(aioble.security._secrets) > 0)

        # Let scheduled _save_secrets write JSON to flash.
        await asyncio.sleep(0.5)

        # --- Phase 2: Reconnect with stored bond ---
        aioble.core.stop()
        await asyncio.sleep(0.5)

        multitest.broadcast("phase2_ready")
        multitest.wait("phase2_ready")

        # Reload secrets from JSON and reactivate BLE.
        aioble.core.ensure_active()
        ble.config(mitm=True, le_secure=True, bond=True)

        # Re-register service.
        ((char_handle,),) = ble.gatts_register_services((SERVICE_DEF,))
        ble.gatts_write(char_handle, b"bonded")

        print("phase2_advertise")
        connection = await aioble.advertise(
            100_000,
            services=[SERVICE_UUID],
            timeout_ms=TIMEOUT_MS,
        )
        print("phase2_connected")

        try:
            await connection.disconnected(timeout_ms=TIMEOUT_MS)
        except asyncio.TimeoutError:
            pass
        print("phase2_disconnected")
        print("encrypted:", int(connection.encrypted))

    try:
        asyncio.run(_run())
    finally:
        aioble.core.stop()


# Acting in central role.
def instance1():
    multitest.next()

    async def _run():
        aioble.core.ensure_active()
        aioble.core.ble.config(mitm=True, le_secure=True, bond=True)
        aioble.core.ble.gap_unpair()

        # --- Phase 1: Connect, pair, read ---
        print("phase1_connect")
        device = aioble.Device(*BDADDR)
        connection = await device.connect(timeout_ms=TIMEOUT_MS)
        print("phase1_connected")

        await connection.pair(bond=True, le_secure=True, mitm=True, timeout_ms=TIMEOUT_MS)
        print("paired encrypted:", int(connection.encrypted), "bonded:", int(connection.bonded))

        service = await connection.service(SERVICE_UUID, timeout_ms=TIMEOUT_MS)
        char = await service.characteristic(CHAR_UUID, timeout_ms=TIMEOUT_MS)
        data = await char.read(timeout_ms=TIMEOUT_MS)
        print("read:", data)

        await connection.disconnect(timeout_ms=TIMEOUT_MS)
        print("phase1_disconnected")
        print("secrets_stored:", len(aioble.security._secrets) > 0)

        # Let scheduled save complete.
        await asyncio.sleep(0.5)

        # --- Phase 2: Reconnect using stored bond ---
        aioble.core.stop()
        await asyncio.sleep(0.5)

        multitest.broadcast("phase2_ready")
        multitest.wait("phase2_ready")

        aioble.core.ensure_active()
        aioble.core.ble.config(mitm=True, le_secure=True, bond=True)

        print("phase2_connect")
        device = aioble.Device(*BDADDR)
        connection = await device.connect(timeout_ms=TIMEOUT_MS)
        print("phase2_connected")

        await connection.pair(bond=True, le_secure=True, mitm=True, timeout_ms=TIMEOUT_MS)
        print("paired encrypted:", int(connection.encrypted), "bonded:", int(connection.bonded))

        service = await connection.service(SERVICE_UUID, timeout_ms=TIMEOUT_MS)
        char = await service.characteristic(CHAR_UUID, timeout_ms=TIMEOUT_MS)
        data = await char.read(timeout_ms=TIMEOUT_MS)
        print("read:", data)

        await connection.disconnect(timeout_ms=TIMEOUT_MS)
        print("phase2_disconnected")

    try:
        asyncio.run(_run())
    finally:
        aioble.core.stop()
