/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2019 Damien P. George
 * Copyright (c) 2020 Jim Mussared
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
#ifndef MICROPY_INCLUDED_MIMXRT_MPHALPORT_H
#define MICROPY_INCLUDED_MIMXRT_MPHALPORT_H

#include <stdint.h>
#include "ticks.h"
#include "py/ringbuf.h"
#include "pin.h"
#include "irq.h"
#include "fsl_clock.h"

#define MICROPY_HAL_VERSION             "2.8.0"

#define MICROPY_BEGIN_ATOMIC_SECTION()     disable_irq()
#define MICROPY_END_ATOMIC_SECTION(state)  enable_irq(state)

// For regular code that wants to prevent "background tasks" from running.
// These background tasks (LWIP, Bluetooth) run in PENDSV context.
#define MICROPY_PY_PENDSV_ENTER   uint32_t atomic_state = raise_irq_pri(IRQ_PRI_PENDSV);
#define MICROPY_PY_PENDSV_REENTER atomic_state = raise_irq_pri(IRQ_PRI_PENDSV);
#define MICROPY_PY_PENDSV_EXIT    restore_irq_pri(atomic_state);

// Prevent the "lwIP task" from running.
#define MICROPY_PY_LWIP_ENTER   MICROPY_PY_PENDSV_ENTER
#define MICROPY_PY_LWIP_REENTER MICROPY_PY_PENDSV_REENTER
#define MICROPY_PY_LWIP_EXIT    MICROPY_PY_PENDSV_EXIT

// Port level Wait-for-Event macro.
#ifndef MICROPY_INTERNAL_WFE
#define MICROPY_INTERNAL_WFE(TIMEOUT_MS) __WFE()
#endif

#if MICROPY_HW_ENABLE_EVENT_SOURCE
// Event wake backing. mp_hal_signal_event() advances mp_hal_event_seq, then raises SEV.
// MICROPY_INTERNAL_WFE() sleeps with WFE: a raise between a waiter's last check and its
// WFE sets the event register, so that WFE returns at once and the raise is not lost.
// Any interrupt also ends WFE, so SysTick (1 kHz) bounds every sleep. A stale event
// register only causes one early return, which waiters re-evaluate. Boards that define
// MICROPY_INTERNAL_WFE as empty (the RT1170 boards) never sleep: WAIT returns at once and
// select spins until a raise or its deadline, as select already does there without this.

// Raise sequence, advanced by every mp_hal_signal_event(). Never cleared: each select
// waiter compares it with its own snapshot, so no waiter consumes another's raise.
extern volatile uint32_t mp_hal_event_seq;

// Callable from any interrupt priority or thread context, no atomic section needed.
static inline void mp_hal_event_raise(void) {
    __atomic_fetch_add(&mp_hal_event_seq, 1, __ATOMIC_RELEASE);
    __SEV();
}
#define mp_hal_signal_event() mp_hal_event_raise()

// Select event-source wait hooks. PREPARE gives the calling poll its own snapshot of the
// raise sequence before the first readiness sweep. It returns false if that cannot be
// kept (threads enabled, an interrupt handler, or too deeply nested polls), in which
// case the caller uses bounded sweeps. WAIT(timeout_ms) returns at once if the sequence
// moved since the caller's snapshot, otherwise once any interrupt has occurred (at most
// one SysTick period); the caller re-sweeps and applies its own deadline. WAIT does not
// sleep for timeout_ms == 0. The caller's stack pointer identifies the poll call, so
// both hooks must be expanded in the same function.
static inline __attribute__((always_inline)) uintptr_t mp_hal_event_waiter_id(void) {
    uintptr_t sp;
    __asm volatile ("mov %0, sp" : "=r" (sp));
    return sp;
}
bool mp_hal_event_prepare(uintptr_t waiter);
void mp_hal_event_wait(uintptr_t waiter, int timeout_ms);
void mp_hal_event_reset(void);
#define MICROPY_PY_SELECT_EVENT_SOURCE_PREPARE() mp_hal_event_prepare(mp_hal_event_waiter_id())
#define MICROPY_PY_SELECT_EVENT_SOURCE_WAIT(timeout_ms) \
    mp_hal_event_wait(mp_hal_event_waiter_id(), (timeout_ms))

// Lock-free LDREX/STREX loop; release on the increment, acquire on the read. Taking an
// exception clears the exclusive monitor, so if an interrupt raises between LDREX and
// STREX the interrupted STREX fails and the loop retries with the new value.
#define MICROPY_EVENT_SIGNAL_COUNT_INC() \
    ((void)__atomic_fetch_add(&mp_event_signal_count, 1, __ATOMIC_RELEASE))
#define MICROPY_EVENT_SIGNAL_COUNT_GET() __atomic_load_n(&mp_event_signal_count, __ATOMIC_ACQUIRE)
#endif

#define MICROPY_HW_USB_CDC_TX_TIMEOUT   (500)

