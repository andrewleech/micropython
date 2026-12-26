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

#ifndef MICROPY_INCLUDED_ZEPHYR_BLE_H4_H
#define MICROPY_INCLUDED_ZEPHYR_BLE_H4_H

#include <zephyr/autoconf.h>
#include <zephyr/drivers/bluetooth.h>

// Largest event and ACL packet, with the H4 type byte.
#define MP_ZEPHYR_H4_PACKET_SIZE (1 + MAX(BT_BUF_EVT_SIZE(255), BT_BUF_ACL_SIZE(CONFIG_BT_BUF_ACL_RX_SIZE)))

// --- Supplied by a port with an external controller ---

// Open the transport and start the controller. Returns 0, or a negative errno and then the
// transport must be closed.
int mp_zephyr_port_hci_open(void);

// failed is true if the host could not close the driver in the normal way, for example
// because the controller did not respond.
void mp_zephyr_port_hci_close(bool failed);

// Send an H4 packet. Returns 0 or a negative errno.
int mp_zephyr_port_hci_write(const uint8_t *packet, size_t len);

// Return the next packet from the controller, or NULL if there is none, or if there is no
// free buffer for it.
struct net_buf *mp_zephyr_port_hci_read(void);

// --- For use by these functions ---

// Copy an H4 packet to a buffer of the host, and set len to 0. Returns NULL and does not
// change len if there is no free buffer, then try again later. Also returns NULL if len is 0
// and for a packet that the host can't use.
struct net_buf *mp_zephyr_h4_to_buf(const uint8_t *packet, size_t *len);

// Collects an H4 packet from single bytes, for a UART. Start with len = 0.
typedef struct _mp_zephyr_h4_rx_t {
    size_t len;
    uint8_t packet[MP_ZEPHYR_H4_PACKET_SIZE];
} mp_zephyr_h4_rx_t;

// Returns true if the packet is complete. Set len to 0 before the next one.
bool mp_zephyr_h4_rx_byte(mp_zephyr_h4_rx_t *rx, uint8_t byte);

#endif // MICROPY_INCLUDED_ZEPHYR_BLE_H4_H
