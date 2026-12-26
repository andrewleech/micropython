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

// The devicetree for the on-core controller, in the form that Zephyr generates it: the HCI
// device, which the controller's hci_driver.c defines, and the entropy device "rng", which
// controller/device.c defines.

#include "kconfig/devicetree.h"

#define DT_N_INST_0_zephyr_bt_hci_ll_sw_split DT_N_S_bt_hci
#define DT_N_INST_zephyr_bt_hci_ll_sw_split_NUM_OKAY 1
#define DT_COMPAT_HAS_OKAY_zephyr_bt_hci_ll_sw_split 1

#define DT_CHOSEN_zephyr_entropy DT_N_S_rng
#define DT_CHOSEN_zephyr_entropy_EXISTS 1
#define DT_N_NODELABEL_rng DT_N_S_rng

#define DT_N_S_rng_EXISTS 1
#define DT_N_S_rng_ORD 1
#define DT_N_S_rng_STATUS_okay 1
#define DT_N_S_rng_FULL_NAME "rng"

#undef DT_FOREACH_OKAY_HELPER
#undef DT_FOREACH_HELPER
#define DT_FOREACH_OKAY_HELPER(fn) fn(DT_N_S_bt_hci) fn(DT_N_S_rng)
#define DT_FOREACH_HELPER(fn) fn(DT_N_S_bt_hci) fn(DT_N_S_rng)
