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

#include "py/runtime.h"
#include "py/stream.h"
#include "py/mphal.h"
#include "shared/timeutils/timeutils.h"
#include "shared/runtime/interrupt_char.h"
#include "shared/tinyusb/mp_usbd_cdc.h"
#include "extmod/misc.h"
#include "ticks.h"
#include "tusb.h"
#include "modmachine.h"

#ifndef MICROPY_HW_STDIN_BUFFER_LEN
#define MICROPY_HW_STDIN_BUFFER_LEN 512
#endif

#include CPU_HEADER_H

static uint8_t stdin_ringbuf_array[MICROPY_HW_STDIN_BUFFER_LEN];
ringbuf_t stdin_ringbuf = {stdin_ringbuf_array, sizeof(stdin_ringbuf_array), 0, 0};

uintptr_t mp_hal_stdio_poll(uintptr_t poll_flags) {
    uintptr_t ret = 0;
    #if MICROPY_HW_USB_CDC
    ret |= mp_usbd_cdc_poll_interfaces(poll_flags);
    #endif
    #if MICROPY_PY_OS_DUPTERM
    ret |= mp_os_dupterm_poll(poll_flags);
    #endif
    return ret;
}

int mp_hal_stdin_rx_chr(void) {
    for (;;) {
        #if MICROPY_HW_USB_CDC
        mp_usbd_cdc_poll_interfaces(0);
        #endif
        int c = ringbuf_get(&stdin_ringbuf);
        if (c != -1) {
            return c;
        }
        #if MICROPY_PY_OS_DUPTERM
        int dupterm_c = mp_os_dupterm_rx_chr();
        if (dupterm_c >= 0) {
            return dupterm_c;
        }
        #endif
        mp_event_wait_indefinite();
    }
}

mp_uint_t mp_hal_stdout_tx_strn(const char *str, mp_uint_t len) {
    mp_uint_t ret = len;
    bool did_write = false;
    #if MICROPY_HW_USB_CDC
    mp_uint_t cdc_res = mp_usbd_cdc_tx_strn(str, len);
    if (cdc_res > 0) {
        did_write = true;
        ret = MIN(cdc_res, ret);
    }
    #endif
    #if MICROPY_PY_OS_DUPTERM
    int dupterm_res = mp_os_dupterm_tx_strn(str, len);
    if (dupterm_res >= 0) {
        did_write = true;
        ret = MIN((mp_uint_t)dupterm_res, ret);
    }
    #endif
    return did_write ? ret : 0;
}

uint64_t mp_hal_time_ns(void) {
    uint64_t ticks = machine_rtc_get_ticks();
    // Need to compute:
    //  nanoseconds = ticks * 1_000_000_000 / 32768
    //              = ticks * 5**9 / 64
    // but split it into upper and lower 32-bit values so the multiplication doesn't overflow.
    return (((ticks >> 32U) * 1953125ULL) << 26U) + (((ticks & 0xffffffff) * 1953125ULL) >> 6U);
}

/*******************************************************************************/
// MAC address

void mp_hal_get_unique_id(uint8_t id[]) {
    #if defined CPU_MIMXRT1176_cm7
    *(uint32_t *)id = OCOTP->FUSEN[0x10].FUSE;
    *(uint32_t *)(id + 4) = OCOTP->FUSEN[0x11].FUSE;
    #else
    *(uint32_t *)id = OCOTP->CFG0;
    *(uint32_t *)(id + 4) = OCOTP->CFG1;
    #endif
}

// Generate a random locally administered MAC address (LAA)
void mp_hal_generate_laa_mac(int idx, uint8_t buf[6]) {
    // Take the MAC addr from the OTP's Configuration and Manufacturing Info
    unsigned char id[8];
    mp_hal_get_unique_id(id);

    uint32_t *pt1 = (uint32_t *)id;
    uint32_t *pt2 = (uint32_t *)(id + 4);

    buf[0] = 0x02; // Locally Administered MAC
    *(uint32_t *)&buf[1] = *pt1 ^ (*pt1 >> 8);
    *(uint16_t *)&buf[4] = (uint16_t)(*pt2 ^ *pt2 >> 16);
    buf[5] ^= (uint8_t)idx;
}

// A board can override this if needed
MP_WEAK void mp_hal_get_mac(int idx, uint8_t buf[6]) {
    mp_hal_generate_laa_mac(idx, buf);
}

#if MICROPY_HW_ENABLE_EVENT_SOURCE
volatile uint32_t mp_hal_event_seq;

#define EVENT_WAITERS_MAX (4)

// Select poll calls in progress, outermost first, each with its own snapshot of
// mp_hal_event_seq. A poll call gives no notice when it returns or raises, so it is
// identified by its stack pointer: a nested poll (for example from a scheduled callback
// run inside an outer poll) has a lower one, and an entry below the current caller's
// stack pointer belongs to a poll that has already returned or raised. Only thread mode
// uses the table.
typedef struct {
    uintptr_t waiter;
    uint32_t seen;
} event_waiter_t;
static event_waiter_t event_waiters[EVENT_WAITERS_MAX];
static size_t event_waiters_len;

bool mp_hal_event_prepare(uintptr_t waiter) {
    #if MICROPY_PY_THREAD
    // Another thread's poll could change the table.
    return false;
    #endif
    if (__get_IPSR() != 0) {
        // A poll in an interrupt handler could preempt a thread-mode table update.
        return false;
    }
    // Drop polls that have returned or raised, including an earlier call from this frame.
    size_t n = event_waiters_len;
    while (n > 0 && event_waiters[n - 1].waiter <= waiter) {
        --n;
    }
    event_waiters_len = n;
    if (n == EVENT_WAITERS_MAX) {
        return false;
    }
    // Taken before the caller's first sweep: a raise after this either is seen by that
    // sweep or leaves the sequence moved for the next WAIT.
    event_waiters[n].waiter = waiter;
    event_waiters[n].seen = __atomic_load_n(&mp_hal_event_seq, __ATOMIC_ACQUIRE);
    event_waiters_len = n + 1;
    return true;
}

void mp_hal_event_wait(uintptr_t waiter, int timeout_ms) {
    if (timeout_ms == 0) {
        return;
    }
    // Drop nested polls that have returned or raised; this caller's entry is then last.
    size_t n = event_waiters_len;
    while (n > 0 && event_waiters[n - 1].waiter < waiter) {
        --n;
    }
    event_waiters_len = n;
    if (n == 0 || event_waiters[n - 1].waiter != waiter) {
        // No snapshot for this caller (not expected), so wait as a bounded sweep would.
        MICROPY_INTERNAL_WFE(timeout_ms);
        return;
    }
    event_waiter_t *w = &event_waiters[n - 1];
    uint32_t seq = __atomic_load_n(&mp_hal_event_seq, __ATOMIC_ACQUIRE);
    if (seq == w->seen) {
        // A raise from here on sets the event register, so the WFE returns at once; any
        // other interrupt, including SysTick, also ends it.
        MICROPY_INTERNAL_WFE(timeout_ms);
        seq = __atomic_load_n(&mp_hal_event_seq, __ATOMIC_ACQUIRE);
    }
    // The caller sweeps again before its next WAIT, which covers every raise up to this
    // value. Only this caller's snapshot moves.
    w->seen = seq;
}

// A soft reset ends every poll call.
void mp_hal_event_reset(void) {
    event_waiters_len = 0;
}
#endif
