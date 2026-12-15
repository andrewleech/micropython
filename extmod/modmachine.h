/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2023 Damien P. George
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

#ifndef MICROPY_INCLUDED_EXTMOD_MODMACHINE_H
#define MICROPY_INCLUDED_EXTMOD_MODMACHINE_H

#include "py/mphal.h"
#include "py/obj.h"
#include "py/stream.h"

#if MICROPY_PY_MACHINE_SPI || MICROPY_PY_MACHINE_SOFTSPI
#include "drivers/bus/spi.h"
#endif

// Whether to enable the ADC.init() method.
// Requires a port to implement mp_machine_adc_init_helper().
#ifndef MICROPY_PY_MACHINE_ADC_INIT
#define MICROPY_PY_MACHINE_ADC_INIT (0)
#endif

// Whether to enable the ADC.deinit() method.
// Requires a port to implement mp_machine_adc_deinit().
#ifndef MICROPY_PY_MACHINE_ADC_DEINIT
#define MICROPY_PY_MACHINE_ADC_DEINIT (0)
#endif

// Whether to enable the ADC.block() method.
// Requires a port to implement mp_machine_adc_block().
#ifndef MICROPY_PY_MACHINE_ADC_BLOCK
#define MICROPY_PY_MACHINE_ADC_BLOCK (0)
#endif

// Whether to enable the ADC.read_uv() method.
// Requires a port to implement mp_machine_adc_read_uv().
#ifndef MICROPY_PY_MACHINE_ADC_READ_UV
#define MICROPY_PY_MACHINE_ADC_READ_UV (0)
#endif

// Whether to enable the ADC.atten() and ADC.width() methods.
// Note: these are legacy and should not be used on new ports.
#ifndef MICROPY_PY_MACHINE_ADC_ATTEN_WIDTH
#define MICROPY_PY_MACHINE_ADC_ATTEN_WIDTH (0)
#endif

// Whether to enable the ADC.read() method.
// Note: this is legacy and should not be used on new ports.
#ifndef MICROPY_PY_MACHINE_ADC_READ
#define MICROPY_PY_MACHINE_ADC_READ (0)
#endif

// Whether to enable the UART.sendbreak() method.
// Requires a port to implement mp_machine_uart_sendbreak().
#ifndef MICROPY_PY_MACHINE_UART_SENDBREAK
#define MICROPY_PY_MACHINE_UART_SENDBREAK (0)
#endif

// Whether to enable the UART.readchar() and UART.writechar() methods.
// Requires a port to implement mp_machine_uart_readchar() and mp_machine_uart_writechar().
#ifndef MICROPY_PY_MACHINE_UART_READCHAR_WRITECHAR
#define MICROPY_PY_MACHINE_UART_READCHAR_WRITECHAR (0)
#endif

// Whether to enable the UART.irq() method.
// Requires a port to implement mp_machine_uart_irq().
#ifndef MICROPY_PY_MACHINE_UART_IRQ
#define MICROPY_PY_MACHINE_UART_IRQ (0)
#endif

#if MICROPY_PY_MACHINE_SOFTI2C
// Temporary support for legacy construction of SoftI2C via I2C type.
#define MP_MACHINE_I2C_CHECK_FOR_LEGACY_SOFTI2C_CONSTRUCTION(n_args, n_kw, all_args) \
    do { \
        if (n_args == 0 || all_args[0] == MP_OBJ_NEW_SMALL_INT(-1)) { \
            mp_print_str(MICROPY_ERROR_PRINTER, "Warning: I2C(-1, ...) is deprecated, use SoftI2C(...) instead\n"); \
            if (n_args != 0) { \
                --n_args; \
                ++all_args; \
            } \
            return MP_OBJ_TYPE_GET_SLOT(&mp_machine_soft_i2c_type, make_new)(&mp_machine_soft_i2c_type, n_args, n_kw, all_args); \
        } \
    } while (0)
#endif

