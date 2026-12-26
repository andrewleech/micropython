# Zephyr BLE host on a Linux Bluetooth controller, via an HCI user channel.
MICROPY_PY_BLUETOOTH = 1
MICROPY_BLUETOOTH_ZEPHYR = 1

FROZEN_MANIFEST ?= variants/standard/manifest.py

# The Zephyr BLE stack runs on one thread.
MICROPY_PY_THREAD = 0

# mpzephyrport_unix.c has its own timer.
ZEPHYR_BLE_SOFT_TIMER = 0

LDFLAGS_EXTRA += -T $(VARIANT_DIR)/zephyr_sections.ld
