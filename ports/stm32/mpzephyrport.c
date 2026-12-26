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

// Port functions for the Zephyr BLE host. HCI goes over IPCC to the RF core on STM32WB, or
// over UART to an external controller on other MCUs.

#include "py/mphal.h"
#include "py/runtime.h"
#include "extmod/modbluetooth.h"
#include "extmod/mpbthci.h"

#if MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR

#include "extmod/zephyr_ble/h4.h"
#include "extmod/zephyr_ble/mp_zephyr_port.h"
#include <zephyr/net_buf.h>
#include "mpbthciport.h"
#include "uart.h"

static mp_zephyr_h4_rx_t rx;

#if defined(STM32WB)

// A read of the RF core returns all its packets.
static sys_slist_t rx_queue;

static void hci_rx_byte(uint8_t byte) {
    if (mp_zephyr_h4_rx_byte(&rx, byte)) {
        struct net_buf *buf = mp_zephyr_h4_to_buf(rx.packet, &rx.len);
        if (buf != NULL) {
            net_buf_slist_put(&rx_queue, buf);
        }
        rx.len = 0;
    }
}

// Without a free buffer a packet is lost, so then leave it unread.
static bool hci_buffers_available(void) {
    struct net_buf *evt = bt_buf_get_rx(BT_BUF_EVT, K_NO_WAIT);
    struct net_buf *acl = bt_buf_get_rx(BT_BUF_ACL_IN, K_NO_WAIT);
    bool available = evt != NULL && acl != NULL;
    if (evt != NULL) {
        net_buf_unref(evt);
    }
    if (acl != NULL) {
        net_buf_unref(acl);
    }
    return available;
}

struct net_buf *mp_zephyr_port_hci_read(void) {
    if (sys_slist_is_empty(&rx_queue) && hci_buffers_available()) {
        mp_bluetooth_hci_uart_readpacket(hci_rx_byte);
    }
    return net_buf_slist_get(&rx_queue);
}

static void hci_discard_byte(uint8_t byte) {
    (void)byte;
}

// Called by rfcore_ble_hci_cmd() while the RF core can't accept another packet.
void mp_bluetooth_zephyr_hci_uart_wfi(void) {
    mp_bluetooth_hci_poll();
    // Give the RF core time between polls of the IPCC.
    mp_hal_delay_us(100);
}

#else

// The length of a complete packet in rx that the host has not received yet.
static size_t rx_packet_len;

struct net_buf *mp_zephyr_port_hci_read(void) {
    while (rx_packet_len == 0) {
        int chr = mp_bluetooth_hci_uart_readchar();
        if (chr < 0) {
            return NULL;
        }
        if (mp_zephyr_h4_rx_byte(&rx, chr)) {
            rx_packet_len = rx.len;
            rx.len = 0;
        }
    }
    return mp_zephyr_h4_to_buf(rx.packet, &rx_packet_len);
}

#endif

int mp_zephyr_port_hci_open(void) {
    rx.len = 0;
    #if defined(STM32WB)
    // Discard events that arrived since the driver was closed, otherwise
    // rfcore_ble_init() takes them as the response to its HCI_Reset.
    mp_bluetooth_hci_uart_readpacket(hci_discard_byte);
    NVIC_EnableIRQ(IPCC_C1_RX_IRQn);
    #else
    rx_packet_len = 0;
    #endif

    // The controller's firmware is downloaded over the UART, so that goes first.
    int ret = mp_bluetooth_hci_uart_init(MICROPY_HW_BLE_UART_ID, MICROPY_HW_BLE_UART_BAUDRATE);
    if (ret == 0) {
        ret = mp_bluetooth_hci_controller_init();
    }
    if (ret != 0) {
        mp_zephyr_port_hci_close(true);
    }
    return ret;
}

void mp_zephyr_port_hci_close(bool failed) {
    (void)failed;
    #if defined(STM32WB)
    // The RF core can still send events. Don't use mp_bluetooth_hci_uart_deinit(),
    // because reinitialising the RF core here corrupts SRAM1.
    NVIC_DisableIRQ(IPCC_C1_RX_IRQn);
    NVIC_ClearPendingIRQ(IPCC_C1_RX_IRQn);

    struct net_buf *buf;
    while ((buf = net_buf_slist_get(&rx_queue)) != NULL) {
        net_buf_unref(buf);
    }
    #else
    mp_bluetooth_hci_controller_deinit();
    mp_bluetooth_hci_uart_deinit();
    #endif
}

int mp_zephyr_port_hci_write(const uint8_t *packet, size_t len) {
    return mp_bluetooth_hci_uart_write(packet, len);
}

int mp_bluetooth_zephyr_port_rand(void *buf, size_t len) {
    // This raises an exception if the RNG fails.
    nlr_buf_t nlr;
    if (nlr_push(&nlr) != 0) {
        return -EIO;
    }
    mp_hal_get_random(len, buf);
    nlr_pop();
    return 0;
}

#endif // MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR
