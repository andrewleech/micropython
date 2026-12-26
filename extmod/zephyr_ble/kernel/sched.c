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

// The scheduler that Zephyr's kernel files call, for code that runs on one stack.
// A thread that has to wait stays on the stack and runs the wait loop. Work handlers
// that run in that loop are on top of it, so the deepest waiter has to finish first.

#include <zephyr/device.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/timer/system_timer.h>
#include <ksched.h>
#include <wait_q.h>
#include "py/nlr.h"
#include "mp_zephyr_kernel.h"
#include "work.h"

// The longest wait, also for K_FOREVER. Two waits can be nested, and together they
// have to be shorter than the time limit of a test.
#define WAIT_MAX_MS (1000)

static struct k_thread main_thread;
struct z_kernel _kernel = { .cpus[0].current = &main_thread };
bool z_sys_post_kernel = true;

volatile bool mp_zephyr_kernel_stopping;
static int wait_depth;

// The longest time between two polls, in case an interrupt from the controller is missed.
#if defined(CONFIG_BT_LL_SW_SPLIT)
#define POLL_INTERVAL_MS (10)
#else
#define POLL_INTERVAL_MS (128)
#endif

// --- Waiting ---

typedef struct _wait_t {
    nlr_jump_callback_node_t nlr_callback;
    struct k_thread thread;
} wait_t;

// End a wait, also when an exception from k_panic() unwinds it.
static void wait_end(void *ctx) {
    wait_t *wait = ctx;
    --wait_depth;
    unsigned int irq = arch_irq_lock();
    if (z_is_thread_pending(&wait->thread)) {
        unpend_thread_no_timeout(&wait->thread);
    }
    arch_irq_unlock(irq);
}

int z_pend_curr(struct k_spinlock *lock, k_spinlock_key_t key, _wait_q_t *wait_q,
    k_timeout_t timeout) {
    bool forever = K_TIMEOUT_EQ(timeout, K_FOREVER);
    if (forever && mp_zephyr_work_sync(wait_q, key)) {
        return 0;
    }
    if (forever && mp_zephyr_kernel_stopping) {
        k_spin_unlock(lock, key);
        return -EAGAIN;
    }

    // _current can already be in a wait below this one, so queue a separate thread. The
    // priority puts the deepest waiter first.
    wait_t wait = { .thread.base = { .prio = -1 - wait_depth, .pended_on = wait_q } };
    struct k_thread *waiter = &wait.thread;
    z_init_thread_timeout(&waiter->base);
    arch_thread_return_value_set(waiter, -EAGAIN);
    z_mark_thread_as_pending(waiter);
    _priq_wait_add(&wait_q->waitq, waiter);
    k_spin_unlock(lock, key);

    // A tick is 1 ms, and K_FOREVER is negative.
    uint32_t limit_ms = MIN((uint32_t)timeout.ticks, WAIT_MAX_MS);
    uint32_t start_ms = mp_zephyr_ticks_ms();

    ++wait_depth;
    nlr_push_jump_callback(&wait.nlr_callback, wait_end);
    while (*(volatile uint8_t *)&waiter->base.thread_state & _THREAD_PENDING) {
        mp_zephyr_wait();
        // A limited wait is for the response to an HCI command. The host panics without
        // one, and a late response would use a stale pointer, so do not interrupt it.
        if ((forever && (mp_zephyr_kernel_stopping || mp_zephyr_interrupted()))
            || mp_zephyr_ticks_ms() - start_ms >= limit_ms) {
            break;
        }
    }
    nlr_pop_jump_callback(true);

    _current->base.swap_data = waiter->base.swap_data;
    return waiter->arch.swap_return_value;
}

void z_impl_k_yield(void) {
}

k_ticks_t z_impl_k_sleep_ticks(k_timeout_t timeout) {
    struct k_spinlock lock = {};
    _wait_q_t wait_q;
    z_waitq_init(&wait_q);
    z_pend_curr(&lock, k_spin_lock(&lock), &wait_q, timeout);
    return 0;
}

int32_t z_impl_k_sleep(k_timeout_t timeout) {
    return z_impl_k_sleep_ticks(timeout);
}

bool mp_zephyr_kernel_active(void) {
    return wait_depth > 0 || mp_zephyr_work_depth > 0;
}

// --- Waking ---

