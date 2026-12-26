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

#ifndef MICROPY_INCLUDED_ZEPHYR_BLE_KERNEL_H
#define MICROPY_INCLUDED_ZEPHYR_BLE_KERNEL_H

#include <stdbool.h>
#include <stdint.h>

// --- Supplied by the kernel layer ---

// Set up the kernel, and remove what the last session left. Call before bt_enable().
void mp_zephyr_kernel_init(void);

// Run expired timeouts, then the work that is ready. Returns true if work ran.
bool mp_zephyr_kernel_poll(void);

// Run work until there is none left. Only for when nothing is running. With
// expire_timeouts also run all delayed work, without waiting for it.
void mp_zephyr_kernel_drain(bool expire_timeouts);

// True while a wait or a work handler is on the stack.
bool mp_zephyr_kernel_active(void);

// While true, waits that have no time limit fail at once.
extern volatile bool mp_zephyr_kernel_stopping;

// --- Used by the kernel layer, see poll.c ---

// Milliseconds, wraps at 32 bits.
uint32_t mp_zephyr_ticks_ms(void);

// Arrange for mp_zephyr_kernel_poll() to run in main context as soon as possible. Can be
// called from an ISR.
void mp_zephyr_poll_now(void);

// The same after this many ms. A new time replaces the last one, but does not affect
// mp_zephyr_poll_now().
void mp_zephyr_poll_in_ms(uint32_t ms);

// One turn of a wait: read HCI input, call mp_zephyr_kernel_poll(), run scheduled
// callbacks without raising, and if there was nothing to do sleep until the next event.
void mp_zephyr_wait(void);

// True if an exception (such as from Ctrl-C) is pending.
bool mp_zephyr_interrupted(void);

#endif // MICROPY_INCLUDED_ZEPHYR_BLE_KERNEL_H
