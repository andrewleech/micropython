/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2016 Damien P. George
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

#include <stdio.h>
#include <string.h>

#include "py/runtime.h"

#if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
#include "py/gc.h"
#include "py/objarray.h"
#include "py/objstr.h"
#include "extmod/modmachine.h"
#include "shared/runtime/mpirq.h"

// Shared by the SPI and I2C non-blocking paths.
bool mp_machine_nb_owned(mp_obj_t obj, bool writable) {
    const mp_obj_type_t *type = mp_obj_get_type(obj);
    if (!writable && (type == &mp_type_bytes || type == &mp_type_str)) {
        return true;
    }
    #if MICROPY_PY_FRAMEBUF && !MICROPY_ENABLE_DYNRUNTIME
    mp_obj_t owner = mp_framebuf_get_buffer_owner(obj);
    if (owner != MP_OBJ_NULL) {
        return mp_machine_nb_owned(owner, writable);
    }
    #endif
    mp_obj_t native = MP_OBJ_NULL;
    #if MICROPY_PY_BUILTINS_BYTEARRAY
    native = mp_obj_cast_to_native_base(obj, MP_OBJ_FROM_PTR(&mp_type_bytearray));
    #endif
    #if MICROPY_PY_ARRAY
    if (native == MP_OBJ_NULL) {
        native = mp_obj_cast_to_native_base(obj, MP_OBJ_FROM_PTR(&mp_type_array));
    }
    #endif
    #if MICROPY_PY_BUILTINS_MEMORYVIEW
    if (native == MP_OBJ_NULL && type == &mp_type_memoryview) {
        native = obj;
    }
    #endif
    if (native == MP_OBJ_NULL) {
        return false;
    }
    const void *items = ((mp_obj_array_t *)MP_OBJ_TO_PTR(native))->items;
    return ((uintptr_t)items & (MICROPY_BYTES_PER_GC_BLOCK - 1)) == 0 && gc_nbytes(items) != 0;
}

