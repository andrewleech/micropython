# MicroPython asyncio profiler
# MIT license; Copyright (c) 2026 Andrew Leech
#
# Optional diagnostic module: measures the time of every task step (each
# coroutine send/throw the scheduler runs) and of the I/O readiness poll sweep
# (IOQueue.wait_io_event).  Nothing here is imported or run unless the
# application imports it and calls enable().
#
#   import asyncio, asyncio.profile as prof
#   prof.enable(threshold_us=1000)
#   asyncio.run(main())
#   prof.report()
#
# enable() swaps core.run_until_complete for the profiled copy of the loop
# below, so the normal loop is untouched and costs nothing while the profiler
# is off.  The swap takes effect for the next run_until_complete() call, so
# enable() must come before asyncio.run() or run_forever().
#
# Recording does not allocate while the loop runs: all counters and the ring of
# slow-step records live in preallocated arrays.  Task names are resolved the
# first time a coroutine is seen (outside the timed span) and kept in a table.
#
# All times are microseconds from time.ticks_us().  Totals are kept as a
# low/high pair (carry at 2**28 us) so they never leave the small integer
# range on 32 bit ports.
#
# The wall time (and so the shares in report()) counts only the time spent
# inside the profiled loop, measured with time.ticks_ms().

import sys, select
from array import array
from micropython import const
from time import ticks_us, ticks_ms, ticks_diff
from . import core

_CARRY = const(1 << 28)
_MASK = const((1 << 30) - 1)  # timestamps are kept modulo 2**30 us
_THR_MAX = const((1 << 30) - 1)

# Ring record kinds, in bits 24 and up of the third record field.
_K_TASK = const(0)
_K_SWEEP = const(1)  # select call with a zero timeout
_K_WAIT = const(2)  # select call with a timeout, duration is the overshoot

# Poll statistics array layout.
_P_N0 = const(0)  # sweeps with dt == 0: count, total lo, total hi, max
_P_N1 = const(4)  # sweeps with dt > 0: count, elapsed lo, hi, overshoot lo, hi, max
_P_ND = const(10)  # dispatch: count, total lo, hi, max, items handled
_P_LEN = const(15)

_orig_run_until_complete = core.run_until_complete

# Profiler state, allocated by enable().
_cfg = None  # [threshold_us, ring head index, records written]
_tn = None  # per task name slot: step count
_tsum = None  # total us, remainder below _CARRY
_tcar = None  # total us, number of carries
_tmx = None  # longest step
_pst = None  # poll statistics
_ring = None  # records of 4 words: timestamp, duration, kind<<24|arg, extra
_names = None  # task names by slot, the last slot is "(other)"
_nmap = None  # name -> slot
_cmap = None  # coroutine -> slot, holds the coroutine until it finishes
_nused = 0
_wall = 0  # ms spent inside the profiled loop, not counting the open segment
_seg = None  # ticks_ms at the start of the open segment, None if no loop is running
_base = 0  # ticks_us at the last reset, the origin for ring timestamps


def enable(threshold_us=0, tasks=32, ring=64):
    """Use the profiled event loop for the next run_until_complete() call.

    Task steps and poll sweeps taking threshold_us or more are written to a
    ring of the last `ring` records; shorter ones only update the counters.
    Counters are kept for up to tasks - 1 distinct coroutine function names,
    others are summed under "(other)".  enable() starts with empty counters,
    unless a profiled loop is running, then it only changes the threshold.
    """
    global _cfg, _tn, _tsum, _tcar, _tmx, _pst, _ring, _names, _nmap, _cmap, _nused
    if tasks < 2 or ring < 1:
        raise ValueError
    thr = min(threshold_us, _THR_MAX)
    if _cfg is not None and _seg is not None:
        _cfg[0] = thr
    else:
        _cfg = array("I", (thr, 0, 0))
        _tn = array("I", bytes(4 * tasks))
        _tsum = array("I", bytes(4 * tasks))
        _tcar = array("I", bytes(4 * tasks))
        _tmx = array("I", bytes(4 * tasks))
        _pst = array("I", bytes(4 * _P_LEN))
        _ring = array("I", bytes(16 * ring))
        _names = [None] * tasks
        _names[tasks - 1] = "(other)"
        _nmap = {}
        _cmap = {}
        _nused = 0
        _wall_set(0)
    core.run_until_complete = _run_until_complete


def disable():
    """Restore the normal event loop for the next run_until_complete() call."""
    core.run_until_complete = _orig_run_until_complete


def _wall_set(v):
    global _wall, _base
    _wall = v
    _base = ticks_us() & _MASK


def reset():
    """Zero the counters and the ring."""
    global _seg
    for a in (_cfg, _tn, _tsum, _tcar, _tmx, _pst, _ring):
        if a is not None:
            for i in range(1 if a is _cfg else 0, len(a)):
                a[i] = 0
    _wall_set(0)
    if _seg is not None:
        _seg = ticks_ms()


# Resolve the function name of a coroutine, give it a slot in the tables.
# This allocates, once for each new coroutine.
def _register(co):
    global _nused
    s = str(co)
    i = s.find("'")
    if i >= 0:
        name = s[i + 1 : s.find("'", i + 1)]
    else:
        name = s[1 : s.find(" ")]
    k = _nmap.get(name)
    if k is None:
        k = _nused
        if k >= len(_names) - 1:
            k = len(_names) - 1
        else:
            _nmap[name] = k
            _names[k] = name
            _nused = k + 1
    _cmap[co] = k
    return k


# Add v to the carry-split total at a[i], a[i + 1].
def _acc(a, i, v):
    v += a[i]
    if v >= _CARRY:
        a[i + 1] += 1
        v -= _CARRY
    a[i] = v


# Count a select call that waited d us, for a requested dt ms (dt < 0 if there
# is no timer, then the wait is open ended).  Returns the overshoot: the wait
# includes the requested sleep, the part beyond it is the wake-up latency and
# overhead.
def _count_wait(ps, d, dt):
    ov = 0
    if dt > 0:
        ov = d - dt * 1000
        if ov < 0:
            ov = 0
    ps[_P_N1] += 1
    _acc(ps, _P_N1 + 1, d)
    _acc(ps, _P_N1 + 3, ov)
    if ov > ps[_P_N1 + 5]:
        ps[_P_N1 + 5] = ov
    return ov


# Count the handling of n ready streams that took dd us.
def _count_dispatch(ps, n, dd):
    ps[_P_ND] += 1
    ps[_P_ND + 4] += n
    _acc(ps, _P_ND + 1, dd)
    if dd > ps[_P_ND + 3]:
        ps[_P_ND + 3] = dd


