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

// nRF52 port functions for the Zephyr BLE stack with the on-core controller. The other
// functions of mp_zephyr_port.h are in extmod/zephyr_ble/controller/hci_driver_wrapper.c.

#include "py/mphal.h"

#if MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR

#include <hal/nrf_rng.h>
#include "extmod/zephyr_ble/mp_zephyr_port.h"

// Random data. The RNG takes about 120us per byte and the controller asks for
// random data in ISRs, so keep some ready.
#define RAND_POOL_SIZE (64)
static uint8_t rand_pool[RAND_POOL_SIZE];
static size_t rand_pool_len;

// Move a byte from the RNG to the pool. Call with interrupts disabled.
static void rand_service(void) {
    if (nrf_rng_event_check(NRF_RNG, NRF_RNG_EVENT_VALRDY)) {
        nrf_rng_event_clear(NRF_RNG, NRF_RNG_EVENT_VALRDY);
        if (rand_pool_len < RAND_POOL_SIZE) {
            rand_pool[rand_pool_len++] = nrf_rng_random_value_get(NRF_RNG);
        }
        if (rand_pool_len == RAND_POOL_SIZE) {
            nrf_rng_task_trigger(NRF_RNG, NRF_RNG_TASK_STOP);
        }
    }
}

void RNG_IRQHandler(void) {
    uint32_t irq_state = __get_PRIMASK();
    __disable_irq();
    rand_service();
    __set_PRIMASK(irq_state);
}

int mp_bluetooth_zephyr_port_rand(void *buf, size_t len) {
    uint8_t *dest = buf;
    while (len > 0) {
        uint32_t irq_state = __get_PRIMASK();
        __disable_irq();
        // Poll as well, RNG_IRQHandler can't run if the caller is an ISR.
        rand_service();
        if (rand_pool_len > 0) {
            *dest++ = rand_pool[--rand_pool_len];
            rand_pool[rand_pool_len] = 0;
            --len;
        }
        nrf_rng_error_correction_enable(NRF_RNG);
        nrf_rng_int_enable(NRF_RNG, NRF_RNG_INT_VALRDY_MASK);
        nrf_rng_task_trigger(NRF_RNG, NRF_RNG_TASK_START);
        NVIC_SetPriority(RNG_IRQn, 7);
        NVIC_EnableIRQ(RNG_IRQn);
        __set_PRIMASK(irq_state);
    }
    return 0;
}

#endif // MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR
