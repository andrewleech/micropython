# PCA10095 (nRF5340 DK) Zephyr BLE variant
# Zephyr BLE host on the application core, controller (Zephyr hci_ipc) on the
# network core. Build the network core image with netcore/build.sh.

MICROPY_BLUETOOTH_ZEPHYR = 1
MICROPY_BLUETOOTH_ZEPHYR_CONTROLLER = 0

# Include variant config header
CFLAGS += -DMICROPY_BOARD_VARIANT_ZEPHYR_BLE=1
CFLAGS += -include boards/$(BOARD)/mpconfigvariant_zephyr_ble.h

# Zephyr options
ZEPHYR_BLE_CONF += $(BOARD_DIR)/zephyr_ble.conf

# GATT pool allocator — required because nRF port uses -nostdlib (no libc malloc)
CFLAGS += -DMICROPY_BLUETOOTH_ZEPHYR_GATT_POOL=1

# Keep the application out of the RAM shared with the network core.
LD_FILES += boards/nrf5340_netcore_shm.ld
