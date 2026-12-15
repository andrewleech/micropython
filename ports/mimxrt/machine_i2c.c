/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2020-2021 Damien P. George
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
#include "py/mphal.h"
#include "py/mperrno.h"
#include "extmod/modmachine.h"
#include CLOCK_CONFIG_H
#include "pin.h"

#include "fsl_iomuxc.h"
#include "fsl_lpi2c.h"
#include "machine_i2c.h"

typedef struct _machine_i2c_obj_t {
    mp_obj_base_t base;
    LPI2C_Type *i2c_inst;
    uint8_t i2c_id;
    uint8_t i2c_hw_id;
    bool transfer_busy;
    status_t transfer_status;
    lpi2c_master_config_t *master_config;
} machine_i2c_obj_t;

typedef struct _iomux_table_t {
    uint32_t muxRegister;
    uint32_t muxMode;
    uint32_t inputRegister;
    uint32_t inputDaisy;
    uint32_t configRegister;
} iomux_table_t;

const uint8_t i2c_index_table[] = MICROPY_HW_I2C_INDEX;
LPI2C_Type *i2c_base_ptr_table[] = LPI2C_BASE_PTRS;
const uint8_t micropy_hw_i2c_num = MICROPY_HW_I2C_NUM;
static const iomux_table_t iomux_table[] = { IOMUX_TABLE_I2C };

#if MICROPY_PY_MACHINE_I2C_NONBLOCKING
// State per LPI2C peripheral, indexed by logical I2C id, shared by all I2C objects of that id.
typedef struct _machine_i2c_nb_state_t {
    mp_machine_i2c_nb_t nb;
    lpi2c_master_handle_t handle;
    bool initialised;
    volatile bool stop_pending; // an error left a STOP queued; see machine_i2c_wait_stop()
} machine_i2c_nb_state_t;

MP_STATIC_ASSERT(sizeof(i2c_index_table) <= MICROPY_HW_MAX_I2C);
static machine_i2c_nb_state_t machine_i2c_nb_state[MICROPY_HW_I2C_NUM];
#endif

#define SCL (iomux_table[index])
#define SDA (iomux_table[index + 1])

bool lpi2c_set_iomux(int8_t hw_i2c, uint8_t drive) {
    int index = (hw_i2c - 1) * 2;
    uint16_t pad_config = pin_generate_config(PIN_PULL_UP_100K, PIN_MODE_OPEN_DRAIN, drive, SCL.configRegister);

    if (SCL.muxRegister != 0) {
        IOMUXC_SetPinMux(SCL.muxRegister, SCL.muxMode, SCL.inputRegister, SCL.inputDaisy, SCL.configRegister, 1U);
        IOMUXC_SetPinConfig(SCL.muxRegister, SCL.muxMode, SCL.inputRegister, SCL.inputDaisy, SCL.configRegister, pad_config);

        IOMUXC_SetPinMux(SDA.muxRegister, SDA.muxMode, SDA.inputRegister, SDA.inputDaisy, SDA.configRegister, 1U);
        IOMUXC_SetPinConfig(SDA.muxRegister, SDA.muxMode, SDA.inputRegister, SDA.inputDaisy, SDA.configRegister, pad_config);
        return true;
    } else {
        return false;
    }
}

static void machine_i2c_print(const mp_print_t *print, mp_obj_t self_in, mp_print_kind_t kind) {
    machine_i2c_obj_t *self = MP_OBJ_TO_PTR(self_in);
    mp_printf(print, "I2C(%u, freq=%u, timeout=%u)",
        self->i2c_id, self->master_config->baudRate_Hz,
        self->master_config->pinLowTimeout_ns / 1000);
}

