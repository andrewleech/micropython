#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <limits.h>

#include "py/obj.h"
#include "py/objfun.h"
#include "py/objint.h"
#include "py/objstr.h"
#include "py/runtime.h"
#include "py/stackctrl.h"
#include "py/gc.h"
#include "py/repl.h"
#include "py/mpz.h"
#include "py/builtin.h"
#include "py/emit.h"
#include "py/formatfloat.h"
#include "py/ringbuf.h"
#include "py/pairheap.h"
#include "py/stream.h"
#include "py/binary.h"
#include "py/bc.h"
#include "py/mphal.h"
#include "py/mperrno.h"
#include "py/mpthread.h"

// expected output of this file is found in extra_coverage.py.exp

#if defined(MICROPY_UNIX_COVERAGE)

// stream testing object
typedef struct _mp_obj_streamtest_t {
    mp_obj_base_t base;
    uint8_t *buf;
    size_t len;
    size_t pos;
    int error_code;
} mp_obj_streamtest_t;

static mp_obj_t stest_set_buf(mp_obj_t o_in, mp_obj_t buf_in) {
    mp_obj_streamtest_t *o = MP_OBJ_TO_PTR(o_in);
    mp_buffer_info_t bufinfo;
    mp_get_buffer_raise(buf_in, &bufinfo, MP_BUFFER_READ);
    o->buf = m_new(uint8_t, bufinfo.len);
    memcpy(o->buf, bufinfo.buf, bufinfo.len);
    o->len = bufinfo.len;
    o->pos = 0;
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(stest_set_buf_obj, stest_set_buf);

static mp_obj_t stest_set_error(mp_obj_t o_in, mp_obj_t err_in) {
    mp_obj_streamtest_t *o = MP_OBJ_TO_PTR(o_in);
    o->error_code = mp_obj_get_int(err_in);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(stest_set_error_obj, stest_set_error);

static mp_uint_t stest_read(mp_obj_t o_in, void *buf, mp_uint_t size, int *errcode) {
    mp_obj_streamtest_t *o = MP_OBJ_TO_PTR(o_in);
    if (o->pos < o->len) {
        if (size > o->len - o->pos) {
            size = o->len - o->pos;
        }
        memcpy(buf, o->buf + o->pos, size);
        o->pos += size;
        return size;
    } else if (o->error_code == 0) {
        return 0;
    } else {
        *errcode = o->error_code;
        return MP_STREAM_ERROR;
    }
}

static mp_uint_t stest_write(mp_obj_t o_in, const void *buf, mp_uint_t size, int *errcode) {
    mp_obj_streamtest_t *o = MP_OBJ_TO_PTR(o_in);
    (void)buf;
    (void)size;
    *errcode = o->error_code;
    return MP_STREAM_ERROR;
}

static mp_uint_t stest_ioctl(mp_obj_t o_in, mp_uint_t request, uintptr_t arg, int *errcode) {
    mp_obj_streamtest_t *o = MP_OBJ_TO_PTR(o_in);
    (void)arg;
    (void)request;
    (void)errcode;
    if (o->error_code != 0) {
        *errcode = o->error_code;
        return MP_STREAM_ERROR;
    }
    return 0;
}

static const mp_rom_map_elem_t rawfile_locals_dict_table[] = {
    { MP_ROM_QSTR(MP_QSTR_set_buf), MP_ROM_PTR(&stest_set_buf_obj) },
    { MP_ROM_QSTR(MP_QSTR_set_error), MP_ROM_PTR(&stest_set_error_obj) },
    { MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR(&mp_stream_read_obj) },
    { MP_ROM_QSTR(MP_QSTR_read1), MP_ROM_PTR(&mp_stream_read1_obj) },
    { MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR(&mp_stream_write_obj) },
    { MP_ROM_QSTR(MP_QSTR_write1), MP_ROM_PTR(&mp_stream_write1_obj) },
    { MP_ROM_QSTR(MP_QSTR_readinto), MP_ROM_PTR(&mp_stream_readinto_obj) },
    { MP_ROM_QSTR(MP_QSTR_readinto1), MP_ROM_PTR(&mp_stream_readinto1_obj) },
    { MP_ROM_QSTR(MP_QSTR_readline), MP_ROM_PTR(&mp_stream_unbuffered_readline_obj) },
    { MP_ROM_QSTR(MP_QSTR_ioctl), MP_ROM_PTR(&mp_stream_ioctl_obj) },
};

static MP_DEFINE_CONST_DICT(rawfile_locals_dict, rawfile_locals_dict_table);

static const mp_stream_p_t fileio_stream_p = {
    .read = stest_read,
    .write = stest_write,
    .ioctl = stest_ioctl,
};

static MP_DEFINE_CONST_OBJ_TYPE(
    mp_type_stest_fileio,
    MP_QSTR_stest_fileio,
    MP_TYPE_FLAG_NONE,
    protocol, &fileio_stream_p,
    locals_dict, &rawfile_locals_dict
    );

// stream read returns non-blocking error
static mp_uint_t stest_read2(mp_obj_t o_in, void *buf, mp_uint_t size, int *errcode) {
    (void)o_in;
    (void)buf;
    (void)size;
    *errcode = MP_EAGAIN;
    return MP_STREAM_ERROR;
}

static const mp_rom_map_elem_t rawfile_locals_dict_table2[] = {
    { MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR(&mp_stream_read_obj) },
};

static MP_DEFINE_CONST_DICT(rawfile_locals_dict2, rawfile_locals_dict_table2);

static const mp_stream_p_t textio_stream_p2 = {
    .read = stest_read2,
    .write = NULL,
    .is_text = true,
};

static MP_DEFINE_CONST_OBJ_TYPE(
    mp_type_stest_textio2,
    MP_QSTR_stest_textio2,
    MP_TYPE_FLAG_NONE,
    protocol, &textio_stream_p2,
    locals_dict, &rawfile_locals_dict2
    );

#if MICROPY_PY_SELECT_EVENT_SOURCE

// A stream that answers MP_STREAM_SET_EVENT_SOURCE itself, standing in for a hardware
// driver so the SOURCE_SIGNAL wake path is testable on unix without real hardware. Built
// with no fd (SelectSignalStream()) it registers as a bare wake source; built with_fd=True
// it opens its own pipe(2) pair and registers as SOURCE_FD, FD_DYNAMIC and SOURCE_SIGNAL
// together, matching a driver that is both fd-backed and able to raise spontaneously (e.g.
// an interrupt landing between two poll() calls on its own fd). The pipe is internal, not
// Python's os.pipe, because the unix port exposes no fd-returning call a test could use to
// supply one from outside.
// With mode 2, the pipe's write end starts watched for read and changes to write during
// the first readiness ask. It reports read readiness once that write end is writable.
//
// ready is this stream's answer to MP_STREAM_POLL, set independently of any fd; signal()
// updates it and then invokes the armed callback synchronously, standing in for an ISR or
// another thread calling mp_event_signal() through it. write_fd() and drain_fd() drive and
// clear real activity on the pipe's read end, for cases that must exercise the kernel's own
// poll() wake rather than this stream's readiness answer. arm_count follows the O3b
// contract: a stream declaring SOURCE_SIGNAL can be registered into more than one poll set
// sharing this one cb/ctx pair, so it counts registrations and releases them only when the
// count returns to zero, never on every individual Unregister.
typedef struct _mp_obj_signal_stream_t {
    mp_obj_base_t base;
    int fd;    // end registered with select.poll(), or -1 if this entry has no fd
    int wr_fd; // other end, or -1 if this entry has no fd
    uint16_t ready;
    uint16_t poll_count;
    bool change_direction;
    uint8_t arm_count;
    #if MICROPY_UNIX_COVERAGE_GENERIC_SELECT
    uint16_t on_poll_mask;
    bool fd_ready_test;
    #endif
    // 0xff before the first MP_STREAM_SET_EVENT_SOURCE call; otherwise one of the
    // MP_STREAM_EVENT_OP_* values from py/stream.h.
    uint8_t last_op;
    void (*cb)(void *ctx);
    void *ctx;
} mp_obj_signal_stream_t;

#if MICROPY_UNIX_COVERAGE_GENERIC_SELECT
MP_REGISTER_ROOT_POINTER(void *coverage_select_wait_stream);
static uint16_t coverage_select_wait_mask;
static bool coverage_select_wait_active;
static bool coverage_select_degraded;
static bool coverage_select_recording;
static unsigned long coverage_select_recorded_timeout;

void mp_coverage_select_record_wait(unsigned long timeout) {
    if (coverage_select_recording) {
        coverage_select_recorded_timeout = timeout;
        coverage_select_recording = false;
    }
}

int mp_coverage_select_prepare(void) {
    if (coverage_select_degraded) {
        return false;
    }
    #if MICROPY_HAL_WAKE_OBJ_HAS_POSIX_FD
    return mp_hal_wake_obj_posix_fd(mp_hal_wake_obj_this_thread()) >= 0;
    #else
    return mp_hal_wake_event_fd() >= 0;
    #endif
}

void mp_coverage_select_wait(long timeout) {
    mp_obj_signal_stream_t *stream = MP_STATE_VM(coverage_select_wait_stream);
    MP_STATE_VM(coverage_select_wait_stream) = NULL;
    if (stream != NULL) {
        stream->ready = coverage_select_wait_mask;
        if (stream->cb != NULL) {
            stream->cb(stream->ctx);
        }
    }
    #if MICROPY_HAL_WAKE_OBJ_HAS_POSIX_FD
    mp_hal_wake_obj_t *wake = mp_hal_wake_obj_this_thread();
    struct pollfd pfd = { .fd = mp_hal_wake_obj_posix_fd(wake), .events = POLLIN };
    #else
    struct pollfd pfd = { .fd = mp_hal_wake_event_fd(), .events = POLLIN };
    #endif
    __atomic_store_n(&coverage_select_wait_active, true, __ATOMIC_RELEASE);
    MP_THREAD_GIL_EXIT();
    int ret = poll(&pfd, 1, timeout > INT_MAX ? INT_MAX : timeout);
    MP_THREAD_GIL_ENTER();
    __atomic_store_n(&coverage_select_wait_active, false, __ATOMIC_RELEASE);
    if (ret > 0) {
        #if MICROPY_HAL_WAKE_OBJ_HAS_POSIX_FD
        mp_hal_wake_obj_drain(wake);
        #else
        mp_hal_wake_event_drain();
        #endif
    }
}

static mp_obj_t signal_stream_on_wait(mp_obj_t self_in, mp_obj_t mask_in) {
    MP_STATE_VM(coverage_select_wait_stream) = MP_OBJ_TO_PTR(self_in);
    coverage_select_wait_mask = mp_obj_get_int(mask_in);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(signal_stream_on_wait_obj, signal_stream_on_wait);

static mp_obj_t signal_stream_wait_active(mp_obj_t self_in) {
    (void)self_in;
    return mp_obj_new_bool(__atomic_load_n(&coverage_select_wait_active, __ATOMIC_ACQUIRE));
}
static MP_DEFINE_CONST_FUN_OBJ_1(signal_stream_wait_active_obj, signal_stream_wait_active);

static mp_obj_t signal_stream_set_degraded(mp_obj_t self_in, mp_obj_t value) {
    (void)self_in;
    coverage_select_degraded = mp_obj_is_true(value);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(signal_stream_set_degraded_obj, signal_stream_set_degraded);

static mp_obj_t signal_stream_watch_wait(mp_obj_t self_in) {
    (void)self_in;
    coverage_select_recorded_timeout = 0;
    coverage_select_recording = true;
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(signal_stream_watch_wait_obj, signal_stream_watch_wait);

static mp_obj_t signal_stream_wait_timeout(mp_obj_t self_in) {
    (void)self_in;
    coverage_select_recording = false;
    return mp_obj_new_int_from_uint(coverage_select_recorded_timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_1(signal_stream_wait_timeout_obj, signal_stream_wait_timeout);

static mp_obj_t signal_stream_on_poll(mp_obj_t self_in, mp_obj_t mask_in) {
    mp_obj_signal_stream_t *self = MP_OBJ_TO_PTR(self_in);
    self->on_poll_mask = mp_obj_get_int(mask_in);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(signal_stream_on_poll_obj, signal_stream_on_poll);
#endif

static mp_obj_t signal_stream_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *args) {
    mp_arg_check_num(n_args, n_kw, 0, 1, false);
    mp_obj_signal_stream_t *o = mp_obj_malloc(mp_obj_signal_stream_t, type);
    o->fd = -1;
    o->wr_fd = -1;
    int mode = n_args > 0 ? mp_obj_get_int(args[0]) : 0;
    if (mode) {
        int fds[2];
        if (pipe(fds) != 0) {
            mp_raise_OSError(errno);
        }
        // Non-blocking so drain_fd() can read until empty without risking a wait of its
        // own; a blocking pipe would hang there once the last pending byte is consumed.
        if (fcntl(fds[0], F_SETFL, O_NONBLOCK) != 0 || fcntl(fds[1], F_SETFL, O_NONBLOCK) != 0) {
            int e = errno;
            close(fds[0]);
            close(fds[1]);
            mp_raise_OSError(e);
        }
        o->fd = fds[mode == 2 ? 1 : 0];
        o->wr_fd = fds[mode == 2 ? 0 : 1];
    }
    o->ready = 0;
    #if MICROPY_UNIX_COVERAGE_GENERIC_SELECT
    o->on_poll_mask = 0;
    o->fd_ready_test = mode == 3;
    #endif
    o->poll_count = 0;
    o->change_direction = mode == 2;
    o->arm_count = 0;
    o->last_op = 0xff;
    o->cb = NULL;
    o->ctx = NULL;
    return MP_OBJ_FROM_PTR(o);
}

static mp_obj_t signal_stream_set_ready(mp_obj_t self_in, mp_obj_t mask_in) {
    mp_obj_signal_stream_t *self = MP_OBJ_TO_PTR(self_in);
    self->ready = mp_obj_get_int(mask_in);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(signal_stream_set_ready_obj, signal_stream_set_ready);

static mp_obj_t signal_stream_write_fd(mp_obj_t self_in) {
    mp_obj_signal_stream_t *self = MP_OBJ_TO_PTR(self_in);
    if (self->wr_fd < 0) {
        mp_raise_OSError(MP_EINVAL);
    }
    if (write(self->wr_fd, "x", 1) != 1) {
        mp_raise_OSError(errno);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(signal_stream_write_fd_obj, signal_stream_write_fd);

// Reads self->fd empty and returns the byte count read, or 0 if the stream has no fd.
// Shared by drain_fd() and the MP_STREAM_POLL case: a hybrid SOURCE_FD+SOURCE_SIGNAL entry
// must not leave its fd readable once it has told the wait loop it is not ready, or the
// kernel poll() call at the top of every remaining loop iteration wakes on the fd and spins
// until the timeout expires.
static mp_int_t signal_stream_drain(mp_obj_signal_stream_t *self) {
    if (self->fd < 0) {
        return 0;
    }
    char buf[64];
    mp_int_t total = 0;
    for (;;) {
        ssize_t n = read(self->fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            mp_raise_OSError(errno);
        }
        if (n == 0) {
            break;
        }
        total += n;
    }
    return total;
}

static mp_obj_t signal_stream_drain_fd(mp_obj_t self_in) {
    mp_obj_signal_stream_t *self = MP_OBJ_TO_PTR(self_in);
    if (self->fd < 0) {
        mp_raise_OSError(MP_EINVAL);
    }
    return mp_obj_new_int(signal_stream_drain(self));
}
static MP_DEFINE_CONST_FUN_OBJ_1(signal_stream_drain_fd_obj, signal_stream_drain_fd);

static mp_obj_t signal_stream_close(mp_obj_t self_in) {
    mp_obj_signal_stream_t *self = MP_OBJ_TO_PTR(self_in);
    if (self->fd >= 0) {
        close(self->fd);
        self->fd = -1;
    }
    if (self->wr_fd >= 0) {
        close(self->wr_fd);
        self->wr_fd = -1;
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(signal_stream_close_obj, signal_stream_close);

static mp_obj_t signal_stream_signal(mp_obj_t self_in, mp_obj_t mask_in) {
    mp_obj_signal_stream_t *self = MP_OBJ_TO_PTR(self_in);
    self->ready = mp_obj_get_int(mask_in);
    if (self->cb != NULL) {
        self->cb(self->ctx);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(signal_stream_signal_obj, signal_stream_signal);

static mp_obj_t signal_stream_poll_count(mp_obj_t self_in) {
    mp_obj_signal_stream_t *self = MP_OBJ_TO_PTR(self_in);
    return mp_obj_new_int(self->poll_count);
}
static MP_DEFINE_CONST_FUN_OBJ_1(signal_stream_poll_count_obj, signal_stream_poll_count);

static mp_obj_t signal_stream_arm_count(mp_obj_t self_in) {
    mp_obj_signal_stream_t *self = MP_OBJ_TO_PTR(self_in);
    return mp_obj_new_int(self->arm_count);
}
static MP_DEFINE_CONST_FUN_OBJ_1(signal_stream_arm_count_obj, signal_stream_arm_count);

static mp_obj_t signal_stream_last_op(mp_obj_t self_in) {
    mp_obj_signal_stream_t *self = MP_OBJ_TO_PTR(self_in);
    if (self->last_op == 0xff) {
        return mp_const_none;
    }
    return mp_obj_new_int(self->last_op);
}
static MP_DEFINE_CONST_FUN_OBJ_1(signal_stream_last_op_obj, signal_stream_last_op);

static void signal_stream_test_callback(void *ctx) {
    (void)ctx;
    mp_event_signal();
}

static void signal_stream_test_callback_other(void *ctx) {
    (void)ctx;
    mp_hal_signal_event();
}

static unsigned int signal_stream_unbacked_count;
static void signal_stream_test_callback_unbacked(void *ctx) {
    (void)ctx;
    __atomic_add_fetch(&signal_stream_unbacked_count, 1, __ATOMIC_RELAXED);
}

static mp_obj_t signal_stream_register_source(mp_obj_t self_in, mp_obj_t obj_in, mp_obj_t mode_in) {
    mp_int_t mode = mp_obj_get_int(mode_in);
    mp_stream_event_source_t source = {
        .cb = mode == 1 ? signal_stream_test_callback_other
            : mode == 3 ? signal_stream_test_callback_unbacked : signal_stream_test_callback,
        .ctx = mode == 2 ? MP_OBJ_TO_PTR(self_in) : NULL,
        .op = MP_STREAM_EVENT_OP_REGISTER,
    };
    int err = 0;
    const mp_stream_p_t *stream = mp_get_stream_raise(obj_in, MP_STREAM_OP_IOCTL);
    mp_uint_t result = stream->ioctl(obj_in, MP_STREAM_SET_EVENT_SOURCE, (uintptr_t)&source, &err);
    return mp_obj_new_int(result == MP_STREAM_ERROR ? err : 0);
}
static MP_DEFINE_CONST_FUN_OBJ_3(signal_stream_register_source_obj, signal_stream_register_source);

static mp_uint_t signal_stream_ioctl(mp_obj_t o_in, mp_uint_t request, uintptr_t arg, int *errcode) {
    mp_obj_signal_stream_t *o = MP_OBJ_TO_PTR(o_in);
    switch (request) {
        case MP_STREAM_POLL:
            ++o->poll_count;
            #if MICROPY_UNIX_COVERAGE_GENERIC_SELECT
            if (o->fd_ready_test) {
                if (o->poll_count == 1) {
                    if (write(o->wr_fd, "x", 1) != 1) {
                        *errcode = errno;
                        return MP_STREAM_ERROR;
                    }
                    return 0;
                }
                struct pollfd pfd = { .fd = o->fd, .events = POLLIN };
                return poll(&pfd, 1, 0) > 0 ? arg & MP_STREAM_POLL_RD : 0;
            }
            if (o->on_poll_mask) {
                o->ready = o->on_poll_mask;
                o->on_poll_mask = 0;
                if (o->cb != NULL) {
                    o->cb(o->ctx);
                }
                return 0;
            }
            #endif
            if (o->change_direction) {
                if (o->poll_count == 1) {
                    return 0;
                }
                struct pollfd pfd = { .fd = o->fd, .events = POLLOUT };
                return poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLOUT)
                    ? arg & MP_STREAM_POLL_RD : 0;
            }
            if ((o->ready & arg) == 0 && o->fd >= 0) {
                // Not ready by this stream's own answer: drain the fd so it stops
                // satisfying the kernel poll() that the wait loop layers on top of it.
                signal_stream_drain(o);
            }
            return o->ready & arg;

        case MP_STREAM_GET_FILENO:
            if (o->fd < 0) {
                *errcode = MP_EINVAL;
                return MP_STREAM_ERROR;
            }
            return o->fd;

        case MP_STREAM_SET_EVENT_SOURCE: {
            mp_stream_event_source_t *source = (mp_stream_event_source_t *)arg;
            o->last_op = source->op;
            switch (source->op) {
                case MP_STREAM_EVENT_OP_REGISTER:
                    o->cb = source->cb;
                    o->ctx = source->ctx;
                    ++o->arm_count;
                    source->fd = o->fd;
                    source->flags = o->change_direction ? 0 : MP_STREAM_EVENT_SOURCE_SIGNAL;
                    if (o->fd >= 0) {
                        source->flags |= MP_STREAM_EVENT_SOURCE_FD | MP_STREAM_EVENT_FD_DYNAMIC;
                        source->fd_events = source->events;
                    } else {
                        source->fd_events = 0;
                    }
                    break;
                case MP_STREAM_EVENT_OP_REFRESH:
                    source->fd_events = o->change_direction && o->poll_count > 0
                        ? MP_STREAM_POLL_WR : source->events;
                    break;
                case MP_STREAM_EVENT_OP_UNREGISTER:
                    // arm_count is never 0 here: an Unregister is issued only for an entry
                    // that is currently registered, and every Register that reached this
                    // stream incremented it first.
                    --o->arm_count;
                    if (o->arm_count == 0) {
                        o->cb = NULL;
                        o->ctx = NULL;
                    }
                    break;
            }
            return 0;
        }

        default:
            return 0;
    }
}

static const mp_rom_map_elem_t signal_stream_locals_dict_table[] = {
    { MP_ROM_QSTR(MP_QSTR_set_ready), MP_ROM_PTR(&signal_stream_set_ready_obj) },
    { MP_ROM_QSTR(MP_QSTR_signal), MP_ROM_PTR(&signal_stream_signal_obj) },
    { MP_ROM_QSTR(MP_QSTR_poll_count), MP_ROM_PTR(&signal_stream_poll_count_obj) },
    { MP_ROM_QSTR(MP_QSTR_arm_count), MP_ROM_PTR(&signal_stream_arm_count_obj) },
    { MP_ROM_QSTR(MP_QSTR_last_op), MP_ROM_PTR(&signal_stream_last_op_obj) },
    #if MICROPY_UNIX_COVERAGE_GENERIC_SELECT
    { MP_ROM_QSTR(MP_QSTR_on_wait), MP_ROM_PTR(&signal_stream_on_wait_obj) },
    { MP_ROM_QSTR(MP_QSTR_on_poll), MP_ROM_PTR(&signal_stream_on_poll_obj) },
    { MP_ROM_QSTR(MP_QSTR_wait_active), MP_ROM_PTR(&signal_stream_wait_active_obj) },
    { MP_ROM_QSTR(MP_QSTR_set_degraded), MP_ROM_PTR(&signal_stream_set_degraded_obj) },
    { MP_ROM_QSTR(MP_QSTR_watch_wait), MP_ROM_PTR(&signal_stream_watch_wait_obj) },
    { MP_ROM_QSTR(MP_QSTR_wait_timeout), MP_ROM_PTR(&signal_stream_wait_timeout_obj) },
    #endif
    { MP_ROM_QSTR(MP_QSTR_register_source), MP_ROM_PTR(&signal_stream_register_source_obj) },
    { MP_ROM_QSTR(MP_QSTR_write_fd), MP_ROM_PTR(&signal_stream_write_fd_obj) },
    { MP_ROM_QSTR(MP_QSTR_drain_fd), MP_ROM_PTR(&signal_stream_drain_fd_obj) },
    { MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&signal_stream_close_obj) },
};
static MP_DEFINE_CONST_DICT(signal_stream_locals_dict, signal_stream_locals_dict_table);

#if MICROPY_HAL_HAS_WAKE_OBJ
// Makes this port report that it cannot create a wake primitive, so a thread claiming one
// from here on is handed the backing-less object instead. Exposed only so a test can reach
// the degraded path deliberately: the real trigger is descriptor or memory exhaustion,
// which a test cannot produce without taking the harness around it down too.
static mp_obj_t signal_stream_force_wake_obj_failure(mp_obj_t enable_in) {
    mp_hal_wake_obj_force_open_failure = mp_obj_is_true(enable_in);
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_1(mp_select_force_wake_obj_failure_obj, signal_stream_force_wake_obj_failure);
#endif

static const mp_stream_p_t signal_stream_p = {
    .ioctl = signal_stream_ioctl,
};

MP_DEFINE_CONST_OBJ_TYPE(
    mp_type_signal_stream,
    MP_QSTR_SelectSignalStream,
    MP_TYPE_FLAG_NONE,
    make_new, signal_stream_make_new,
    protocol, &signal_stream_p,
    locals_dict, &signal_stream_locals_dict
    );

#endif // MICROPY_PY_SELECT_EVENT_SOURCE

// str/bytes objects without a valid hash
static const mp_obj_str_t str_no_hash_obj = {{&mp_type_str}, 0, 10, (const byte *)"0123456789"};
static const mp_obj_str_t bytes_no_hash_obj = {{&mp_type_bytes}, 0, 10, (const byte *)"0123456789"};

static int pairheap_lt(mp_pairheap_t *a, mp_pairheap_t *b) {
    return (uintptr_t)a < (uintptr_t)b;
}

// ops array contain operations: x>=0 means push(x), x<0 means delete(-x)
static void pairheap_test(size_t nops, int *ops) {
    mp_pairheap_t node[8];
    for (size_t i = 0; i < MP_ARRAY_SIZE(node); ++i) {
        mp_pairheap_init_node(pairheap_lt, &node[i]);
    }
    mp_pairheap_t *heap = mp_pairheap_new(pairheap_lt);
    mp_printf(&mp_plat_print, "create:");
    for (size_t i = 0; i < nops; ++i) {
        if (ops[i] >= 0) {
            heap = mp_pairheap_push(pairheap_lt, heap, &node[ops[i]]);
        } else {
            heap = mp_pairheap_delete(pairheap_lt, heap, &node[-ops[i]]);
        }
        if (mp_pairheap_is_empty(pairheap_lt, heap)) {
            mp_printf(&mp_plat_print, " -");
        } else {
            mp_printf(&mp_plat_print, " %d", (int)(mp_pairheap_peek(pairheap_lt, heap) - &node[0]));
            ;
        }
    }
    mp_printf(&mp_plat_print, "\npop all:");
    while (!mp_pairheap_is_empty(pairheap_lt, heap)) {
        mp_printf(&mp_plat_print, " %d", (int)(mp_pairheap_peek(pairheap_lt, heap) - &node[0]));
        ;
        heap = mp_pairheap_pop(pairheap_lt, heap);
    }
    mp_printf(&mp_plat_print, "\n");
}

static mp_sched_node_t mp_coverage_sched_node;
static bool coverage_sched_function_continue;

static void coverage_sched_function(mp_sched_node_t *node) {
    (void)node;
    mp_printf(&mp_plat_print, "scheduled function\n");
    if (coverage_sched_function_continue) {
        // Re-scheduling node will cause it to run again next time scheduled functions are run
        mp_sched_schedule_node(&mp_coverage_sched_node, coverage_sched_function);
    }
}

// function to run extra tests for things that can't be checked by scripts
static mp_obj_t extra_coverage(void) {
    // mp_printf (used by ports that don't have a native printf)
    {
        mp_printf(&mp_plat_print, "# mp_printf\n");
        mp_printf(&mp_plat_print, "%d %+d % d\n", -123, 123, 123); // sign
        mp_printf(&mp_plat_print, "%05d\n", -123); // negative number with zero padding
        mp_printf(&mp_plat_print, "%ld\n", 123l); // long
        mp_printf(&mp_plat_print, "%lx\n", 0x123fl); // long hex
        mp_printf(&mp_plat_print, "%lX\n", 0x123fl); // capital long hex
        if (sizeof(mp_int_t) == 8) {
            mp_printf(&mp_plat_print, "%llx\n", LLONG_MAX); // long long hex
            mp_printf(&mp_plat_print, "%llX\n", LLONG_MAX); // capital long long hex
            mp_printf(&mp_plat_print, "%llu\n", ULLONG_MAX); // unsigned long long
        } else {
            // fake for platforms without narrower mp_int_t
            mp_printf(&mp_plat_print, "7fffffffffffffff\n");
            mp_printf(&mp_plat_print, "7FFFFFFFFFFFFFFF\n");
            mp_printf(&mp_plat_print, "18446744073709551615\n");
        }
        mp_printf(&mp_plat_print, "%p\n", (void *)0x789f); // pointer
        mp_printf(&mp_plat_print, "%P\n", (void *)0x789f); // pointer uppercase
        mp_printf(&mp_plat_print, "%.2s %.3s '%4.4s' '%5.5q' '%.3q'\n", "abc", "abc", "abc", (qstr)MP_QSTR_True, (qstr)MP_QSTR_True); // fixed string precision
        mp_printf(&mp_plat_print, "%.*s\n", -1, "abc"); // negative string precision
        mp_printf(&mp_plat_print, "%b %b\n", 0, 1); // bools
        #ifndef NDEBUG
        mp_printf(&mp_plat_print, "%s\n", NULL); // null string
        #else
        mp_printf(&mp_plat_print, "(null)\n"); // without debugging mp_printf won't check for null
        #endif
        mp_printf(&mp_plat_print, "%d\n", 0x80000000); // should print signed
        mp_printf(&mp_plat_print, "%u\n", 0x80000000); // should print unsigned
        mp_printf(&mp_plat_print, "%x\n", 0x8000000f); // should print unsigned
        mp_printf(&mp_plat_print, "%X\n", 0x8000000f); // should print unsigned
        // note: storing the string in a variable is enough to prevent the
        // format string checker from checking this format string. Otherwise,
        // it would be a compile time diagnostic under the format string
        // checker.
        const char msg[] = "abc\n%";
        mp_printf(&mp_plat_print, msg); // string ends in middle of format specifier
        mp_printf(&mp_plat_print, "%%\n"); // literal % character
        mp_printf(&mp_plat_print, ".%-3s.\n", "a"); // left adjust

        // Check that all kinds of mp_printf arguments are parsed out
        // correctly, by having a char argument before and after each main type
        // of value that can be formatted.
        mp_printf(&mp_plat_print, "%c%%%c\n", '<', '>');
        mp_printf(&mp_plat_print, "%c%p%c\n", '<', (void *)0xaaaa, '>');
        mp_printf(&mp_plat_print, "%c%b%c\n", '<', true, '>');
        mp_printf(&mp_plat_print, "%c%d%c\n", '<', 0xaaaa, '>');
        mp_printf(&mp_plat_print, "%c%ld%c\n", '<', 0xaaaal, '>');
        mp_printf(&mp_plat_print, "%c" INT_FMT "%c\n", '<', (mp_int_t)0xaaaa, '>');
        mp_printf(&mp_plat_print, "%c%s%c\n", '<', "test", '>');
        mp_printf(&mp_plat_print, "%c%f%c\n", '<', MICROPY_FLOAT_CONST(1000.), '>');
        mp_printf(&mp_plat_print, "%c%q%c\n", '<', (qstr)MP_QSTR_True, '>');
        if (sizeof(mp_int_t) == 8) {
            mp_printf(&mp_plat_print, "%c%lld%c\n", '<', LLONG_MAX, '>');
        } else {
            mp_printf(&mp_plat_print, "<9223372036854775807>\n");
        }


    }

    // GC
    {
        mp_printf(&mp_plat_print, "# GC\n");

        // calling gc_free while GC is locked
        gc_lock();
        gc_free(NULL);
        gc_unlock();

        // using gc_realloc to resize to 0, which means free the memory
        void *p = gc_alloc(4, 0);
        mp_printf(&mp_plat_print, "%p\n", gc_realloc(p, 0, false));

        // using gc_realloc to resize a block with a finaliser, to test that
        // the block is relocated and the finaliser bit is copied
        p = gc_alloc(4, GC_ALLOC_FLAG_HAS_FINALISER);
        void *q = gc_alloc(4, 0);
        mp_printf(&mp_plat_print, "p==q:%d p-bits:%x q-bits:%x\n", p == q, gc_meta_bits(p), gc_meta_bits(q));
        void *p_realloc = gc_realloc(p, 128, true);
        mp_printf(&mp_plat_print, "p==p_realloc:%d p_realloc-bits:%x\n", p == p_realloc, gc_meta_bits(p_realloc));
        gc_free(p_realloc);
        gc_free(q);

        p = gc_alloc(4, GC_ALLOC_FLAG_CONTAINS_NO_GC_POINTERS);
        q = gc_alloc(4, 0);
        mp_printf(&mp_plat_print, "p==q:%d p-bits:%x q-bits:%x\n", p == q, gc_meta_bits(p), gc_meta_bits(q));
        p_realloc = gc_realloc(p, 128, true);
        mp_printf(&mp_plat_print, "p==p_realloc:%d p_realloc-bits:%x\n", p == p_realloc, gc_meta_bits(p_realloc));
        gc_buf_contains_ptrs((byte *)p_realloc + 64); // Pointer is not head of allocation
        mp_printf(&mp_plat_print, "p_realloc-bits:%x\n", gc_meta_bits(p_realloc));
        gc_buf_contains_ptrs(NULL); // Should be no-op
        gc_free(p_realloc);
        gc_free(q);

        // calling gc_nbytes with a non-heap pointer
        mp_printf(&mp_plat_print, "%d\n", (int)gc_nbytes(NULL));

        // test gc_info_fast
        void *p0 = gc_alloc(4, 0);
        void *p1 = gc_alloc(4, 0);
        void *p2 = gc_alloc(4, 0);

        // Create a hole
        gc_free(p1);

        gc_info_t info_slow;
        gc_info_t info_fast;

        gc_info(&info_slow);
        gc_info_fast(&info_fast);

        // Free allocs
        gc_free(p0);
        gc_free(p2);

        // Should be equal
        mp_printf(&mp_plat_print, "%d\n", info_slow.used == info_fast.used);
        mp_printf(&mp_plat_print, "%d\n", info_slow.free == info_fast.free);
    }

    // GC initialisation and allocation stress test, to check the logic behind ALLOC_TABLE_GAP_BYTE
    // (the following test should fail when ALLOC_TABLE_GAP_BYTE=0)
    {
        mp_printf(&mp_plat_print, "# GC part 2\n");

        // check the GC is unlocked and save its state
        assert(MP_STATE_THREAD(gc_lock_depth) == 0);
        mp_state_mem_t mp_state_mem_orig = mp_state_ctx.mem;

        // perform the test
        unsigned heap_size = 64 * MICROPY_BYTES_PER_GC_BLOCK;
        for (unsigned j = 0; j < 256 * MP_BYTES_PER_OBJ_WORD; ++j) {
            char *heap = calloc(heap_size, 1);
            gc_init(heap, heap + heap_size);

            m_malloc(MICROPY_BYTES_PER_GC_BLOCK);
            void *o = gc_alloc(MICROPY_BYTES_PER_GC_BLOCK, GC_ALLOC_FLAG_HAS_FINALISER);
            ((mp_obj_base_t *)o)->type = NULL; // ensure type is cleared so GC doesn't look for finaliser
            for (unsigned i = 0; i < heap_size / MICROPY_BYTES_PER_GC_BLOCK; ++i) {
                void *p = m_malloc_maybe(MICROPY_BYTES_PER_GC_BLOCK);
                if (!p) {
                    break;
                }
                *(void **)p = o;
                o = p;
            }
            gc_collect();
            free(heap);
            heap_size += MICROPY_BYTES_PER_GC_BLOCK / 16;
        }
        mp_printf(&mp_plat_print, "pass\n");

        // restore the GC state (the original heap)
        mp_state_ctx.mem = mp_state_mem_orig;
    }

    // GC realloc test, to check that growing a block in place into the last block of the heap
    // leaves gc_last_used_block as a valid (inclusive) block index
    {
        mp_printf(&mp_plat_print, "# GC part 3\n");

        // check the GC is unlocked and save its state
        assert(MP_STATE_THREAD(gc_lock_depth) == 0);
        mp_state_mem_t mp_state_mem_orig = mp_state_ctx.mem;

        unsigned heap_size = 64 * MICROPY_BYTES_PER_GC_BLOCK;
        char *heap = calloc(heap_size, 1);
        gc_init(heap, heap + heap_size);
        mp_state_mem_area_t *area = &MP_STATE_MEM(area);
        size_t n_blocks = (area->gc_pool_end - area->gc_pool_start) / MICROPY_BYTES_PER_GC_BLOCK;

        // grow a single block in place, one block at a time, until it fills the heap
        void *p = gc_alloc(MICROPY_BYTES_PER_GC_BLOCK, 0);
        size_t n = 1;
        while (gc_realloc(p, (n + 1) * MICROPY_BYTES_PER_GC_BLOCK, false) != NULL) {
            ++n;
        }
        mp_printf(&mp_plat_print, "%d\n", n == n_blocks);
        mp_printf(&mp_plat_print, "%d\n", area->gc_last_used_block < n_blocks);
        free(heap);

        // restore the GC state (the original heap)
        mp_state_ctx.mem = mp_state_mem_orig;
    }

    // tracked allocation
    {
        #define NUM_PTRS (8)
        #define NUM_BYTES (128)
        #define FLIP_POINTER(p) ((uint8_t *)((uintptr_t)(p) ^ 0x0f))

        mp_printf(&mp_plat_print, "# tracked allocation\n");
        mp_printf(&mp_plat_print, "m_tracked_head = %p\n", MP_STATE_VM(m_tracked_head));

        uint8_t *ptrs[NUM_PTRS];

        // allocate memory blocks
        for (size_t i = 0; i < NUM_PTRS; ++i) {
            ptrs[i] = m_tracked_calloc(1, NUM_BYTES);
            bool all_zero = true;
            for (size_t j = 0; j < NUM_BYTES; ++j) {
                if (ptrs[i][j] != 0) {
                    all_zero = false;
                    break;
                }
                ptrs[i][j] = j;
            }
            mp_printf(&mp_plat_print, "%d %d\n", (int)i, (int)all_zero);

            // hide the pointer from the GC and collect
            ptrs[i] = FLIP_POINTER(ptrs[i]);
            gc_collect();
        }

        // resize one of the blocks
        void *before = ptrs[1];
        ptrs[1] = FLIP_POINTER(m_tracked_realloc(FLIP_POINTER(ptrs[1]), 2 * NUM_BYTES));
        void *after = ptrs[1];
        bool location_changed = before != after;
        mp_printf(&mp_plat_print, "%d\n", location_changed);

        // check the memory blocks have the correct content
        for (size_t i = 0; i < NUM_PTRS; ++i) {
            bool correct_contents = true;
            for (size_t j = 0; j < NUM_BYTES; ++j) {
                if (FLIP_POINTER(ptrs[i])[j] != j) {
                    correct_contents = false;
                    break;
                }
            }
            mp_printf(&mp_plat_print, "%d %d\n", (int)i, (int)correct_contents);
        }

        // free the memory blocks
        for (size_t i = 0; i < NUM_PTRS; ++i) {
            m_tracked_free(FLIP_POINTER(ptrs[i]));
        }

        mp_printf(&mp_plat_print, "m_tracked_head = %p\n", MP_STATE_VM(m_tracked_head));

        // Test realloc with black-box behavioral testing
        mp_printf(&mp_plat_print, "# tracked realloc\n");

        // Test 1: Basic realloc with data preservation
        uint8_t *test_ptr = m_tracked_calloc(1, 32);
        for (int i = 0; i < 32; i++) {
            test_ptr[i] = i;
        }

        test_ptr = m_tracked_realloc(test_ptr, 64);  // Grow
        bool data_preserved = (test_ptr[0] == 0 && test_ptr[31] == 31);
        mp_printf(&mp_plat_print, "grow preserves data: %d\n", data_preserved);

        test_ptr = m_tracked_realloc(test_ptr, 16);  // Shrink
        bool shrink_ok = (test_ptr[0] == 0 && test_ptr[15] == 15);
        mp_printf(&mp_plat_print, "shrink preserves data: %d\n", shrink_ok);

        m_tracked_free(test_ptr);

        // Test 2: Multiple allocations + reallocs + GC stability
        uint8_t *realloc_ptrs[5];
        for (int i = 0; i < 5; i++) {
            realloc_ptrs[i] = m_tracked_calloc(1, 32);
            realloc_ptrs[i][0] = 'A' + i;  // Mark each
        }

        // Realloc some in different positions
        realloc_ptrs[0] = m_tracked_realloc(realloc_ptrs[0], 64);  // First allocated (tail of list)
        realloc_ptrs[2] = m_tracked_realloc(realloc_ptrs[2], 64);  // Middle
        realloc_ptrs[4] = m_tracked_realloc(realloc_ptrs[4], 64);  // Last allocated (head of list)

        // Run GC - if list corrupted, this might crash/fail
        gc_collect();

        // Verify markers intact
        bool markers_ok = true;
        for (int i = 0; i < 5; i++) {
            if (realloc_ptrs[i][0] != 'A' + i) {
                markers_ok = false;
                break;
            }
        }
        mp_printf(&mp_plat_print, "realloc gc stable: %d\n", markers_ok);

        // Cleanup
        for (int i = 0; i < 5; i++) {
            m_tracked_free(realloc_ptrs[i]);
        }

        // Test 3: Edge cases
        uint8_t *null_alloc = m_tracked_realloc(NULL, 32);
        null_alloc[0] = 'X';
        mp_printf(&mp_plat_print, "realloc(NULL) ok: %d\n", null_alloc[0] == 'X');

        void *free_result = m_tracked_realloc(null_alloc, 0);
        mp_printf(&mp_plat_print, "realloc(ptr, 0) returns NULL: %d\n", free_result == NULL);

        mp_printf(&mp_plat_print, "m_tracked_head after cleanup: %p\n", MP_STATE_VM(m_tracked_head));
    }

    // vstr
    {
        mp_printf(&mp_plat_print, "# vstr\n");
        vstr_t *vstr = vstr_new(16);
        vstr_hint_size(vstr, 32);
        vstr_add_str(vstr, "ts");
        vstr_ins_byte(vstr, 1, 'e');
        vstr_ins_char(vstr, 3, 't');
        vstr_ins_char(vstr, 10, 's');
        mp_printf(&mp_plat_print, "%.*s\n", (int)vstr->len, vstr->buf);

        vstr_cut_head_bytes(vstr, 2);
        mp_printf(&mp_plat_print, "%.*s\n", (int)vstr->len, vstr->buf);

        vstr_cut_tail_bytes(vstr, 10);
        mp_printf(&mp_plat_print, "%.*s\n", (int)vstr->len, vstr->buf);

        vstr_printf(vstr, "t%cst", 'e');
        mp_printf(&mp_plat_print, "%.*s\n", (int)vstr->len, vstr->buf);

        vstr_cut_out_bytes(vstr, 3, 10);
        mp_printf(&mp_plat_print, "%.*s\n", (int)vstr->len, vstr->buf);

        VSTR_FIXED(fix, 4);
        nlr_buf_t nlr;
        if (nlr_push(&nlr) == 0) {
            vstr_add_str(&fix, "large");
            nlr_pop();
        } else {
            mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(nlr.ret_val));
        }

        fix.len = fix.alloc;
        if (nlr_push(&nlr) == 0) {
            vstr_null_terminated_str(&fix);
            nlr_pop();
        } else {
            mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(nlr.ret_val));
        }
    }

    // repl autocomplete
    {
        mp_printf(&mp_plat_print, "# repl\n");

        const char *str;
        size_t len = mp_repl_autocomplete("__n", 3, &mp_plat_print, &str); // expect "ame__"
        mp_printf(&mp_plat_print, "%.*s\n", (int)len, str);

        len = mp_repl_autocomplete("im", 2,  &mp_plat_print, &str); // expect "port"
        mp_printf(&mp_plat_print, "%.*s\n", (int)len, str);
        mp_repl_autocomplete("import ", 7,  &mp_plat_print, &str); // expect the list of builtins
        len = mp_repl_autocomplete("import ti", 9,  &mp_plat_print, &str); // expect "me"
        mp_printf(&mp_plat_print, "%.*s\n", (int)len, str);
        mp_repl_autocomplete("import m", 8,  &mp_plat_print, &str); // expect "micropython machine math"

        mp_store_global(MP_QSTR_sys, mp_import_name(MP_QSTR_sys, mp_const_none, MP_OBJ_NEW_SMALL_INT(0)));
        mp_repl_autocomplete("sys.", 4, &mp_plat_print, &str); // expect dir(sys)
        len = mp_repl_autocomplete("sys.impl", 8, &mp_plat_print, &str); // expect "ementation"
        mp_printf(&mp_plat_print, "%.*s\n", (int)len, str);
    }

    // attrtuple
    {
        mp_printf(&mp_plat_print, "# attrtuple\n");

        static const qstr fields[] = {MP_QSTR_start, MP_QSTR_stop, MP_QSTR_step};
        static const mp_obj_t items[] = {MP_OBJ_NEW_SMALL_INT(1), MP_OBJ_NEW_SMALL_INT(2), MP_OBJ_NEW_SMALL_INT(3)};
        mp_obj_print_helper(&mp_plat_print, mp_obj_new_attrtuple(fields, 3, items), PRINT_REPR);
        mp_printf(&mp_plat_print, "\n");
    }

    // str
    {
        mp_printf(&mp_plat_print, "# str\n");

        // intern string
        mp_printf(&mp_plat_print, "%d\n", mp_obj_is_qstr(mp_obj_str_intern(mp_obj_new_str_from_cstr("intern me"))));
    }

    // bytearray
    {
        mp_printf(&mp_plat_print, "# bytearray\n");

        // create a bytearray via mp_obj_new_bytearray
        mp_buffer_info_t bufinfo;
        mp_get_buffer_raise(mp_obj_new_bytearray(4, "data"), &bufinfo, MP_BUFFER_RW);
        mp_printf(&mp_plat_print, "%.*s\n", (int)bufinfo.len, bufinfo.buf);
    }

    // mpz
    {
        mp_printf(&mp_plat_print, "# mpz\n");

        mp_uint_t value;
        mpz_t mpz;
        mpz_init_zero(&mpz);

        // mpz_as_uint_checked, with success
        mpz_set_from_int(&mpz, 12345678);
        mp_printf(&mp_plat_print, "%d\n", mpz_as_uint_checked(&mpz, &value));
        mp_printf(&mp_plat_print, "%d\n", (int)value);

        // mpz_as_uint_checked, with negative arg
        mpz_set_from_int(&mpz, -1);
        mp_printf(&mp_plat_print, "%d\n", mpz_as_uint_checked(&mpz, &value));

        // mpz_as_uint_checked, with overflowing arg
        mpz_set_from_int(&mpz, 1);
        mpz_shl_inpl(&mpz, &mpz, 70);
        mp_printf(&mp_plat_print, "%d\n", mpz_as_uint_checked(&mpz, &value));

        // mpz_set_from_float with inf as argument
        mpz_set_from_float(&mpz, 1.0 / 0.0);
        mpz_as_uint_checked(&mpz, &value);
        mp_printf(&mp_plat_print, "%d\n", (int)value);

        // mpz_set_from_float with 0 as argument
        mpz_set_from_float(&mpz, 0);
        mpz_as_uint_checked(&mpz, &value);
        mp_printf(&mp_plat_print, "%d\n", (int)value);

        // mpz_set_from_float with 0<x<1 as argument
        mpz_set_from_float(&mpz, 1e-10);
        mpz_as_uint_checked(&mpz, &value);
        mp_printf(&mp_plat_print, "%d\n", (int)value);

        // mpz_set_from_float with 1<=x<2 as argument
        mpz_set_from_float(&mpz, 1.5);
        mpz_as_uint_checked(&mpz, &value);
        mp_printf(&mp_plat_print, "%d\n", (int)value);

        // mpz_set_from_float with 2<x as argument
        mpz_set_from_float(&mpz, 12345);
        mpz_as_uint_checked(&mpz, &value);
        mp_printf(&mp_plat_print, "%d\n", (int)value);

        // mpz_mul_inpl with dest==rhs, lhs!=rhs
        mpz_t mpz2;
        mpz_set_from_int(&mpz, 2);
        mpz_init_from_int(&mpz2, 3);
        mpz_mul_inpl(&mpz, &mpz2, &mpz);
        mpz_as_uint_checked(&mpz, &value);
        mp_printf(&mp_plat_print, "%d\n", (int)value);

        // mpz_not_inpl with argument==0, testing ~0
        mpz_set_from_int(&mpz, 0);
        mpz_not_inpl(&mpz, &mpz);
        mp_int_t value_signed;
        mpz_as_int_checked(&mpz, &value_signed);
        mp_printf(&mp_plat_print, "%d\n", (int)value_signed);

        // hash the zero mpz integer
        mpz_set_from_int(&mpz, 0);
        mp_printf(&mp_plat_print, "%d\n", (int)mpz_hash(&mpz));

        // convert the mpz zero integer to int
        mp_printf(&mp_plat_print, "%d\n", mpz_as_int_checked(&mpz, &value_signed));
        mp_printf(&mp_plat_print, "%d\n", (int)value_signed);

        // mpz_set_from_float with 0 as argument
        mpz_set_from_float(&mpz, 0);
        mp_printf(&mp_plat_print, "%f\n", mpz_as_float(&mpz));

        // convert a large integer value (stored in a mpz) to mp_uint_t and to ll;
        mp_obj_t obj_bigint = mp_obj_new_int_from_uint((mp_uint_t)0xdeadbeef);
        mp_printf(&mp_plat_print, "%x\n", (int)mp_obj_get_uint(obj_bigint));
        obj_bigint = mp_obj_new_int_from_ll(0xc0ffee777c0ffeell);
        long long value_ll = mp_obj_get_ll(obj_bigint);
        mp_printf(&mp_plat_print, "%x%08x\n", (uint32_t)(value_ll >> 32), (uint32_t)value_ll);

        // convert a large integer value (stored via a struct object) to uint and to ll
        // `deadbeef` global is an uctypes.struct defined by extra_coverage.py
        obj_bigint = mp_load_global(MP_QSTR_deadbeef);
        mp_printf(&mp_plat_print, "%x\n", (int)mp_obj_get_uint(obj_bigint));
        value_ll = mp_obj_get_ll(obj_bigint);
        mp_printf(&mp_plat_print, "%x%08x\n", (uint32_t)(value_ll >> 32), (uint32_t)value_ll);

        // convert a smaller integer value to mp_uint_t and to ll
        obj_bigint = mp_obj_new_int_from_uint(0xc0ffee);
        mp_printf(&mp_plat_print, "%x\n", (int)mp_obj_get_uint(obj_bigint));
        value_ll = mp_obj_get_ll(obj_bigint);
        mp_printf(&mp_plat_print, "%x%08x\n", (uint32_t)(value_ll >> 32), (uint32_t)value_ll);
    }

    // list argument helpers
    {
        mp_printf(&mp_plat_print, "# list argument helpers\n");

        // Create a list to test with
        mp_obj_t list_items[] = { mp_const_none, MP_OBJ_NEW_SMALL_INT(77), mp_obj_new_str_from_cstr("hello") };
        size_t list_len = MP_ARRAY_SIZE(list_items);
        mp_obj_t list = mp_obj_new_list(list_len, list_items);

        // mp_obj_list_ensure
        nlr_buf_t nlr;
        if (nlr_push(&nlr) == 0) {
            mp_obj_list_ensure(MP_OBJ_NEW_SMALL_INT(-1), 5); // Not a list
            nlr_pop();
        } else {
            mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(nlr.ret_val));
        }

        if (nlr_push(&nlr) == 0) {
            mp_obj_list_ensure(list, list_len + 2); // List shorter than minimum length
            nlr_pop();
        } else {
            mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(nlr.ret_val));
        }

        mp_obj_list_t *as_ptr = mp_obj_list_ensure(list, list_len);  // Acceptable!
        mp_printf(&mp_plat_print, "mp_obj_list_ensure same list? %d\n", MP_OBJ_TO_PTR(list) == as_ptr);

        // mp_obj_list_optional_arg()
        as_ptr = mp_obj_list_optional_arg(list, list_len);
        mp_printf(&mp_plat_print, "mp_obj_list_optional_arg same list? %d\n", MP_OBJ_TO_PTR(list) == as_ptr);

        as_ptr = mp_obj_list_optional_arg(mp_const_none, list_len);
        mp_printf(&mp_plat_print, "mp_obj_list_optional_arg new list len " SIZE_FMT "\n", as_ptr->len);

        as_ptr = mp_obj_list_optional_arg(MP_OBJ_NULL, list_len);
        mp_printf(&mp_plat_print, "mp_obj_list_optional_arg new list from NULL len " SIZE_FMT "\n", as_ptr->len);
    }

    // runtime utils
    {
        mp_printf(&mp_plat_print, "# runtime utils\n");

        // call mp_call_function_1_protected
        mp_call_function_1_protected(MP_OBJ_FROM_PTR(&mp_builtin_abs_obj), MP_OBJ_NEW_SMALL_INT(1));
        // call mp_call_function_1_protected with invalid args
        mp_call_function_1_protected(MP_OBJ_FROM_PTR(&mp_builtin_abs_obj), mp_obj_new_str_from_cstr("abc"));

        // call mp_call_function_2_protected
        mp_call_function_2_protected(MP_OBJ_FROM_PTR(&mp_builtin_divmod_obj), MP_OBJ_NEW_SMALL_INT(1), MP_OBJ_NEW_SMALL_INT(1));
        // call mp_call_function_2_protected with invalid args
        mp_call_function_2_protected(MP_OBJ_FROM_PTR(&mp_builtin_divmod_obj), mp_obj_new_str_from_cstr("abc"), mp_obj_new_str_from_cstr("abc"));

        // mp_obj_int_get_checked with mp_obj_int_t that has a value that is a small integer
        mp_printf(&mp_plat_print, "%d\n", (int)mp_obj_int_get_checked(MP_OBJ_FROM_PTR(mp_obj_int_new_mpz())));

        // mp_obj_int_get_uint_checked with non-negative small-int
        mp_printf(&mp_plat_print, "%d\n", (int)mp_obj_int_get_uint_checked(MP_OBJ_NEW_SMALL_INT(1)));

        // mp_obj_int_get_uint_checked with non-negative big-int
        mp_printf(&mp_plat_print, "%d\n", (int)mp_obj_int_get_uint_checked(mp_obj_new_int_from_ll(2)));

        // mp_obj_int_get_uint_checked with negative small-int (should raise exception)
        nlr_buf_t nlr;
        if (nlr_push(&nlr) == 0) {
            mp_obj_int_get_uint_checked(MP_OBJ_NEW_SMALL_INT(-1));
            nlr_pop();
        } else {
            mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(nlr.ret_val));
        }

        // mp_obj_int_get_uint_checked with negative big-int (should raise exception)
        if (nlr_push(&nlr) == 0) {
            mp_obj_int_get_uint_checked(mp_obj_new_int_from_ll(-2));
            nlr_pop();
        } else {
            mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(nlr.ret_val));
        }

        // mp_obj_get_uint from a non-int object (should raise exception)
        if (nlr_push(&nlr) == 0) {
            mp_obj_get_uint(mp_const_none);
            nlr_pop();
        } else {
            mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(nlr.ret_val));
        }

        // mp_obj_int_get_ll from a non-int object (should raise exception)
        if (nlr_push(&nlr) == 0) {
            mp_obj_get_ll(mp_const_none);
            nlr_pop();
        } else {
            mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(nlr.ret_val));
        }

        // call mp_obj_new_exception_args (it's a part of the public C API and not used in the core)
        mp_obj_print_exception(&mp_plat_print, mp_obj_new_exception_args(&mp_type_ValueError, 0, NULL));
    }

    // warning
    {
        mp_emitter_warning(MP_PASS_CODE_SIZE, "test");
    }

    // VM
    {
        mp_printf(&mp_plat_print, "# VM\n");

        // call mp_execute_bytecode with invalid bytecode (should raise NotImplementedError)
        mp_module_context_t context;
        mp_obj_fun_bc_t fun_bc;
        fun_bc.context = &context;
        fun_bc.child_table = NULL;
        fun_bc.bytecode = (const byte *)"\x01"; // just needed for n_state
        #if MICROPY_PY_SYS_SETTRACE
        struct _mp_raw_code_t rc = {};
        fun_bc.rc = &rc;
        #endif
        mp_code_state_t *code_state = m_new_obj_var(mp_code_state_t, state, mp_obj_t, 1);
        code_state->fun_bc = &fun_bc;
        code_state->ip = (const byte *)"\x00"; // just needed for an invalid opcode
        code_state->sp = &code_state->state[0];
        code_state->exc_sp_idx = 0;
        code_state->old_globals = NULL;
        #if MICROPY_STACKLESS
        code_state->prev = NULL;
        #endif
        #if MICROPY_PY_SYS_SETTRACE
        code_state->prev_state = NULL;
        code_state->frame = NULL;
        #endif

        mp_vm_return_kind_t ret = mp_execute_bytecode(code_state, MP_OBJ_NULL);
        mp_printf(&mp_plat_print, "%d %d\n", (int)ret, mp_obj_get_type(code_state->state[0]) == &mp_type_NotImplementedError);
    }

    // scheduler
    {
        mp_printf(&mp_plat_print, "# scheduler\n");

        // lock scheduler
        mp_sched_lock();

        // schedule multiple callbacks; last one should fail
        for (int i = 0; i < 5; ++i) {
            mp_printf(&mp_plat_print, "sched(%d)=%d\n", i, mp_sched_schedule(MP_OBJ_FROM_PTR(&mp_builtin_print_obj), MP_OBJ_NEW_SMALL_INT(i)));
        }

        // test nested locking/unlocking
        mp_sched_lock();
        mp_sched_unlock();

        // shouldn't do anything while scheduler is locked
        mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);

        // unlock scheduler
        mp_sched_unlock();
        mp_printf(&mp_plat_print, "unlocked\n");

        // drain pending callbacks, and test mp_event_wait_ms()
        while (mp_sched_num_pending()) {
            mp_event_wait_ms(1);
        }

        // test mp_event_wait_indefinite(), raising the wake event first so the
        // wait has something to return on
        mp_hal_signal_event();
        mp_event_wait_indefinite();

        // setting the keyboard interrupt and raising it during mp_handle_pending
        mp_sched_keyboard_interrupt();
        nlr_buf_t nlr;
        if (nlr_push(&nlr) == 0) {
            mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);
            nlr_pop();
        } else {
            mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(nlr.ret_val));
        }

        // setting the keyboard interrupt (twice) and cancelling it during mp_handle_pending
        mp_sched_keyboard_interrupt();
        mp_sched_keyboard_interrupt();
        mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_CLEAR_EXCEPTIONS);

        // setting keyboard interrupt and a pending event (intr should be handled first)
        mp_sched_schedule(MP_OBJ_FROM_PTR(&mp_builtin_print_obj), MP_OBJ_NEW_SMALL_INT(10));
        mp_sched_keyboard_interrupt();
        if (nlr_push(&nlr) == 0) {
            mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);
            nlr_pop();
        } else {
            mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(nlr.ret_val));
        }
        mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);

        coverage_sched_function_continue = true;
        mp_sched_schedule_node(&mp_coverage_sched_node, coverage_sched_function);
        for (int i = 0; i < 3; ++i) {
            mp_printf(&mp_plat_print, "loop\n");
            mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);
        }
        // Clear this flag to prevent the function scheduling itself again
        coverage_sched_function_continue = false;
        // Will only run the first time through this loop, then not scheduled again
        for (int i = 0; i < 3; ++i) {
            mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);
        }
    }

    // ringbuf
    {
        byte buf[100];
        ringbuf_t ringbuf = {buf, sizeof(buf), 0, 0};

        mp_printf(&mp_plat_print, "# ringbuf\n");

        // Single-byte put/get with empty ringbuf.
        mp_printf(&mp_plat_print, "%d %d\n", (int)ringbuf_free(&ringbuf), (int)ringbuf_avail(&ringbuf));
        ringbuf_put(&ringbuf, 22);
        mp_printf(&mp_plat_print, "%d %d\n", (int)ringbuf_free(&ringbuf), (int)ringbuf_avail(&ringbuf));
        mp_printf(&mp_plat_print, "%d\n", ringbuf_get(&ringbuf));
        mp_printf(&mp_plat_print, "%d %d\n", (int)ringbuf_free(&ringbuf), (int)ringbuf_avail(&ringbuf));

        // Two-byte put/get with empty ringbuf.
        ringbuf_put16(&ringbuf, 0xaa55);
        mp_printf(&mp_plat_print, "%d %d\n", (int)ringbuf_free(&ringbuf), (int)ringbuf_avail(&ringbuf));
        mp_printf(&mp_plat_print, "%04x\n", ringbuf_get16(&ringbuf));
        mp_printf(&mp_plat_print, "%d %d\n", (int)ringbuf_free(&ringbuf), (int)ringbuf_avail(&ringbuf));

        // Two-byte put with full ringbuf.
        for (int i = 0; i < 99; ++i) {
            ringbuf_put(&ringbuf, i);
        }
        mp_printf(&mp_plat_print, "%d %d\n", (int)ringbuf_free(&ringbuf), (int)ringbuf_avail(&ringbuf));
        mp_printf(&mp_plat_print, "%d\n", ringbuf_put16(&ringbuf, 0x11bb));
        // Two-byte put with one byte free.
        ringbuf_get(&ringbuf);
        mp_printf(&mp_plat_print, "%d %d\n", (int)ringbuf_free(&ringbuf), (int)ringbuf_avail(&ringbuf));
        mp_printf(&mp_plat_print, "%d\n", ringbuf_put16(&ringbuf, 0x3377));
        ringbuf_get(&ringbuf);
        mp_printf(&mp_plat_print, "%d %d\n", (int)ringbuf_free(&ringbuf), (int)ringbuf_avail(&ringbuf));
        mp_printf(&mp_plat_print, "%d\n", ringbuf_put16(&ringbuf, 0xcc99));
        for (int i = 0; i < 97; ++i) {
            ringbuf_get(&ringbuf);
        }
        mp_printf(&mp_plat_print, "%04x\n", ringbuf_get16(&ringbuf));
        mp_printf(&mp_plat_print, "%d %d\n", (int)ringbuf_free(&ringbuf), (int)ringbuf_avail(&ringbuf));

        // Two-byte put with wrap around on first byte:
        ringbuf.iput = 0;
        ringbuf.iget = 0;
        for (int i = 0; i < 99; ++i) {
            ringbuf_put(&ringbuf, i);
            ringbuf_get(&ringbuf);
        }
        mp_printf(&mp_plat_print, "%d\n", ringbuf_put16(&ringbuf, 0x11bb));
        mp_printf(&mp_plat_print, "%04x\n", ringbuf_get16(&ringbuf));

        // Two-byte put with wrap around on second byte:
        ringbuf.iput = 0;
        ringbuf.iget = 0;
        for (int i = 0; i < 98; ++i) {
            ringbuf_put(&ringbuf, i);
            ringbuf_get(&ringbuf);
        }
        mp_printf(&mp_plat_print, "%d\n", ringbuf_put16(&ringbuf, 0x22ff));
        mp_printf(&mp_plat_print, "%04x\n", ringbuf_get16(&ringbuf));

        // Two-byte get from empty ringbuf.
        ringbuf.iput = 0;
        ringbuf.iget = 0;
        mp_printf(&mp_plat_print, "%d\n", ringbuf_get16(&ringbuf));

        // Two-byte get from ringbuf with one byte available.
        ringbuf.iput = 0;
        ringbuf.iget = 0;
        ringbuf_put(&ringbuf, 0xaa);
        mp_printf(&mp_plat_print, "%d\n", ringbuf_get16(&ringbuf));

        // ringbuf_put_bytes() / ringbuf_get_bytes() functions.
        ringbuf.iput = 0;
        ringbuf.iget = 0;
        uint8_t *put = (uint8_t *)"abc123";
        uint8_t get[7] = {0};
        mp_printf(&mp_plat_print, "%d\n", ringbuf_put_bytes(&ringbuf, put, 7));
        mp_printf(&mp_plat_print, "%d\n", ringbuf_get_bytes(&ringbuf, get, 7));
        mp_printf(&mp_plat_print, "%s\n", get);
        // Prefill ringbuffer.
        for (size_t i = 0; i < sizeof(buf) - 3; ++i) {
            ringbuf_put(&ringbuf, i);
        }
        // Should fail - too full.
        mp_printf(&mp_plat_print, "%d\n", ringbuf_put_bytes(&ringbuf, put, 7));
        // Should fail - buffer too big.
        uint8_t large[sizeof(buf) + 5] = {0};
        mp_printf(&mp_plat_print, "%d\n", ringbuf_put_bytes(&ringbuf, large, sizeof(large)));
    }

    // pairheap
    {
        mp_printf(&mp_plat_print, "# pairheap\n");

        // Basic case.
        int t0[] = {0, 2, 1, 3};
        pairheap_test(MP_ARRAY_SIZE(t0), t0);

        // All pushed in reverse order.
        int t1[] = {7, 6, 5, 4, 3, 2, 1, 0};
        pairheap_test(MP_ARRAY_SIZE(t1), t1);

        // Basic deletion.
        int t2[] = {1, -1, -1, 1, 2, -2, 2, 3, -3};
        pairheap_test(MP_ARRAY_SIZE(t2), t2);

        // Deletion of first child that has next node (the -3).
        int t3[] = {1, 2, 3, 4, -1, -3};
        pairheap_test(MP_ARRAY_SIZE(t3), t3);

        // Deletion of node that's not first child (the -2).
        int t4[] = {1, 2, 3, 4, -2};
        pairheap_test(MP_ARRAY_SIZE(t4), t4);

        // Deletion of node that's not first child and has children (the -3).
        int t5[] = {3, 4, 5, 1, 2, -3};
        pairheap_test(MP_ARRAY_SIZE(t5), t5);
    }

    // mp_obj_is_type and derivatives
    {
        mp_printf(&mp_plat_print, "# mp_obj_is_type\n");

        // mp_obj_is_bool accepts only booleans
        mp_printf(&mp_plat_print, "%d %d\n", mp_obj_is_bool(mp_const_true), mp_obj_is_bool(mp_const_false));
        mp_printf(&mp_plat_print, "%d %d\n", mp_obj_is_bool(MP_OBJ_NEW_SMALL_INT(1)), mp_obj_is_bool(mp_const_none));

        // mp_obj_is_integer accepts ints and booleans
        mp_printf(&mp_plat_print, "%d %d\n", mp_obj_is_integer(MP_OBJ_NEW_SMALL_INT(1)), mp_obj_is_integer(mp_obj_new_int_from_ll(1)));
        mp_printf(&mp_plat_print, "%d %d\n", mp_obj_is_integer(mp_const_true), mp_obj_is_integer(mp_const_false));
        mp_printf(&mp_plat_print, "%d %d\n", mp_obj_is_integer(mp_obj_new_str_from_cstr("1")), mp_obj_is_integer(mp_const_none));

        // mp_obj_is_int accepts small int and object ints
        mp_printf(&mp_plat_print, "%d %d\n", mp_obj_is_int(MP_OBJ_NEW_SMALL_INT(1)), mp_obj_is_int(mp_obj_new_int_from_ll(1)));
    }

    // Legacy stackctrl.h API, this has been replaced by cstack.h
    {
        mp_printf(&mp_plat_print, "# stackctrl\n");
        char *old_stack_top = MP_STATE_THREAD(stack_top);
        size_t old_stack_limit = 0;
        size_t new_stack_limit = SIZE_MAX;
        #if MICROPY_STACK_CHECK
        old_stack_limit = MP_STATE_THREAD(stack_limit);
        MP_STACK_CHECK();
        #endif

        mp_stack_ctrl_init(); // Will set stack top incorrectly
        mp_stack_set_top(old_stack_top); // ... and restore it

        #if MICROPY_STACK_CHECK
        mp_stack_set_limit(MP_STATE_THREAD(stack_limit));
        MP_STACK_CHECK();
        new_stack_limit = MP_STATE_THREAD(stack_limit);
        #endif

        // Nothing should have changed
        mp_printf(&mp_plat_print, "%d %d\n",
            old_stack_top == MP_STATE_THREAD(stack_top),
            MICROPY_STACK_CHECK == 0 || old_stack_limit == new_stack_limit);
    }

    mp_printf(&mp_plat_print, "# end coverage.c\n");

    mp_obj_streamtest_t *s = mp_obj_malloc(mp_obj_streamtest_t, &mp_type_stest_fileio);
    s->buf = NULL;
    s->len = 0;
    s->pos = 0;
    s->error_code = 0;
    mp_obj_streamtest_t *s2 = mp_obj_malloc(mp_obj_streamtest_t, &mp_type_stest_textio2);

    // return a tuple of data for testing on the Python side
    mp_obj_t items[] = {MP_OBJ_FROM_PTR(&str_no_hash_obj), MP_OBJ_FROM_PTR(&bytes_no_hash_obj), MP_OBJ_FROM_PTR(s), MP_OBJ_FROM_PTR(s2)};
    return mp_obj_new_tuple(MP_ARRAY_SIZE(items), items);
}
MP_DEFINE_CONST_FUN_OBJ_0(extra_coverage_obj, extra_coverage);

#endif