#define MP_HAL_PIN_FMT                  "%q"
#define MP_HAL_PIN_MODE_INPUT           PIN_MODE_IN
#define MP_HAL_PIN_MODE_OUTPUT          PIN_MODE_OUT
#define MP_HAL_PIN_MODE_ALT             PIN_MODE_ALT
#define MP_HAL_PIN_MODE_OPEN_DRAIN      PIN_MODE_OPEN_DRAIN

#define MP_HAL_PIN_PULL_NONE            PIN_PULL_DISABLED
#define MP_HAL_PIN_PULL_UP              PIN_PULL_UP_100K
#define MP_HAL_PIN_PULL_DOWN            PIN_PULL_DOWN_100K

#define MP_HAL_PIN_SPEED_LOW            (0)
#define MP_HAL_PIN_SPEED_MEDIUM         (1)
#define MP_HAL_PIN_SPEED_HIGH           (2)
#define MP_HAL_PIN_SPEED_VERY_HIGH      (3)

#define MP_HAL_PIN_TRIGGER_NONE         kGPIO_NoIntmode
#define MP_HAL_PIN_TRIGGER_FALL         kGPIO_IntFallingEdge
#define MP_HAL_PIN_TRIGGER_RISE         kGPIO_IntRisingEdge
#define MP_HAL_PIN_TRIGGER_RISE_FALL    kGPIO_IntRisingOrFallingEdge

extern int mp_interrupt_char;
extern ringbuf_t stdin_ringbuf;

#define mp_hal_pin_obj_t const machine_pin_obj_t *
void mp_hal_pin_interrupt(mp_hal_pin_obj_t pin, mp_obj_t handler, mp_uint_t trigger, bool hard);
void mp_hal_pin_interrupt_enable(mp_hal_pin_obj_t pin, bool enable);
#define mp_hal_get_pin_obj(o)   pin_find(o)
#define mp_hal_pin_name(p)      ((p)->name)
#define mp_hal_pin_input(p) machine_pin_set_mode(p, PIN_MODE_IN);
#define mp_hal_pin_output(p) machine_pin_set_mode(p, PIN_MODE_OUT);
#define mp_hal_pin_open_drain(p) machine_pin_set_mode(p, PIN_MODE_OPEN_DRAIN);
#define mp_hal_pin_high(p) (p->gpio->DR_SET = 1 << p->pin)
#define mp_hal_pin_low(p) (p->gpio->DR_CLEAR = 1 << p->pin)
#define mp_hal_pin_write(p, value) (GPIO_PinWrite(p->gpio, p->pin, value))
#define mp_hal_pin_toggle(p) (GPIO_PortToggle(p->gpio, (1 << p->pin)))
#define mp_hal_pin_read(p) (GPIO_PinReadPadStatus(p->gpio, p->pin))

#define mp_hal_pin_od_low(p)    mp_hal_pin_low(p)
#define mp_hal_pin_od_high(p)   mp_hal_pin_high(p)

#define mp_hal_quiet_timing_enter() raise_irq_pri(1)
#define mp_hal_quiet_timing_exit(irq_state) restore_irq_pri(irq_state)

__attribute__((always_inline)) static inline void enable_irq(uint32_t state) {
    __set_PRIMASK(state);
}

__attribute__((always_inline)) static inline uint32_t disable_irq(void) {
    uint32_t state = __get_PRIMASK();
    __disable_irq();
    return state;
}

void mp_hal_set_interrupt_char(int c);

static inline void mp_hal_wake_main_task_from_isr(void) {
    // Defined for tinyusb support, nothing needs to be done here.
}

static inline mp_uint_t mp_hal_ticks_ms(void) {
    return ticks_ms32();
}

static inline mp_uint_t mp_hal_ticks_us(void) {
    return ticks_us32();
}

static inline void mp_hal_delay_ms(mp_uint_t ms) {
    // This function must run events at least once, so do that now.
    mp_event_handle_nowait();

    uint64_t us = (uint64_t)ms * 1000;
    ticks_delay_us64(us);
}

static inline void mp_hal_delay_us(mp_uint_t us) {
    ticks_delay_us64(us);
}

#define mp_hal_delay_us_fast(us) mp_hal_delay_us(us)

static inline void mp_hal_ticks_cpu_enable(void) {
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->LAR = 0xc5acce55;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static inline mp_uint_t mp_hal_ticks_cpu(void) {
    return DWT->CYCCNT;
}

static inline mp_uint_t mp_hal_get_cpu_freq(void) {
    return CLOCK_GetCpuClkFreq();
}

enum {
    MP_HAL_MAC_WLAN0 = 0,
    MP_HAL_MAC_WLAN1,
    MP_HAL_MAC_BDADDR,
    MP_HAL_MAC_ETH0,
    MP_HAL_MAC_ETH1,
};

void mp_hal_generate_laa_mac(int idx, uint8_t buf[6]);
void mp_hal_get_mac(int idx, uint8_t buf[6]);
void mp_hal_get_mac_ascii(int idx, size_t chr_off, size_t chr_len, char *dest);
void mp_hal_get_unique_id(uint8_t id[]);
void mp_hal_get_random(size_t n, uint8_t *buf);

#endif // MICROPY_INCLUDED_MIMXRT_MPHALPORT_H
