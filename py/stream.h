/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2013, 2014 Damien P. George
 * Copyright (c) 2014-2016 Paul Sokolovsky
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
#ifndef MICROPY_INCLUDED_PY_STREAM_H
#define MICROPY_INCLUDED_PY_STREAM_H

#include "py/mpconfig.h"
#include "py/obj.h"
#include "py/mperrno.h"

#define MP_STREAM_ERROR ((mp_uint_t)-1)

// Stream ioctl request codes
#define MP_STREAM_FLUSH             (1)
#define MP_STREAM_SEEK              (2)
#define MP_STREAM_POLL              (3)
#define MP_STREAM_CLOSE             (4)
#define MP_STREAM_TIMEOUT           (5)  // Get/set timeout (single op)
#define MP_STREAM_GET_OPTS          (6)  // Get stream options
#define MP_STREAM_SET_OPTS          (7)  // Set stream options
#define MP_STREAM_GET_DATA_OPTS     (8)  // Get data/message options
#define MP_STREAM_SET_DATA_OPTS     (9)  // Set data/message options
#define MP_STREAM_GET_FILENO        (10) // Get fileno of underlying file
#define MP_STREAM_GET_BUFFER_SIZE   (11) // Get preferred buffer size for file
#if MICROPY_STREAMS_DELEGATE_ERROR
#define MP_STREAM_RAISE_ERROR       (12) // Raise an error with detailed error string
#endif
// Allocated unconditionally: 12 is already conditional on
// MICROPY_STREAMS_DELEGATE_ERROR, and a second config-dependent ioctl number
// would make the numbering fragile.
#define MP_STREAM_SET_EVENT_SOURCE  (13) // Declare the stream's wake source(s); see mp_stream_event_source_t

// These poll ioctl values are compatible with Linux
#define MP_STREAM_POLL_RD       (0x0001)
#define MP_STREAM_POLL_WR       (0x0004)
#define MP_STREAM_POLL_ERR      (0x0008)
#define MP_STREAM_POLL_HUP      (0x0010)
#define MP_STREAM_POLL_NVAL     (0x0020)

// Argument structure for MP_STREAM_SEEK
struct mp_stream_seek_t {
    // If whence == MP_SEEK_SET, offset should be treated as unsigned.
    // This allows dealing with full-width stream sizes (16, 32, 64,
    // etc. bits). For other seek types, should be treated as signed.
    mp_off_t offset;
    int whence;
};

// seek ioctl "whence" values
#define MP_SEEK_SET (0)
#define MP_SEEK_CUR (1)
#define MP_SEEK_END (2)

// Wake source flags returned by MP_STREAM_SET_EVENT_SOURCE. Unsupported
// streams conventionally return MP_STREAM_ERROR with MP_EINVAL. POSIX poll
// probes GET_FILENO first and retains that fd unless Register returns
// SOURCE_FD with a non-negative fd. With zero flags that fd is authoritative;
// with nonzero flags it is authoritative only with FD_IS_READINESS, otherwise
// fd_events sets its wake direction. Non-POSIX poll cannot watch fd properties:
// sets containing SOURCE_SIGNAL use bounded polling if any entry also declares
// SOURCE_FD or lacks a reliable wake. Sets without SOURCE_SIGNAL retain the
// port's existing wait behaviour.
#define MP_STREAM_EVENT_SOURCE_FD        (0x01) // fd in .fd should be watched
#define MP_STREAM_EVENT_SOURCE_SIGNAL    (0x02) // stream will call cb(ctx)
#define MP_STREAM_EVENT_FD_IS_READINESS  (0x04) // fd revents ARE readiness; skip my POLL
#define MP_STREAM_EVENT_FD_DYNAMIC       (0x08) // refresh fd_events before poll

// FD_IS_READINESS together with SOURCE_SIGNAL is not a useful combination: an entry whose
// readiness comes straight from its own fd (FD_IS_READINESS) never has its MP_STREAM_POLL
// ioctl consulted by the wait loop, so a callback armed through SOURCE_SIGNAL on the same
// registration is never the thing that ends up reporting readiness for it. A driver should
// declare one or the other, not both.
// Do not combine FD_IS_READINESS and FD_DYNAMIC: refresh writes fd_events
// directly to the kernel mask, but fd revents are then reported as readiness.
// SOURCE_FD names a wake fd; fd_events can differ from requested events.
// Without FD_DYNAMIC its direction must stay valid for the registration.
// The selected fd number must stay open and unchanged while registered;
// remove it from all poll sets before closing it. Refresh cannot replace it.
// Declare every source needed to observe readiness changes.

// Cadences for MP_STREAM_SET_EVENT_SOURCE, distinguished by .op. cb == NULL
// is not sufficient to tell Refresh and Unregister apart, since Refresh also
// passes cb == NULL to avoid disturbing an existing arm.
#define MP_STREAM_EVENT_OP_REGISTER   (0) // entering the poll set
#define MP_STREAM_EVENT_OP_REFRESH    (1) // re-querying fd_events before a block
#define MP_STREAM_EVENT_OP_UNREGISTER (2) // leaving the poll set

// Argument structure for MP_STREAM_SET_EVENT_SOURCE, passed as a pointer via
// the ioctl's uintptr_t arg. .op selects one of three cadences:
//   OP_REGISTER:   called in VM context, where allocation is permitted, when the
//                  object first enters a poll set. Return fd, fd_events and flags;
//                  retain cb/ctx if SOURCE_SIGNAL. events is a snapshot: modifying
//                  an existing entry does not call Register again.
//   OP_REFRESH:    before each poll for an armed FD_DYNAMIC entry with an fd.
//                  A readiness check may have run first, including one that
//                  found readiness. Only fd_events is used; do not change
//                  the retained cb/ctx.
//   OP_UNREGISTER: called at most once per successful SOURCE_SIGNAL registration,
//                  on explicit removal, with cb/ctx NULL and events zero. A poll
//                  set has no finaliser.
// Register and Refresh must not register or unregister an entry in the same
// poll set, directly or through a callback. The caller must check readiness
// after registration and before blocking.
//
// Register errors and Exception subclasses other than MemoryError are treated
// as an unsupported ioctl. MemoryError and exceptions outside Exception
// propagate. Refresh errors retain the previous fd direction; exceptions
// propagate. Unregister's return value is ignored;
// exceptions propagate after removal.
//
// Poll callers supply the same static callback and NULL context to every
// registration. A stream can be in multiple poll sets at once.
// Register must accept repeated registrations with that pair; a stream may
// keep it armed for its lifetime and treat Unregister as advisory. A stream
// that retains one pair may reject a different pair with MP_STREAM_ERROR and
// MP_EBUSY. The poll probe treats that as an unsupported ioctl and falls back
// to polling. It must not disarm while another poll set may still wait. If it
// counts registrations, it must tolerate missing Unregister calls after a
// failed or abandoned registration as well as poll-set collection, and not
// reject later Register with the shared pair.
//
// Publish cb/ctx safely before enabling a concurrent producer, and signal all
// relevant readiness transitions, not only the Register events snapshot.
// Publish readiness before calling cb(ctx); the callback is a wake hint, not
// readiness itself. On teardown, publish and signal HUP or error as applicable
// to wake remaining waiters before stopping producers and destroying or
// resetting their state.
// An ISR or thread may call the callback only where the target's counter and
// wake implementation support that producer context. Neither ISR safety nor
// a latched wake is guaranteed on every port.
typedef struct _mp_stream_event_source_t {
    // In: cb/ctx are supplied on Register and NULL otherwise. The stream
    // retains them only for SOURCE_SIGNAL. ctx is opaque and must not point
    // into movable or short-lived poll-owned storage.
    void (*cb)(void *ctx);
    void *ctx;
    // In: requested MP_STREAM_POLL mask, or zero on Unregister.
    uint16_t events;
    // In: operation above.
    uint8_t op;
    // Out: fd and flags remain stable for a registration; fd_events is the
    // kernel wake direction, which can differ from the requested events.
    int fd;             // -1 if none
    uint16_t fd_events; // kernel direction for the selected fd
    uint8_t flags;      // MP_STREAM_EVENT_* flags above
} mp_stream_event_source_t;

