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

// Zephyr's buf.c, with a separate pool for received ACL data. Compile this file and not buf.c.
//
// By default events and ACL data share one pool, where every buffer has the size of the
// larger ACL buffers. Separate pools are only available with ACL flow control, which not all
// controllers support, so enable it for this file alone.

#include <zephyr/net_buf.h>
#include <zephyr/bluetooth/buf.h>

#define CONFIG_BT_HCI_ACL_FLOW_CONTROL 1

// Zephyr derives the size of the ACL pool from this. The result is
// CONFIG_BT_BUF_ACL_RX_COUNT, plus BT_BUF_ACL_RX_COUNT_EXTRA for reassembly.
#undef BT_BUF_RX_COUNT
#define BT_BUF_RX_COUNT (CONFIG_BT_BUF_ACL_RX_COUNT + 1 + BT_BUF_ACL_RX_COUNT_EXTRA)

#define bt_hci_host_num_completed_packets(buf) net_buf_destroy(buf)

#include "lib/zephyr/subsys/bluetooth/host/buf.c"
