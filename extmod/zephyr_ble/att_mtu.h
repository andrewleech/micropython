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

#ifndef MICROPY_INCLUDED_EXTMOD_ZEPHYR_BLE_ATT_MTU_H
#define MICROPY_INCLUDED_EXTMOD_ZEPHYR_BLE_ATT_MTU_H

#include <stdint.h>
#include <zephyr/bluetooth/l2cap.h>

#define MP_BLUETOOTH_ZEPHYR_ATT_MTU_MIN (23)

// Largest MTU that both the receive and transmit buffers can hold.
enum { MP_BLUETOOTH_ZEPHYR_ATT_MTU_MAX = MIN(BT_L2CAP_RX_MTU, BT_L2CAP_TX_MTU) };

// The MTU offered in an MTU exchange.
extern uint16_t mp_bluetooth_zephyr_att_mtu;

#endif // MICROPY_INCLUDED_EXTMOD_ZEPHYR_BLE_ATT_MTU_H
