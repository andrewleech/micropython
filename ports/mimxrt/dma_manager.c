/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2021 Robert Hammelrath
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

#include <stdbool.h>
#include "py/mpconfig.h"
#include "py/mphal.h"
#include "fsl_edma.h"
#include "dma_manager.h"

// List of channel flags: true: channel used, false: channel available
static bool channel_list[FSL_FEATURE_DMAMUX_MODULE_CHANNEL] = {
    true, true, true, true, false, false, false, false,
    false, false, false, false, false, false, false, false,

    #if FSL_FEATURE_DMAMUX_MODULE_CHANNEL > 16

    false, false, false, false, false, false, false, false,
    false, false, false, false, false, false, false, false

    #endif
};

static bool dma_initialized = false;

// allocate_channel(): retrieve an available channel. Return the number or -1
int allocate_dma_channel(void) {
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    #endif
    int channel = -1;
    for (int i = 0; i < ARRAY_SIZE(channel_list); i++) {
        if (!channel_list[i]) {
            channel_list[i] = true;
            channel = i;
            break;
        }
    }
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
    MICROPY_END_ATOMIC_SECTION(irq_state);
    #endif
    return channel;
}

int dma_available_channels(void) {
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    #endif
    int count = 0;
    for (int i = 0; i < ARRAY_SIZE(channel_list); ++i) {
        count += !channel_list[i];
    }
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
    MICROPY_END_ATOMIC_SECTION(irq_state);
    #endif
    return count;
}

// free_channel(n): Declare channel as free
void free_dma_channel(int n) {
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    #endif
    if (n >= 0 && n < ARRAY_SIZE(channel_list)) {
        channel_list[n] = false;
    }
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
    MICROPY_END_ATOMIC_SECTION(irq_state);
    #endif
}

void dma_init(void) {
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    #endif
    if (!dma_initialized) {
        edma_config_t dmaConfig;
        EDMA_GetDefaultConfig(&dmaConfig);
        EDMA_Init(DMA0, &dmaConfig);
        dma_initialized = true;
    }
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
    MICROPY_END_ATOMIC_SECTION(irq_state);
    #endif
}
