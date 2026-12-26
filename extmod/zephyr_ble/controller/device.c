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

// Devices and hardware functions that Zephyr's drivers supply to the controller.

#include <zephyr/device.h>
#include <zephyr/drivers/entropy.h>
#include <nrf_sys_event.h>
#include "mp_zephyr_port.h"
#include "nrf.h"

static int rng_get_entropy(const struct device *dev, uint8_t *buf, uint16_t len) {
    return mp_bluetooth_zephyr_port_rand(buf, len);
}

static int rng_get_entropy_isr(const struct device *dev, uint8_t *buf, uint16_t len, uint32_t flags) {
    int err = mp_bluetooth_zephyr_port_rand(buf, len);
    return err ? err : len;
}

static DEVICE_API(entropy, rng_api) = {
    .get_entropy = rng_get_entropy,
    .get_entropy_isr = rng_get_entropy_isr,
};

// The node "rng" in kconfig/devicetree_nrf52.h.
const struct device DEVICE_DT_NAME_GET(DT_NODELABEL(rng)) = {
    .name = "rng",
    .api = &rng_api,
};

int nrf_sys_event_request_global_constlat(void) {
    NRF_POWER->TASKS_CONSTLAT = 1;
    return 0;
}

int nrf_sys_event_release_global_constlat(void) {
    NRF_POWER->TASKS_LOWPWR = 1;
    return 0;
}
