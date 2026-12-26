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

#ifndef MICROPY_INCLUDED_ZEPHYR_BLE_KERNEL_WORK_H
#define MICROPY_INCLUDED_ZEPHYR_BLE_KERNEL_WORK_H

#include <zephyr/kernel.h>

extern int mp_zephyr_work_depth;

void mp_zephyr_work_init(void);

// Run the work that is ready. Returns true if there was any.
bool mp_zephyr_work_run(void);

// If wait_q is that of a k_work_flush() or k_work_cancel_sync(), complete it, unlock
// interrupts with key and return true. Call with interrupts locked.
bool mp_zephyr_work_sync(_wait_q_t *wait_q, k_spinlock_key_t key);

#endif // MICROPY_INCLUDED_ZEPHYR_BLE_KERNEL_WORK_H
