set(PICO_PLATFORM "rp2350")

# Use the Zephyr BLE host instead of BTstack.
set(MICROPY_BLUETOOTH_BTSTACK OFF)
set(MICROPY_BLUETOOTH_ZEPHYR ON)

# The host allocates GATT services with malloc.
set(MICROPY_C_HEAP_SIZE 16384)