mp_obj_t machine_i2c_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *all_args) {
    enum { ARG_id, ARG_freq, ARG_drive, ARG_timeout};
    static const mp_arg_t allowed_args[] = {
        { MP_QSTR_id, MP_ARG_INT, {.u_int = DEFAULT_I2C_ID} },
        { MP_QSTR_freq, MP_ARG_INT, {.u_int = DEFAULT_I2C_FREQ} },
        { MP_QSTR_drive, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = DEFAULT_I2C_DRIVE} },
        { MP_QSTR_timeout, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = DEFAULT_I2C_TIMEOUT} },
    };

    // Parse args.
    mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

    // Get I2C bus.
    int i2c_id = args[ARG_id].u_int;
    if (i2c_id < 0 || i2c_id >= MICROPY_HW_I2C_NUM || i2c_index_table[i2c_id] == 0) {
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("I2C(%d) doesn't exist"), i2c_id);
    }

    // Get I2C Object.
    machine_i2c_obj_t *self = mp_obj_malloc(machine_i2c_obj_t, &machine_i2c_type);
    self->i2c_id = i2c_id;
    self->i2c_hw_id = i2c_index_table[i2c_id];  // the hw i2c number 1..n
    self->i2c_inst = i2c_base_ptr_table[self->i2c_hw_id];

    #if MICROPY_PY_MACHINE_I2C_NONBLOCKING
    machine_i2c_nb_state[i2c_id].nb.index = i2c_id;
    mp_machine_i2c_nb_reconfigure(&self->base);
    #endif

    uint8_t drive = args[ARG_drive].u_int;
    if (drive < 1 || drive > 7) {
        drive = DEFAULT_I2C_DRIVE;
    }

    // Initialise the I2C peripheral if any arguments given, or it was not initialised previously.
    lpi2c_set_iomux(self->i2c_hw_id, drive);
    self->master_config = m_new_obj(lpi2c_master_config_t);
    LPI2C_MasterGetDefaultConfig(self->master_config);
    // Initialise the I2C peripheral.
    self->master_config->baudRate_Hz = args[ARG_freq].u_int;
    if (args[ARG_timeout].u_int >= 0) {
        self->master_config->pinLowTimeout_ns = args[ARG_timeout].u_int * 1000; // to be set as ns
    }
    LPI2C_MasterInit(self->i2c_inst, self->master_config, BOARD_BOOTCLOCKRUN_LPI2C_CLK_ROOT);
    #if MICROPY_PY_MACHINE_I2C_NONBLOCKING
    machine_i2c_nb_state[i2c_id].initialised = true;
    #endif

    return MP_OBJ_FROM_PTR(self);
}

static void lpi2c_master_callback(LPI2C_Type *base, lpi2c_master_handle_t *handle, status_t status, void *self_in) {
    machine_i2c_obj_t *self = (machine_i2c_obj_t *)self_in;

    self->transfer_busy = false;
    self->transfer_status = status;
}

// Fill in a single-buffer transfer. A 10-bit address sends its low byte as a subaddress.
static void lpi2c_xfer_init(lpi2c_master_transfer_t *xfer, uint16_t addr, uint8_t *buf, size_t len, unsigned int flags) {
    memset(xfer, 0, sizeof(*xfer));
    if (addr < 0x80) {  // 7 or 10 bit address?
        xfer->slaveAddress = addr;
    } else {
        xfer->slaveAddress = 0x78 | ((addr >> 8) & 0x03);
        xfer->subaddress = addr & 0xff;
        xfer->subaddressSize = 1;
    }
    xfer->direction = (flags & MP_MACHINE_I2C_FLAG_READ) ? kLPI2C_Read : kLPI2C_Write;
    xfer->data = buf;
    xfer->dataSize = len;
    xfer->flags = (flags & MP_MACHINE_I2C_FLAG_STOP) ? kLPI2C_TransferDefaultFlag : kLPI2C_TransferNoStopFlag;
}

// Maps a failed SDK status to -errno.
static int lpi2c_errno(status_t status) {
    return status == kStatus_LPI2C_Nak ? -MP_ENODEV : -MP_EIO;
}

