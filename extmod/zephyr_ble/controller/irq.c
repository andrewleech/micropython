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

// The interrupts of the nRF52 that the controller uses.

#include <zephyr/irq.h>

static struct {
    mp_zephyr_isr_t isr;
    const void *param;
} handlers[SWI5_EGU5_IRQn + 1];

void mp_zephyr_irq_connect(unsigned int irq, unsigned int priority, mp_zephyr_isr_t isr, const void *param) {
    handlers[irq].param = param;
    handlers[irq].isr = isr;
    NVIC_SetPriority(irq, priority);
}

static void irq_handler(unsigned int irq) {
    handlers[irq].isr(handlers[irq].param);
}

// The controller waits with this for its hardware. The nRF port enables SEVONPEND, so an
// interrupt that can't run also ends the wait.
void arch_cpu_atomic_idle(unsigned int key) {
    __WFE();
    arch_irq_unlock(key);
}

// Radio events.
void RADIO_IRQHandler(void) {
    irq_handler(RADIO_IRQn);
}

// The ticker, and the upper link layer's high priority work.
void RTC0_IRQHandler(void) {
    irq_handler(RTC0_IRQn);
}

// The lower link layer's work.
void SWI4_EGU4_IRQHandler(void) {
    irq_handler(SWI4_EGU4_IRQn);
}

// The upper link layer's low priority work.
void SWI5_EGU5_IRQHandler(void) {
    irq_handler(SWI5_EGU5_IRQn);
}
