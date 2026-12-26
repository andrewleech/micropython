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

// Zephyr's work queues, run by a poll function in place of threads. This file includes
// Zephyr's kernel/work.c for its static work_queue_main() and pending_cancels.

#include <zephyr/kernel.h>

static void work_yield(void);
#define k_yield work_yield
#include "lib/zephyr/kernel/work.c"
#undef k_yield

#include "py/nlr.h"
#include "mp_zephyr_kernel.h"
#include "work.h"

// The system, BT RX, BT long and BT TX work queues.
#define MAX_QUEUES (4)

// Work items to run from a queue in one poll. Work that submits itself again could
// otherwise keep the main program from running.
#define MAX_ITEMS (64)

struct k_work_q k_sys_work_q;
static struct k_work_q *queues[MAX_QUEUES];
int mp_zephyr_work_depth;

// The queue that runs now, and its state when it had no more work.
static struct k_work_q *running;
static k_spinlock_key_t idle_key;
static uint32_t idle_flags;
// The number of work items that it can still run, and the ones for the next poll.
static size_t items_left;
static sys_slist_t deferred;

// True while a handler of the queue is on the stack.
static bool is_busy(struct k_work_q *queue) {
    return flag_test(&queue->flags, K_WORK_QUEUE_BUSY_BIT);
}

// k_work_queue_start() creates the thread of the queue with this.
k_tid_t z_impl_k_thread_create(struct k_thread *thread, k_thread_stack_t *stack,
    size_t stack_size, k_thread_entry_t entry, void *p1, void *p2, void *p3, int prio,
    uint32_t options, k_timeout_t delay) {
    *thread = (struct k_thread) {};
    z_init_thread_timeout(&thread->base);
    // The port polls for the controller's receive threads, they are not run here.
    if (entry == work_queue_main) {
        size_t i = 0;
        while (queues[i] != NULL && queues[i] != p1) {
            ++i;
            __ASSERT_NO_MSG(i < MAX_QUEUES);
        }
        queues[i] = p1;
        mp_zephyr_poll_now();
    }
    return thread;
}

// k_thread_start() calls it for a new thread, which z_impl_k_thread_create() has started.
void z_impl_k_wakeup(k_tid_t thread) {
}

static void discard_pending(struct k_work_q *queue) {
    unsigned int key = arch_irq_lock();
    sys_snode_t *node;
    while ((node = sys_slist_peek_head(&queue->pending)) != NULL) {
        cancel_async_locked(CONTAINER_OF(node, struct k_work, node));
    }
    arch_irq_unlock(key);
}

// The host stops its queue with this. It can be started again.
void z_impl_k_thread_abort(k_tid_t thread) {
    for (size_t i = 0; i < MAX_QUEUES && queues[i] != NULL; ++i) {
        if (queues[i]->thread_id == thread) {
            discard_pending(queues[i]);
        }
    }
}

int z_impl_k_thread_join(struct k_thread *thread, k_timeout_t timeout) {
    return 0;
}

// work_queue_main() waits with this for more work. The stop flag makes it return instead,
// and it clears all flags. Interrupts stay locked until run_queue() has restored them.
int z_sched_wait(struct k_spinlock *lock, k_spinlock_key_t key, _wait_q_t *wait_q,
    k_timeout_t timeout, void **data) {
    if (running == NULL || wait_q != &running->notifyq) {
        return z_pend_curr(lock, key, wait_q, timeout);
    }
    struct k_thread *thread = running->thread_id;
    if (!z_is_thread_pending(thread)) {
        z_mark_thread_as_pending(thread);
        thread->base.pended_on = wait_q;
        _priq_wait_add(&wait_q->waitq, thread);
    }
    idle_key = key;
    idle_flags = running->flags;
    flag_set(&running->flags, K_WORK_QUEUE_STOP_BIT);
    return 0;
}