#if MICROPY_PY_MACHINE_I2C_NONBLOCKING
// After a failed non-blocking transfer the SDK queues a STOP and the completion callback
// returns at once, so the master can still be busy. Wait for the STOP here, in thread
// context, before the next transfer. A STOP follows at most one byte, so 16 bit times at
// the configured baud rate is a safe limit.
static void machine_i2c_wait_stop(machine_i2c_obj_t *self, machine_i2c_nb_state_t *st) {
    if (!st->stop_pending) {
        return;
    }
    st->stop_pending = false;
    mp_uint_t start = mp_hal_ticks_us();
    mp_uint_t limit = 16000000 / self->master_config->baudRate_Hz;
    for (;;) {
        uint32_t flags = LPI2C_MasterGetStatusFlags(self->i2c_inst);
        if ((flags & kLPI2C_MasterStopDetectFlag) || !(flags & kLPI2C_MasterBusyFlag)
            || mp_hal_ticks_us() - start > limit) {
            break;
        }
    }
}
#endif

static int machine_i2c_transfer_single(mp_obj_base_t *self_in, uint16_t addr, size_t len, uint8_t *buf, unsigned int flags) {
    machine_i2c_obj_t *self = (machine_i2c_obj_t *)self_in;
    #if MICROPY_PY_MACHINE_I2C_NONBLOCKING
    machine_i2c_nb_state_t *st = &machine_i2c_nb_state[self->i2c_id];
    if (!st->initialised) {
        return -MP_EIO;
    }
    machine_i2c_wait_stop(self, st);
    #endif
    status_t ret;
    lpi2c_master_handle_t g_master_handle;
    lpi2c_master_transfer_t masterXfer;
    LPI2C_MasterTransferCreateHandle(self->i2c_inst, &g_master_handle, lpi2c_master_callback, self);
    lpi2c_xfer_init(&masterXfer, addr, buf, len, flags);
    self->transfer_busy = true;

    // Send master data to slave in non-blocking mode
    ret = LPI2C_MasterTransferNonBlocking(self->i2c_inst, &g_master_handle, &masterXfer);
    if (ret != kStatus_Success) {
        return -MP_EIO;
    }
    //  Wait for the transfer to complete
    while (self->transfer_busy) {
        mp_event_wait_ms(1);
    }

    // Transfer will not send a stop in case of errors like NAK. So it's done here.
    if (flags & MP_MACHINE_I2C_FLAG_STOP && self->transfer_status != kStatus_Success) {
        LPI2C_MasterStop(self->i2c_inst);
    }

    return self->transfer_status == kStatus_Success ? (int)len : lpi2c_errno(self->transfer_status);
}

#if MICROPY_PY_MACHINE_I2C_NONBLOCKING

static mp_machine_i2c_nb_t *machine_i2c_nb_get(mp_obj_base_t *self_in) {
    machine_i2c_obj_t *self = (machine_i2c_obj_t *)self_in;
    return &machine_i2c_nb_state[self->i2c_id].nb;
}

// Runs in the LPI2C ISR. On error the SDK has already called LPI2C_MasterTransferAbort(),
// which queues a STOP if the master is still busy; the next transfer waits for it.
static void lpi2c_master_nb_callback(LPI2C_Type *base, lpi2c_master_handle_t *handle, status_t status, void *user_data) {
    machine_i2c_nb_state_t *st = user_data;
    int err = 0;
    if (status != kStatus_Success) {
        err = lpi2c_errno(status);
        st->stop_pending = true;
    }
    mp_machine_i2c_nb_done(&st->nb, err);
}