// Stream protocol
typedef struct _mp_stream_p_t {
    // On error, functions should return MP_STREAM_ERROR and fill in *errcode
    // (values are are implementation-dependent, but will be exposed to user).
    // If MICROPY_STREAMS_DELEGATE_ERROR is enabled and ioctl is not null the
    // stream will receive a MP_STREAM_RAISE_ERROR ioctl request with the arg
    // containing the errcode, so it may raise a more detailed error. If that
    // ioctl returns without raising, an OSError with the errcode will raised.
    mp_uint_t (*read)(mp_obj_t obj, void *buf, mp_uint_t size, int *errcode);
    mp_uint_t (*write)(mp_obj_t obj, const void *buf, mp_uint_t size, int *errcode);
    mp_uint_t (*ioctl)(mp_obj_t obj, mp_uint_t request, uintptr_t arg, int *errcode);
    mp_uint_t is_text : 1; // default is bytes, set this for text stream
} mp_stream_p_t;

MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_stream_read_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_stream_read1_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_stream_readinto_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_stream_readinto1_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_stream_unbuffered_readline_obj);
MP_DECLARE_CONST_FUN_OBJ_1(mp_stream_unbuffered_readlines_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_stream_write_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_stream_write1_obj);
MP_DECLARE_CONST_FUN_OBJ_1(mp_stream_close_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_stream___exit___obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_stream_seek_obj);
MP_DECLARE_CONST_FUN_OBJ_1(mp_stream_tell_obj);
MP_DECLARE_CONST_FUN_OBJ_1(mp_stream_flush_obj);
MP_DECLARE_CONST_FUN_OBJ_VAR_BETWEEN(mp_stream_ioctl_obj);

// these are for mp_get_stream_raise and can be or'd together
#define MP_STREAM_OP_READ (1)
#define MP_STREAM_OP_WRITE (2)
#define MP_STREAM_OP_IOCTL (4)

// Object is assumed to have a non-NULL stream protocol with valid r/w/ioctl methods
static inline const mp_stream_p_t *mp_get_stream(mp_const_obj_t self) {
    return (const mp_stream_p_t *)MP_OBJ_TYPE_GET_SLOT(((const mp_obj_base_t *)MP_OBJ_TO_PTR(self))->type, protocol);
}

const mp_stream_p_t *mp_get_stream_raise(mp_obj_t self_in, int flags);
mp_obj_t mp_stream_close(mp_obj_t stream);

// Iterator which uses mp_stream_unbuffered_readline_obj
mp_obj_t mp_stream_unbuffered_iter(mp_obj_t self);

mp_obj_t mp_stream_write(mp_obj_t self_in, const void *buf, size_t len, byte flags);

// C-level helper functions
#define MP_STREAM_RW_READ  0
#define MP_STREAM_RW_WRITE 2
#define MP_STREAM_RW_ONCE  1
mp_uint_t mp_stream_rw(mp_obj_t stream, void *buf, mp_uint_t size, int *errcode, byte flags);
#define mp_stream_write_exactly(stream, buf, size, err) mp_stream_rw(stream, (byte *)buf, size, err, MP_STREAM_RW_WRITE)
#define mp_stream_read_exactly(stream, buf, size, err) mp_stream_rw(stream, buf, size, err, MP_STREAM_RW_READ)
mp_off_t mp_stream_seek(mp_obj_t stream, mp_off_t offset, int whence, int *errcode);

void mp_stream_write_adaptor(void *self, const char *buf, size_t len);

#if MICROPY_STREAMS_POSIX_API
#include <sys/types.h>
// Functions with POSIX-compatible signatures
// "stream" is assumed to be a pointer to a concrete object with the stream protocol
ssize_t mp_stream_posix_write(void *stream, const void *buf, size_t len);
ssize_t mp_stream_posix_read(void *stream, void *buf, size_t len);
off_t mp_stream_posix_lseek(void *stream, off_t offset, int whence);
int mp_stream_posix_fsync(void *stream);
#endif

#if MICROPY_STREAMS_NON_BLOCK
#define mp_is_nonblocking_error(errno) ((errno) == MP_EAGAIN || (errno) == MP_EWOULDBLOCK)
#else
#define mp_is_nonblocking_error(errno) (0)
#endif

#endif // MICROPY_INCLUDED_PY_STREAM_H
