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

// Flash access for the nRF port, see ports/nrf/drivers/flash.h. The CPU stops while the flash
// is busy, for up to 90 ms, and the controller can't miss its radio events for that long. So
// this erases and writes in short slots that Zephyr's soc_flash_nrf_ticker.c reserves between
// the radio events.

#include <zephyr/kernel.h>
#include "drivers/flash.h"
#include "py/mphal.h"

// Wait for the end of the operation. The caller is a filesystem, so nothing but interrupts can
// run: no scheduled callbacks and no exceptions.
static int wait_no_events(struct k_sem *sem, k_timeout_t timeout) {
    mp_uint_t start = mp_hal_ticks_ms();
    while (k_sem_take(sem, K_NO_WAIT) != 0) {
        // A tick is 1 ms.
        if (mp_hal_ticks_ms() - start >= timeout.ticks) {
            return -EAGAIN;
        }
    }
    return 0;
}

// A radio event starts EVENT_OVERHEAD_XTAL_US after its slot, and it also ends that much later.
// The file waits as long before it stops the radio only with this option. Without the wait it
// can stop the end of an advertising event, when a central has just sent CONNECT_IND. The file
// uses the option for nothing else.
#define CONFIG_BT_TICKER_LOW_LAT 1
#define k_sem_take wait_no_events
#include "lib/zephyr/subsys/bluetooth/controller/flash/soc_flash_nrf_ticker.c"
#undef k_sem_take
BUILD_ASSERT(FLASH_RADIO_ABORT_DELAY_US == EVENT_OVERHEAD_XTAL_US);
#undef CONFIG_BT_TICKER_LOW_LAT

// The work in a slot starts after FLASH_SYNC_SWITCHING_TIME, about 1.8 ms, and takes up to
// 6.3 ms. It has to end before the next slot starts, otherwise that one is skipped.
#define SLOT_US (8500)
#define PARTIAL_ERASE_MS (3)
#define PARTIAL_ERASES_PER_SLOT (2)
// A write takes up to 41 us for each word.
#define WRITE_SIZE_PER_SLOT (512)

// The current operation, len is 0 when it is complete. It is static because after a timeout
// there can be one more slot.
static struct flash_context op;

// These run in a slot, in the interrupt of the ticker.

static int erase_slot(void *context) {
    for (int i = 0; i < PARTIAL_ERASES_PER_SLOT && op.len > 0; ++i) {
        if (nrfx_nvmc_page_partial_erase_continue()) {
            op.len = 0;
        }
    }
    return op.len > 0 ? FLASH_OP_ONGOING : FLASH_OP_DONE;
}

static int write_slot(void *context) {
    // End at a word boundary, a word can only be written twice between erases.
    uint32_t len = MIN(op.len, WRITE_SIZE_PER_SLOT - op.flash_addr % sizeof(uint32_t));
    if (len > 0) {
        nrfx_nvmc_bytes_write(op.flash_addr, (const void *)op.data_addr, len);
        op.flash_addr += len;
        op.data_addr += len;
        op.len -= len;
    }
    return op.len > 0 ? FLASH_OP_ONGOING : FLASH_OP_DONE;
}

static bool run_in_slots(flash_op_handler_t handler) {
    static struct flash_op_desc desc;
    desc.handler = handler;
    nrf_flash_sync_init();
    nrf_flash_sync_set_context(SLOT_US);
    // The result is also 0 if the controller could not schedule a slot, so look at len.
    nrf_flash_sync_exe(&desc);
    bool complete = op.len == 0;
    op.len = 0;
    return complete;
}

static bool controller_is_running(void) {
    // If the controller did not stop in the normal way only its interrupts are disabled.
    return nrf_flash_sync_is_required() && NVIC_GetEnableIRQ(RTC0_IRQn);
}

bool flash_page_erase(uint32_t address) {
    if (!controller_is_running()) {
        return nrfx_nvmc_page_erase(address) == NRFX_SUCCESS;
    }
    if (nrfx_nvmc_page_partial_erase_init(address, PARTIAL_ERASE_MS) != NRFX_SUCCESS) {
        return false;
    }
    op.len = FLASH_PAGESIZE;
    return run_in_slots(erase_slot);
}

bool flash_write_bytes(uint32_t address, const uint8_t *src, uint32_t num_bytes) {
    if (!controller_is_running()) {
        nrfx_nvmc_bytes_write(address, src, num_bytes);
        return true;
    }
    while (num_bytes > 0) {
        // The time limit is for one operation, so limit its size.
        uint32_t len = MIN(num_bytes, FLASH_PAGESIZE - address % FLASH_PAGESIZE);
        op.flash_addr = address;
        op.data_addr = (uint32_t)src;
        op.len = len;
        if (!run_in_slots(write_slot)) {
            return false;
        }
        address += len;
        src += len;
        num_bytes -= len;
    }
    return true;
}
