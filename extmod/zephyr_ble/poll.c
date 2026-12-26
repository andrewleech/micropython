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

// Connects Zephyr's Bluetooth host to MicroPython: the scheduler runs its work, and its
// output and errors go to Python.

#include <stdarg.h>
#include <stdio.h>

#include "py/mphal.h"
#include "py/runtime.h"
#include "extmod/modbluetooth.h"

#if MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR

#include <zephyr/kernel.h>
#include <zephyr/fatal.h>
#include <zephyr/sys/printk.h>
#include "host/hci_core.h"
#include "kernel/mp_zephyr_kernel.h"
#include "mp_zephyr_port.h"

// Packets to handle before other scheduled callbacks and the main program can run.
#define MAX_PACKETS_PER_POLL (32)

void mp_bluetooth_zephyr_l2cap_flush_recv_notify(void);
void mp_bluetooth_hci_poll(void);

static mp_sched_node_t poll_node;
static bool poll_enabled;
bool mp_zephyr_had_fatal_error;

static void poll_task(mp_sched_node_t *node) {
    (void)node;
    if (poll_enabled) {
        mp_bluetooth_hci_poll();
    }
}

void mp_zephyr_poll_now(void) {
    mp_sched_schedule_node(&poll_node, poll_task);
}

void mp_zephyr_poll_in_ms(uint32_t ms) {
    if (poll_enabled) {
        mp_zephyr_port_poll_in_ms(ms);
    }
}

void mp_zephyr_poll_enable(bool enable) {
    poll_enabled = enable;
    if (enable) {
        mp_zephyr_poll_now();
    }
}

bool mp_zephyr_run_work(void) {
    // The host holds this lock while the driver sends, and work handlers also take it. If
    // the driver waits, a handler would wait for a lock that is held below it on the stack.
    if (bt_dev.lock.owner != NULL) {
        mp_zephyr_poll_now();
        return false;
    }

    bool did_work = mp_zephyr_kernel_poll();
    #if MICROPY_PY_BLUETOOTH_ENABLE_L2CAP_CHANNELS
    if (did_work && !mp_zephyr_kernel_active()) {
        mp_bluetooth_zephyr_l2cap_flush_recv_notify();
    }
    #endif
    return did_work;
}

bool mp_zephyr_poll(void) {
    bool did_work = false;
    for (size_t i = 0; mp_zephyr_port_hci_poll(); ++i) {
        did_work = true;
        // Process each packet before the next, as Zephyr's threads would.
        mp_zephyr_run_work();
        if (i == MAX_PACKETS_PER_POLL) {
            mp_zephyr_poll_now();
            break;
        }
    }
    did_work |= mp_zephyr_run_work();
    return did_work;
}

// All Bluetooth stacks have this function, the HCI and wait functions of some ports call it.
// The scheduler and those functions can't be unwound, so raise an exception later.
void mp_bluetooth_hci_poll(void) {
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_zephyr_poll();
        nlr_pop();
    } else {
        mp_sched_exception(MP_OBJ_FROM_PTR(nlr.ret_val));
    }
}

void mp_zephyr_wait(void) {
    bool did_work = mp_zephyr_poll();
    mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_ONLY);
    if (!did_work) {
        MICROPY_INTERNAL_WFE(1);
    }
}

bool mp_zephyr_interrupted(void) {
    return MP_STATE_THREAD(mp_pending_exception) != MP_OBJ_NULL;
}

uint32_t mp_zephyr_ticks_ms(void) {
    return mp_hal_ticks_ms();
}

#if !defined(__ARM_ARCH_PROFILE) || __ARM_ARCH_PROFILE != 'M'
unsigned int mp_zephyr_irq_lock(void) {
    return MICROPY_BEGIN_ATOMIC_SECTION();
}

void mp_zephyr_irq_unlock(unsigned int key) {
    MICROPY_END_ATOMIC_SECTION(key);
}
#endif

// Zephyr prints only errors, everything else goes to its logging, which is disabled.
void vprintk_unlocked(const char *fmt, va_list ap) {
    mp_vprintf(&mp_plat_print, fmt, ap);
}

void printk(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintk_unlocked(fmt, ap);
    va_end(ap);
}

int snprintk(char *str, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(str, size, fmt, ap);
    va_end(ap);
    return ret;
}

// From k_panic(), after a failed assertion.
void z_fatal_error(unsigned int reason, const struct arch_esf *esf) {
    (void)reason;
    (void)esf;
    if (k_is_in_isr()) {
        nlr_jump_fail(NULL);
    }
    // The exception unwinds functions that wait for a command. The host must not signal them
    // any more, their semaphores are on the stack.
    k_fifo_init(&bt_dev.cmd_tx_queue);
    bt_dev.sent_cmd = NULL;
    mp_zephyr_had_fatal_error = true;
    mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("BLE stack fatal error"));
}

#endif // MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR
