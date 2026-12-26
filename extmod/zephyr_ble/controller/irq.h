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

// Zephyr's interrupt macros for the on-core controller, for zephyr/arch/cpu.h.

#ifndef MICROPY_INCLUDED_ZEPHYR_BLE_CONTROLLER_IRQ_H
#define MICROPY_INCLUDED_ZEPHYR_BLE_CONTROLLER_IRQ_H

#include "nrf.h"

typedef void (*mp_zephyr_isr_t)(const void *param);

void mp_zephyr_irq_connect(unsigned int irq, unsigned int priority, mp_zephyr_isr_t isr, const void *param);

#define ARCH_IRQ_CONNECT(irq, priority, isr, param, flags) \
    mp_zephyr_irq_connect(irq, priority, isr, param)

#define ARCH_IRQ_DIRECT_CONNECT(irq, priority, isr, flags) \
    mp_zephyr_irq_connect(irq, priority, isr, NULL)

// The body of a direct ISR returns if it needs a reschedule.
#define ARCH_ISR_DIRECT_DECLARE(name) \
    static inline int name##_body(void); \
    static void name(const void *param) { \
        (void)name##_body(); \
    } \
    static inline int name##_body(void)

#define ARCH_ISR_DIRECT_PM()

#define arch_irq_enable(irq) NVIC_EnableIRQ(irq)
#define arch_irq_disable(irq) NVIC_DisableIRQ(irq)
#define arch_irq_is_enabled(irq) NVIC_GetEnableIRQ(irq)

#endif // MICROPY_INCLUDED_ZEPHYR_BLE_CONTROLLER_IRQ_H
