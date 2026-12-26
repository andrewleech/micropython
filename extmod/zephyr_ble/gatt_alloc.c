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

// malloc() and free() for the GATT server, for ports without a C library's heap. Zephyr keeps
// pointers to services, so they can't be on the MicroPython heap. Memory is only free again
// after mp_zephyr_gatt_pool_reset().

#include "py/mpconfig.h"

#if MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR && MICROPY_BLUETOOTH_ZEPHYR_GATT_POOL

#include <stddef.h>
#include <stdlib.h>

#include "py/misc.h"
#include "mp_zephyr_port.h"

#ifndef MICROPY_BLUETOOTH_ZEPHYR_GATT_POOL_SIZE
#define MICROPY_BLUETOOTH_ZEPHYR_GATT_POOL_SIZE (4096)
#endif

static uint32_t pool[MICROPY_BLUETOOTH_ZEPHYR_GATT_POOL_SIZE / sizeof(uint32_t)];
static size_t used;

void *malloc(size_t size) {
    size_t n = (size + sizeof(uint32_t) - 1) / sizeof(uint32_t);
    if (n > MP_ARRAY_SIZE(pool) - used) {
        return NULL;
    }
    void *ptr = &pool[used];
    used += n;
    return ptr;
}

void free(void *ptr) {
    (void)ptr;
}

void mp_zephyr_gatt_pool_reset(void) {
    used = 0;
}

#endif // MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR && MICROPY_BLUETOOTH_ZEPHYR_GATT_POOL
