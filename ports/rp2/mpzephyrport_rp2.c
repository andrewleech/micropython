/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2025 MicroPython Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

// Port functions for the Zephyr BLE host. HCI goes over the CYW43's shared WiFi/BT bus.

#include "py/runtime.h"
#include "py/mphal.h"
#include "extmod/modbluetooth.h"

#if MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR

#include "lib/cyw43-driver/src/cyw43.h"

#include "extmod/zephyr_ble/h4.h"
#include "extmod/zephyr_ble/mp_zephyr_port.h"
#include <zephyr/net_buf.h>

// On the bus an H4 packet, type byte included, follows a 3 byte length that the
// CYW43 driver fills in. Buffers must be word aligned and hold whole words.
#define CYW43_LENGTH_SIZE (3)
#define HCI_RX_BUF_SIZE (4 + 1024)
#define HCI_TX_BUF_SIZE ROUND_UP(CYW43_LENGTH_SIZE \
    + MAX(BT_BUF_CMD_TX_SIZE, BT_BUF_ACL_SIZE(CONFIG_BT_BUF_ACL_TX_SIZE)), 4)

// Longest time between reads, in case an interrupt from the controller is missed.
#define HCI_POLL_INTERVAL_MS (10)

// The packet type selects the net_buf pool, so a packet is read to here first.
static uint8_t hci_rx_buf[HCI_RX_BUF_SIZE] __attribute__((aligned(4)));
// Length of the packet in hci_rx_buf, or 0 if the host has received it.
static size_t hci_rx_len;
// Set from the CYW43 interrupt when the controller has data to read.
static volatile bool hci_rx_pending;
static uint32_t hci_rx_last_ms;

// Read a packet to hci_rx_buf, if there is one.
static void hci_read(void) {
    // Every read also interrupts the controller, even if there is no data, and
    // the wait for a response gets here often enough to stop it from responding.
    uint32_t now = mp_hal_ticks_ms();
    if (!hci_rx_pending && now - hci_rx_last_ms < HCI_POLL_INTERVAL_MS) {
        return;
    }
    hci_rx_last_ms = now;
    hci_rx_pending = false;

    uint32_t len = 0;
    int ret = cyw43_bluetooth_hci_read(hci_rx_buf, sizeof(hci_rx_buf), &len);
    if (ret == 0 && len > CYW43_LENGTH_SIZE) {
        hci_rx_len = len - CYW43_LENGTH_SIZE;
        // There may be more.
        hci_rx_pending = true;
    }
}

struct net_buf *mp_zephyr_port_hci_read(void) {
    if (hci_rx_len == 0) {
        hci_read();
    }
    return mp_zephyr_h4_to_buf(&hci_rx_buf[CYW43_LENGTH_SIZE], &hci_rx_len);
}

// Called by the CYW43 driver, at PendSV level, when the controller has data.
void cyw43_bluetooth_hci_process(void) {
    hci_rx_pending = true;
    mp_zephyr_poll_now();
}

int mp_zephyr_port_hci_open(void) {
    // Loads the firmware, unless that was done before.
    if (cyw43_bluetooth_hci_init() != 0) {
        return -EIO;
    }

    // Discard packets that arrived since the driver was closed.
    uint32_t len;
    do {
        len = 0;
    } while (cyw43_bluetooth_hci_read(hci_rx_buf, sizeof(hci_rx_buf), &len) == 0 && len > 0);
    hci_rx_len = 0;
    return 0;
}

void mp_zephyr_port_hci_close(bool failed) {
    if (failed) {
        // Load the controller's firmware again the next time.
        cyw43_state.bt_loaded = false;
    }
}

int mp_zephyr_port_hci_write(const uint8_t *packet, size_t len) {
    uint8_t buf[HCI_TX_BUF_SIZE] __attribute__((aligned(4)));
    if (len > sizeof(buf) - CYW43_LENGTH_SIZE) {
        return -EMSGSIZE;
    }
    memcpy(&buf[CYW43_LENGTH_SIZE], packet, len);
    return cyw43_bluetooth_hci_write(buf, CYW43_LENGTH_SIZE + len) == 0 ? 0 : -EIO;
}

int mp_bluetooth_zephyr_port_rand(void *buf, size_t len) {
    mp_hal_get_random(len, buf);
    return 0;
}

#endif // MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR
