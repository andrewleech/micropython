/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2014-2023 Damien P. George
 * Copyright (c) 2015-2017 Paul Sokolovsky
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

#include "py/mpconfig.h"
#include "py/runtime.h"
#include "py/obj.h"
#include "py/objlist.h"
#include "py/stream.h"
#include "py/mperrno.h"
#include "py/mphal.h"
#include "py/smallint.h"

#ifndef MICROPY_PY_SELECT_PROFILE
#define MICROPY_PY_SELECT_PROFILE (0)
#endif

#if MICROPY_PY_SELECT_PROFILE
typedef struct {
    bool enabled;
    bool pending_active;
    // Counters saturate at the largest representable integer on NONE and
    // LONGLONG builds; MPZ builds wrap modulo 2^64. Tick intervals are
    // modulo 2^32 microseconds.
    uint64_t sweep_count, sweep_us;
    uint64_t wait_count, wait_us;
    uint64_t pending_count, pending_us;
    uint64_t loop_count, loop_us;
} poll_profile_t;

static inline void poll_profile_add(uint64_t *counter, uint32_t value) {
    #if MICROPY_LONGINT_IMPL == MICROPY_LONGINT_IMPL_NONE || MICROPY_LONGINT_IMPL == MICROPY_LONGINT_IMPL_LONGLONG
    #if MICROPY_LONGINT_IMPL == MICROPY_LONGINT_IMPL_NONE
    const uint64_t limit = MP_SMALL_INT_MAX;
    #else
    const uint64_t limit = UINT64_MAX >> 1;
    #endif
    if (value > limit - *counter) {
        *counter = limit;
    } else {
        *counter += value;
    }
    #else
    *counter += value;
    #endif
}

#define POLL_PROFILE_MEASURE(profile, name, statement) do { \
        if (profile != NULL) { \
            uint32_t profile_start = mp_hal_ticks_us(); \
            nlr_buf_t profile_nlr; \
            poll_profile_add(&(profile)->name##_count, 1); \
            if (nlr_push(&profile_nlr) == 0) { \
                statement; \
                nlr_pop(); \
                poll_profile_add(&(profile)->name##_us, (uint32_t)(mp_hal_ticks_us() - profile_start)); \
            } else { \
                poll_profile_add(&(profile)->name##_us, (uint32_t)(mp_hal_ticks_us() - profile_start)); \
                nlr_jump(profile_nlr.ret_val); \
            } \
        } else { \
            statement; \
        } \
} while (0)

// Nested pending dispatch is already included in its outer dispatch.
#define POLL_PROFILE_PENDING(profile, statement) do { \
        if (profile != NULL && !(profile)->pending_active) { \
            nlr_buf_t pending_nlr; \
            (profile)->pending_active = true; \
            if (nlr_push(&pending_nlr) == 0) { \
                POLL_PROFILE_MEASURE(profile, pending, statement); \
                nlr_pop(); \
                (profile)->pending_active = false; \
            } else { \
                (profile)->pending_active = false; \
                nlr_jump(pending_nlr.ret_val); \
            } \
        } else { \
            statement; \
        } \
} while (0)
#else
#define POLL_PROFILE_MEASURE(profile, name, statement) do { statement; } while (0)
#define POLL_PROFILE_PENDING(profile, statement) do { statement; } while (0)
#endif

#if MICROPY_PY_SELECT

#if MICROPY_PY_SELECT_SELECT && MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
#error "select.select is not supported with MICROPY_PY_SELECT_POSIX_OPTIMISATIONS"
#endif

#if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS

#include <assert.h>
#include <string.h>
#include <poll.h>

#if !((MP_STREAM_POLL_RD) == (POLLIN) && \
    (MP_STREAM_POLL_WR) == (POLLOUT) && \
    (MP_STREAM_POLL_ERR) == (POLLERR) && \
    (MP_STREAM_POLL_HUP) == (POLLHUP) && \
    (MP_STREAM_POLL_NVAL) == (POLLNVAL))
#error "With MICROPY_PY_SELECT_POSIX_OPTIMISATIONS enabled, POLL constants must match"
#endif

// When non-file-descriptor objects are on the list to be polled (the polling of
// which involves repeatedly calling ioctl(MP_STREAM_POLL)), this variable sets
// the period between polling these objects.
#define MICROPY_PY_SELECT_IOCTL_CALL_PERIOD_MS (1)

#endif

// Flags for ipoll()
#define FLAG_ONESHOT (1)

// A single pollable object.
typedef struct _poll_obj_t {
    mp_obj_t obj;
    mp_uint_t (*ioctl)(mp_obj_t obj, mp_uint_t request, uintptr_t arg, int *errcode);

    // Requested events and readiness resolved from the fd or the stream ioctl.
    #if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS && !MICROPY_PY_SELECT_EVENT_SOURCE
    uint16_t events;
    uint16_t revents;
    #else
    mp_uint_t events;
    mp_uint_t revents;
    #endif

    #if MICROPY_PY_SELECT_EVENT_SOURCE && !MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
    uint8_t event_flags;
    #endif

    #if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
    // The fd is either the readiness source or a wake source for the stream ioctl.
    struct pollfd *pollfd;

    #if MICROPY_PY_SELECT_EVENT_SOURCE
    // Wake-source properties supplied at registration.
    uint16_t event_fd_events;
    uint8_t event_flags;
    #endif
    #endif
} poll_obj_t;

// A set of pollable objects.
typedef struct _poll_set_t {
    // Map containing a dict with key=object to poll, value=its corresponding poll_obj_t.
    mp_map_t map;
    #if MICROPY_PY_SELECT_PROFILE
    poll_profile_t *profile;
    #endif

    #if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
    // Array of pollfd entries for objects that have a file descriptor.
    unsigned short alloc; // memory allocated for pollfds
    unsigned short max_used; // maximum number of used entries in pollfds
    unsigned short used; // actual number of used entries in pollfds
    struct pollfd *pollfds;

    #if MICROPY_PY_SELECT_EVENT_SOURCE
    // Signal sources, and those without a pollfd.
    unsigned short n_signal;
    unsigned short n_signal_nofd;
    #endif
    #endif
} poll_set_t;

static void poll_set_init(poll_set_t *poll_set, size_t n) {
    mp_map_init(&poll_set->map, n);
    #if MICROPY_PY_SELECT_PROFILE
    poll_set->profile = NULL;
    #endif
    #if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    // Reserve the first pollfd for the wake event.
    poll_set->alloc = 1;
    poll_set->max_used = 1;
    poll_set->used = 1;
    poll_set->pollfds = m_new(struct pollfd, 1);
    poll_set->pollfds[0].fd = -1;
    poll_set->pollfds[0].events = POLLIN;
    poll_set->pollfds[0].revents = 0;
    poll_set->n_signal = 0;
    poll_set->n_signal_nofd = 0;
    #else
    poll_set->alloc = 0;
    poll_set->max_used = 0;
    poll_set->used = 0;
    poll_set->pollfds = NULL;
    #endif
    #endif
}

#if MICROPY_PY_SELECT_SELECT
static void poll_set_deinit(poll_set_t *poll_set) {
    #if MICROPY_PY_SELECT_EVENT_SOURCE && !MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
    for (mp_uint_t i = 0; i < poll_set->map.alloc; ++i) {
        if (mp_map_slot_is_filled(&poll_set->map, i)) {
            poll_obj_t *poll_obj = MP_OBJ_TO_PTR(poll_set->map.table[i].value);
            if (poll_obj->event_flags & MP_STREAM_EVENT_SOURCE_SIGNAL) {
                mp_stream_event_source_t source = {
                    .cb = NULL, .ctx = NULL, .events = 0, .op = MP_STREAM_EVENT_OP_UNREGISTER,
                    .fd = -1, .fd_events = 0, .flags = 0,
                };
                int errcode;
                poll_obj->ioctl(poll_obj->obj, MP_STREAM_SET_EVENT_SOURCE, (uintptr_t)&source, &errcode);
            }
        }
    }
    #endif
    mp_map_deinit(&poll_set->map);
}
#endif

#if MICROPY_PY_SELECT_EVENT_SOURCE && !MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
static void poll_signal_cb(void *ctx) {
    (void)ctx;
    mp_event_signal();
}
#endif

#if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS

static mp_uint_t poll_obj_get_events(poll_obj_t *poll_obj) {
    return poll_obj->events;
}

// Whether the fd, rather than the stream ioctl, determines readiness.
static bool poll_obj_fd_is_readiness(poll_obj_t *poll_obj) {
    if (poll_obj->pollfd == NULL) {
        return false;
    }
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    if (poll_obj->event_flags != 0) {
        return (poll_obj->event_flags & MP_STREAM_EVENT_FD_IS_READINESS) != 0;
    }
    #endif
    // Without event-source metadata, an fd determines readiness.
    return true;
}

// A composed stream supplies its fd direction; a zero mask disarms it.
static mp_uint_t poll_obj_fd_level_events(poll_obj_t *poll_obj, mp_uint_t events) {
    if (poll_obj_fd_is_readiness(poll_obj)) {
        return events;
    }
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    return events == 0 ? 0 : poll_obj->event_fd_events;
    #else
    return events;
    #endif
}

static void poll_obj_set_events(poll_obj_t *poll_obj, mp_uint_t events) {
    poll_obj->events = events;
    if (poll_obj->pollfd != NULL) {
        poll_obj->pollfd->events = poll_obj_fd_level_events(poll_obj, events);
    }
}

#if MICROPY_PY_SELECT_EVENT_SOURCE
// An fd-authoritative stream does not need the signal wake path.
static bool poll_obj_counts_as_signal(poll_obj_t *poll_obj) {
    return (poll_obj->event_flags & MP_STREAM_EVENT_SOURCE_SIGNAL) != 0
           && (poll_obj->event_flags & MP_STREAM_EVENT_FD_IS_READINESS) == 0;
}
#endif

// Query streams when their fd or signal fires, or on every pass if they have no fd.
static bool poll_obj_should_be_asked(poll_obj_t *poll_obj, bool signalled) {
    if (poll_obj->pollfd == NULL) {
        return true;
    }
    if (poll_obj->pollfd->revents != 0) {
        return true;
    }
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    if (signalled && (poll_obj->event_flags & MP_STREAM_EVENT_SOURCE_SIGNAL) != 0) {
        return true;
    }
    #else
    (void)signalled;
    #endif
    return false;
}

#if MICROPY_PY_SELECT_EVENT_SOURCE && MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
// Snapshot helpers for the POSIX loop. The snapshot is owned by the poll invocation
// and passed in by pointer, so a re-entrant inner poll updates its own copy and cannot
// discharge a raise the outer invocation still needs. Mirrors the generic loop's
// stack-local signal_seen.
//
// Observe a signal without consuming it before the next pre-block check.
static bool poll_set_peek_signal(uint32_t *signal_seen) {
    return MICROPY_EVENT_SIGNAL_COUNT_GET() != *signal_seen;
}

// Refresh the snapshot only when its result drives a pre-block readiness check.
static bool poll_set_take_signal(uint32_t *signal_seen) {
    uint32_t seen = MICROPY_EVENT_SIGNAL_COUNT_GET();
    bool moved = seen != *signal_seen;
    *signal_seen = seen;
    return moved;
}

// Every signal source wakes all poll sets.
static void poll_signal_cb(void *ctx) {
    (void)ctx;
    mp_event_signal();
}
#endif

static mp_uint_t poll_obj_get_revents(poll_obj_t *poll_obj) {
    if (poll_obj_fd_is_readiness(poll_obj)) {
        return poll_obj->pollfd->revents;
    }
    return poll_obj->revents;
}

static void poll_obj_set_revents(poll_obj_t *poll_obj, mp_uint_t revents) {
    // Always the resolved-readiness field, never pollfd->revents: that storage belongs to
    // poll() alone, so a subsequent poll() call can never overwrite a value set here.
    poll_obj->revents = revents;
}

// How much (in pollfds) to grow the allocation for poll_set->pollfds by.
#define POLL_SET_ALLOC_INCREMENT (4)

// Make sure poll_set->pollfds has a free slot, growing the allocation if needed.
// After this call, poll_set_add_fd() will not allocate memory.
static void poll_set_reserve_fd(poll_set_t *poll_set) {
    if (poll_set->used < poll_set->max_used || poll_set->max_used < poll_set->alloc) {
        // There is already a free slot.
        return;
    }

    size_t new_alloc = poll_set->alloc + POLL_SET_ALLOC_INCREMENT;
    // Try to grow in-place.
    struct pollfd *new_fds = m_renew_maybe(struct pollfd, poll_set->pollfds, poll_set->alloc, new_alloc, false);
    if (!new_fds) {
        // Failed to grow in-place. Do a new allocation and copy over the pollfd values.
        new_fds = m_new(struct pollfd, new_alloc);
        memcpy(new_fds, poll_set->pollfds, sizeof(struct pollfd) * poll_set->alloc);

        // Update existing poll_obj_t to update their pollfd field to
        // point to the same offset inside the new allocation.
        for (mp_uint_t i = 0; i < poll_set->map.alloc; ++i) {
            if (!mp_map_slot_is_filled(&poll_set->map, i)) {
                continue;
            }

            poll_obj_t *poll_obj = MP_OBJ_TO_PTR(poll_set->map.table[i].value);
            assert(poll_obj != NULL);
            if (poll_obj->pollfd == NULL) {
                // Object doesn't have a file descriptor, so there's
                // nothing to update.
                continue;
            }

            poll_obj->pollfd = new_fds + (poll_obj->pollfd - poll_set->pollfds);
        }

        // Delete the old allocation.
        m_del(struct pollfd, poll_set->pollfds, poll_set->alloc);
    }

    poll_set->pollfds = new_fds;
    poll_set->alloc = new_alloc;
}

static struct pollfd *poll_set_add_fd(poll_set_t *poll_set, int fd) {
    struct pollfd *free_slot = NULL;

    poll_set_reserve_fd(poll_set);

    if (poll_set->used == poll_set->max_used) {
        // No free slots below max_used, so expand max_used.
        free_slot = &poll_set->pollfds[poll_set->max_used++];
    } else {
        // There should be a free slot below max_used.
        #if MICROPY_PY_SELECT_EVENT_SOURCE
        // Start at 1: pollfds[0] is the reserved wake-event slot (see poll_set_init), which
        // sits at fd == -1 whenever the wake event is momentarily unavailable, e.g. before
        // the first poll() call in this set or while gated off between iterations. Scanning
        // from 0 would read that as a free slot and hand the reservation to this object.
        unsigned int start = 1;
        #else
        unsigned int start = 0;
        #endif
        for (unsigned int i = start; i < poll_set->max_used; ++i) {
            struct pollfd *slot = &poll_set->pollfds[i];
            if (slot->fd == -1) {
                free_slot = slot;
                break;
            }
        }
        assert(free_slot != NULL);
    }

    free_slot->fd = fd;
    ++poll_set->used;

    return free_slot;
}

#if MICROPY_PY_SELECT_EVENT_SOURCE
// A deadline wait needs a wake token that another thread cannot consume.
static bool poll_set_signal_wake_is_reliable(void) {
    #if MICROPY_HAL_WAKE_OBJ_HAS_POSIX_FD
    return true;
    #elif MICROPY_HAL_WAKE_EVENT_HAS_POSIX_FD
    return mp_sched_thread_can_run_callbacks() && mp_hal_wake_event_fd() >= 0;
    #else
    // Without a wake descriptor, signal sources need periodic polling.
    return false;
    #endif
}
#endif

// Block to the deadline only if every entry has a reliable wake source.
// Composed entries are checked before blocking to catch already-buffered data.
static bool poll_set_all_have_wake_sources(poll_set_t *poll_set) {
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    assert(poll_set->n_signal_nofd <= poll_set->n_signal && poll_set->n_signal <= poll_set->map.used);
    // Exclude the reserved wake fd and count fd-less signal sources.
    if (poll_set->map.used != (mp_uint_t)(poll_set->used - 1) + poll_set->n_signal_nofd) {
        return false;
    }
    return poll_set->n_signal == 0 || poll_set_signal_wake_is_reliable();
    #else
    return poll_set->map.used == poll_set->used;
    #endif
}

#else

static inline mp_uint_t poll_obj_get_events(poll_obj_t *poll_obj) {
    return poll_obj->events;
}

static inline void poll_obj_set_events(poll_obj_t *poll_obj, mp_uint_t events) {
    poll_obj->events = events;
}

static inline mp_uint_t poll_obj_get_revents(poll_obj_t *poll_obj) {
    return poll_obj->revents;
}

static inline void poll_obj_set_revents(poll_obj_t *poll_obj, mp_uint_t revents) {
    poll_obj->revents = revents;
}

#endif

static void poll_set_add_obj(poll_set_t *poll_set, const mp_obj_t *obj, mp_uint_t obj_len, mp_uint_t events, bool or_events) {
    for (mp_uint_t i = 0; i < obj_len; i++) {
        mp_obj_t key = mp_obj_id(obj[i]);
        mp_map_elem_t *elem = mp_map_lookup(&poll_set->map, key, MP_MAP_LOOKUP);
        if (elem == NULL) {
            // object not found; get its ioctl and add it to the poll list

            // Everything that may raise an exception is done before the object is added to
            // the map and to pollfds, so a failed registration leaves the poll set unchanged.

            poll_obj_t *poll_obj = m_new_obj(poll_obj_t);
            poll_obj->obj = obj[i];

            #if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
            int fd = -1;
            #if MICROPY_PY_SELECT_EVENT_SOURCE
            poll_obj->event_fd_events = 0;
            poll_obj->event_flags = 0;
            #endif
            if (mp_obj_is_int(obj[i])) {
                // A file descriptor integer passed in as the object, so use it directly.
                fd = mp_obj_get_int(obj[i]);
                if (fd < 0) {
                    mp_raise_ValueError(NULL);
                }
                poll_obj->ioctl = NULL;
            } else {
                // An object passed in.  Check if it has a file descriptor.
                const mp_stream_p_t *stream_p = mp_get_stream_raise(obj[i], MP_STREAM_OP_IOCTL);
                poll_obj->ioctl = stream_p->ioctl;
                int err;
                mp_uint_t res = stream_p->ioctl(obj[i], MP_STREAM_GET_FILENO, 0, &err);
                if (res != MP_STREAM_ERROR) {
                    fd = res;
                }
                #if MICROPY_PY_SELECT_EVENT_SOURCE
                // Probe once at registration. Unknown ioctls may raise, but resource
                // failures and asynchronous exceptions must propagate.
                mp_stream_event_source_t source = {
                    .cb = poll_signal_cb, .ctx = NULL, .events = events, .op = MP_STREAM_EVENT_OP_REGISTER,
                    .fd = -1, .fd_events = 0, .flags = 0,
                };
                nlr_buf_t nlr;
                if (nlr_push(&nlr) == 0) {
                    mp_uint_t source_res = stream_p->ioctl(obj[i], MP_STREAM_SET_EVENT_SOURCE, (uintptr_t)&source, &err);
                    if (source_res != MP_STREAM_ERROR) {
                        poll_obj->event_fd_events = source.fd_events;
                        poll_obj->event_flags = source.flags;
                        if ((source.flags & MP_STREAM_EVENT_SOURCE_FD) != 0 && source.fd >= 0) {
                            // The Register cadence's own answer for which fd is a wake
                            // source is authoritative over the plain GET_FILENO probe
                            // above: a driver may answer GET_FILENO with a fd that is not
                            // the one its wake events arrive on (e.g. a control fd
                            // distinct from a data fd), and only this ioctl knows which
                            // one to give poll() a stake in.
                            fd = source.fd;
                        }
                    }
                    nlr_pop();
                } else {
                    mp_obj_t exc = MP_OBJ_FROM_PTR(nlr.ret_val);
                    if (mp_obj_exception_match(exc, MP_OBJ_FROM_PTR(&mp_type_MemoryError))
                        || !mp_obj_exception_match(exc, MP_OBJ_FROM_PTR(&mp_type_Exception))) {
                        nlr_jump(nlr.ret_val);
                    }
                }
                #endif
            }
            if (fd >= 0) {
                // Make room in pollfds now, so adding the fd below can't fail.
                poll_set_reserve_fd(poll_set);
            }
            #else
            const mp_stream_p_t *stream_p = mp_get_stream_raise(obj[i], MP_STREAM_OP_IOCTL);
            poll_obj->ioctl = stream_p->ioctl;
            #if MICROPY_PY_SELECT_EVENT_SOURCE
            poll_obj->event_flags = 0;
            int err;
            mp_stream_event_source_t source = {
                .cb = poll_signal_cb, .ctx = NULL, .events = events, .op = MP_STREAM_EVENT_OP_REGISTER,
                .fd = -1, .fd_events = 0, .flags = 0,
            };
            nlr_buf_t nlr;
            if (nlr_push(&nlr) == 0) {
                if (stream_p->ioctl(obj[i], MP_STREAM_SET_EVENT_SOURCE, (uintptr_t)&source, &err) != MP_STREAM_ERROR) {
                    poll_obj->event_flags = source.flags;
                }
                nlr_pop();
            } else {
                mp_obj_t exc = MP_OBJ_FROM_PTR(nlr.ret_val);
                if (mp_obj_exception_match(exc, MP_OBJ_FROM_PTR(&mp_type_MemoryError))
                    || !mp_obj_exception_match(exc, MP_OBJ_FROM_PTR(&mp_type_Exception))) {
                    nlr_jump(nlr.ret_val);
                }
            }
            #endif
            #endif

            elem = mp_map_lookup(&poll_set->map, key, MP_MAP_LOOKUP_ADD_IF_NOT_FOUND);

            #if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
            if (fd >= 0) {
                // Object has a file descriptor so add it to pollfds.
                poll_obj->pollfd = poll_set_add_fd(poll_set, fd);
                #if MICROPY_PY_SELECT_EVENT_SOURCE
                if (!poll_obj_fd_is_readiness(poll_obj)) {
                    // Composed entry: this fd is a wake source only, not authoritative for
                    // readiness, so its own declared fd_events, not the caller's requested
                    // mask below, decides what kernel activity should end a poll() block.
                    poll_obj->pollfd->events = poll_obj_fd_level_events(poll_obj, poll_obj->events);
                }
                #endif
            } else {
                // Object doesn't have a file descriptor.
                poll_obj->pollfd = NULL;
            }
            #if MICROPY_PY_SELECT_EVENT_SOURCE
            if (poll_obj_counts_as_signal(poll_obj)) {
                poll_set->n_signal++;
                if (poll_obj->pollfd == NULL) {
                    poll_set->n_signal_nofd++;
                }
            }
            #endif
            #endif

            poll_obj_set_events(poll_obj, events);
            poll_obj_set_revents(poll_obj, 0);
            elem->value = MP_OBJ_FROM_PTR(poll_obj);
        } else {
            // object exists; update its events
            poll_obj_t *poll_obj = (poll_obj_t *)MP_OBJ_TO_PTR(elem->value);
            #if MICROPY_PY_SELECT_SELECT
            if (or_events) {
                events |= poll_obj_get_events(poll_obj);
            }
            #else
            (void)or_events;
            #endif
            poll_obj_set_events(poll_obj, events);
        }
    }
}

#if !MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
// For each object in the poll set, poll it once. Only used by the non-POSIX wait loop
// below; the POSIX-optimised path resolves readiness via poll_set_resolve_readiness()
// instead, which additionally accounts for objects with a wake-source-only fd.
static mp_uint_t poll_set_poll_once(poll_set_t *poll_set, size_t *rwx_num
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    , bool ask_signalled
    #endif
    ) {
    mp_uint_t n_ready = 0;
    for (mp_uint_t i = 0; i < poll_set->map.alloc; ++i) {
        if (!mp_map_slot_is_filled(&poll_set->map, i)) {
            continue;
        }

        poll_obj_t *poll_obj = MP_OBJ_TO_PTR(poll_set->map.table[i].value);
        #if MICROPY_PY_SELECT_EVENT_SOURCE
        if ((poll_obj->event_flags & (MP_STREAM_EVENT_SOURCE_SIGNAL | MP_STREAM_EVENT_SOURCE_FD))
            == MP_STREAM_EVENT_SOURCE_SIGNAL && !ask_signalled) {
            continue;
        }
        #endif

        int errcode;
        mp_int_t ret = poll_obj->ioctl(poll_obj->obj, MP_STREAM_POLL, poll_obj_get_events(poll_obj), &errcode);
        poll_obj_set_revents(poll_obj, ret);

        if (ret == -1) {
            // error doing ioctl
            mp_raise_OSError(errcode);
        }

        if (ret != 0) {
            // object is ready
            n_ready += 1;
            #if MICROPY_PY_SELECT_SELECT
            if (rwx_num != NULL) {
                if (ret & MP_STREAM_POLL_RD) {
                    rwx_num[0] += 1;
                }
                if (ret & MP_STREAM_POLL_WR) {
                    rwx_num[1] += 1;
                }
                if ((ret & ~(MP_STREAM_POLL_RD | MP_STREAM_POLL_WR)) != 0) {
                    rwx_num[2] += 1;
                }
            }
            #else
            (void)rwx_num;
            #endif
        }
    }
    return n_ready;
}
#endif // !MICROPY_PY_SELECT_POSIX_OPTIMISATIONS

#if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS && MICROPY_PY_SELECT_EVENT_SOURCE
// The Refresh cadence (py/stream.h): re-queries fd_events for every entry that declared
// FD_DYNAMIC, immediately before the poll() call that can block on it. Only fd_events is
// consulted; cb/ctx are never touched here, per the ioctl's Refresh contract. Writes
// pollfd->events only when the direction actually changed, matching libev/libuv/Zephyr,
// since FD_DYNAMIC re-queries every cycle and the answer is usually identical.
static void poll_set_refresh_fd_events(poll_set_t *poll_set) {
    for (mp_uint_t i = 0; i < poll_set->map.alloc; ++i) {
        if (!mp_map_slot_is_filled(&poll_set->map, i)) {
            continue;
        }

        poll_obj_t *poll_obj = MP_OBJ_TO_PTR(poll_set->map.table[i].value);
        if (poll_obj->pollfd == NULL || !(poll_obj->event_flags & MP_STREAM_EVENT_FD_DYNAMIC)) {
            continue;
        }
        if (poll_obj->events == 0) {
            // Disarmed, so do not ask: a driver is entitled to keep naming a direction
            // regardless of what it was asked with (modtls_mbedtls.c latches a poll_mask
            // across calls), and honouring that here would re-arm the descriptor behind
            // poll_obj_set_events()'s back.
            poll_obj->pollfd->events = 0;
            continue;
        }

        mp_stream_event_source_t source = {
            .cb = NULL, .ctx = NULL, .events = poll_obj->events, .op = MP_STREAM_EVENT_OP_REFRESH,
            .fd = -1, .fd_events = 0, .flags = 0,
        };
        int errcode;
        mp_uint_t res = poll_obj->ioctl(poll_obj->obj, MP_STREAM_SET_EVENT_SOURCE, (uintptr_t)&source, &errcode);
        if (res != MP_STREAM_ERROR && poll_obj->pollfd->events != source.fd_events) {
            poll_obj->pollfd->events = source.fd_events;
        }
    }
}
#endif

#if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS && MICROPY_PY_SELECT_EVENT_SOURCE
// Clears every registered entry's resolved readiness back to "nothing known yet this
// call". Called once, before the pre-block ask below has a chance to return without ever
// running poll(): without this, an entry whose readiness this call never touches before
// that early return (a fd_is_readiness entry, resolved only by the poll() syscall further
// down this same loop and so not yet run this call, or a fd-less entry that
// poll_set_resolve_pre_block() below does not ask) would still carry whatever non-zero
// value poll() left in it from a previous, unrelated call to this same poll set. The
// caller then walks every registered entry and collects every non-zero one into a list
// sized for the n_ready this function returned, so a stale non-zero here is a mismatched
// count, not just a wrong answer; one entry too many for the list's allocation.
static void poll_set_reset_revents(poll_set_t *poll_set) {
    for (mp_uint_t i = 0; i < poll_set->map.alloc; ++i) {
        if (!mp_map_slot_is_filled(&poll_set->map, i)) {
            continue;
        }
        poll_obj_t *poll_obj = MP_OBJ_TO_PTR(poll_set->map.table[i].value);
        if (poll_obj->pollfd != NULL) {
            poll_obj->pollfd->revents = 0;
        }
        poll_obj_set_revents(poll_obj, 0);
    }
}

// Ask every non-fd-authoritative entry that needs it before
// poll_set_poll_until_ready_or_timeout() computes its first timeout, not only after poll()
// returns. Two cadences share this function because they are asked here for two different
// reasons, and an entry may qualify for either or both:
//
// - A composed entry (fd-backed but not fd-authoritative, e.g. SSL) is asked once,
//   unconditionally, on `first_pass`. Its readiness can only change as the result of this
//   loop's own ioctl call, never spontaneously, so the one thing this ask has to catch is
//   readiness left over from before this call began (e.g. a TLS record larger than the
//   caller's last read() left a remainder decrypted-but-unread), which has no fd signal to
//   filter on. Nothing changes for it between one pass and the next beyond what its own fd
//   firing already reports, so `first_pass` is enough; asking it again on `signalled` would
//   just be extra ioctls for an answer poll_set_resolve_readiness() already has.
// - A SOURCE_SIGNAL entry (fd-backed or not) is asked on `first_pass`, for the same
//   leftover-readiness reason, and again whenever `signalled` is true. Its readiness can
//   change from an ISR or another thread at any point, including while this loop is
//   between passes running scheduled callbacks; the intervening work can drain the wake
//   token that would otherwise have carried news of the raise (mp_hal_wake_event_wait_tv()
//   is a counting drain, not one this loop controls), so the counter checked via
//   `signalled` is the only thing left that still catches it.
//
// See poll_set_all_have_wake_sources()'s doc comment for why the composed-entry ask in particular
// has to happen before the deadline-sleep gate is consulted.
static mp_uint_t poll_set_resolve_pre_block(poll_set_t *poll_set, bool first_pass, bool signalled) {
    mp_uint_t n_ready = 0;
    for (mp_uint_t i = 0; i < poll_set->map.alloc; ++i) {
        if (!mp_map_slot_is_filled(&poll_set->map, i)) {
            continue;
        }
        poll_obj_t *poll_obj = MP_OBJ_TO_PTR(poll_set->map.table[i].value);
        if (poll_obj_fd_is_readiness(poll_obj)) {
            continue;
        }
        bool is_signal = (poll_obj->event_flags & MP_STREAM_EVENT_SOURCE_SIGNAL) != 0;
        bool composed_fd = poll_obj->pollfd != NULL;
        if (!((composed_fd && first_pass) || (is_signal && (first_pass || signalled)))) {
            continue;
        }
        int errcode;
        mp_int_t ret = poll_obj->ioctl(poll_obj->obj, MP_STREAM_POLL, poll_obj_get_events(poll_obj), &errcode);
        if (ret == -1) {
            mp_raise_OSError(errcode);
        }
        poll_obj_set_revents(poll_obj, ret);
        if (poll_obj->revents != 0) {
            n_ready += 1;
        }
    }
    return n_ready;
}
#endif

#if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
// Resolve readiness for every entry in the poll set from whichever source is authoritative
// for it, called once poll() has produced fresh kernel state for every fd in the set. Each
// entry takes its readiness from exactly one place, decided by poll_obj_fd_is_readiness():
// a plain read of pollfd->revents (cheap, never filtered), or its own MP_STREAM_POLL ioctl,
// filtered by poll_obj_should_be_asked() so a wake-source-only fd is asked exactly when its
// own fd fired, or a SOURCE_SIGNAL entry is asked exactly when it declared or its fd fired.
// An entry with no fd at all is always asked: poll_obj_should_be_asked() returns true
// unconditionally for it, since it has no fd signal to filter on and no other caller ever
// asks it first (poll_set_resolve_pre_block() above skips a fd-less non-signal entry).
static mp_uint_t poll_set_resolve_readiness(poll_set_t *poll_set
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    , uint32_t *signal_seen
    #endif
    ) {
    mp_uint_t n_ready = 0;
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    // Peek, not take: this call runs after poll() for the current pass, so a raise it
    // learns of here has already missed this pass's own pre-block ask and must wait for
    // the next one, which reads the same movement again via poll_set_take_signal() at the
    // top of the loop. Refreshing the snapshot here as well would discharge that movement
    // on an observation that never asked anything on its behalf. The snapshot is this
    // invocation's own, so a re-entrant inner poll cannot discharge it here.
    bool signalled = poll_set_peek_signal(signal_seen);
    #else
    bool signalled = false;
    #endif
    for (mp_uint_t i = 0; i < poll_set->map.alloc; ++i) {
        if (!mp_map_slot_is_filled(&poll_set->map, i)) {
            continue;
        }

        poll_obj_t *poll_obj = MP_OBJ_TO_PTR(poll_set->map.table[i].value);

        if (poll_obj_fd_is_readiness(poll_obj)) {
            if (poll_obj->pollfd->revents != 0) {
                n_ready += 1;
            }
            continue;
        }

        if (poll_obj_should_be_asked(poll_obj, signalled)) {
            int errcode;
            mp_int_t ret = poll_obj->ioctl(poll_obj->obj, MP_STREAM_POLL, poll_obj_get_events(poll_obj), &errcode);
            if (ret == -1) {
                mp_raise_OSError(errcode);
            }
            poll_obj_set_revents(poll_obj, ret);
        }
        // Else skipped: poll_obj->revents keeps whatever this entry was last resolved to.
        // For a fd-authoritative entry that is necessarily 0, carried over from a previous
        // pass (a non-zero value there would have already ended that pass). For a composed
        // or hybrid-signal entry it may instead be the non-zero value poll_set_resolve_pre_block()
        // left here earlier in this same pass, before poll() ran with a forced zero timeout to
        // collect fresh state for the rest of the set; that value is still current since
        // nothing between the two calls could have changed it.

        if (poll_obj->revents != 0) {
            n_ready += 1;
        }
    }
    return n_ready;
}
#endif // MICROPY_PY_SELECT_POSIX_OPTIMISATIONS

static mp_uint_t poll_set_poll_until_ready_or_timeout_inner(poll_set_t *poll_set, size_t *rwx_num, mp_uint_t timeout
    #if MICROPY_PY_SELECT_PROFILE
    , poll_profile_t *profile
    #endif
    ) {
    mp_uint_t start_ticks = mp_hal_ticks_ms();
    bool has_timeout = timeout != (mp_uint_t)-1;

    POLL_PROFILE_PENDING(profile, mp_handle_pending(true));

    #if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS

    // select.select() cannot coexist with these optimisations (see the #error above), so
    // rwx_num is always NULL here; only the non-POSIX loop below uses it.
    (void)rwx_num;

    #if MICROPY_PY_SELECT_EVENT_SOURCE
    // This invocation's own snapshot of the signal counter, on the stack rather than in
    // the poll set. A callback pumped during this wait can re-enter the same poll set, and
    // the inner invocation owns its own snapshot: a raise the inner poll consumes is not
    // discharged here, so this invocation still sees the movement and asks the sources.
    // Mirrors the generic loop's per-invocation snapshot below.
    uint32_t signal_seen = MICROPY_EVENT_SIGNAL_COUNT_GET();
    // Whether this is the first iteration of the loop below, used only by the pre-block
    // ask: composed and signal entries need a leftover-readiness check before the first
    // poll() of this call, never on later passes for the composed half (see
    // poll_set_resolve_pre_block()'s doc comment). Meaningless without event sources, since
    // nothing else in this loop varies by iteration count.
    bool first_pass = true;
    #endif

    #if MICROPY_PY_SELECT_EVENT_SOURCE && MICROPY_HAL_WAKE_OBJ_HAS_POSIX_FD
    // Claimed once for the whole call rather than per pass. A thread holds the same object
    // for its lifetime, so re-asking each pass answers the same thing; it matters because a
    // claim the port could not service is deliberately not cached, and re-asking would
    // repeat its failed allocation on every pass of the sweep.
    mp_hal_wake_obj_t *wake_obj = mp_hal_wake_obj_this_thread();
    #endif

    for (;;) {
        #if MICROPY_PY_SELECT_EVENT_SOURCE
        // Whether the pre-block ask below found an entry already ready. Never returned on
        // directly: doing so would report only the entries this ask resolves (composed and
        // signal entries) without ever calling poll(), leaving every fd-authoritative entry's
        // pollfd->revents at the zero poll_set_reset_revents() left it, so a fd-authoritative
        // entry that was already readable when this call began would go unreported. Recorded
        // here and forced into the timeout below instead, so poll() still runs, non-blocking,
        // and poll_set_resolve_readiness() after it resolves every entry in one place.
        bool pre_block_ready = false;
        // mp_event_signal() is process-wide, so the count moves for raises aimed at other
        // poll sets too. A set holding no SOURCE_SIGNAL entry has nothing that could have
        // been readied by one, so it skips the snapshot entirely rather than resolving every
        // entry again on each unrelated raise. Leaving its snapshot stale is safe: a later
        // registration just sees movement it cannot attribute and does one extra ask. The
        // snapshot is this invocation's own, so a re-entrant inner poll updates its own copy.
        bool signalled = poll_set->n_signal > 0 && poll_set_take_signal(&signal_seen);
        if (first_pass || signalled) {
            if (first_pass) {
                poll_set_reset_revents(poll_set);
            }
            POLL_PROFILE_MEASURE(profile, sweep, pre_block_ready = poll_set_resolve_pre_block(poll_set, first_pass, signalled) > 0);
        }
        // The pre-block ask may change a composed stream's requested fd direction.
        poll_set_refresh_fd_events(poll_set);

        // Refresh the reserved slot immediately before poll() blocks on it, with this
        // thread's own wake object where the port has one: it belongs to no other thread,
        // so a raise reaching it is never stolen by another thread's wait the way a single
        // shared descriptor could be. A SOURCE_SIGNAL entry only ever depends on this slot
        // to end a deadline block when poll_set_signal_wake_is_reliable() is true for it,
        // and otherwise falls back to the period-capped sweep below regardless of what
        // this slot is wired to. A purely fd-backed or composed entry is unaffected either
        // way, as neither relies on this reserved slot for its own readiness.
        #if MICROPY_HAL_WAKE_OBJ_HAS_POSIX_FD
        poll_set->pollfds[0].fd = mp_hal_wake_obj_posix_fd(wake_obj);
        #elif MICROPY_HAL_WAKE_EVENT_HAS_POSIX_FD
        // No per-thread wake object on this port or build: the shared wake event is the
        // only mechanism left, safe to inject for the same entitlement
        // poll_set_signal_wake_is_reliable() checks above (at most one thread ever holds
        // it), and -1 for every other thread so its poll() always falls back to the
        // periodic sweep below.
        poll_set->pollfds[0].fd = mp_sched_thread_can_run_callbacks() ? mp_hal_wake_event_fd() : -1;
        #else
        // No wake primitive this poll set can be given, so the slot stays empty and every
        // signal source falls back to the periodic sweep below.
        poll_set->pollfds[0].fd = -1;
        #endif
        poll_set->pollfds[0].events = POLLIN;
        poll_set->pollfds[0].revents = 0;
        #endif

        // Whether this pass may block to the caller's deadline rather than falling back to
        // the period-capped sweep below. Answered once: the unwakeable-wait check and the
        // timeout computation both need it, and nothing between them can change it.
        bool can_block_to_deadline = poll_set_all_have_wake_sources(poll_set);

        #if MICROPY_PY_SELECT_EVENT_SOURCE && MICROPY_HAL_WAKE_OBJ_HAS_POSIX_FD
        // A wake object the port could not back has no descriptor to inject, so nothing in
        // the set below can be woken by a raise. Every way of reaching poll() from here
        // absorbs that except one: a zero timeout returns immediately, a finite one is
        // bounded by what the caller already asked for, and a set with no SOURCE_SIGNAL
        // entries never depended on the slot at all. An indefinite wait holding entries
        // whose only wake source is a raise has nothing left able to end it, so it raises
        // here instead of blocking forever.
        //
        // This also raises where the set holds fd-backed entries that could have satisfied
        // the poll on their own, which is deliberate. Proceeding would run the poll with
        // its signal half inoperative: returning when a descriptor happened to fire, and
        // hanging when only a raise would have, which is a lost wakeup presenting as a hang
        // triggered by unrelated traffic. Failing where we know part of what was asked for
        // cannot be honoured is the behaviour that stays diagnosable.
        //
        // Checked with the GIL still held, since it raises, and before the timeout is
        // computed below, where all four of its inputs are already settled.
        if (poll_set->pollfds[0].fd < 0 && poll_set->n_signal > 0
            && timeout == (mp_uint_t)-1 && !pre_block_ready && can_block_to_deadline) {
            mp_raise_OSError(MP_EMFILE);
        }
        #endif

        #if MICROPY_PY_SELECT_PROFILE
        if (profile != NULL) {
            poll_profile_add(&profile->loop_count, 1);
        }
        #endif
        MP_THREAD_GIL_EXIT();

        // Compute the timeout.
        int t = MICROPY_PY_SELECT_IOCTL_CALL_PERIOD_MS;
        #if MICROPY_PY_SELECT_EVENT_SOURCE
        if (pre_block_ready) {
            // Never block: the pre-block ask above already found something ready, so this
            // call to poll() exists only to collect fresh kernel state for the rest of the
            // set (see pre_block_ready's declaration above), not to wait for anything.
            t = 0;
        } else
        #endif
        if (can_block_to_deadline) {
            // Every entry has a wake source, so use a blocking poll and let it (the
            // underlying system) handle the timeout.
            if (timeout == (mp_uint_t)-1) {
                t = -1;
            } else {
                mp_uint_t delta = mp_hal_ticks_ms() - start_ticks;
                if (delta >= timeout) {
                    t = 0;
                } else {
                    t = timeout - delta;
                }
            }
        }

        // Call system poll for those objects that have a file descriptor.
        #if MICROPY_PY_SELECT_PROFILE
        uint32_t wait_start = profile != NULL ? mp_hal_ticks_us() : 0;
        #endif
        int n = poll(poll_set->pollfds, poll_set->max_used, t);
        #if MICROPY_PY_SELECT_PROFILE
        int poll_errno = errno;
        #endif

        MP_THREAD_GIL_ENTER();
        #if MICROPY_PY_SELECT_PROFILE
        if (profile != NULL) {
            poll_profile_add(&profile->wait_count, 1);
            poll_profile_add(&profile->wait_us, (uint32_t)(mp_hal_ticks_us() - wait_start));
        }
        errno = poll_errno;
        #endif

        // The call to poll() may have been interrupted, but per PEP 475 we must retry if the
        // signal is EINTR (this implements a special case of calling MP_HAL_RETRY_SYSCALL()).
        if (n == -1) {
            int err = errno;
            if (err != EINTR) {
                mp_raise_OSError(err);
            }
        }

        #if MICROPY_PY_SELECT_EVENT_SOURCE
        // Drain only after polling readable, never before: the reserved slot's fd is
        // level-triggered and counting, so draining ahead of the wait it was meant to end
        // discards the raise and leaves that wait with nothing to wake it.
        if (poll_set->pollfds[0].revents != 0) {
            #if MICROPY_HAL_WAKE_OBJ_HAS_POSIX_FD
            mp_hal_wake_obj_drain(wake_obj);
            #elif MICROPY_HAL_WAKE_EVENT_HAS_POSIX_FD
            mp_hal_wake_event_drain();
            #endif
        }
        #endif

        // Resolve readiness for every entry now that poll() has produced fresh state. On the
        // first iteration, the pre-block ask above already asked every composed entry once;
        // this call still asks any entry whose own fd just fired (poll_obj_should_be_asked()),
        // composed or not, and always asks any entry with no fd at all.
        mp_uint_t n_ready;
        #if MICROPY_PY_SELECT_EVENT_SOURCE
        POLL_PROFILE_MEASURE(profile, sweep, n_ready = poll_set_resolve_readiness(poll_set, &signal_seen));
        #else
        POLL_PROFILE_MEASURE(profile, sweep, n_ready = poll_set_resolve_readiness(poll_set));
        #endif

        // Return if an object is ready, or if the timeout expired.
        if (n_ready > 0 || (has_timeout && mp_hal_ticks_ms() - start_ticks >= timeout)) {
            return n_ready;
        }

        // Drain before pumping: mp_sched_unlock() raises for any callbacks left queued
        // after a pump, and draining afterwards would eat that token. The wake-event drain
        // above already happened before this point, so this is only the queued-callback pump.
        //
        // This would be mp_event_wait_ms() but the call to poll() above already includes a
        // delay.
        POLL_PROFILE_PENDING(profile, mp_event_handle_nowait());
        #if MICROPY_PY_SELECT_EVENT_SOURCE
        first_pass = false;
        #endif
    }

    #else

    #if MICROPY_PY_SELECT_EVENT_SOURCE
    // This invocation's own snapshot of the signal counter, on the stack rather than in
    // the poll set. A callback pumped during this wait can re-enter the same poll set, and
    // the inner invocation owns its own snapshot: a raise the inner poll consumes is not
    // discharged here, so this invocation still sees the movement and asks the sources.
    // Updating it each pass keeps the no-event wait bounded; a frozen entry value would
    // re-sweep and skip the wait forever after any unrelated raise.
    uint32_t signal_seen = MICROPY_EVENT_SIGNAL_COUNT_GET();
    bool first_pass = true;
    #if defined(MICROPY_PY_SELECT_EVENT_SOURCE_PREPARE) && defined(MICROPY_PY_SELECT_EVENT_SOURCE_WAIT)
    bool wake_reliable = false;
    for (mp_uint_t i = 0; i < poll_set->map.alloc; ++i) {
        if (mp_map_slot_is_filled(&poll_set->map, i)) {
            poll_obj_t *poll_obj = MP_OBJ_TO_PTR(poll_set->map.table[i].value);
            if (poll_obj->event_flags & MP_STREAM_EVENT_SOURCE_SIGNAL) {
                wake_reliable = MICROPY_PY_SELECT_EVENT_SOURCE_PREPARE();
                break;
            }
        }
    }
    #elif defined(MICROPY_PY_SELECT_EVENT_SOURCE_PREPARE) || defined(MICROPY_PY_SELECT_EVENT_SOURCE_WAIT)
    #error "Generic select event wake requires both PREPARE and WAIT"
    #endif
    #endif
    for (;;) {
        #if MICROPY_PY_SELECT_PROFILE
        if (profile != NULL) {
            poll_profile_add(&profile->loop_count, 1);
        }
        #endif
        mp_uint_t n_ready;
        #if MICROPY_PY_SELECT_EVENT_SOURCE
        // Read and refresh this invocation's own snapshot: a re-entrant poll inside a
        // callback pumped below updates its own stack-local copy instead, so the raise it
        // consumes is not hidden from this invocation's next pass.
        uint32_t seen = MICROPY_EVENT_SIGNAL_COUNT_GET();
        bool signalled = first_pass || seen != signal_seen;
        signal_seen = seen;
        POLL_PROFILE_MEASURE(profile, sweep, n_ready = poll_set_poll_once(poll_set, rwx_num, signalled));
        first_pass = false;
        #else
        POLL_PROFILE_MEASURE(profile, sweep, n_ready = poll_set_poll_once(poll_set, rwx_num));
        #endif
        uint32_t elapsed = mp_hal_ticks_ms() - start_ticks;
        if (n_ready > 0 || (has_timeout && elapsed >= timeout)) {
            return n_ready;
        }
        #if MICROPY_PY_SELECT_EVENT_SOURCE
        if (poll_set->map.used == 0) {
            if (has_timeout) {
                POLL_PROFILE_MEASURE(profile, wait, mp_event_wait_ms(timeout - elapsed));
            } else {
                POLL_PROFILE_MEASURE(profile, wait, mp_event_wait_indefinite());
            }
            continue;
        }
        POLL_PROFILE_PENDING(profile, mp_event_handle_nowait());
        if (MICROPY_EVENT_SIGNAL_COUNT_GET() != signal_seen) {
            continue;
        }
        bool all_signalled = true;
        for (mp_uint_t i = 0; i < poll_set->map.alloc; ++i) {
            if (mp_map_slot_is_filled(&poll_set->map, i)) {
                poll_obj_t *poll_obj = MP_OBJ_TO_PTR(poll_set->map.table[i].value);
                if ((poll_obj->event_flags & (MP_STREAM_EVENT_SOURCE_SIGNAL | MP_STREAM_EVENT_SOURCE_FD))
                    != MP_STREAM_EVENT_SOURCE_SIGNAL) {
                    all_signalled = false;
                    break;
                }
            }
        }
        elapsed = mp_hal_ticks_ms() - start_ticks;
        if (has_timeout && elapsed >= timeout) {
            return 0;
        }
        #ifdef MICROPY_PY_SELECT_EVENT_SOURCE_WAIT
        if (wake_reliable && all_signalled) {
            mp_uint_t remaining = has_timeout ? timeout - elapsed : 0;
            mp_int_t wait_ms = has_timeout ? (mp_int_t)MIN(remaining, (mp_uint_t)MP_INT_MAX) : -1;
            POLL_PROFILE_MEASURE(profile, wait, MICROPY_PY_SELECT_EVENT_SOURCE_WAIT(wait_ms));
        } else
        #else
        (void)all_signalled;
        #endif
        {
            POLL_PROFILE_MEASURE(profile, wait, mp_event_wait_ms(1));
        }
        #else
        if (has_timeout) {
            POLL_PROFILE_MEASURE(profile, wait, mp_event_wait_ms(timeout - elapsed));
        } else {
            POLL_PROFILE_MEASURE(profile, wait, mp_event_wait_indefinite());
        }
        #endif
    }

    #endif
}

static mp_uint_t poll_set_poll_until_ready_or_timeout(poll_set_t *poll_set, size_t *rwx_num, mp_uint_t timeout) {
    #if MICROPY_PY_SELECT_PROFILE
    poll_profile_t *profile = poll_set->profile;
    if (profile != NULL && profile->enabled) {
        uint32_t start = mp_hal_ticks_us();
        nlr_buf_t nlr;
        if (nlr_push(&nlr) == 0) {
            mp_uint_t result = poll_set_poll_until_ready_or_timeout_inner(poll_set, rwx_num, timeout, profile);
            nlr_pop();
            poll_profile_add(&profile->loop_us, (uint32_t)(mp_hal_ticks_us() - start));
            return result;
        }
        poll_profile_add(&profile->loop_us, (uint32_t)(mp_hal_ticks_us() - start));
        nlr_jump(nlr.ret_val);
    }
    return poll_set_poll_until_ready_or_timeout_inner(poll_set, rwx_num, timeout, NULL);
    #else
    return poll_set_poll_until_ready_or_timeout_inner(poll_set, rwx_num, timeout);
    #endif
}

#if MICROPY_PY_SELECT_SELECT
// select(rlist, wlist, xlist[, timeout])
static mp_obj_t select_select(size_t n_args, const mp_obj_t *args) {
    // get array data from tuple/list arguments
    size_t rwx_len[3];
    mp_obj_t *r_array, *w_array, *x_array;
    mp_obj_get_array(args[0], &rwx_len[0], &r_array);
    mp_obj_get_array(args[1], &rwx_len[1], &w_array);
    mp_obj_get_array(args[2], &rwx_len[2], &x_array);

    // get timeout
    mp_uint_t timeout = -1;
    if (n_args == 4) {
        if (args[3] != mp_const_none) {
            #if MICROPY_PY_BUILTINS_FLOAT
            float timeout_f = mp_obj_get_float_to_f(args[3]);
            if (timeout_f >= 0) {
                timeout = (mp_uint_t)(timeout_f * 1000);
            }
            #else
            timeout = mp_obj_get_int(args[3]) * 1000;
            #endif
        }
    }

    // merge separate lists and get the ioctl function for each object
    poll_set_t poll_set;
    poll_set_init(&poll_set, rwx_len[0] + rwx_len[1] + rwx_len[2]);
    poll_set_add_obj(&poll_set, r_array, rwx_len[0], MP_STREAM_POLL_RD, true);
    poll_set_add_obj(&poll_set, w_array, rwx_len[1], MP_STREAM_POLL_WR, true);
    poll_set_add_obj(&poll_set, x_array, rwx_len[2], MP_STREAM_POLL_ERR | MP_STREAM_POLL_HUP, true);

    // poll all objects
    rwx_len[0] = rwx_len[1] = rwx_len[2] = 0;
    poll_set_poll_until_ready_or_timeout(&poll_set, rwx_len, timeout);

    // one or more objects are ready, or we had a timeout
    mp_obj_t list_array[3];
    list_array[0] = mp_obj_new_list(rwx_len[0], NULL);
    list_array[1] = mp_obj_new_list(rwx_len[1], NULL);
    list_array[2] = mp_obj_new_list(rwx_len[2], NULL);
    rwx_len[0] = rwx_len[1] = rwx_len[2] = 0;
    for (mp_uint_t i = 0; i < poll_set.map.alloc; ++i) {
        if (!mp_map_slot_is_filled(&poll_set.map, i)) {
            continue;
        }
        poll_obj_t *poll_obj = MP_OBJ_TO_PTR(poll_set.map.table[i].value);
        if (poll_obj->revents & MP_STREAM_POLL_RD) {
            ((mp_obj_list_t *)MP_OBJ_TO_PTR(list_array[0]))->items[rwx_len[0]++] = poll_obj->obj;
        }
        if (poll_obj->revents & MP_STREAM_POLL_WR) {
            ((mp_obj_list_t *)MP_OBJ_TO_PTR(list_array[1]))->items[rwx_len[1]++] = poll_obj->obj;
        }
        if ((poll_obj->revents & ~(MP_STREAM_POLL_RD | MP_STREAM_POLL_WR)) != 0) {
            ((mp_obj_list_t *)MP_OBJ_TO_PTR(list_array[2]))->items[rwx_len[2]++] = poll_obj->obj;
        }
    }
    poll_set_deinit(&poll_set);
    return mp_obj_new_tuple(3, list_array);
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(mp_select_select_obj, 3, 4, select_select);
#endif // MICROPY_PY_SELECT_SELECT

typedef struct _mp_obj_poll_t {
    mp_obj_base_t base;
    poll_set_t poll_set;
    short iter_cnt;
    short iter_idx;
    int flags;
    #if MICROPY_PY_SELECT_PROFILE
    poll_profile_t profile;
    #endif
    // callee-owned tuple
    mp_obj_t ret_tuple;
} mp_obj_poll_t;

// register(obj[, eventmask])
static mp_obj_t poll_register(size_t n_args, const mp_obj_t *args) {
    mp_obj_poll_t *self = MP_OBJ_TO_PTR(args[0]);
    mp_uint_t events;
    if (n_args == 3) {
        events = mp_obj_get_int(args[2]);
    } else {
        events = MP_STREAM_POLL_RD | MP_STREAM_POLL_WR;
    }
    poll_set_add_obj(&self->poll_set, &args[1], 1, events, false);
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(poll_register_obj, 2, 3, poll_register);

// unregister(obj)
static mp_obj_t poll_unregister(mp_obj_t self_in, mp_obj_t obj_in) {
    mp_obj_poll_t *self = MP_OBJ_TO_PTR(self_in);
    mp_map_elem_t *elem = mp_map_lookup(&self->poll_set.map, mp_obj_id(obj_in), MP_MAP_LOOKUP_REMOVE_IF_FOUND);

    #if MICROPY_PY_SELECT_POSIX_OPTIMISATIONS
    if (elem != NULL) {
        poll_obj_t *poll_obj = (poll_obj_t *)MP_OBJ_TO_PTR(elem->value);
        #if MICROPY_PY_SELECT_EVENT_SOURCE
        // is_signal drives the Unregister ioctl call below, issued for any stream that
        // declared SOURCE_SIGNAL so it can release its stored cb/ctx, regardless of
        // whether that declaration also counted toward n_signal/n_signal_nofd. counts_as_signal
        // mirrors the condition poll_set_add_obj() incremented under, so the decrement
        // here can never touch a counter this entry never contributed to.
        bool is_signal = (poll_obj->event_flags & MP_STREAM_EVENT_SOURCE_SIGNAL) != 0;
        bool counts_as_signal = poll_obj_counts_as_signal(poll_obj);
        bool is_signal_nofd = counts_as_signal && poll_obj->pollfd == NULL;
        #endif
        if (poll_obj->pollfd != NULL) {
            poll_obj->pollfd->fd = -1;
            --self->poll_set.used;
            #if MICROPY_PY_SELECT_EVENT_SOURCE
            // Cleared so nothing can reach this pollfd through poll_obj between here and
            // the Unregister ioctl below, which can re-enter Python. Not needed without
            // that ioctl call: no code below this point ever reads poll_obj->pollfd again.
            poll_obj->pollfd = NULL;
            #endif
        }
        elem->value = MP_OBJ_NULL;
        #if MICROPY_PY_SELECT_EVENT_SOURCE
        // n_signal/n_signal_nofd are brought back in step with map.used here, before the
        // Unregister ioctl below that can re-enter Python: poll_set_all_have_wake_sources()
        // must never see a registration this entry no longer holds, even if that ioctl call
        // triggers nested access to this poll set.
        if (counts_as_signal) {
            --self->poll_set.n_signal;
            if (is_signal_nofd) {
                --self->poll_set.n_signal_nofd;
            }
        }
        // Issued only for a stream that declared SOURCE_SIGNAL, after every poll-set
        // mutation above is complete: mp_map_lookup() with MP_MAP_LOOKUP_REMOVE_IF_FOUND
        // has already cleared this slot's key and decremented map->used, so poll_obj is
        // already invisible to poll_set_add_fd()'s realloc fixup loop, and elem->value and
        // pollfd are cleared above, so a driver that re-enters Python from its own
        // unregister handling can only observe a poll set that is already fully consistent
        // without this entry.
        if (is_signal) {
            mp_stream_event_source_t source = {
                .cb = NULL, .ctx = NULL, .events = 0, .op = MP_STREAM_EVENT_OP_UNREGISTER,
                .fd = -1, .fd_events = 0, .flags = 0,
            };
            int errcode;
            poll_obj->ioctl(poll_obj->obj, MP_STREAM_SET_EVENT_SOURCE, (uintptr_t)&source, &errcode);
        }
        #endif
    }
    #elif MICROPY_PY_SELECT_EVENT_SOURCE
    if (elem != NULL) {
        poll_obj_t *poll_obj = MP_OBJ_TO_PTR(elem->value);
        elem->value = MP_OBJ_NULL;
        if (poll_obj->event_flags & MP_STREAM_EVENT_SOURCE_SIGNAL) {
            mp_stream_event_source_t source = {
                .cb = NULL, .ctx = NULL, .events = 0, .op = MP_STREAM_EVENT_OP_UNREGISTER,
                .fd = -1, .fd_events = 0, .flags = 0,
            };
            int errcode;
            poll_obj->ioctl(poll_obj->obj, MP_STREAM_SET_EVENT_SOURCE, (uintptr_t)&source, &errcode);
        }
    }
    #else
    (void)elem;
    #endif

    // TODO raise KeyError if obj didn't exist in map
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_2(poll_unregister_obj, poll_unregister);

// modify(obj, eventmask)
static mp_obj_t poll_modify(mp_obj_t self_in, mp_obj_t obj_in, mp_obj_t eventmask_in) {
    mp_obj_poll_t *self = MP_OBJ_TO_PTR(self_in);
    mp_map_elem_t *elem = mp_map_lookup(&self->poll_set.map, mp_obj_id(obj_in), MP_MAP_LOOKUP);
    if (elem == NULL) {
        mp_raise_OSError(MP_ENOENT);
    }
    poll_obj_set_events((poll_obj_t *)MP_OBJ_TO_PTR(elem->value), mp_obj_get_int(eventmask_in));
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_3(poll_modify_obj, poll_modify);

#if MICROPY_PY_SELECT_PROFILE
static mp_obj_t poll_profile(mp_obj_t self_in, mp_obj_t enable_in) {
    mp_obj_poll_t *self = MP_OBJ_TO_PTR(self_in);
    self->profile.enabled = mp_obj_is_true(enable_in);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(poll_profile_obj, poll_profile);

static mp_obj_t poll_profile_stats(size_t n_args, const mp_obj_t *args, mp_map_t *kw_args) {
    enum { ARG_reset };
    static const mp_arg_t allowed_args[] = {
        { MP_QSTR_reset, MP_ARG_BOOL, {.u_bool = false} },
    };
    mp_arg_val_t vals[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all(n_args - 1, args + 1, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, vals);
    mp_obj_poll_t *self = MP_OBJ_TO_PTR(args[0]);
    bool reset = vals[ARG_reset].u_bool;
    poll_profile_t snapshot = self->profile;
    mp_obj_t dict = mp_obj_new_dict(8);
    #define PROFILE_STAT(name, key) \
    mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(key), \
        snapshot.name <= MP_SMALL_INT_POSITIVE_MASK \
        ? MP_OBJ_NEW_SMALL_INT(snapshot.name) : mp_obj_new_int_from_ull(snapshot.name))
    PROFILE_STAT(sweep_count, MP_QSTR_sweep_count);
    PROFILE_STAT(sweep_us, MP_QSTR_sweep_us);
    PROFILE_STAT(wait_count, MP_QSTR_wait_count);
    PROFILE_STAT(wait_us, MP_QSTR_wait_us);
    PROFILE_STAT(pending_count, MP_QSTR_pending_count);
    PROFILE_STAT(pending_us, MP_QSTR_pending_us);
    PROFILE_STAT(loop_count, MP_QSTR_loop_count);
    PROFILE_STAT(loop_us, MP_QSTR_loop_us);
#undef PROFILE_STAT
    if (reset) {
        self->profile.sweep_count = self->profile.sweep_us = 0;
        self->profile.wait_count = self->profile.wait_us = 0;
        self->profile.pending_count = self->profile.pending_us = 0;
        self->profile.loop_count = self->profile.loop_us = 0;
    }
    return dict;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(poll_profile_stats_obj, 1, poll_profile_stats);
#endif

static mp_uint_t poll_poll_internal(uint n_args, const mp_obj_t *args) {
    mp_obj_poll_t *self = MP_OBJ_TO_PTR(args[0]);

    // work out timeout (its given already in ms)
    mp_uint_t timeout = -1;
    int flags = 0;
    if (n_args >= 2) {
        if (args[1] != mp_const_none) {
            mp_int_t timeout_i = mp_obj_get_int(args[1]);
            if (timeout_i >= 0) {
                timeout = timeout_i;
            }
        }
        if (n_args >= 3) {
            flags = mp_obj_get_int(args[2]);
        }
    }

    self->flags = flags;

    return poll_set_poll_until_ready_or_timeout(&self->poll_set, NULL, timeout);
}

static mp_obj_t poll_poll(size_t n_args, const mp_obj_t *args) {
    mp_obj_poll_t *self = MP_OBJ_TO_PTR(args[0]);
    mp_uint_t n_ready = poll_poll_internal(n_args, args);

    // one or more objects are ready, or we had a timeout
    mp_obj_list_t *ret_list = MP_OBJ_TO_PTR(mp_obj_new_list(n_ready, NULL));
    n_ready = 0;
    for (mp_uint_t i = 0; i < self->poll_set.map.alloc; ++i) {
        if (!mp_map_slot_is_filled(&self->poll_set.map, i)) {
            continue;
        }
        poll_obj_t *poll_obj = MP_OBJ_TO_PTR(self->poll_set.map.table[i].value);
        if (poll_obj_get_revents(poll_obj) != 0) {
            mp_obj_t tuple[2] = {poll_obj->obj, MP_OBJ_NEW_SMALL_INT(poll_obj_get_revents(poll_obj))};
            ret_list->items[n_ready++] = mp_obj_new_tuple(2, tuple);
        }
    }
    return MP_OBJ_FROM_PTR(ret_list);
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(poll_poll_obj, 1, 2, poll_poll);

static mp_obj_t poll_ipoll(size_t n_args, const mp_obj_t *args) {
    mp_obj_poll_t *self = MP_OBJ_TO_PTR(args[0]);

    if (self->ret_tuple == MP_OBJ_NULL) {
        self->ret_tuple = mp_obj_new_tuple(2, NULL);
    }

    int n_ready = poll_poll_internal(n_args, args);
    self->iter_cnt = n_ready;
    self->iter_idx = 0;

    return args[0];
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(poll_ipoll_obj, 1, 3, poll_ipoll);

static mp_obj_t poll_iternext(mp_obj_t self_in) {
    mp_obj_poll_t *self = MP_OBJ_TO_PTR(self_in);

    if (self->iter_cnt == 0) {
        return MP_OBJ_STOP_ITERATION;
    }

    self->iter_cnt--;

    for (mp_uint_t i = self->iter_idx; i < self->poll_set.map.alloc; ++i) {
        self->iter_idx++;
        if (!mp_map_slot_is_filled(&self->poll_set.map, i)) {
            continue;
        }
        poll_obj_t *poll_obj = MP_OBJ_TO_PTR(self->poll_set.map.table[i].value);
        if (poll_obj_get_revents(poll_obj) != 0) {
            mp_obj_tuple_t *t = MP_OBJ_TO_PTR(self->ret_tuple);
            t->items[0] = poll_obj->obj;
            t->items[1] = MP_OBJ_NEW_SMALL_INT(poll_obj_get_revents(poll_obj));
            if (self->flags & FLAG_ONESHOT) {
                // Don't poll next time, until new event mask will be set explicitly
                poll_obj_set_events(poll_obj, 0);
            }
            return MP_OBJ_FROM_PTR(t);
        }
    }

    assert(!"inconsistent number of poll active entries");
    self->iter_cnt = 0;
    return MP_OBJ_STOP_ITERATION;
}

static const mp_rom_map_elem_t poll_locals_dict_table[] = {
    { MP_ROM_QSTR(MP_QSTR_register), MP_ROM_PTR(&poll_register_obj) },
    { MP_ROM_QSTR(MP_QSTR_unregister), MP_ROM_PTR(&poll_unregister_obj) },
    { MP_ROM_QSTR(MP_QSTR_modify), MP_ROM_PTR(&poll_modify_obj) },
    { MP_ROM_QSTR(MP_QSTR_poll), MP_ROM_PTR(&poll_poll_obj) },
    { MP_ROM_QSTR(MP_QSTR_ipoll), MP_ROM_PTR(&poll_ipoll_obj) },
    #if MICROPY_PY_SELECT_PROFILE
    { MP_ROM_QSTR(MP_QSTR_profile), MP_ROM_PTR(&poll_profile_obj) },
    { MP_ROM_QSTR(MP_QSTR_profile_stats), MP_ROM_PTR(&poll_profile_stats_obj) },
    #endif
};
static MP_DEFINE_CONST_DICT(poll_locals_dict, poll_locals_dict_table);

static MP_DEFINE_CONST_OBJ_TYPE(
    mp_type_poll,
    MP_QSTR_poll,
    MP_TYPE_FLAG_ITER_IS_ITERNEXT,
    iter, poll_iternext,
    locals_dict, &poll_locals_dict
    );

// poll()
static mp_obj_t select_poll(void) {
    mp_obj_poll_t *poll = mp_obj_malloc(mp_obj_poll_t, &mp_type_poll);
    poll_set_init(&poll->poll_set, 0);
    #if MICROPY_PY_SELECT_PROFILE
    poll->profile = (poll_profile_t) {0};
    poll->poll_set.profile = &poll->profile;
    #endif
    poll->iter_cnt = 0;
    poll->ret_tuple = MP_OBJ_NULL;
    return MP_OBJ_FROM_PTR(poll);
}
MP_DEFINE_CONST_FUN_OBJ_0(mp_select_poll_obj, select_poll);

static const mp_rom_map_elem_t mp_module_select_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_select) },
    #if MICROPY_PY_SELECT_SELECT
    { MP_ROM_QSTR(MP_QSTR_select), MP_ROM_PTR(&mp_select_select_obj) },
    #endif
    { MP_ROM_QSTR(MP_QSTR_poll), MP_ROM_PTR(&mp_select_poll_obj) },
    { MP_ROM_QSTR(MP_QSTR_POLLIN), MP_ROM_INT(MP_STREAM_POLL_RD) },
    { MP_ROM_QSTR(MP_QSTR_POLLOUT), MP_ROM_INT(MP_STREAM_POLL_WR) },
    { MP_ROM_QSTR(MP_QSTR_POLLERR), MP_ROM_INT(MP_STREAM_POLL_ERR) },
    { MP_ROM_QSTR(MP_QSTR_POLLHUP), MP_ROM_INT(MP_STREAM_POLL_HUP) },
};

static MP_DEFINE_CONST_DICT(mp_module_select_globals, mp_module_select_globals_table);

const mp_obj_module_t mp_module_select = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *)&mp_module_select_globals,
};

MP_REGISTER_EXTENSIBLE_MODULE(MP_QSTR_select, mp_module_select);

#endif // MICROPY_PY_SELECT