# The same loop as core.run_until_complete, with the profiling added around the
# coroutine step and the poll sweep (IOQueue.wait_io_event, inlined here to save
# a call).  poller.ipoll() does the whole sweep when called, the iteration only
# hands out the results, so the two are timed separately.  Keep it in step with
# core.py.
#
# Time differences are (t1 - t0) & _MASK instead of ticks_diff(): every port's
# tick period is a power of two of at least 2**30.
def _loop(main_task):
    CancelledError = core.CancelledError
    excs_all = (CancelledError, Exception)  # To prevent heap allocation in loop
    excs_stop = (CancelledError, StopIteration)  # To prevent heap allocation in loop
    tq = core._task_queue
    io = core._io_queue
    ipoll = io.poller.ipoll
    cfg = _cfg
    tn = _tn
    tsum = _tsum
    tcar = _tcar
    tmx = _tmx
    ps = _pst
    ring = _ring
    cmap = _cmap
    rlen = len(ring)
    other = len(_names) - 1
    pollin = select.POLLIN
    pollout = select.POLLOUT
    us = ticks_us
    diff = ticks_diff
    ms = ticks_ms
    while True:
        # Wait until the head of _task_queue is ready to run
        dt = 1
        while dt > 0:
            dt = -1
            t = tq.peek()
            if t:
                # A task waiting on _task_queue; "ph_key" is time to schedule task at
                dt = max(0, diff(t.ph_key, ms()))
            elif not io.map:
                # No tasks can be woken
                core.cur_task = None
                if not main_task or not main_task.state:
                    # no main_task, or main_task is done so finished running
                    return
                # At this point, there is theoretically nothing that could wake the
                # scheduler, but it is not allowed to exit either. We keep the code
                # running so that a hypothetical debugger (or other such meta-process)
                # can get a view of what is happening and possibly abort.
                dt = 3

            # IOQueue.wait_io_event(dt), with the select call timed
            t0 = us()
            it = ipoll(dt)
            t1 = us()
            d = (t1 - t0) & _MASK
            if dt:
                d = _count_wait(ps, d, dt)
            else:
                ps[_P_N0] += 1
                x = ps[_P_N0 + 1] + d
                if x >= _CARRY:
                    ps[_P_N0 + 2] += 1
                    x -= _CARRY
                ps[_P_N0 + 1] = x
                if d > ps[_P_N0 + 3]:
                    ps[_P_N0 + 3] = d
            n = 0
            for st, ev in it:
                n += 1
                sm = io.map[id(st)]
                if ev & ~pollout and sm[0] is not None:
                    # POLLIN or error
                    tq.push(sm[0])
                    sm[0] = None
                if ev & ~pollin and sm[1] is not None:
                    # POLLOUT or error
                    tq.push(sm[1])
                    sm[1] = None
                if sm[0] is None and sm[1] is None:
                    io._dequeue(st)
                elif sm[0] is None:
                    io.poller.modify(st, pollout)
                else:
                    io.poller.modify(st, pollin)
            dd = 0
            if n:
                t2 = us()
                dd = (t2 - t1) & _MASK
                _count_dispatch(ps, n, dd)
                t1 = t2
            if d + dd >= cfg[0]:
                # The kind, the number of streams handled and the number of streams
                # still registered (after the dispatch, which may have removed some).
                h = cfg[1]
                ring[h] = t1 & _MASK
                ring[h + 1] = d
                ring[h + 2] = (
                    ((_K_WAIT if dt else _K_SWEEP) << 24)
                    | ((n if n < 255 else 255) << 16)
                    | (len(io.map) & 0xFFFF)
                )
                ring[h + 3] = dd
                h += 4
                if h >= rlen:
                    h = 0
                cfg[1] = h
                cfg[2] += 1

        # Get next task to run and continue it
        t = tq.pop()
        core.cur_task = t
        co = t.coro
        try:
            k = cmap[co]
        except KeyError:
            try:
                k = _register(co)
            except MemoryError:
                # Can't resolve the name (heap locked), count it as "(other)"
                k = other
        try:
            # Continue running the coroutine, it's responsible for rescheduling itself
            exc = t.data
            t0 = us()
            try:
                if not exc:
                    co.send(None)
                else:
                    # If the task is finished and on the run queue and gets here, then it
                    # had an exception and was not await'ed on.  Throwing into it now will
                    # raise StopIteration and the code below will catch this and run the
                    # call_exception_handler function.
                    t.data = None
                    co.throw(exc)
            finally:
                t1 = us()
                d = (t1 - t0) & _MASK
                tn[k] += 1
                x = tsum[k] + d
                if x >= _CARRY:
                    tcar[k] += 1
                    x -= _CARRY
                tsum[k] = x
                if d > tmx[k]:
                    tmx[k] = d
                if d >= cfg[0]:
                    h = cfg[1]
                    ring[h] = t1 & _MASK
                    ring[h + 1] = d
                    ring[h + 2] = k
                    h += 4
                    if h >= rlen:
                        h = 0
                    cfg[1] = h
                    cfg[2] += 1
        except excs_all as er:
            # The coroutine is finished
            cmap.pop(co, None)
            # Check the task is not on any event queue
            assert t.data is None
            # If it's the main task, it is considered as awaited by the caller
            awaited = t is main_task
            if awaited:
                core.cur_task = None
                if not isinstance(er, StopIteration):
                    t.state = False
                    raise er
                if t.state is None:
                    t.state = False
            if t.state:
                # Task was running but is now finished.
                if t.state is True:
                    # "None" indicates that the task is complete and not await'ed on (yet).
                    t.state = False if awaited else None
                elif callable(t.state):
                    # The task has a callback registered to be called on completion.
                    t.state(t, er)
                    t.state = False
                    awaited = True
                else:
                    # Schedule any other tasks waiting on the completion of this task.
                    while t.state.peek():
                        tq.push(t.state.pop())
                        awaited = True
                    # "False" indicates that the task is complete and has been await'ed on.
                    t.state = False
                if not awaited and not isinstance(er, excs_stop):
                    # An exception ended this detached task, so queue it for later
                    # execution to handle the uncaught exception if no other task retrieves
                    # the exception in the meantime (this is handled by Task.throw).
                    tq.push(t)
                # Save return value of coro to pass up to caller.
                t.data = er
            elif t.state is None:
                # Task is already finished and nothing await'ed on the task,
                # so call the exception handler.

                # Save exception raised by the coro for later use.
                t.data = exc

                # Create exception context and call the exception handler.
                core._exc_context["exception"] = exc
                core._exc_context["future"] = t
                core.Loop.call_exception_handler(core._exc_context)
            # If it's the main task then the loop should stop
            if t is main_task:
                return er.value


def _run_until_complete(main_task=None, /):
    global _wall, _seg
    prev = _seg
    _seg = ticks_ms()
    try:
        return _loop(main_task)
    finally:
        if prev is None:
            _wall += ticks_diff(ticks_ms(), _seg)
        _seg = prev


## Reading the results


def _total(a, i):
    return a[i] + a[i + 1] * _CARRY


def stats():
    """Per task name: a list of (name, count, total_us, max_us), largest total first."""
    rows = []
    for k in range(len(_names)):
        n = _tn[k]
        if n:
            rows.append((_names[k], n, _tsum[k] + _tcar[k] * _CARRY, _tmx[k]))
    rows.sort(key=lambda r: -r[2])
    return rows


