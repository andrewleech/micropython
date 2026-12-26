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

// The devicetree, in the form that Zephyr generates it: one node, the HCI device. The port
// defines its struct device __device_dts_ord_0.

#define DT_CHOSEN_zephyr_bt_hci DT_N_S_bt_hci
#define DT_CHOSEN_zephyr_bt_hci_EXISTS 1

#define DT_N_S_bt_hci_EXISTS 1
#define DT_N_S_bt_hci_ORD 0
#define DT_N_S_bt_hci_STATUS_okay 1
#define DT_N_S_bt_hci_FULL_NAME "bt_hci"

#define DT_FOREACH_OKAY_HELPER(fn) fn(DT_N_S_bt_hci)
#define DT_FOREACH_HELPER(fn) fn(DT_N_S_bt_hci)

// bt-hci-quirks = "no-auto-dle": the controller does not start a data length update by itself.
#define DT_N_S_bt_hci_P_bt_hci_quirks_EXISTS 1
#define DT_N_S_bt_hci_P_bt_hci_quirks_IDX_0_STRING_UPPER_TOKEN NO_AUTO_DLE
#define DT_N_S_bt_hci_P_bt_hci_quirks_FOREACH_PROP_ELEM_SEP(fn, sep) \
    fn(DT_N_S_bt_hci, bt_hci_quirks, 0)