// A waiter sees its own state, the thread of a work queue has to be run.
void z_sched_ready_locked(struct k_thread *thread) {
    if (thread->base.prio >= 0) {
        mp_zephyr_poll_now();
    }
}

// For priority inheritance in mutexes. The owner can't run before the caller returns.
bool z_thread_prio_set(struct k_thread *thread, int prio) {
    return false;
}

#if defined(CONFIG_POLL)
// Nothing here waits with k_poll(). Only the controller's receive thread refers to it, and
// that thread does not run, the port polls in its place.
int z_impl_k_poll(struct k_poll_event *events, int num_events, k_timeout_t timeout) {
    return -ENOTSUP;
}

int z_impl_k_poll_signal_raise(struct k_poll_signal *sig, int result) {
    sig->result = result;
    sig->signaled = 1;
    return 0;
}

// Called when an object has more for a thread than it waits for. In an ISR that is the
// controller, which has data for its receive thread.
bool z_handle_obj_poll_events(sys_dlist_t *events, uint32_t state) {
    if (arch_is_in_isr()) {
        mp_zephyr_poll_now();
    }
    return false;
}
#endif

int z_unpend_all(_wait_q_t *wait_q) {
    int woken = 0;
    while (z_sched_wake(wait_q, 0, NULL)) {
        woken = 1;
    }
    return woken;
}

void z_reschedule(struct k_spinlock *lock, k_spinlock_key_t key) {
    k_spin_unlock(lock, key);
}

void z_reschedule_irqlock(uint32_t key) {
    arch_irq_unlock(key);
}

// Nothing else runs until the current code waits.
void k_sched_lock(void) {
}

void k_sched_unlock(void) {
}

k_tid_t z_impl_k_sched_current_thread_query(void) {
    return _current;
}

bool k_is_in_isr(void) {
    return arch_is_in_isr();
}

int z_impl_k_thread_name_set(k_tid_t thread, const char *str) {
    return 0;
}

// The drivers have no init functions.
bool z_impl_device_is_ready(const struct device *dev) {
    return true;
}

// Only for k_queue_alloc_append(), which returns -ENOMEM.
void *z_thread_malloc(size_t size) {
    return NULL;
}

void k_free(void *ptr) {
}

// --- Clock, one tick is 1 ms ---

BUILD_ASSERT(CONFIG_SYS_CLOCK_TICKS_PER_SEC == 1000);

static uint32_t announced_ms;

uint32_t sys_clock_elapsed(void) {
    return mp_zephyr_ticks_ms() - announced_ms;
}

void sys_clock_set_timeout(uint32_t ticks, bool idle) {
    mp_zephyr_poll_in_ms(MIN(ticks, POLL_INTERVAL_MS));
}

// --- Set up and poll ---

void mp_zephyr_kernel_init(void) {
    mp_zephyr_kernel_stopping = false;
    if (k_sys_work_q.thread_id == NULL) {
        extern const struct init_entry __init_POST_KERNEL_start[], __init_APPLICATION_start[];
        announced_ms = mp_zephyr_ticks_ms();
        STRUCT_SECTION_FOREACH(k_mem_slab, slab) {
            k_mem_slab_init(slab, slab->buffer, slab->info.block_size, slab->info.num_blocks);
        }
        const struct init_entry *entry = __init_POST_KERNEL_start;
        for (; entry < __init_APPLICATION_start; ++entry) {
            // It is NULL in the entry of a device.
            if (entry->init_fn != NULL) {
                entry->init_fn();
            }
        }
    }
    mp_zephyr_work_init();
}

bool mp_zephyr_kernel_poll(void) {
    uint32_t ticks = sys_clock_elapsed();
    if (ticks > 0) {
        announced_ms += ticks;
        sys_clock_announce(ticks);
    } else {
        mp_zephyr_poll_in_ms(1);
    }
    return mp_zephyr_work_run();
}

void mp_zephyr_kernel_drain(bool expire_timeouts) {
    // The limit is for work that submits itself again.
    for (int i = 0; i < 100 && mp_zephyr_kernel_poll(); ++i) {
    }
    if (expire_timeouts) {
        // Longer than any timeout of the host.
        sys_clock_announce(24 * 60 * 60 * MSEC_PER_SEC);
        mp_zephyr_kernel_drain(false);
    }
}
