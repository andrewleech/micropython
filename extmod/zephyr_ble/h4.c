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

// HCI driver for an external controller, on the transport functions of the port in h4.h. The
// on-core controller has its own, see controller/hci_driver_wrapper.c.

#include "py/runtime.h"

#if MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR && !defined(CONFIG_BT_LL_SW_SPLIT)

#include <zephyr/bluetooth/buf.h>
#include <zephyr/bluetooth/hci_types.h>
#include <zephyr/device.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/printk.h>
#include "h4.h"
#include "mp_zephyr_port.h"

// Zephyr sets hci_data.recv before it calls open.
static struct bt_hci_driver_data hci_data;
static const struct bt_hci_driver_config hci_config = BT_DT_HCI_DRIVER_CONFIG_GET(DT_CHOSEN(zephyr_bt_hci));
static bool is_open;
static bool is_reading;

// Some ports handle events while they wait, which can raise an exception, for example from
// Ctrl-C. The host and the driver can't be unwound here, so raise it later. Then result does
// not change.
#define PORT_CALL(result, call) do { \
        nlr_buf_t nlr; \
        if (nlr_push(&nlr) == 0) { \
            result = call; \
            nlr_pop(); \
        } else { \
            mp_sched_exception(MP_OBJ_FROM_PTR(nlr.ret_val)); \
        } \
} while (0)

static int hci_open(const struct device *dev) {
    (void)dev;
    int err = -EINTR;
    PORT_CALL(err, mp_zephyr_port_hci_open());
    if (err == -EINTR) {
        mp_zephyr_port_hci_close(true);
    }
    if (err) {
        printk("HCI ERROR: cannot start the controller: %d\n", err);
        return err;
    }
    is_reading = false;
    is_open = true;
    return 0;
}

static int hci_close(const struct device *dev) {
    (void)dev;
    is_open = false;
    mp_zephyr_port_hci_close(false);
    return 0;
}

static int hci_send(const struct device *dev, struct net_buf *buf) {
    (void)dev;
    // The buffer has the type byte. The host releases it if there was an error.
    int err = -EINTR;
    PORT_CALL(err, mp_zephyr_port_hci_write(buf->data, buf->len));
    if (!err) {
        net_buf_unref(buf);
    }
    return err;
}

static DEVICE_API(bt_hci, hci_api) = {
    .open = hci_open,
    .close = hci_close,
    .send = hci_send,
};

// Named to match what DEVICE_DT_GET() expands to.
const struct device __device_dts_ord_0 = {
    .name = "HCI",
    .config = &hci_config,
    .api = &hci_api,
    .data = &hci_data,
};

void mp_zephyr_port_deinit(void) {
    if (hci_data.recv != NULL) {
        hci_data.recv = NULL;
        is_open = false;
        mp_zephyr_port_hci_close(true);
    }
}

bool mp_zephyr_port_hci_poll(void) {
    // Some ports run scheduled callbacks while they read, which can get back to here.
    if (!is_open || is_reading) {
        return false;
    }
    is_reading = true;
    struct net_buf *buf = NULL;
    PORT_CALL(buf, mp_zephyr_port_hci_read());
    is_reading = false;
    if (buf == NULL) {
        return false;
    }
    bt_hci_recv(&__device_dts_ord_0, buf);
    return true;
}

struct net_buf *mp_zephyr_h4_to_buf(const uint8_t *packet, size_t *len) {
    struct net_buf *buf = NULL;
    if (*len > 1) {
        if (packet[0] == BT_HCI_H4_EVT) {
            buf = bt_buf_get_evt(packet[1], false, K_NO_WAIT);
        } else if (packet[0] == BT_HCI_H4_ACL) {
            buf = bt_buf_get_rx(BT_BUF_ACL_IN, K_NO_WAIT);
        } else {
            *len = 0;
        }
        if (buf == NULL) {
            return NULL;
        }

        // The buffer already has the type byte.
        if (*len - 1 > net_buf_tailroom(buf)) {
            printk("HCI ERROR: packet too long: %u\n", (unsigned int)*len);
            net_buf_unref(buf);
            buf = NULL;
        } else {
            net_buf_add_mem(buf, packet + 1, *len - 1);
        }
    }
    *len = 0;
    return buf;
}

bool mp_zephyr_h4_rx_byte(mp_zephyr_h4_rx_t *rx, uint8_t byte) {
    const uint8_t *packet = rx->packet;
    if (rx->len == 0 && byte != BT_HCI_H4_EVT && byte != BT_HCI_H4_ACL) {
        printk("HCI ERROR: unknown H4 type 0x%02x\n", byte);
        return false;
    }

    // Read a packet that is too long to its end, but don't store all of it.
    if (rx->len < sizeof(rx->packet)) {
        rx->packet[rx->len] = byte;
    }
    ++rx->len;

    if (packet[0] == BT_HCI_H4_EVT) {
        return rx->len >= 1 + BT_HCI_EVT_HDR_SIZE && rx->len == 1u + BT_HCI_EVT_HDR_SIZE + packet[2];
    } else {
        return rx->len >= 1 + BT_HCI_ACL_HDR_SIZE
               && rx->len == 1u + BT_HCI_ACL_HDR_SIZE + sys_get_le16(&packet[3]);
    }
}

#endif // MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR && !defined(CONFIG_BT_LL_SW_SPLIT)