static mp_obj_t machine_nb_setblocking(mp_obj_t self_in, mp_obj_t flag) {
    // SPI and I2C protocol structs both start with mp_stream_p_t; the soft classes leave
    // its ioctl NULL.
    const mp_stream_p_t *stream = MP_OBJ_TYPE_GET_SLOT(mp_obj_get_type(self_in), protocol);
    bool blocking = mp_obj_is_true(flag);
    if (stream->ioctl == NULL) {
        if (!blocking) {
            mp_raise_OSError(MP_EOPNOTSUPP);
        }
        return mp_const_none;
    }
    int error;
    if (stream->ioctl(self_in, MP_STREAM_TIMEOUT, blocking ? (uintptr_t)-1 : 0, &error) == MP_STREAM_ERROR) {
        mp_raise_OSError(error);
    }
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_2(mp_machine_nb_setblocking_obj, machine_nb_setblocking);

static mp_obj_t machine_nb_flush(mp_obj_t self_in) {
    const mp_stream_p_t *stream = MP_OBJ_TYPE_GET_SLOT(mp_obj_get_type(self_in), protocol);
    int error;
    if (stream->ioctl != NULL && stream->ioctl(self_in, MP_STREAM_FLUSH, 0, &error) == MP_STREAM_ERROR) {
        mp_raise_OSError(error);
    }
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_1(mp_machine_nb_flush_obj, machine_nb_flush);

mp_uint_t mp_machine_nb_irq_trigger(mp_machine_nb_common_t *nb, mp_uint_t trigger) {
    if (trigger & ~1) {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid IRQ trigger"));
    }
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    nb->irq_trigger = trigger;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    return 0;
}

mp_uint_t mp_machine_nb_irq_info(mp_machine_nb_common_t *nb, mp_uint_t info) {
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    mp_uint_t result = info == MP_IRQ_INFO_FLAGS ? nb->irq_pending : nb->irq_trigger;
    if (info == MP_IRQ_INFO_FLAGS) {
        nb->irq_pending = false;
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    return result;
}

#if MICROPY_PY_SELECT_EVENT_SOURCE
// Every poll set passes the same cb/ctx pair (py/stream.h), so one retained pair serves
// all of them. The pair is dropped when the last registration leaves; registrations that
// are never unregistered (abandoned poll sets) keep it armed, and the count saturates.
mp_uint_t mp_machine_nb_set_event_source(mp_machine_nb_common_t *nb, bool supported, uintptr_t arg, int *errcode) {
    mp_stream_event_source_t *source = (mp_stream_event_source_t *)arg;
    if (!supported) {
        *errcode = MP_EINVAL;
        return MP_STREAM_ERROR;
    }
    if (source->op == MP_STREAM_EVENT_OP_REGISTER) {
        if (nb->event_cb == NULL) {
            nb->event_ctx = source->ctx;
            __atomic_store_n(&nb->event_cb, source->cb, __ATOMIC_RELEASE);
        } else if (nb->event_cb != source->cb || nb->event_ctx != source->ctx) {
            *errcode = MP_EBUSY;
            return MP_STREAM_ERROR;
        }
        if (nb->event_refs != UINT16_MAX) {
            nb->event_refs += 1;
        }
        source->fd = -1;
        source->fd_events = 0;
        source->flags = MP_STREAM_EVENT_SOURCE_SIGNAL;
    } else if (source->op == MP_STREAM_EVENT_OP_UNREGISTER) {
        if (nb->event_refs != 0 && nb->event_refs != UINT16_MAX && --nb->event_refs == 0) {
            __atomic_store_n(&nb->event_cb, NULL, __ATOMIC_RELAXED);
        }
    }
    return 0;
}
#endif
#endif

#if MICROPY_PY_MACHINE_SPI || MICROPY_PY_MACHINE_SOFTSPI || MICROPY_PY_MACHINE_SPI_NONBLOCKING

#include "extmod/modmachine.h"

#if MICROPY_PY_MACHINE_SPI_NONBLOCKING
#include "shared/runtime/mpirq.h"

MP_REGISTER_ROOT_POINTER(void *machine_spi_nb_root[MICROPY_HW_MAX_SPI * 3]);
MP_REGISTER_ROOT_POINTER(void *machine_spi_nb_self[MICROPY_HW_MAX_SPI]);
MP_REGISTER_ROOT_POINTER(struct _mp_irq_obj_t *machine_spi_irq[MICROPY_HW_MAX_SPI]);

static bool machine_spi_nb_shutting_down;

void mp_machine_spi_nb_set_shutdown(bool shutdown) {
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    machine_spi_nb_shutting_down = shutdown;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
}

static void machine_spi_nb_reap(mp_obj_base_t *self, const mp_machine_spi_p_t *spi,
    mp_machine_spi_nb_t *nb) {
    if (spi->nb_in_irq(self) || spi->nb_irqs_disabled(self)) {
        return;
    }
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    bool timeout = nb->state == NB_ACTIVE && (int32_t)(mp_hal_ticks_ms() - nb->deadline_ms) >= 0;
    if (nb->starter != NULL || (nb->state != NB_HW_DONE && nb->state != NB_HW_ERROR && !timeout)) {
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return;
    }
    bool failed = timeout || nb->state == NB_HW_ERROR;
    if (timeout) {
        nb->hw_error = MP_ETIMEDOUT;
    }
    nb->state = NB_REAPING;
    MICROPY_END_ATOMIC_SECTION(atomic_state);

    int error = timeout ? spi->nb_abort(self) : spi->nb_finish(self);
    atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (error) {
        nb->state = NB_FAULT;
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return;
    }
    size_t index = nb->index * 3;
    if (failed) {
        if (nb->kind == NB_KIND_RX_KICK) {
            nb->rx_error = nb->hw_error;
            nb->capture_ready = false;
            MP_STATE_VM(machine_spi_nb_root)[index + 1] = NULL;
        } else {
            nb->tx_error = nb->hw_error;
        }
    } else if (nb->kind == NB_KIND_RX_KICK) {
        nb->capture_ready = true;
    }
    MP_STATE_VM(machine_spi_nb_root)[index] = NULL;
    MP_STATE_VM(machine_spi_nb_root)[index + 2] = NULL;
    if (!nb->capture_ready) {
        MP_STATE_VM(machine_spi_nb_self)[nb->index] = NULL;
    }
    nb->state = NB_IDLE;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
}

void mp_machine_spi_nb_hardware_done(mp_machine_spi_nb_t *nb, int error) {
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (nb->state == NB_ACTIVE) {
        nb->hw_error = error;
        __atomic_store_n(&nb->state, error ? NB_HW_ERROR : NB_HW_DONE, __ATOMIC_RELEASE);
        MP_MACHINE_NB_EVENT_SIGNAL(nb);
        mp_irq_obj_t *irq = MP_STATE_VM(machine_spi_irq)[nb->index];
        if (irq != NULL && nb->irq_trigger) {
            nb->irq_pending = true;
            mp_irq_handler(irq);
        }
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
}

int mp_machine_spi_nb_service(mp_obj_base_t *obj) {
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(obj->type, protocol);
    if (spi->nb_get == NULL) {
        return 0;
    }
    if (spi->nb_in_irq(obj) || spi->nb_irqs_disabled(obj)) {
        return MP_EBUSY;
    }
    mp_machine_spi_nb_t *nb = spi->nb_get(obj);
    machine_spi_nb_reap(obj, spi, nb);
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    int error = nb->state == NB_FAULT ? MP_EIO : (nb->state == NB_IDLE ? 0 : MP_EAGAIN);
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    return error;
}
#endif
#if MICROPY_PY_MACHINE_SPI_NONBLOCKING
void mp_machine_spi_bind_system_user(mp_obj_base_t *obj) {
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(obj->type, protocol);
    if (spi->nb_get == NULL) {
        return;
    }
    if (spi->nb_bind_system_user != NULL) {
        int error = spi->nb_bind_system_user(obj);
        if (error) {
            mp_raise_OSError(error);
        }
        return;
    }
    mp_machine_spi_nb_t *nb = spi->nb_get(obj);
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    bool busy = nb->mode_nb || nb->state != NB_IDLE || nb->capture_ready;
    if (!busy) {
        nb->system_user = true;
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    if (busy) {
        mp_raise_OSError(MP_EBUSY);
    }
}

int mp_machine_spi_nb_reconfigure(mp_obj_base_t *obj) {
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(obj->type, protocol);
    if (spi->nb_get == NULL) {
        return 0;
    }
    mp_machine_spi_nb_t *nb = spi->nb_get(obj);
    int error = spi->nb_quiesce(obj, 0);
    if (error) {
        return error;
    }
    machine_spi_nb_reap(obj, spi, nb);
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (nb->state == NB_FAULT) {
        error = MP_EIO;
    } else if (nb->capture_ready) {
        error = MP_EBUSY;
    } else if (nb->state != NB_IDLE || nb->irq_busy || nb->capture_busy) {
        error = MP_EBUSY;
    } else {
        nb->mode_nb = false;
        nb->closed = false;
        nb->irq_pending = false;
        MP_STATE_VM(machine_spi_irq)[spi->nb_index(obj)] = NULL;
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    if (!error) {
        MP_MACHINE_NB_EVENT_SIGNAL(nb);
    }
    return error;
}
static int machine_spi_nb_abort(mp_obj_base_t *obj, bool rx_only, bool close) {
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(obj->type, protocol);
    if (spi->nb_get == NULL) {
        return 0;
    }
    mp_machine_spi_nb_t *nb = spi->nb_get(obj);
    uint32_t deadline = mp_hal_ticks_ms() + 1000;
    for (;;) {
        bool in_irq = spi->nb_in_irq(obj);
        bool irqs_disabled = spi->nb_irqs_disabled(obj);
        mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
        if (nb->state == NB_FAULT) {
            MICROPY_END_ATOMIC_SECTION(atomic_state);
            return MP_EIO;
        }
        if (nb->capture_busy || (!rx_only && nb->irq_busy) || ((nb->starter != NULL || nb->state == NB_REAPING)
                                                               && (!rx_only || nb->kind == NB_KIND_RX_KICK))) {
            if (in_irq || irqs_disabled) {
                MICROPY_END_ATOMIC_SECTION(atomic_state);
                return MP_EBUSY;
            }
            if (nb->starter != NULL && (!rx_only || nb->kind == NB_KIND_RX_KICK)) {
                nb->abort_requested = true;
            }
            MICROPY_END_ATOMIC_SECTION(atomic_state);
            if ((int32_t)(mp_hal_ticks_ms() - deadline) >= 0) {
                return MP_ETIMEDOUT;
            }
            mp_hal_delay_ms(1);
            continue;
        }
        if (rx_only && nb->state != NB_IDLE && nb->kind != NB_KIND_RX_KICK) {
            if (in_irq && (nb->capture_ready || nb->rx_error)) {
                MICROPY_END_ATOMIC_SECTION(atomic_state);
                return MP_EBUSY;
            }
            MP_STATE_VM(machine_spi_nb_root)[spi->nb_index(obj) * 3 + 1] = NULL;
            nb->cap_data = NULL;
            nb->cap_len = nb->cap_pos = 0;
            nb->capture_ready = false;
            nb->rx_error = 0;
            MICROPY_END_ATOMIC_SECTION(atomic_state);
            return 0;
        }
        bool running = nb->state != NB_IDLE;
        if (in_irq && (running || nb->capture_ready)) {
            MICROPY_END_ATOMIC_SECTION(atomic_state);
            return MP_EBUSY;
        }
        if (running && irqs_disabled) {
            MICROPY_END_ATOMIC_SECTION(atomic_state);
            return MP_EBUSY;
        }
        nb->state = NB_REAPING;
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        int error = running ? spi->nb_abort(obj) : 0;
        atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
        if (error) {
            nb->state = NB_FAULT;
            MICROPY_END_ATOMIC_SECTION(atomic_state);
            MP_MACHINE_NB_EVENT_SIGNAL(nb);
            return MP_EIO;
        }
        size_t root = spi->nb_index(obj) * 3;
        MP_STATE_VM(machine_spi_nb_root)[root + 1] = NULL;
        nb->cap_data = NULL;
        nb->cap_len = nb->cap_pos = 0;
        nb->capture_ready = false;
        MP_STATE_VM(machine_spi_nb_self)[spi->nb_index(obj)] = NULL;
        nb->rx_error = 0;
        if (!rx_only) {
            MP_STATE_VM(machine_spi_nb_root)[root] = NULL;
            MP_STATE_VM(machine_spi_nb_root)[root + 2] = NULL;
            nb->tx_error = 0;
            if (close) {
                nb->closed = true;
                MP_STATE_VM(machine_spi_irq)[spi->nb_index(obj)] = NULL;
            }
        }
        nb->state = NB_IDLE;
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        MP_MACHINE_NB_EVENT_SIGNAL(nb);
        return 0;
    }
}

int mp_machine_spi_nb_shutdown(mp_obj_base_t *obj) {
    return machine_spi_nb_abort(obj, false, false);
}

int mp_machine_spi_nb_reset(mp_obj_base_t *obj) {
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(obj->type, protocol);
    if (spi->nb_get == NULL) {
        return 0;
    }
    mp_machine_spi_nb_t *nb = spi->nb_get(obj);
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    nb->starter = NULL;
    nb->state = NB_REAPING;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    int error = spi->nb_abort(obj);
    atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (error) {
        nb->state = NB_FAULT;
    } else {
        size_t index = spi->nb_index(obj);
        MP_STATE_VM(machine_spi_nb_root)[index * 3] = NULL;
        MP_STATE_VM(machine_spi_nb_root)[index * 3 + 1] = NULL;
        MP_STATE_VM(machine_spi_nb_root)[index * 3 + 2] = NULL;
        MP_STATE_VM(machine_spi_nb_self)[index] = NULL;
        MP_STATE_VM(machine_spi_irq)[index] = NULL;
        memset(nb, 0, sizeof(*nb));
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    return error;
}


static int machine_spi_nb_start(mp_obj_t self_in, mp_machine_spi_nb_xfer_t *xfer,
    mp_obj_t src_owner, mp_obj_t dst_owner) {
    mp_obj_base_t *self = MP_OBJ_TO_PTR(self_in);
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(self->type, protocol);
    mp_machine_spi_nb_t *nb = spi->nb_get(self);
    if (spi->nb_in_irq(self) || spi->nb_irqs_disabled(self) || (MP_STATE_THREAD(gc_lock_depth) & GC_COLLECT_FLAG)) {
        return MP_EBUSY;
    }
    machine_spi_nb_reap(self, spi, nb);
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (machine_spi_nb_shutting_down) {
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return MP_EBUSY;
    }
    if (nb->closed) {
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return MP_EBADF;
    }
    if (nb->state == NB_FAULT) {
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return MP_EIO;
    }
    if (!nb->mode_nb) {
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return MP_EBUSY;
    }
    if (nb->system_user) {
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return MP_EBUSY;
    }
    int path_error = xfer->kind == NB_KIND_RX_KICK ? nb->rx_error : nb->tx_error;
    if (path_error) {
        if (xfer->kind == NB_KIND_RX_KICK) {
            nb->rx_error = 0;
        } else {
            nb->tx_error = 0;
        }
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return path_error;
    }
    if (nb->external_busy || nb->state != NB_IDLE || (xfer->kind == NB_KIND_RX_KICK && nb->capture_ready)) {
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return MP_EAGAIN;
    }
    nb->state = NB_STARTING;
    nb->starter = self;
    nb->abort_requested = false;
    nb->kind = xfer->kind;
    nb->index = spi->nb_index(self);
    if (!spi->nb_managed_lifetime) {
        MP_STATE_VM(machine_spi_nb_self)[nb->index] = self;
    }
    size_t root = nb->index * 3;
    if (xfer->kind == NB_KIND_RX_KICK) {
        nb->cap_len = xfer->len;
        nb->cap_pos = 0;
        nb->cap_data = xfer->dst;
        nb->capture_vstr = xfer->capture_vstr;
        MP_STATE_VM(machine_spi_nb_root)[root + 1] = MP_OBJ_TO_PTR(dst_owner);
    } else {
        MP_STATE_VM(machine_spi_nb_root)[root] = MP_OBJ_TO_PTR(src_owner);
        if (xfer->kind == NB_KIND_DUPLEX) {
            MP_STATE_VM(machine_spi_nb_root)[root + 2] = MP_OBJ_TO_PTR(dst_owner);
        }
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    int error = spi->nb_validate(self, xfer);
    if (!error) {
        if (xfer->kind == NB_KIND_RX_KICK) {
            memset(xfer->dst, xfer->fill, xfer->len);
        }
        spi->nb_prepare(self, xfer);
        atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
        error = nb->abort_requested ? MP_ECANCELED : spi->nb_claim(self, xfer);
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        if (!error) {
            error = spi->nb_start(self, xfer);
        }
    }
    atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    nb->starter = NULL;
    if (error && nb->state != NB_FAULT) {
        if (xfer->kind == NB_KIND_RX_KICK) {
            MP_STATE_VM(machine_spi_nb_root)[root + 1] = NULL;
            nb->cap_data = NULL;
            nb->cap_len = 0;
        } else {
            MP_STATE_VM(machine_spi_nb_root)[root] = NULL;
            MP_STATE_VM(machine_spi_nb_root)[root + 2] = NULL;
        }
        if (!nb->capture_ready) {
            MP_STATE_VM(machine_spi_nb_self)[nb->index] = NULL;
        }
        nb->state = NB_IDLE;
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    return error;
}

mp_uint_t mp_machine_spi_stream_read(mp_obj_t self_in, void *buf, mp_uint_t size, int *errcode) {
    mp_obj_base_t *self = MP_OBJ_TO_PTR(self_in);
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(self->type, protocol);
    mp_machine_spi_nb_t *nb = spi->nb_get(self);
    if (nb->closed) {
        *errcode = MP_EBADF;
        return MP_STREAM_ERROR;
    }
    int error = spi->nb_quiesce(self, 0);
    if (error) {
        *errcode = error;
        return MP_STREAM_ERROR;
    }
    memset(buf, 0, size);
    spi->transfer(self, size, buf, buf);
    return size;
}

mp_uint_t mp_machine_spi_stream_write(mp_obj_t self_in, const void *buf, mp_uint_t size, int *errcode) {
    mp_obj_base_t *self = MP_OBJ_TO_PTR(self_in);
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(self->type, protocol);
    mp_machine_spi_nb_t *nb = spi->nb_get(self);
    if (nb->closed) {
        *errcode = MP_EBADF;
        return MP_STREAM_ERROR;
    }
    int error = spi->nb_quiesce(self, 0);
    if (error) {
        *errcode = error;
        return MP_STREAM_ERROR;
    }
    spi->transfer(self, size, buf, NULL);
    return size;
}

mp_uint_t mp_machine_spi_stream_ioctl(mp_obj_t self_in, mp_uint_t request, uintptr_t arg, int *errcode) {
    mp_obj_base_t *self = MP_OBJ_TO_PTR(self_in);
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(self->type, protocol);
    mp_machine_spi_nb_t *nb = spi->nb_get(self);
    if (request == MP_STREAM_POLL) {
        mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
        if (nb->closed) {
            MICROPY_END_ATOMIC_SECTION(atomic_state);
            return MP_STREAM_POLL_NVAL;
        }
        bool ready = !nb->mode_nb || nb->state == NB_IDLE || nb->state == NB_HW_DONE
            || nb->state == NB_HW_ERROR || nb->state == NB_FAULT
            || (nb->state == NB_ACTIVE && (int32_t)(mp_hal_ticks_ms() - nb->deadline_ms) >= 0);
        bool check_claims = nb->mode_nb && nb->state == NB_IDLE;
        bool rx_ready = nb->rx_error || nb->capture_ready;
        bool tx_ready = nb->tx_error;
        mp_uint_t result = 0;
        if (rx_ready || ready) {
            result |= arg & MP_STREAM_POLL_RD;
        }
        if (tx_ready || ready) {
            result |= arg & MP_STREAM_POLL_WR;
        }
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        if (check_claims && spi->nb_poll(self) == MP_EAGAIN) {
            result &= ~(MP_STREAM_POLL_RD | MP_STREAM_POLL_WR);
            if (rx_ready) {
                result |= arg & MP_STREAM_POLL_RD;
            }
            if (tx_ready) {
                result |= arg & MP_STREAM_POLL_WR;
            }
        }
        return result;
    }
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    if (request == MP_STREAM_SET_EVENT_SOURCE) {
        return mp_machine_nb_set_event_source((mp_machine_nb_common_t *)nb, spi->nb_event_source, arg, errcode);
    }
    #endif
    if (request == MP_STREAM_CLOSE) {
        if (nb->closed) {
            return 0;
        }
        int error = machine_spi_nb_abort(self, false, true);
        if (error) {
            *errcode = error;
            return MP_STREAM_ERROR;
        }
        if (spi->deinit != NULL) {
            spi->deinit(self);
        }
        return 0;
    }
    if (nb->closed) {
        *errcode = MP_EBADF;
        return MP_STREAM_ERROR;
    }
    if (request == MP_STREAM_FLUSH) {
        if (spi->nb_in_irq(self)) {
            *errcode = MP_EBUSY;
            return MP_STREAM_ERROR;
        }
        machine_spi_nb_reap(self, spi, nb);
        mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
        int error = 0;
        if (nb->state == NB_FAULT) {
            error = MP_EIO;
        } else if (nb->tx_error) {
            error = nb->tx_error;
            nb->tx_error = 0;
        } else if (nb->kind != NB_KIND_RX_KICK && nb->state != NB_IDLE) {
            error = MP_EAGAIN;
        }
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        if (error) {
            *errcode = error;
            return MP_STREAM_ERROR;
        }
        return 0;
    }
    if (request == MP_STREAM_TIMEOUT) {
        machine_spi_nb_reap(self, spi, nb);
        mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
        int error = 0;
        if (nb->state == NB_FAULT) {
            error = MP_EIO;
        } else if (arg == 0 && nb->system_user) {
            error = MP_EBUSY;
        } else if (arg == 0 && nb->external_busy) {
            error = MP_EBUSY;
        } else if (arg != 0 && (nb->state != NB_IDLE || nb->capture_ready || nb->capture_busy)) {
            error = MP_EAGAIN;
        } else {
            nb->mode_nb = arg == 0;
        }
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        if (error) {
            *errcode = error;
            return MP_STREAM_ERROR;
        }
        // setblocking(True) makes the stream ready even while the backend has no free claim.
        MP_MACHINE_NB_EVENT_SIGNAL(nb);
        return 0;
    }
    *errcode = MP_EINVAL;
    return MP_STREAM_ERROR;
}

static mp_machine_spi_nb_t *machine_spi_nb_get(mp_obj_t self_in) {
    mp_obj_base_t *self = MP_OBJ_TO_PTR(self_in);
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(self->type, protocol);
    if (spi->nb_get == NULL) {
        return NULL;
    }
    mp_machine_spi_nb_t *nb = spi->nb_get(self);
    if (nb->closed) {
        mp_raise_OSError(MP_EBADF);
    }
    if (nb->state == NB_FAULT) {
        mp_raise_OSError(MP_EIO);
    }
    return nb;
}

static mp_obj_t machine_spi_nb_write(mp_obj_t self_in, mp_obj_t src_owner,
    const mp_buffer_info_t *src, mp_obj_t dst_owner, const mp_buffer_info_t *dst) {
    mp_obj_base_t *self = MP_OBJ_TO_PTR(self_in);
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(self->type, protocol);
    mp_machine_spi_nb_t *nb = spi->nb_get(self);
    if (spi->nb_in_irq(self)) {
        mp_raise_OSError(MP_EBUSY);
    }
    machine_spi_nb_reap(self, spi, nb);
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    int pending_error = nb->closed ? MP_EBADF : (nb->state == NB_FAULT ? MP_EIO : nb->tx_error);
    nb->tx_error = 0;
    bool busy = nb->state != NB_IDLE;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    if (pending_error) {
        mp_raise_OSError(pending_error);
    }
    if (src->len == 0) {
        return MP_OBJ_NEW_SMALL_INT(0);
    }
    mp_machine_spi_nb_xfer_t xfer = {
        .src = src->buf,
        .dst = dst == NULL ? NULL : dst->buf,
        .len = src->len,
        .kind = dst == NULL ? NB_KIND_TX : NB_KIND_DUPLEX,
    };
    int error = spi->nb_validate(self, &xfer);
    if (error == MP_EAGAIN) {
        return mp_const_none;
    }
    if (error) {
        mp_raise_OSError(error);
    }
    if (dst != NULL && !mp_machine_nb_owned(dst_owner, true)) {
        mp_raise_ValueError(MP_ERROR_TEXT("receive buffer must own its storage"));
    }
    if (busy) {
        return mp_const_none;
    }
    mp_obj_t result = mp_obj_new_int_from_uint(src->len);
    const uint8_t *data = src->buf;
    if (!mp_machine_nb_owned(src_owner, false)) {
        uint8_t *copy = m_new(uint8_t, src->len);
        memcpy(copy, data, src->len);
        data = copy;
        src_owner = MP_OBJ_FROM_PTR(copy);
    }
    xfer.src = data;
    error = machine_spi_nb_start(self_in, &xfer, src_owner, dst_owner);
    if (error == MP_EAGAIN) {
        return mp_const_none;
    }
    if (error) {
        mp_raise_OSError(error);
    }
    return result;
}

static mp_obj_t machine_spi_nb_read(mp_obj_t self_in, mp_obj_t dst_owner,
    void *dst, size_t len, int fill, bool as_bytes) {
    mp_obj_base_t *self = MP_OBJ_TO_PTR(self_in);
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(self->type, protocol);
    mp_machine_spi_nb_t *nb = spi->nb_get(self);
    if (spi->nb_in_irq(self)) {
        mp_raise_OSError(MP_EBUSY);
    }
    machine_spi_nb_reap(self, spi, nb);
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    int error = nb->closed ? MP_EBADF : (nb->state == NB_FAULT ? MP_EIO : nb->rx_error);
    if (error) {
        nb->rx_error = 0;
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        mp_raise_OSError(error);
    }
    if (len == 0) {
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return as_bytes ? mp_const_empty_bytes : MP_OBJ_NEW_SMALL_INT(0);
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    mp_machine_spi_nb_xfer_t request = {
        .dst = dst,
        .len = len,
        .kind = NB_KIND_RX_KICK,
        .fill = fill,
    };
    error = spi->nb_validate(self, &request);
    if (error == MP_EAGAIN) {
        return mp_const_none;
    }
    if (error) {
        mp_raise_OSError(error);
    }
    atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    error = nb->closed ? MP_EBADF : (nb->state == NB_FAULT ? MP_EIO : nb->rx_error);
    if (error) {
        nb->rx_error = 0;
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        mp_raise_OSError(error);
    }
    if (nb->capture_ready && !nb->capture_busy) {
        nb->capture_busy = true;
        size_t n = MIN(len, nb->cap_len - nb->cap_pos);
        const uint8_t *src = nb->cap_data + nb->cap_pos;
        bool reuse_vstr = as_bytes && nb->capture_vstr && nb->cap_pos == 0 && n == nb->cap_len;
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        mp_obj_t result;
        nlr_buf_t nlr;
        if (nlr_push(&nlr) != 0) {
            atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
            nb->capture_busy = false;
            MICROPY_END_ATOMIC_SECTION(atomic_state);
            nlr_jump(nlr.ret_val);
        }
        if (reuse_vstr) {
            vstr_t vstr = { .alloc = n + 1, .len = n, .buf = (char *)src, .fixed_buf = false };
            result = mp_obj_new_bytes_from_vstr(&vstr);
        } else if (as_bytes) {
            result = mp_obj_new_bytes(src, n);
        } else {
            result = mp_obj_new_int_from_uint(n);
            if (src != dst) {
                memmove(dst, src, n);
            }
        }
        nlr_pop();
        atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
        nb->cap_pos += n;
        if (nb->cap_pos == nb->cap_len) {
            MP_STATE_VM(machine_spi_nb_root)[nb->index * 3 + 1] = NULL;
            nb->cap_data = NULL;
            nb->cap_len = nb->cap_pos = 0;
            nb->capture_ready = false;
            if (nb->state == NB_IDLE) {
                MP_STATE_VM(machine_spi_nb_self)[nb->index] = NULL;
            }
        }
        nb->capture_busy = false;
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return result;
    }
    bool busy = nb->capture_busy || nb->state != NB_IDLE;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    if (busy) {
        return mp_const_none;
    }
    if (as_bytes || !mp_machine_nb_owned(dst_owner, true)) {
        dst = m_new(uint8_t, len + (as_bytes ? 1 : 0));
        dst_owner = MP_OBJ_FROM_PTR(dst);
    }
    mp_machine_spi_nb_xfer_t xfer = {
        .src = dst,
        .dst = dst,
        .len = len,
        .kind = NB_KIND_RX_KICK,
        .fill = fill,
        .capture_vstr = as_bytes,
    };
    error = machine_spi_nb_start(self_in, &xfer, MP_OBJ_NULL, dst_owner);
    if (error && error != MP_EAGAIN) {
        mp_raise_OSError(error);
    }
    return mp_const_none;
}
#endif

/******************************************************************************/
// MicroPython bindings for generic machine.SPI

mp_obj_t mp_machine_spi_init(size_t n_args, const mp_obj_t *args, mp_map_t *kw_args) {
    mp_obj_base_t *s = (mp_obj_base_t *)MP_OBJ_TO_PTR(args[0]);
    mp_machine_spi_p_t *spi_p = (mp_machine_spi_p_t *)MP_OBJ_TYPE_GET_SLOT(s->type, protocol);
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    int error = mp_machine_spi_nb_reconfigure(s);
    if (error) {
        mp_raise_OSError(error);
    }
    #endif
    spi_p->init(s, n_args - 1, args + 1, kw_args);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(machine_spi_init_obj, 1, mp_machine_spi_init);

static mp_obj_t machine_spi_deinit(mp_obj_t self) {
    mp_obj_base_t *s = (mp_obj_base_t *)MP_OBJ_TO_PTR(self);
    mp_machine_spi_p_t *spi_p = (mp_machine_spi_p_t *)MP_OBJ_TYPE_GET_SLOT(s->type, protocol);
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    int error = machine_spi_nb_abort(s, false, true);
    if (error) {
        mp_raise_OSError(error);
    }
    #endif
    if (spi_p->deinit != NULL) {
        spi_p->deinit(s);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(machine_spi_deinit_obj, machine_spi_deinit);

static void mp_machine_spi_transfer(mp_obj_t self, size_t len, const void *src, void *dest) {
    mp_obj_base_t *s = (mp_obj_base_t *)MP_OBJ_TO_PTR(self);
    mp_machine_spi_p_t *spi_p = (mp_machine_spi_p_t *)MP_OBJ_TYPE_GET_SLOT(s->type, protocol);
    spi_p->transfer(s, len, src, dest);
}

static mp_obj_t mp_machine_spi_read(size_t n_args, const mp_obj_t *args) {
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    mp_machine_spi_nb_t *nb = machine_spi_nb_get(args[0]);
    if (nb != NULL && nb->mode_nb) {
        mp_int_t len = mp_obj_get_int(args[1]);
        if (len < 0) {
            mp_raise_ValueError(MP_ERROR_TEXT("negative read length"));
        }
        int fill = n_args == 3 ? mp_obj_get_int(args[2]) : 0;
        return machine_spi_nb_read(args[0], MP_OBJ_NULL, NULL, len, fill, true);
    }
    #endif
    vstr_t vstr;
    vstr_init_len(&vstr, mp_obj_get_int(args[1]));
    memset(vstr.buf, n_args == 3 ? mp_obj_get_int(args[2]) : 0, vstr.len);
    mp_machine_spi_transfer(args[0], vstr.len, vstr.buf, vstr.buf);
    return mp_obj_new_bytes_from_vstr(&vstr);
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(mp_machine_spi_read_obj, 2, 3, mp_machine_spi_read);

static mp_obj_t mp_machine_spi_readinto(size_t n_args, const mp_obj_t *args) {
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    mp_machine_spi_nb_t *nb = machine_spi_nb_get(args[0]);
    #endif
    mp_buffer_info_t bufinfo;
    mp_get_buffer_raise(args[1], &bufinfo, MP_BUFFER_WRITE);
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    if (nb != NULL && nb->mode_nb) {
        int fill = n_args == 3 ? mp_obj_get_int(args[2]) : 0;
        return machine_spi_nb_read(args[0], args[1], bufinfo.buf, bufinfo.len, fill, false);
    }
    #endif
    memset(bufinfo.buf, n_args == 3 ? mp_obj_get_int(args[2]) : 0, bufinfo.len);
    mp_machine_spi_transfer(args[0], bufinfo.len, bufinfo.buf, bufinfo.buf);
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(mp_machine_spi_readinto_obj, 2, 3, mp_machine_spi_readinto);

static mp_obj_t mp_machine_spi_write(mp_obj_t self, mp_obj_t wr_buf) {
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    mp_machine_spi_nb_t *nb = machine_spi_nb_get(self);
    #endif
    mp_buffer_info_t src;
    mp_get_buffer_raise(wr_buf, &src, MP_BUFFER_READ);
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    if (nb != NULL && nb->mode_nb) {
        return machine_spi_nb_write(self, wr_buf, &src, MP_OBJ_NULL, NULL);
    }
    #endif
    mp_machine_spi_transfer(self, src.len, (const uint8_t *)src.buf, NULL);
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_2(mp_machine_spi_write_obj, mp_machine_spi_write);

static mp_obj_t mp_machine_spi_write_readinto(mp_obj_t self, mp_obj_t wr_buf, mp_obj_t rd_buf) {
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    mp_machine_spi_nb_t *nb = machine_spi_nb_get(self);
    #endif
    mp_buffer_info_t src;
    mp_get_buffer_raise(wr_buf, &src, MP_BUFFER_READ);
    mp_buffer_info_t dest;
    mp_get_buffer_raise(rd_buf, &dest, MP_BUFFER_WRITE);
    if (src.len != dest.len) {
        mp_raise_ValueError(MP_ERROR_TEXT("buffers must be the same length"));
    }
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    if (nb != NULL && nb->mode_nb) {
        return machine_spi_nb_write(self, wr_buf, &src, rd_buf, &dest);
    }
    #endif
    mp_machine_spi_transfer(self, src.len, src.buf, dest.buf);
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_3(mp_machine_spi_write_readinto_obj, mp_machine_spi_write_readinto);

#if MICROPY_PY_MACHINE_SPI_NONBLOCKING
static mp_obj_t machine_spi_cancel_read(mp_obj_t self_in) {
    mp_machine_spi_nb_t *nb = machine_spi_nb_get(self_in);
    if (nb != NULL) {
        int error = machine_spi_nb_abort(MP_OBJ_TO_PTR(self_in), true, false);
        if (error) {
            mp_raise_OSError(error);
        }
    }
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_1(mp_machine_spi_cancel_read_obj, machine_spi_cancel_read);

mp_obj_t mp_machine_spi_close(mp_obj_t self_in) {
    mp_obj_base_t *self = MP_OBJ_TO_PTR(self_in);
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(self->type, protocol);
    if (spi->nb_get == NULL) {
        if (spi->deinit != NULL) {
            spi->deinit(self);
        }
    } else {
        int error;
        if (mp_machine_spi_stream_ioctl(self_in, MP_STREAM_CLOSE, 0, &error) == MP_STREAM_ERROR) {
            mp_raise_OSError(error);
        }
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(machine_spi_close_obj, mp_machine_spi_close);

static mp_uint_t machine_spi_irq_trigger(mp_obj_t self_in, mp_uint_t trigger) {
    return mp_machine_nb_irq_trigger((mp_machine_nb_common_t *)machine_spi_nb_get(self_in), trigger);
}

static mp_uint_t machine_spi_irq_info(mp_obj_t self_in, mp_uint_t info) {
    return mp_machine_nb_irq_info((mp_machine_nb_common_t *)machine_spi_nb_get(self_in), info);
}

static const mp_irq_methods_t machine_spi_irq_methods = {
    .trigger = machine_spi_irq_trigger,
    .info = machine_spi_irq_info,
};

static mp_obj_t machine_spi_irq(size_t n_args, const mp_obj_t *args, mp_map_t *kw_args) {
    static const mp_arg_t allowed_args[] = {
        { MP_QSTR_handler, MP_ARG_OBJ, {.u_rom_obj = MP_ROM_NONE} },
        { MP_QSTR_trigger, MP_ARG_INT, {.u_int = 1} },
        { MP_QSTR_hard, MP_ARG_BOOL, {.u_bool = false} },
    };
    mp_obj_base_t *self = MP_OBJ_TO_PTR(args[0]);
    const mp_machine_spi_p_t *spi = MP_OBJ_TYPE_GET_SLOT(self->type, protocol);
    mp_machine_spi_nb_t *nb = machine_spi_nb_get(args[0]);
    if (nb == NULL) {
        mp_raise_OSError(MP_EOPNOTSUPP);
    }
    bool configure = n_args > 1 || kw_args->used != 0;
    mp_arg_val_t parsed[MP_ARRAY_SIZE(allowed_args)];
    if (configure) {
        mp_arg_parse_all(n_args - 1, args + 1, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, parsed);
        if (parsed[2].u_bool || (parsed[1].u_int & ~1)) {
            mp_raise_ValueError(MP_ERROR_TEXT("invalid IRQ configuration"));
        }
    }
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (nb->closed || nb->irq_busy) {
        int error = nb->closed ? MP_EBADF : MP_EBUSY;
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        mp_raise_OSError(error);
    }
    nb->irq_busy = true;
    size_t index = spi->nb_index(self);
    mp_irq_obj_t *irq = MP_STATE_VM(machine_spi_irq)[index];
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    nlr_buf_t nlr;
    if (nlr_push(&nlr) != 0) {
        atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
        nb->irq_busy = false;
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        nlr_jump(nlr.ret_val);
    }
    if (irq == NULL) {
        irq = mp_irq_new(&machine_spi_irq_methods, args[0]);
    }
    atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (configure) {
        irq->handler = parsed[0].u_obj;
        MP_STATE_VM(machine_spi_irq)[index] = parsed[0].u_obj == mp_const_none ? NULL : irq;
        nb->irq_trigger = parsed[1].u_int;
        nb->irq_pending = false;
    }
    nb->irq_busy = false;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    nlr_pop();
    return MP_OBJ_FROM_PTR(irq);
}
MP_DEFINE_CONST_FUN_OBJ_KW(mp_machine_spi_irq_obj, 1, machine_spi_irq);
#endif

static const mp_rom_map_elem_t machine_spi_locals_dict_table[] = {
    { MP_ROM_QSTR(MP_QSTR_init), MP_ROM_PTR(&machine_spi_init_obj) },
    { MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&machine_spi_deinit_obj) },
    { MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR(&mp_machine_spi_read_obj) },
    { MP_ROM_QSTR(MP_QSTR_readinto), MP_ROM_PTR(&mp_machine_spi_readinto_obj) },
    { MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR(&mp_machine_spi_write_obj) },
    { MP_ROM_QSTR(MP_QSTR_write_readinto), MP_ROM_PTR(&mp_machine_spi_write_readinto_obj) },
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    { MP_ROM_QSTR(MP_QSTR_setblocking), MP_ROM_PTR(&mp_machine_nb_setblocking_obj) },
    { MP_ROM_QSTR(MP_QSTR_flush), MP_ROM_PTR(&mp_machine_nb_flush_obj) },
    { MP_ROM_QSTR(MP_QSTR_cancel_read), MP_ROM_PTR(&mp_machine_spi_cancel_read_obj) },
    { MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&machine_spi_close_obj) },
    { MP_ROM_QSTR(MP_QSTR_irq), MP_ROM_PTR(&mp_machine_spi_irq_obj) },
    { MP_ROM_QSTR(MP_QSTR_IRQ_DONE), MP_ROM_INT(1) },
    #endif

    { MP_ROM_QSTR(MP_QSTR_MSB), MP_ROM_INT(MICROPY_PY_MACHINE_SPI_MSB) },
    { MP_ROM_QSTR(MP_QSTR_LSB), MP_ROM_INT(MICROPY_PY_MACHINE_SPI_LSB) },
};
MP_DEFINE_CONST_DICT(mp_machine_spi_locals_dict, machine_spi_locals_dict_table);

#endif // MICROPY_PY_MACHINE_SPI || MICROPY_PY_MACHINE_SOFTSPI

/******************************************************************************/
// Implementation of soft SPI

#if MICROPY_PY_MACHINE_SOFTSPI

static uint32_t baudrate_from_delay_half(uint32_t delay_half) {
    #ifdef MICROPY_HW_SOFTSPI_MIN_DELAY
    if (delay_half == MICROPY_HW_SOFTSPI_MIN_DELAY) {
        return MICROPY_HW_SOFTSPI_MAX_BAUDRATE;
    } else
    #endif
    {
        return 500000 / delay_half;
    }
}

static uint32_t baudrate_to_delay_half(uint32_t baudrate) {
    #ifdef MICROPY_HW_SOFTSPI_MIN_DELAY
    if (baudrate >= MICROPY_HW_SOFTSPI_MAX_BAUDRATE) {
        return MICROPY_HW_SOFTSPI_MIN_DELAY;
    } else
    #endif
    {
        uint32_t delay_half = 500000 / baudrate;
        // round delay_half up so that: actual_baudrate <= requested_baudrate
        if (500000 % baudrate != 0) {
            delay_half += 1;
        }
        return delay_half;
    }
}

static void mp_machine_soft_spi_print(const mp_print_t *print, mp_obj_t self_in, mp_print_kind_t kind) {
    mp_machine_soft_spi_obj_t *self = MP_OBJ_TO_PTR(self_in);
    mp_printf(print, "SoftSPI(baudrate=%u, polarity=%u, phase=%u, firstbit=%u,"
        " sck=" MP_HAL_PIN_FMT ", mosi=" MP_HAL_PIN_FMT ", miso=" MP_HAL_PIN_FMT ")",
        baudrate_from_delay_half(self->spi.delay_half), self->spi.polarity, self->spi.phase, self->spi.firstbit,
        mp_hal_pin_name(self->spi.sck), mp_hal_pin_name(self->spi.mosi), mp_hal_pin_name(self->spi.miso));
}

static mp_obj_t mp_machine_soft_spi_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *all_args) {
    enum { ARG_baudrate, ARG_polarity, ARG_phase, ARG_bits, ARG_firstbit, ARG_sck, ARG_mosi, ARG_miso };
    static const mp_arg_t allowed_args[] = {
        { MP_QSTR_baudrate, MP_ARG_INT, {.u_int = 500000} },
        { MP_QSTR_polarity, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 0} },
        { MP_QSTR_phase,    MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 0} },
        { MP_QSTR_bits,     MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 8} },
        { MP_QSTR_firstbit, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = MICROPY_PY_MACHINE_SPI_MSB} },
        { MP_QSTR_sck,      MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_mosi,     MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_miso,     MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
    };
    mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

    // create new object
    mp_machine_soft_spi_obj_t *self = mp_obj_malloc(mp_machine_soft_spi_obj_t, &mp_machine_soft_spi_type);

    // set parameters
    self->spi.delay_half = baudrate_to_delay_half(args[ARG_baudrate].u_int);
    self->spi.polarity = args[ARG_polarity].u_int;
    self->spi.phase = args[ARG_phase].u_int;
    if (args[ARG_bits].u_int != 8) {
        mp_raise_ValueError(MP_ERROR_TEXT("bits must be 8"));
    }
    self->spi.firstbit = args[ARG_firstbit].u_int;
    if (args[ARG_sck].u_obj == MP_OBJ_NULL
        || args[ARG_mosi].u_obj == MP_OBJ_NULL
        || args[ARG_miso].u_obj == MP_OBJ_NULL) {
        mp_raise_ValueError(MP_ERROR_TEXT("must specify all of sck/mosi/miso"));
    }
    self->spi.sck = mp_hal_get_pin_obj(args[ARG_sck].u_obj);
    self->spi.mosi = mp_hal_get_pin_obj(args[ARG_mosi].u_obj);
    self->spi.miso = mp_hal_get_pin_obj(args[ARG_miso].u_obj);

    // configure bus
    mp_soft_spi_ioctl(&self->spi, MP_SPI_IOCTL_INIT);

    return MP_OBJ_FROM_PTR(self);
}

static void mp_machine_soft_spi_init(mp_obj_base_t *self_in, size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args) {
    mp_machine_soft_spi_obj_t *self = (mp_machine_soft_spi_obj_t *)self_in;

    enum { ARG_baudrate, ARG_polarity, ARG_phase, ARG_firstbit, ARG_sck, ARG_mosi, ARG_miso };
    static const mp_arg_t allowed_args[] = {
        { MP_QSTR_baudrate, MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_polarity, MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_phase, MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_firstbit, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_sck, MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_mosi, MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_miso, MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
    };
    mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

    if (args[ARG_baudrate].u_int != -1) {
        self->spi.delay_half = baudrate_to_delay_half(args[ARG_baudrate].u_int);
    }
    if (args[ARG_polarity].u_int != -1) {
        self->spi.polarity = args[ARG_polarity].u_int;
    }
    if (args[ARG_phase].u_int != -1) {
        self->spi.phase = args[ARG_phase].u_int;
    }
    if (args[ARG_firstbit].u_int != -1) {
        self->spi.firstbit = args[ARG_firstbit].u_int;
    }
    if (args[ARG_sck].u_obj != MP_OBJ_NULL) {
        self->spi.sck = mp_hal_get_pin_obj(args[ARG_sck].u_obj);
    }
    if (args[ARG_mosi].u_obj != MP_OBJ_NULL) {
        self->spi.mosi = mp_hal_get_pin_obj(args[ARG_mosi].u_obj);
    }
    if (args[ARG_miso].u_obj != MP_OBJ_NULL) {
        self->spi.miso = mp_hal_get_pin_obj(args[ARG_miso].u_obj);
    }

    // configure bus
    mp_soft_spi_ioctl(&self->spi, MP_SPI_IOCTL_INIT);
}

static void mp_machine_soft_spi_transfer(mp_obj_base_t *self_in, size_t len, const uint8_t *src, uint8_t *dest) {
    mp_machine_soft_spi_obj_t *self = (mp_machine_soft_spi_obj_t *)self_in;
    mp_soft_spi_transfer(&self->spi, len, src, dest);
}

const mp_machine_spi_p_t mp_machine_soft_spi_p = {
    .init = mp_machine_soft_spi_init,
    .deinit = NULL,
    .transfer = mp_machine_soft_spi_transfer,
};

MP_DEFINE_CONST_OBJ_TYPE(
    mp_machine_soft_spi_type,
    MP_QSTR_SoftSPI,
    MP_TYPE_FLAG_NONE,
    make_new, mp_machine_soft_spi_make_new,
    print, mp_machine_soft_spi_print,
    protocol, &mp_machine_soft_spi_p,
    locals_dict, &mp_machine_spi_locals_dict
    );

#endif // MICROPY_PY_MACHINE_SOFTSPI
