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

#ifndef MICROPY_INCLUDED_ZEPHYR_BLE_MP_ZEPHYR_PORT_H
#define MICROPY_INCLUDED_ZEPHYR_BLE_MP_ZEPHYR_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// --- Supplied by the port ---
//
// For an external controller the port also supplies the functions in h4.h.

// Call mp_zephyr_poll_now() after this many ms. A new time replaces the last one.
// zephyr_ble.mk and zephyr_ble.cmake have an implementation with a soft timer.
void mp_zephyr_port_poll_in_ms(uint32_t ms);

// Fill buf with cryptographic random data. Returns 0 or a negative errno.
int mp_bluetooth_zephyr_port_rand(void *buf, size_t len);

// --- Supplied by this component ---

// The HCI driver has these two functions: h4.c for an external controller, and
// controller/hci_driver_wrapper.c for the on-core one.

// Deliver one packet from the controller to the host. Returns false if there was none, or if
// it could not be delivered yet. Can be called again while the host handles the packet.
bool mp_zephyr_port_hci_poll(void);

// Close the driver if it is still open, the host does not close it after an error.
void mp_zephyr_port_deinit(void);

// Run the Bluetooth host from the scheduler as soon as possible. Can be called from an
// ISR, for example when the controller has data to read.
void mp_zephyr_poll_now(void);

// Read from the controller and run the host's work. Only call it in main context.
// Returns true if there was anything to do.
bool mp_zephyr_poll(void);

// Run the host's work, without reading from the controller.
bool mp_zephyr_run_work(void);

// Start and stop calls of mp_zephyr_poll() from the scheduler.
void mp_zephyr_poll_enable(bool enable);

// Set when a failed assertion of the host has raised an exception.
extern bool mp_zephyr_had_fatal_error;

// Free all memory of the GATT server, with MICROPY_BLUETOOTH_ZEPHYR_GATT_POOL.
void mp_zephyr_gatt_pool_reset(void);

#endif // MICROPY_INCLUDED_ZEPHYR_BLE_MP_ZEPHYR_PORT_H
