/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2026 Andrew Leech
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

// Simulated SPI devices for testing the generic non-blocking SPI code in
// extmod/machine_spi.c on the unix coverage build. They are exposed by the
// built-in "spi_loop" module and do not drive any hardware.

#include "py/runtime.h"

#if MICROPY_PY_MACHINE_SPI_NONBLOCKING

#include <string.h>

#include "py/mphal.h"
#include "extmod/modmachine.h"

#if !MICROPY_ENABLE_FINALISER
#error "The simulated SPI device requires finalisers"
#endif

// The simulated device holds one fixed-size loopback register.
#define SPI_LOOP_BUF_SIZE (64)

typedef struct _spi_loop_obj_t {
    mp_obj_base_t base;
    mp_machine_spi_nb_t nb;
    mp_machine_spi_nb_xfer_t xfer;
    size_t slot;
    uint32_t xfer_count;
    size_t loop_len;
    uint8_t loop_buf[SPI_LOOP_BUF_SIZE];
} spi_loop_obj_t;

static bool spi_loop_slots[MICROPY_HW_MAX_SPI];

static size_t spi_loop_reserve_slot(void) {
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    for (size_t i = 0; i < MICROPY_HW_MAX_SPI; ++i) {
        if (!spi_loop_slots[i]) {
            spi_loop_slots[i] = true;
            MICROPY_END_ATOMIC_SECTION(atomic_state);
            return i;
        }
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    mp_raise_OSError(MP_EBUSY);
}

static void spi_loop_release_slot(spi_loop_obj_t *self) {
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (self->slot != SIZE_MAX) {
        spi_loop_slots[self->slot] = false;
        self->slot = SIZE_MAX;
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
}

static const mp_obj_type_t spi_loop_type;

static mp_obj_t spi_loop_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *all_args) {
    (void)all_args;
    mp_arg_check_num(n_args, n_kw, 0, 0, false);
    spi_loop_obj_t *self;
    if (type == &spi_loop_type) {
        self = mp_obj_malloc_with_finaliser(spi_loop_obj_t, type);
    } else {
        self = mp_obj_malloc(spi_loop_obj_t, type);
    }
    memset(&self->nb, 0, sizeof(*self) - offsetof(spi_loop_obj_t, nb));
    self->slot = SIZE_MAX;
    if (type == &spi_loop_type) {
        self->slot = spi_loop_reserve_slot();
    }
    return MP_OBJ_FROM_PTR(self);
}

static void spi_loop_init(mp_obj_base_t *self_in, size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args) {
    (void)self_in;
    (void)pos_args;
    mp_arg_check_num(n_args, kw_args->used, 0, 0, false);
}

static void spi_loop_transfer(mp_obj_base_t *self_in, size_t len, const uint8_t *src, uint8_t *dst) {
    spi_loop_obj_t *self = (spi_loop_obj_t *)self_in;
    if (len > SPI_LOOP_BUF_SIZE) {
        mp_raise_ValueError(MP_ERROR_TEXT("buffer too large"));
    }
    if (src != NULL && src != dst) {
        memcpy(self->loop_buf, src, len);
        self->loop_len = len;
    }
    if (dst != NULL) {
        memcpy(dst, self->loop_buf, len);
    }
    self->xfer_count++;
}

static mp_machine_spi_nb_t *spi_loop_nb_get(mp_obj_base_t *self) {
    return &((spi_loop_obj_t *)self)->nb;
}

static size_t spi_loop_nb_index(mp_obj_base_t *self) {
    return ((spi_loop_obj_t *)self)->slot;
}

static void spi_loop_nb_prepare(mp_obj_base_t *self, const mp_machine_spi_nb_xfer_t *xfer) {
    (void)self;
    (void)xfer;
}

static int spi_loop_nb_claim(mp_obj_base_t *self, const mp_machine_spi_nb_xfer_t *xfer) {
    (void)self;
    return xfer->len > SPI_LOOP_BUF_SIZE ? MP_EINVAL : 0;
}

static int spi_loop_nb_validate(mp_obj_base_t *self, const mp_machine_spi_nb_xfer_t *xfer) {
    spi_loop_obj_t *loop = (spi_loop_obj_t *)self;
    if (xfer->kind == NB_KIND_RX_KICK && loop->nb.capture_ready) {
        return 0;
    }
    return spi_loop_nb_claim(self, xfer);
}

static int spi_loop_nb_start(mp_obj_base_t *self_in, const mp_machine_spi_nb_xfer_t *xfer) {
    spi_loop_obj_t *self = (spi_loop_obj_t *)self_in;
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (self->nb.abort_requested) {
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return MP_ECANCELED;
    }
    self->xfer = *xfer;
    self->xfer_count++;
    self->nb.deadline_ms = mp_hal_ticks_ms() + 60000;
    self->nb.state = NB_ACTIVE;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    return 0;
}

static int spi_loop_nb_abort(mp_obj_base_t *self) {
    memset(&((spi_loop_obj_t *)self)->xfer, 0, sizeof(mp_machine_spi_nb_xfer_t));
    return 0;
}

static int spi_loop_nb_finish(mp_obj_base_t *self) {
    memset(&((spi_loop_obj_t *)self)->xfer, 0, sizeof(mp_machine_spi_nb_xfer_t));
    return 0;
}

static int spi_loop_nb_quiesce(mp_obj_base_t *self, uint32_t timeout_ms) {
    (void)timeout_ms;
    int error = mp_machine_spi_nb_service(self);
    return error == MP_EAGAIN ? MP_EBUSY : error;
}

static int spi_loop_nb_poll(mp_obj_base_t *self) {
    (void)self;
    return 0;
}

static bool spi_loop_nb_in_irq(mp_obj_base_t *self) {
    (void)self;
    return false;
}

static bool spi_loop_nb_irqs_disabled(mp_obj_base_t *self) {
    (void)self;
    return false;
}

// Simulates the hardware completing the transfer in flight.
static mp_obj_t spi_loop_complete(mp_obj_t self_in) {
    spi_loop_obj_t *self = MP_OBJ_TO_PTR(self_in);
    if (self->nb.closed) {
        mp_raise_OSError(MP_EBADF);
    }
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (self->nb.state == NB_ACTIVE) {
        const mp_machine_spi_nb_xfer_t *xfer = &self->xfer;
        if (xfer->kind != NB_KIND_RX_KICK) {
            memcpy(self->loop_buf, xfer->src, xfer->len);
            self->loop_len = xfer->len;
        }
        if (xfer->dst != NULL) {
            memcpy(xfer->dst, self->loop_buf, xfer->len);
        }
        mp_machine_spi_nb_hardware_done(&self->nb, 0);
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(spi_loop_complete_obj, spi_loop_complete);

// Number of transfers started on the device.
static mp_obj_t spi_loop_xfer_count(mp_obj_t self_in) {
    spi_loop_obj_t *self = MP_OBJ_TO_PTR(self_in);
    return mp_obj_new_int_from_uint(self->xfer_count);
}
static MP_DEFINE_CONST_FUN_OBJ_1(spi_loop_xfer_count_obj, spi_loop_xfer_count);

static mp_obj_t spi_loop_close(mp_obj_t self_in) {
    spi_loop_obj_t *self = MP_OBJ_TO_PTR(self_in);
    if (self->slot != SIZE_MAX) {
        mp_machine_spi_close(self_in);
        spi_loop_release_slot(self);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(spi_loop_close_obj, spi_loop_close);

static mp_obj_t spi_loop_finalise(mp_obj_t self_in) {
    spi_loop_obj_t *self = MP_OBJ_TO_PTR(self_in);
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (self->slot != SIZE_MAX) {
        size_t index = self->slot;
        MP_STATE_VM(machine_spi_nb_root)[index * 3] = NULL;
        MP_STATE_VM(machine_spi_nb_root)[index * 3 + 1] = NULL;
        MP_STATE_VM(machine_spi_nb_root)[index * 3 + 2] = NULL;
        MP_STATE_VM(machine_spi_nb_self)[index] = NULL;
        MP_STATE_VM(machine_spi_irq)[index] = NULL;
        spi_loop_slots[index] = false;
        self->slot = SIZE_MAX;
    }
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(spi_loop_finalise_obj, spi_loop_finalise);

static mp_obj_t spi_loop_init_method(size_t n_args, const mp_obj_t *args, mp_map_t *kw_args) {
    mp_arg_check_num(n_args - 1, kw_args->used, 0, 0, false);
    spi_loop_obj_t *self = MP_OBJ_TO_PTR(args[0]);
    if (self->slot == SIZE_MAX) {
        self->slot = spi_loop_reserve_slot();
        memset(&self->nb, 0, sizeof(self->nb));
    }
    return mp_machine_spi_init(n_args, args, kw_args);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(spi_loop_init_obj, 1, spi_loop_init_method);

static const mp_machine_spi_p_t spi_loop_p = {
    .stream = {
        .read = mp_machine_spi_stream_read,
        .write = mp_machine_spi_stream_write,
        .ioctl = mp_machine_spi_stream_ioctl,
    },
    .init = spi_loop_init,
    .transfer = spi_loop_transfer,
    .nb_get = spi_loop_nb_get,
    .nb_index = spi_loop_nb_index,
    .nb_validate = spi_loop_nb_validate,
    .nb_prepare = spi_loop_nb_prepare,
    .nb_claim = spi_loop_nb_claim,
    .nb_start = spi_loop_nb_start,
    .nb_abort = spi_loop_nb_abort,
    .nb_finish = spi_loop_nb_finish,
    .nb_quiesce = spi_loop_nb_quiesce,
    .nb_poll = spi_loop_nb_poll,
    .nb_in_irq = spi_loop_nb_in_irq,
    .nb_irqs_disabled = spi_loop_nb_irqs_disabled,
    .nb_managed_lifetime = true,
};

static const mp_rom_map_elem_t spi_loop_locals_dict_table[] = {
    { MP_ROM_QSTR(MP_QSTR_init), MP_ROM_PTR(&spi_loop_init_obj) },
    { MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&spi_loop_close_obj) },
    { MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&spi_loop_close_obj) },
    { MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&spi_loop_finalise_obj) },
    { MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR(&mp_machine_spi_read_obj) },
    { MP_ROM_QSTR(MP_QSTR_readinto), MP_ROM_PTR(&mp_machine_spi_readinto_obj) },
    { MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR(&mp_machine_spi_write_obj) },
    { MP_ROM_QSTR(MP_QSTR_write_readinto), MP_ROM_PTR(&mp_machine_spi_write_readinto_obj) },
    { MP_ROM_QSTR(MP_QSTR_ioctl), MP_ROM_PTR(&mp_stream_ioctl_obj) },
    { MP_ROM_QSTR(MP_QSTR_setblocking), MP_ROM_PTR(&mp_machine_nb_setblocking_obj) },
    { MP_ROM_QSTR(MP_QSTR_flush), MP_ROM_PTR(&mp_machine_nb_flush_obj) },
    { MP_ROM_QSTR(MP_QSTR_cancel_read), MP_ROM_PTR(&mp_machine_spi_cancel_read_obj) },
    { MP_ROM_QSTR(MP_QSTR_irq), MP_ROM_PTR(&mp_machine_spi_irq_obj) },
    { MP_ROM_QSTR(MP_QSTR_IRQ_DONE), MP_ROM_INT(1) },
    { MP_ROM_QSTR(MP_QSTR__complete), MP_ROM_PTR(&spi_loop_complete_obj) },
    { MP_ROM_QSTR(MP_QSTR_xfer_count), MP_ROM_PTR(&spi_loop_xfer_count_obj) },
};
static MP_DEFINE_CONST_DICT(spi_loop_locals_dict, spi_loop_locals_dict_table);

static MP_DEFINE_CONST_OBJ_TYPE(
    spi_loop_type,
    MP_QSTR_SPILoop,
    MP_TYPE_FLAG_NONE,
    make_new, spi_loop_make_new,
    protocol, &spi_loop_p,
    locals_dict, &spi_loop_locals_dict
    );

// An SPI type that does not implement the stream protocol: its protocol
// table has a zeroed .stream, as every SPI type without non-blocking support
// has. Used to check that mp_get_stream_raise() rejects it cleanly, for
// example in select.poll().register().
static const mp_machine_spi_p_t spi_no_stream_p = {
    .init = spi_loop_init,
    .transfer = spi_loop_transfer,
};

static MP_DEFINE_CONST_OBJ_TYPE(
    spi_no_stream_type,
    MP_QSTR_SPINoStream,
    MP_TYPE_FLAG_NONE,
    make_new, spi_loop_make_new,
    protocol, &spi_no_stream_p
    );

static const mp_rom_map_elem_t spi_loop_module_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_spi_loop) },
    { MP_ROM_QSTR(MP_QSTR_SPILoop), MP_ROM_PTR(&spi_loop_type) },
    { MP_ROM_QSTR(MP_QSTR_SPINoStream), MP_ROM_PTR(&spi_no_stream_type) },
};
static MP_DEFINE_CONST_DICT(spi_loop_module_globals, spi_loop_module_globals_table);

const mp_obj_module_t spi_loop_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *)&spi_loop_module_globals,
};

MP_REGISTER_MODULE(MP_QSTR_spi_loop, spi_loop_module);

#endif // MICROPY_PY_MACHINE_SPI_NONBLOCKING
