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

// Zephyr's hci_driver.c, with a function to poll in place of its receive thread. Compile
// this file and not hci_driver.c.

int mp_zephyr_ll_deinit(void);
#define ll_deinit mp_zephyr_ll_deinit
#include "lib/zephyr/subsys/bluetooth/controller/hci/hci_driver.c"
#undef ll_deinit

#include "mp_zephyr_port.h"
#include "py/mphal.h"

// Stopping a role can leave the lower link layer's one-shot preempt ticker running for up to
// EVENT_OVERHEAD_XTAL_US (1.5ms), and ll_deinit() fails if any ticker is active. Stop all
// roles so that it can't be started again, then let it expire. During the delay the
// interrupts also run the work (mayflies) that is still queued. It would make the queues
// inconsistent in the next session.
int mp_zephyr_ll_deinit(void) {
    int ll_deinit(void);
    ll_reset();
    mp_hal_delay_us(2000);
    return ll_deinit();
}

// Set while mp_zephyr_port_hci_poll() handles a packet.
static bool busy;

void mp_zephyr_port_deinit(void) {
    // An exception from k_panic() can have left it set.
    busy = false;
    const struct device *dev = DEVICE_DT_GET(DT_DRV_INST(0));
    struct bt_hci_driver_data *data = dev->data;
    if (data->recv != NULL) {
        hci_driver_close(dev);
        data->recv = NULL;
    }
}

bool mp_zephyr_port_hci_poll(void) {
    const struct device *dev = DEVICE_DT_GET(DT_DRV_INST(0));
    const struct bt_hci_driver_data *data = dev->data;

    if (data->recv == NULL) {
        return false;
    }

    // node_rx_recv() can wait for a buffer, and that wait polls.
    if (busy) {
        return false;
    }
    busy = true;

    if (k_sem_take(&sem_recv, K_NO_WAIT) == 0) {
        node_rx_recv(dev);
    }

    struct node_rx_pdu *node_rx = k_fifo_get(&recv_fifo, K_NO_WAIT);
    if (node_rx != NULL) {
        struct net_buf *buf = process_node(node_rx);
        while (buf != NULL) {
            struct net_buf *frag = net_buf_ref(buf);
            buf = net_buf_frag_del(NULL, buf);
            if (frag->len > 1) {
                bt_hci_recv(dev, frag);
            } else {
                net_buf_unref(frag);
            }
        }
    }
    busy = false;
    return node_rx != NULL;
}
