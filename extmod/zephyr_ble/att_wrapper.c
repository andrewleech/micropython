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

// Zephyr's att.c, with an MTU that BLE.config(mtu) can change. Compile this file and not att.c.
//
// Zephyr takes the MTU to offer in an MTU exchange from compile-time buffer sizes.
// BT_LOCAL_ATT_MTU_UATT expands to BT_L2CAP_RX_MTU where it is used, so redefining the
// latter here replaces it with a variable.

#include <zephyr/bluetooth/l2cap.h>
#include "att_mtu.h"

uint16_t mp_bluetooth_zephyr_att_mtu = MP_BLUETOOTH_ZEPHYR_ATT_MTU_MAX;

enum { ATT_POOL_BUF_SIZE = BT_L2CAP_SDU_BUF_SIZE(MP_BLUETOOTH_ZEPHYR_ATT_MTU_MAX) };
enum { ATT_HEADROOM_SIZE = BT_L2CAP_SDU_BUF_SIZE(0) };

// The ATT buffer pool is static, so size it for the largest MTU.
#undef BT_L2CAP_SDU_BUF_SIZE
#define BT_L2CAP_SDU_BUF_SIZE(mtu) \
    (__builtin_choose_expr(__builtin_constant_p(mtu), ATT_HEADROOM_SIZE, ATT_POOL_BUF_SIZE))

#undef BT_L2CAP_RX_MTU
#define BT_L2CAP_RX_MTU mp_bluetooth_zephyr_att_mtu

#include "host/att.c"