#if MICROPY_PY_MACHINE_SOFTSPI
// Temporary support for legacy construction of SoftSPI via SPI type.
#define MP_MACHINE_SPI_CHECK_FOR_LEGACY_SOFTSPI_CONSTRUCTION(n_args, n_kw, all_args) \
    do { \
        if (n_args == 0 || all_args[0] == MP_OBJ_NEW_SMALL_INT(-1)) { \
            mp_print_str(MICROPY_ERROR_PRINTER, "Warning: SPI(-1, ...) is deprecated, use SoftSPI(...) instead\n"); \
            if (n_args != 0) { \
                --n_args; \
                ++all_args; \
            } \
            return MP_OBJ_TYPE_GET_SLOT(&mp_machine_soft_spi_type, make_new)(&mp_machine_soft_spi_type, n_args, n_kw, all_args); \
        } \
    } while (0)
#endif

#if MICROPY_PY_MACHINE_I2C || MICROPY_PY_MACHINE_SOFTI2C

#define MP_MACHINE_I2C_FLAG_READ (0x01) // if not set then it's a write
#define MP_MACHINE_I2C_FLAG_STOP (0x02)

#if MICROPY_PY_MACHINE_I2C_TRANSFER_WRITE1 || MICROPY_PY_MACHINE_I2C_NONBLOCKING
// If set, the first mp_machine_i2c_buf_t in a transfer is a write.
#define MP_MACHINE_I2C_FLAG_WRITE1 (0x04)
#endif

#endif

// A port must provide these types, but they are otherwise opaque.
typedef struct _machine_adc_obj_t machine_adc_obj_t;
typedef struct _machine_adc_block_obj_t machine_adc_block_obj_t;
typedef struct _machine_i2c_target_obj_t machine_i2c_target_obj_t;
typedef struct _machine_i2s_obj_t machine_i2s_obj_t;
typedef struct _machine_pwm_obj_t machine_pwm_obj_t;
typedef struct _machine_uart_obj_t machine_uart_obj_t;
typedef struct _machine_wdt_obj_t machine_wdt_obj_t;

typedef struct _machine_mem_obj_t {
    mp_obj_base_t base;
    unsigned elem_size; // in bytes
} machine_mem_obj_t;

#if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
#if MICROPY_PY_SELECT_EVENT_SOURCE
// MP_STREAM_SET_EVENT_SOURCE callback retained while event_refs registrations are held.
// Written in thread context, read from IRQ context by mp_machine_nb_event_signal().
#define MP_MACHINE_NB_EVENT_SOURCE \
    void (*event_cb)(void *); \
    void *event_ctx; \
    uint16_t event_refs;
#else
#define MP_MACHINE_NB_EVENT_SOURCE
#endif

// Leading fields of the SPI and I2C non-blocking state structs, shared by the setblocking,
// flush, irq and event-source code.
#define MP_MACHINE_NB_COMMON \
    MP_MACHINE_NB_EVENT_SOURCE \
    uint8_t mode_nb; /* setblocking(False) in effect */ \
    uint8_t irq_trigger; \
    uint8_t irq_pending

typedef struct {
    MP_MACHINE_NB_COMMON;
} mp_machine_nb_common_t;

#if MICROPY_PY_SELECT_EVENT_SOURCE
// MP_STREAM_SET_EVENT_SOURCE for a non-blocking SPI or I2C stream. A backend sets
// nb_event_source in its protocol only if it calls mp_machine_nb_event_signal() after
// every readiness change it makes outside the extmod completion hooks; otherwise
// registration fails with MP_EINVAL and select polls the stream.
mp_uint_t mp_machine_nb_set_event_source(mp_machine_nb_common_t *nb, bool supported, uintptr_t arg, int *errcode);

// Calls the retained callback, if any. Call after publishing the new state; IRQ safe.
static inline void mp_machine_nb_event_signal(mp_machine_nb_common_t *nb) {
    void (*cb)(void *) = __atomic_load_n(&nb->event_cb, __ATOMIC_ACQUIRE);
    if (cb != NULL) {
        cb(nb->event_ctx);
    }
}

// Drops every registration; call from the soft-reset path only.
static inline void mp_machine_nb_event_source_reset(mp_machine_nb_common_t *nb) {
    __atomic_store_n(&nb->event_cb, NULL, __ATOMIC_RELAXED);
    nb->event_refs = 0;
}