def poll_stats():
    """The poll sweep counters, in microseconds, as a dict.

    sweeps, sweep_us, sweep_max: select calls with a zero timeout.
    waits, wait_us, overshoot_us, overshoot_max: select calls with a timeout,
        wait_us is their whole duration, overshoot_us the part beyond the
        requested time.  A wait with no timer to wake for (only streams to
        wait for) counts in waits and wait_us, and has no overshoot.
    dispatches, dispatch_us, dispatch_max, ready: handling of ready streams
        (after the select call), count, time and number of streams handled.
    """
    p = _pst
    return {
        "sweeps": p[_P_N0],
        "sweep_us": _total(p, _P_N0 + 1),
        "sweep_max": p[_P_N0 + 3],
        "waits": p[_P_N1],
        "wait_us": _total(p, _P_N1 + 1),
        "overshoot_us": _total(p, _P_N1 + 3),
        "overshoot_max": p[_P_N1 + 5],
        "dispatches": p[_P_ND],
        "dispatch_us": _total(p, _P_ND + 1),
        "dispatch_max": p[_P_ND + 3],
        "ready": p[_P_ND + 4],
    }


def wall_ms():
    """Milliseconds spent in the profiled loop since enable() or reset()."""
    w = _wall
    if _seg is not None:
        w += ticks_diff(ticks_ms(), _seg)
    return w


def records():
    """The ring, oldest first, as (ms since reset, duration_us, kind, what, extra).

    The time is kept modulo 2**30 us (about 17.9 minutes).

    For a task step, kind is "task", what the function name and extra 0.
    For a poll sweep, kind is "sweep" (zero timeout, duration is the select
    call) or "wait" (duration is the overshoot beyond the timeout), what is
    the number of registered streams and extra the dispatch time in us.
    """
    n = min(_cfg[2], len(_ring) // 4)
    h = _cfg[1] - 4 * n
    if h < 0:
        h += len(_ring)
    out = []
    for _ in range(n):
        ts = (_ring[h] - _base) & _MASK
        tag = _ring[h + 2]
        kind = tag >> 24
        if kind == _K_TASK:
            out.append((ts // 1000, _ring[h + 1], "task", _names[tag], 0))
        else:
            out.append(
                (
                    ts // 1000,
                    _ring[h + 1],
                    "sweep" if kind == _K_SWEEP else "wait",
                    tag & 0xFFFF,
                    _ring[h + 3],
                )
            )
        h += 4
        if h >= len(_ring):
            h = 0
    return out


def _ms(us):
    return "%d.%03d" % (us // 1000, us % 1000)


def _row(f, name, n, tot, mx, w):
    if n:
        print("%-*s %8d %11s %9d %9d" % (w, name, n, _ms(tot), mx, tot // n), file=f)


def report(file=None, ring=False):
    """Print the task and poll tables and the share of wall time.

    With ring=True also print the slow-step ring records.
    """
    f = file or sys.stdout
    rows = stats()
    p = poll_stats()
    w = 24
    for r in rows:
        w = max(w, len(r[0]))
    print("%-*s %8s %11s %9s %9s" % (w, "task", "count", "total ms", "max us", "mean us"), file=f)
    t_tot = 0
    for r in rows:
        _row(f, r[0], r[1], r[2], r[3], w)
        t_tot += r[2]
    print(file=f)
    print("%-*s %8s %11s %9s %9s" % (w, "poll", "count", "total ms", "max us", "mean us"), file=f)
    _row(f, "sweep (timeout 0)", p["sweeps"], p["sweep_us"], p["sweep_max"], w)
    _row(f, "wait overshoot", p["waits"], p["overshoot_us"], p["overshoot_max"], w)
    _row(f, "dispatch", p["dispatches"], p["dispatch_us"], p["dispatch_max"], w)
    wall = wall_ms() * 1000
    poll = p["sweep_us"] + p["overshoot_us"] + p["dispatch_us"]
    idle = p["wait_us"] - p["overshoot_us"]
    other = max(0, wall - t_tot - poll - idle)
    print(file=f)
    print("wall %s ms" % _ms(wall), file=f)
    for name, v in (("tasks", t_tot), ("poll", poll), ("idle", idle), ("other", other)):
        pc = v * 1000 // wall if wall else 0
        print("%-6s %11s ms %3d.%d %%" % (name, _ms(v), pc // 10, pc % 10), file=f)
    n = min(_cfg[2], len(_ring) // 4)
    print("threshold %d us, %d records (ring of %d)" % (_cfg[0], n, len(_ring) // 4), file=f)
    if ring:
        for r in records():
            print("%8d ms %9d us %-5s %s %d" % r, file=f)