static int machine_i2c_nb_start(mp_obj_base_t *self_in, uint16_t addr, size_t n, mp_machine_i2c_buf_t *bufs, unsigned int flags) {
    machine_i2c_obj_t *self = (machine_i2c_obj_t *)self_in;
    machine_i2c_nb_state_t *st = &machine_i2c_nb_state[self->i2c_id];
    lpi2c_master_transfer_t masterXfer;

    if (!st->initialised) {
        return -MP_EIO;
    }

    mp_machine_i2c_buf_t *data = &bufs[n - 1];
    // The SDK keeps the remaining byte count in 16 bits.
    if (data->len > 0xffff) {
        return -MP_EINVAL;
    }

    lpi2c_xfer_init(&masterXfer, addr, data->buf, data->len, flags);
    if (n == 2) {
        // Memory address write (1 to 4 bytes), repeated START, read. The 10-bit address
        // low byte uses the same SDK subaddress field, so it cannot be combined.
        if (addr >= 0x80) {
            return -MP_EINVAL;
        }
        uint32_t subaddr = 0;
        for (size_t i = 0; i < bufs[0].len; ++i) {
            subaddr = (subaddr << 8) | bufs[0].buf[i];
        }
        masterXfer.subaddress = subaddr;
        masterXfer.subaddressSize = bufs[0].len;
    }

    machine_i2c_wait_stop(self, st);
    // Re-create the handle every time: a blocking transfer re-points the SDK's per-instance handle.
    LPI2C_MasterTransferCreateHandle(self->i2c_inst, &st->handle, lpi2c_master_nb_callback, st);
    status_t ret = LPI2C_MasterTransferNonBlocking(self->i2c_inst, &st->handle, &masterXfer);
    // Only Success, Busy and InvalidArgument are returned.
    return ret == kStatus_Success ? 0 : (ret == kStatus_LPI2C_Busy ? -MP_EBUSY : -MP_EINVAL);
}

// Stops any transfer and resets the master, which also releases a bus held by stop=False.
// The peripheral must be initialised again before use.
static void machine_i2c_nb_abort(mp_obj_base_t *self_in) {
    machine_i2c_obj_t *self = (machine_i2c_obj_t *)self_in;
    machine_i2c_nb_state_t *st = &machine_i2c_nb_state[self->i2c_id];
    st->stop_pending = false;
    if (!st->initialised) {
        return;
    }
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    LPI2C_MasterTransferAbort(self->i2c_inst, &st->handle);
    LPI2C_MasterReset(self->i2c_inst);
    MICROPY_END_ATOMIC_SECTION(atomic_state);
}

static void machine_i2c_deinit(mp_obj_base_t *self_in) {
    machine_i2c_obj_t *self = (machine_i2c_obj_t *)self_in;
    machine_i2c_nb_state_t *st = &machine_i2c_nb_state[self->i2c_id];
    if (st->initialised) {
        LPI2C_MasterDeinit(self->i2c_inst);
        st->initialised = false;
    }
}

#if MICROPY_PY_SELECT_EVENT_SOURCE
void machine_i2c_nb_event_source_reset(void) {
    for (size_t i = 0; i < MP_ARRAY_SIZE(machine_i2c_nb_state); ++i) {
        mp_machine_nb_event_source_reset((mp_machine_nb_common_t *)&machine_i2c_nb_state[i].nb);
    }
}
#endif

#endif

static const mp_machine_i2c_p_t machine_i2c_p = {
    #if MICROPY_PY_MACHINE_I2C_NONBLOCKING
    .stream = { .ioctl = mp_machine_i2c_stream_ioctl },
    .deinit = machine_i2c_deinit,
    .nb_get = machine_i2c_nb_get,
    .nb_start = machine_i2c_nb_start,
    .nb_abort = machine_i2c_nb_abort,
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    .nb_event_source = true,
    #endif
    #endif
    .transfer = mp_machine_i2c_transfer_adaptor,
    .transfer_single = machine_i2c_transfer_single,
};

MP_DEFINE_CONST_OBJ_TYPE(
    machine_i2c_type,
    MP_QSTR_I2C,
    MP_TYPE_FLAG_NONE,
    make_new, machine_i2c_make_new,
    print, machine_i2c_print,
    protocol, &machine_i2c_p,
    locals_dict, &mp_machine_i2c_locals_dict
    );