#define MP_MACHINE_NB_EVENT_SIGNAL(nb) mp_machine_nb_event_signal((mp_machine_nb_common_t *)(nb))
#else
#define MP_MACHINE_NB_EVENT_SIGNAL(nb) ((void)0)
#endif
#endif

#if MICROPY_PY_MACHINE_I2C || MICROPY_PY_MACHINE_SOFTI2C

typedef struct _mp_machine_i2c_buf_t {
    size_t len;
    uint8_t *buf;
} mp_machine_i2c_buf_t;

#if MICROPY_PY_MACHINE_I2C_NONBLOCKING
typedef enum {
    MP_MACHINE_I2C_NB_IDLE = 0,
    MP_MACHINE_I2C_NB_BUSY,
    MP_MACHINE_I2C_NB_DONE,
} mp_machine_i2c_nb_state_t;

// One per peripheral, in static storage, returned by nb_get().
// The backend sets `index` once and otherwise treats every field as read-only,
// except that it passes `result` through mp_machine_i2c_nb_done().
typedef struct _mp_machine_i2c_nb_t {
    MP_MACHINE_NB_COMMON;
    volatile uint8_t state; // mp_machine_i2c_nb_state_t
    uint8_t index; // peripheral slot, < MICROPY_HW_MAX_I2C
    int32_t result; // valid in DONE: 0 or -errno
    // Transaction in flight (valid from nb_start until the hook runs).
    uint8_t memaddr[4];
    mp_machine_i2c_buf_t bufs[2];
} mp_machine_i2c_nb_t;
#endif

// I2C protocol:
// - init must be non-NULL
// - start/stop/read/write can be NULL, meaning operation is not supported;
//   they must be NULL in a backend that has nb_get
// - transfer must be non-NULL
// - transfer_single only needs to be set if transfer=mp_machine_i2c_transfer_adaptor
typedef struct _mp_machine_i2c_p_t {
    #if MICROPY_PY_MACHINE_I2C_NONBLOCKING
    // Must be first; a backend sets only .ioctl = mp_machine_i2c_stream_ioctl.
    mp_stream_p_t stream;
    #endif
    #if MICROPY_PY_MACHINE_I2C_TRANSFER_WRITE1
    bool transfer_supports_write1;
    #endif
    void (*init)(mp_obj_base_t *obj, size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args);
    void (*deinit)(mp_obj_base_t *obj); // can be NULL
    int (*start)(mp_obj_base_t *obj);
    int (*stop)(mp_obj_base_t *obj);
    int (*read)(mp_obj_base_t *obj, uint8_t *dest, size_t len, bool nack);
    int (*write)(mp_obj_base_t *obj, const uint8_t *src, size_t len);
    int (*transfer)(mp_obj_base_t *obj, uint16_t addr, size_t n, mp_machine_i2c_buf_t *bufs, unsigned int flags);
    int (*transfer_single)(mp_obj_base_t *obj, uint16_t addr, size_t len, uint8_t *buf, unsigned int flags);
    #if MICROPY_PY_MACHINE_I2C_NONBLOCKING
    // All NULL in a type without a non-blocking backend (SoftI2C).
    // nb_start: called with state already BUSY and the roots stored. Returns 0 and
    // later calls mp_machine_i2c_nb_done() exactly once, or returns -errno with the
    // hardware untouched. n == 1, or n == 2 only as FLAG_WRITE1 | FLAG_READ | FLAG_STOP.
    // nb_abort: any state, idempotent; releases the bus, no hook call afterwards.
    mp_machine_i2c_nb_t *(*nb_get)(mp_obj_base_t * obj);
    int (*nb_start)(mp_obj_base_t *obj, uint16_t addr, size_t n, mp_machine_i2c_buf_t *bufs, unsigned int flags);
    void (*nb_abort)(mp_obj_base_t *obj);
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    bool nb_event_source; // see mp_machine_nb_set_event_source()
    #endif
    #endif
} mp_machine_i2c_p_t;