// work_queue_main() calls this after each work item. At the limit take the other items away
// from it, then it has no more work.
static void work_yield(void) {
    unsigned int key = arch_irq_lock();
    if (--items_left == 0) {
        deferred = running->pending;
        sys_slist_init(&running->pending);
    }
    arch_irq_unlock(key);
}

typedef struct _caller_t {
    nlr_jump_callback_node_t nlr_callback;
    struct k_thread *thread;
    struct k_work_q *queue;
    size_t items_left;
    bool busy;
} caller_t;

static void run_queue_end(void *ctx) {
    caller_t *caller = ctx;
    WRITE_BIT(running->flags, K_WORK_QUEUE_BUSY_BIT, caller->busy);
    running = caller->queue;
    items_left = caller->items_left;
    z_current_thread_set(caller->thread);
    --mp_zephyr_work_depth;
}

static void run_queue(struct k_work_q *queue) {
    caller_t caller = {
        .thread = _current,
        .queue = running,
        .items_left = items_left,
        .busy = is_busy(queue),
    };
    ++mp_zephyr_work_depth;
    z_current_thread_set(queue->thread_id);
    running = queue;
    items_left = MAX_ITEMS;
    // For an exception from k_panic() in a handler.
    nlr_push_jump_callback(&caller.nlr_callback, run_queue_end);

    work_queue_main(queue, NULL, NULL);
    queue->flags = idle_flags;
    if (!sys_slist_is_empty(&deferred)) {
        sys_slist_merge_slist(&deferred, &queue->pending);
        queue->pending = deferred;
        sys_slist_init(&deferred);
        z_sched_wake(&queue->notifyq, 0, NULL);
    }

    k_spinlock_key_t key = idle_key;
    nlr_pop_jump_callback(true);
    arch_irq_unlock(key.key);
}

// While a handler waits the other queues can run on top of it, as with threads.
bool mp_zephyr_work_run(void) {
    bool did_work = false;
    for (size_t i = 0; i < MAX_QUEUES && queues[i] != NULL; ++i) {
        // New work wakes the thread of the queue.
        if (!is_busy(queues[i]) && !z_is_thread_pending(queues[i]->thread_id)) {
            did_work |= !sys_slist_is_empty(&queues[i]->pending);
            run_queue(queues[i]);
        }
    }
    return did_work;
}

bool mp_zephyr_work_sync(_wait_q_t *wait_q, k_spinlock_key_t key) {
    // k_work_cancel_sync() waits for a running handler to end. That handler is below its
    // caller on the stack, so forget the wait. The work is cancelled and can't be queued
    // again until the handler ends.
    struct z_work_canceller *cancel = CONTAINER_OF(wait_q, struct z_work_canceller, sem.wait_q);
    if (sys_slist_find_and_remove(&pending_cancels, &cancel->node)) {
        arch_irq_unlock(key.key);
        return true;
    }
    // k_work_flush() waits for a marker in the queue, and the marker is on its caller's
    // stack. Run the queue even if it is busy, so that the wait always ends.
    struct z_work_flusher *flush = CONTAINER_OF(wait_q, struct z_work_flusher, sem.wait_q);
    for (size_t i = 0; i < MAX_QUEUES && queues[i] != NULL; ++i) {
        sys_snode_t *prev;
        if (sys_slist_find(&queues[i]->pending, &flush->work.node, &prev)) {
            arch_irq_unlock(key.key);
            do {
                run_queue(queues[i]);
            } while (sys_slist_find(&queues[i]->pending, &flush->work.node, &prev));
            return true;
        }
    }
    return false;
}

void mp_zephyr_work_init(void) {
    static K_KERNEL_STACK_DEFINE(stack, 1);
    for (size_t i = 0; i < MAX_QUEUES && queues[i] != NULL; ++i) {
        discard_pending(queues[i]);
    }
    if (k_sys_work_q.thread_id == NULL) {
        k_work_queue_start(&k_sys_work_q, stack, 1, 0, NULL);
    }
}
