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

#ifndef MICROPY_INCLUDED_ZEPHYR_BLE_ARCH_CPU_H
#define MICROPY_INCLUDED_ZEPHYR_BLE_ARCH_CPU_H

// The "architecture" Zephyr is built for: MicroPython's single stack. It takes the
// place of zephyr/arch/cpu.h, which selects one of Zephyr's own architectures.

#include <zephyr/autoconf.h>
#include <zephyr/arch/arch_interface.h>
#include <zephyr/arch/common/ffs.h>
#include <stdbool.h>
#include <stdint.h>

#define ARCH_STACK_PTR_ALIGN 8

struct _callee_saved {
};

struct _thread_arch {
    int swap_return_value;
};

uint32_t sys_clock_cycle_get_32(void);

static inline uint32_t arch_k_cycle_get_32(void) {
    return sys_clock_cycle_get_32();
}

static inline uint64_t arch_k_cycle_get_64(void) {
    return sys_clock_cycle_get_32();
}

#if defined(__ARM_ARCH_PROFILE) && __ARM_ARCH_PROFILE == 'M'

static ALWAYS_INLINE unsigned int arch_irq_lock(void) {
    unsigned int key;
    __asm volatile ("mrs %0, primask\n cpsid i" : "=r" (key) :: "memory");
    return key;
}

static ALWAYS_INLINE void arch_irq_unlock(unsigned int key) {
    __asm volatile ("msr primask, %0" :: "r" (key) : "memory");
}

static ALWAYS_INLINE bool mp_zephyr_arch_in_isr(void) {
    unsigned int ipsr;
    __asm volatile ("mrs %0, ipsr" : "=r" (ipsr));
    return ipsr != 0;
}

#else

unsigned int mp_zephyr_irq_lock(void);
void mp_zephyr_irq_unlock(unsigned int key);

static ALWAYS_INLINE unsigned int arch_irq_lock(void) {
    return mp_zephyr_irq_lock();
}

static ALWAYS_INLINE void arch_irq_unlock(unsigned int key) {
    mp_zephyr_irq_unlock(key);
}

static ALWAYS_INLINE bool mp_zephyr_arch_in_isr(void) {
    // The unix port has only a signal handler, and that only schedules a poll.
    return false;
}

#endif

static ALWAYS_INLINE bool arch_irq_unlocked(unsigned int key) {
    return key == 0;
}

static ALWAYS_INLINE bool arch_cpu_irqs_are_enabled(void) {
    unsigned int key = arch_irq_lock();
    arch_irq_unlock(key);
    return arch_irq_unlocked(key);
}

static ALWAYS_INLINE void arch_nop(void) {
    __asm volatile ("nop");
}

#if defined(CONFIG_BT_LL_SW_SPLIT)
#include "controller/irq.h"
#endif

#endif // MICROPY_INCLUDED_ZEPHYR_BLE_ARCH_CPU_H