#if MICROPY_PY_MACHINE_I2C_NONBLOCKING
void mp_machine_i2c_nb_done(mp_machine_i2c_nb_t *nb, int err); // ISR safe
mp_uint_t mp_machine_i2c_stream_ioctl(mp_obj_t self_in, mp_uint_t request, uintptr_t arg, int *errcode);
void mp_machine_i2c_nb_reconfigure(mp_obj_base_t *obj); // call first in make_new; extmod init and deinit call it
void mp_machine_i2c_nb_soft_reset(void); // call once from the port soft-reset path
#endif

// SoftI2C object.
typedef struct _mp_machine_soft_i2c_obj_t {
    mp_obj_base_t base;
    uint32_t us_delay;
    uint32_t us_timeout;
    mp_hal_pin_obj_t scl;
    mp_hal_pin_obj_t sda;
} mp_machine_soft_i2c_obj_t;

#endif

#if MICROPY_PY_MACHINE_SPI || MICROPY_PY_MACHINE_SOFTSPI || MICROPY_PY_MACHINE_SPI_NONBLOCKING

#if MICROPY_PY_MACHINE_SPI_NONBLOCKING
typedef enum {
    NB_IDLE, NB_STARTING, NB_ACTIVE, NB_HW_DONE, NB_HW_ERROR, NB_REAPING, NB_FAULT,
} mp_machine_spi_nb_state_t;

typedef enum {
    NB_KIND_TX, NB_KIND_RX_KICK, NB_KIND_DUPLEX,
} mp_machine_spi_nb_kind_t;

typedef struct {
    MP_MACHINE_NB_COMMON;
    volatile uint8_t state;
    uint8_t kind, closed, abort_requested, irq_busy, system_user, external_busy, capture_ready, capture_busy, capture_vstr;
    int8_t hw_error, tx_error, rx_error;
    void *starter;
    uint32_t deadline_ms;
    size_t cap_len, cap_pos;
    uint8_t *cap_data;
    size_t index;
} mp_machine_spi_nb_t;

typedef struct {
    const uint8_t *src;
    uint8_t *dst;
    size_t len;
    uint8_t kind, fill, capture_vstr;
} mp_machine_spi_nb_xfer_t;
#endif

// SPI protocol.
//
// mp_stream_p_t is embedded as the first member so that the single
// `protocol` type slot can serve both the machine-SPI dispatch
// (init/deinit/transfer) and, for SPI types that fill in the embedded
// stream's read/write/ioctl, the generic stream dispatch used by
// mp_get_stream_raise() (py/stream.c) and asyncio.Stream. A designated
// initializer that omits `.stream` leaves it zeroed, so mp_get_stream_raise()
// correctly reports "stream operation not supported" for SPI types that do
// not implement the stream protocol.
typedef struct _mp_machine_spi_p_t {
    mp_stream_p_t stream;
    void (*init)(mp_obj_base_t *obj, size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args);
    void (*deinit)(mp_obj_base_t *obj); // can be NULL
    void (*transfer)(mp_obj_base_t *obj, size_t len, const uint8_t *src, uint8_t *dest);
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    mp_machine_spi_nb_t *(*nb_get)(mp_obj_base_t * obj);
    size_t (*nb_index)(mp_obj_base_t *obj);
    int (*nb_validate)(mp_obj_base_t *obj, const mp_machine_spi_nb_xfer_t *xfer);
    void (*nb_prepare)(mp_obj_base_t *obj, const mp_machine_spi_nb_xfer_t *xfer);
    int (*nb_claim)(mp_obj_base_t *obj, const mp_machine_spi_nb_xfer_t *xfer);
    int (*nb_start)(mp_obj_base_t *obj, const mp_machine_spi_nb_xfer_t *xfer);
    int (*nb_abort)(mp_obj_base_t *obj);
    int (*nb_finish)(mp_obj_base_t *obj);
    int (*nb_quiesce)(mp_obj_base_t *obj, uint32_t timeout_ms);
    int (*nb_poll)(mp_obj_base_t *obj);
    bool (*nb_in_irq)(mp_obj_base_t *obj);
    bool (*nb_irqs_disabled)(mp_obj_base_t *obj);
    int (*nb_bind_system_user)(mp_obj_base_t *obj);
    bool nb_managed_lifetime;
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    bool nb_event_source; // see mp_machine_nb_set_event_source()
    #endif
    #endif
} mp_machine_spi_p_t;

#if MICROPY_PY_MACHINE_SPI_NONBLOCKING
void mp_machine_spi_nb_hardware_done(mp_machine_spi_nb_t *nb, int error);
int mp_machine_spi_nb_service(mp_obj_base_t *obj);
void mp_machine_spi_nb_set_shutdown(bool shutdown);
int mp_machine_spi_nb_reset(mp_obj_base_t *obj);
int mp_machine_spi_nb_reconfigure(mp_obj_base_t *obj);
int mp_machine_spi_nb_shutdown(mp_obj_base_t *obj);
void mp_machine_spi_bind_system_user(mp_obj_base_t *obj);
mp_uint_t mp_machine_spi_stream_read(mp_obj_t obj, void *buf, mp_uint_t size, int *errcode);
mp_uint_t mp_machine_spi_stream_write(mp_obj_t obj, const void *buf, mp_uint_t size, int *errcode);
mp_uint_t mp_machine_spi_stream_ioctl(mp_obj_t obj, mp_uint_t request, uintptr_t arg, int *errcode);
#endif

#endif

#if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
#if MICROPY_PY_FRAMEBUF && !MICROPY_ENABLE_DYNRUNTIME
mp_obj_t mp_framebuf_get_buffer_owner(mp_obj_t obj);
#endif
bool mp_machine_nb_owned(mp_obj_t obj, bool writable);
#endif

#if MICROPY_PY_MACHINE_SOFTSPI

// SoftSPI object.
typedef struct _mp_machine_soft_spi_obj_t {
    mp_obj_base_t base;
    mp_soft_spi_obj_t spi;
} mp_machine_soft_spi_obj_t;

#endif

// Objects for machine.mem8, machine.mem16 and machine.mem32.
extern const machine_mem_obj_t machine_mem8_obj;
extern const machine_mem_obj_t machine_mem16_obj;
extern const machine_mem_obj_t machine_mem32_obj;

#if MICROPY_PY_MACHINE_SPI_NONBLOCKING || MICROPY_PY_MACHINE_I2C_NONBLOCKING
// Shared by SPI and I2C; dispatch on the stream ioctl at the start of the type's protocol.
MP_DECLARE_CONST_FUN_OBJ_2(mp_machine_nb_setblocking_obj);
MP_DECLARE_CONST_FUN_OBJ_1(mp_machine_nb_flush_obj);
mp_uint_t mp_machine_nb_irq_trigger(mp_machine_nb_common_t *nb, mp_uint_t trigger);
mp_uint_t mp_machine_nb_irq_info(mp_machine_nb_common_t *nb, mp_uint_t info);

// Pieces of the generic SPI type that SPI types with their own locals dict reuse.
mp_obj_t mp_machine_spi_init(size_t n_args, const mp_obj_t *args, mp_map_t *kw_args);
mp_obj_t mp_machine_spi_close(mp_obj_t self_in);
MP_DECLARE_CONST_FUN_OBJ_1(mp_machine_spi_cancel_read_obj);
MP_DECLARE_CONST_FUN_OBJ_KW(mp_machine_spi_irq_obj);
#endif

#if MICROPY_PY_MACHINE_MEM_BACKUP
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(machine_mem_backup_fun_obj);
#endif

// These classes correspond to machine.Type entries in the machine module.
// Their Python bindings are implemented in extmod, and their implementation
// is provided by a port.
extern const mp_obj_type_t machine_adc_type;
extern const mp_obj_type_t machine_adc_block_type;
extern const mp_obj_type_t machine_can_type;
extern const mp_obj_type_t machine_i2c_type;
extern const mp_obj_type_t machine_i2c_target_type;
extern const mp_obj_type_t machine_i2s_type;
extern const mp_obj_type_t machine_mem_type;
extern const mp_obj_type_t machine_pin_type;
extern const mp_obj_type_t machine_pinbase_type;
extern const mp_obj_type_t machine_pwm_type;
extern const mp_obj_type_t machine_rtc_type;
extern const mp_obj_type_t machine_sdcard_type;
extern const mp_obj_type_t machine_signal_type;
extern const mp_obj_type_t machine_spi_type;
extern const mp_obj_type_t machine_timer_type;
extern const mp_obj_type_t machine_uart_type;
extern const mp_obj_type_t machine_usbd_type;
extern const mp_obj_type_t machine_wdt_type;
#if MICROPY_PY_MACHINE_QECNT
extern const mp_obj_type_t machine_encoder_type;
extern const mp_obj_type_t machine_counter_type;
#endif

#if MICROPY_PY_MACHINE_SOFTI2C
extern const mp_obj_type_t mp_machine_soft_i2c_type;
#endif
#if MICROPY_PY_MACHINE_I2C || MICROPY_PY_MACHINE_SOFTI2C
extern const mp_obj_dict_t mp_machine_i2c_locals_dict;
#endif

#if MICROPY_PY_MACHINE_SOFTSPI
extern const mp_obj_type_t mp_machine_soft_spi_type;
extern const mp_machine_spi_p_t mp_machine_soft_spi_p;
#endif
#if MICROPY_PY_MACHINE_SPI || MICROPY_PY_MACHINE_SOFTSPI
extern const mp_obj_dict_t mp_machine_spi_locals_dict;
#endif

#if MICROPY_HW_ENABLE_USB_RUNTIME_DEVICE
extern const mp_obj_type_t machine_usb_device_type;
#endif

#if defined(MICROPY_MACHINE_MEM_GET_READ_ADDR)
uintptr_t MICROPY_MACHINE_MEM_GET_READ_ADDR(mp_obj_t addr_o, uint align);
#endif
#if defined(MICROPY_MACHINE_MEM_GET_WRITE_ADDR)
uintptr_t MICROPY_MACHINE_MEM_GET_WRITE_ADDR(mp_obj_t addr_o, uint align);
#endif

MP_NORETURN mp_obj_t machine_bootloader(size_t n_args, const mp_obj_t *args);
void machine_bitstream_high_low(mp_hal_pin_obj_t pin, uint32_t *timing_ns, const uint8_t *buf, size_t len);
mp_uint_t machine_time_pulse_us(mp_hal_pin_obj_t pin, int pulse_level, mp_uint_t timeout_us);

MP_DECLARE_CONST_FUN_OBJ_0(machine_unique_id_obj);
MP_DECLARE_CONST_FUN_OBJ_0(machine_reset_obj);
MP_DECLARE_CONST_FUN_OBJ_0(machine_reset_cause_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(machine_freq_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(machine_lightsleep_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(machine_deepsleep_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(machine_bootloader_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(machine_bitstream_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(machine_time_pulse_us_obj);

#if MICROPY_PY_MACHINE_I2C
int mp_machine_i2c_transfer_adaptor(mp_obj_base_t *self, uint16_t addr, size_t n, mp_machine_i2c_buf_t *bufs, unsigned int flags);
int mp_machine_soft_i2c_transfer(mp_obj_base_t *self, uint16_t addr, size_t n, mp_machine_i2c_buf_t *bufs, unsigned int flags);
#endif

#if MICROPY_PY_MACHINE_I2C_TARGET
void mp_machine_i2c_target_deinit_all(void);
#endif

#if MICROPY_PY_MACHINE_SPI
mp_obj_t mp_machine_spi_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *args);
#endif
#if MICROPY_PY_MACHINE_SPI || MICROPY_PY_MACHINE_SPI_NONBLOCKING
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_machine_spi_read_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_machine_spi_readinto_obj);
MP_DECLARE_CONST_FUN_OBJ_2(mp_machine_spi_write_obj);
MP_DECLARE_CONST_FUN_OBJ_3(mp_machine_spi_write_readinto_obj);
#endif

#endif // MICROPY_INCLUDED_EXTMOD_MODMACHINE_H
