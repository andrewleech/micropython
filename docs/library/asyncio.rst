:mod:`asyncio` --- asynchronous I/O scheduler
=============================================

.. module:: asyncio
   :synopsis: asynchronous I/O scheduler for writing concurrent code

|see_cpython_module|
`asyncio <https://docs.python.org/3.8/library/asyncio.html>`_

Example::

    import asyncio

    async def blink(led, period_ms):
        while True:
            led.on()
            await asyncio.sleep_ms(5)
            led.off()
            await asyncio.sleep_ms(period_ms)

    async def main(led1, led2):
        asyncio.create_task(blink(led1, 700))
        asyncio.create_task(blink(led2, 400))
        await asyncio.sleep_ms(10_000)

    # Running on a pyboard
    from pyb import LED
    asyncio.run(main(LED(1), LED(2)))

    # Running on a generic board
    from machine import Pin
    asyncio.run(main(Pin(1), Pin(2)))

Core functions
--------------

.. function:: create_task(coro, /)

    Create a new task from the given coroutine and schedule it to run.

    Returns the corresponding `Task` object.

    If task priorities are enabled, *priority* can be given to select the
    priority level of the task, see `Task priority`_.  This is a MicroPython
    extension.

.. function:: current_task()

    Return the `Task` object associated with the currently running task.

.. function:: run(coro, /)

    Create a new task from the given coroutine and run it until it completes.

    Returns the value returned by *coro*.

.. function:: sleep(t, /)

    Sleep for *t* seconds (can be a float).

    This is a coroutine.

.. function:: sleep_ms(t, /)

    Sleep for *t* milliseconds.

    This is a coroutine, and a MicroPython extension.

Additional functions
--------------------

.. function:: wait_for(awaitable, /, timeout)

    Wait for the *awaitable* to complete, but cancel it if it takes longer
    than *timeout* seconds.  If *awaitable* is not a task then a task will be
    created from it.

    If a timeout occurs, it cancels the task and raises ``asyncio.TimeoutError``:
    this should be trapped by the caller.  The task receives
    ``asyncio.CancelledError`` which may be ignored or trapped using ``try...except``
    or ``try...finally`` to run cleanup code.

    Returns the return value of *awaitable*.

    This is a coroutine.

.. function:: wait_for_ms(awaitable, /, timeout)

    Similar to `wait_for` but *timeout* is an integer in milliseconds.

    This is a coroutine, and a MicroPython extension.

.. function:: gather(*awaitables, return_exceptions=False)

    Run all *awaitables* concurrently.  Any *awaitables* that are not tasks are
    promoted to tasks.

    Returns a list of return values of all *awaitables*.

    This is a coroutine.

class Task
----------

.. class:: Task()

    This object wraps a coroutine into a running task.  Tasks can be waited on
    using ``await task``, which will wait for the task to complete and return
    the return value of the task.

    Tasks should not be created directly, rather use `create_task` to create them.

.. method:: Task.cancel()

    Cancel the task by injecting ``asyncio.CancelledError`` into it.  The task may
    ignore this exception.  Cleanup code may be run by trapping it, or via
    ``try ... finally``.

.. attribute:: Task.prio

    The priority level of the task.  This is only available if task priorities
    are enabled.  The level is set when the task is created and must not be
    changed.

Task priority
-------------

Tasks can have a priority level.  This is a MicroPython extension.  When the
built-in ``_asyncio`` module is used, priorities are available if MicroPython
is built with the ``MICROPY_PY_ASYNCIO_PRIORITY`` build option, which is
disabled by default.  The Python task implementation always supports priorities.
When priorities are unavailable, `create_task` has no *priority* argument and
``asyncio.HIGH``, ``asyncio.NORMAL`` and ``asyncio.LOW`` are not defined.
Use ``hasattr(asyncio, "HIGH")`` to check whether priorities are available.

The *priority* argument of `create_task` and `Loop.create_task` selects the level
of the new task.  The levels are:

.. data:: HIGH
          NORMAL
          LOW

    The priority levels, with the values 0, 1 and 2.  A smaller number is more
    urgent.  Tasks created without *priority* have the level ``NORMAL``,
    including the coroutine passed to `run` and the tasks that `wait_for` and
    `gather` create internally.

The scheduler uses strict priority.  It runs a task of the most urgent level
that has a runnable task.  A task is runnable when it was scheduled to run, or
when the time it sleeps until has passed, or when the event it waits for has
happened (an `Event` or `ThreadSafeFlag` is set, a `Lock` is released, a task it
waits for completes, or a stream it waits for is ready).  Tasks of a lower
level only run when no task of a more urgent level is runnable.  Tasks of the
same level run in the order in which they became runnable.

Tasks are not preempted.  A task that becomes runnable while another task runs
does not interrupt it: the new task runs when the running task waits.  A task
that does not wait delays every other task whatever its level.

Priorities have the following limitations:

* A task that is always runnable prevents all tasks of lower levels from
  running.  For example a ``NORMAL`` task that never waits for a timer, event or
  stream starves every ``LOW`` task, and a ``HIGH`` task that does this starves
  the ``NORMAL`` main task as well.  A task that wakes up often with little
  work, for example by sleeping for a short time in a loop, has the same effect
  on the less urgent levels.

* There is no priority inheritance.  If a ``HIGH`` task waits for a `Lock` or
  an `Event` that a ``LOW`` task releases, it waits for as long as the ``LOW``
  task does not run, which can be as long as there are runnable tasks of a more
  urgent level.

* Tasks that wait for a `Lock` get it in the order in which they started
  waiting, whatever their level.  The level only decides when a task that has
  been woken runs.

* A task keeps the level it was created with.  Waking a task, waiting for a
  task, or cancelling a task does not change its level.

Example::

    import asyncio

    async def worker(name):
        for i in range(2):
            print(name, i)
            await asyncio.sleep_ms(0)

    async def main():
        low = asyncio.create_task(worker("low"), priority=asyncio.LOW)
        asyncio.create_task(worker("normal"))
        asyncio.create_task(worker("high"), priority=asyncio.HIGH)
        await low

    asyncio.run(main())

This prints ``high 0``, ``high 1``, ``normal 0``, ``normal 1``, ``low 0`` and
``low 1``, each on its own line.

Profiling
---------

The optional ``asyncio.profile`` module measures task steps and poll activity.
It must be included in the firmware, for example by including the asyncio
manifest with ``profile=True``.  Import it and enable profiling before
starting the event loop::

    import asyncio
    import asyncio.profile as prof

    prof.enable(threshold_us=1000)
    asyncio.run(main())
    prof.report()

``enable(threshold_us=0, tasks=32, ring=64)`` reserves space for task
statistics and recent records.  Steps and poll calls taking at least
*threshold_us* are recorded in the ring; shorter ones still update the
statistics.  Task statistics are grouped by coroutine function name, with
names beyond the available slots grouped as ``(other)``.  ``stats()``,
``poll_stats()`` and ``records()`` return the collected data, ``reset()``
clears it, and ``disable()`` restores the normal loop for the next run.
``report(ring=True)`` also prints the recent records.

The optional ``MICROPY_PY_ASYNCIO_PROFILE`` build option provides a C task
profiling helper used by ``asyncio.profile`` when available.  It is disabled
by default.  Task-step times are elapsed times, not CPU times or signal
latencies.  Profiling adds runtime and memory overhead and can affect the
timings it measures.  The C helper's count and total for each task slot
saturate at the largest small integer; tick timestamps and durations wrap
with the port's tick period, so long-running measurements require care.

class Event
-----------

.. class:: Event()

    Create a new event which can be used to synchronise tasks.  Events start
    in the cleared state.

.. method:: Event.is_set()

    Returns ``True`` if the event is set, ``False`` otherwise.

.. method:: Event.set()

    Set the event.  Any tasks waiting on the event will be scheduled to run.

    Note: This must be called from within a task. It is not safe to call this
    from an IRQ, scheduler callback, or other thread. See `ThreadSafeFlag`.

.. method:: Event.clear()

    Clear the event.

.. method:: Event.wait()

    Wait for the event to be set.  If the event is already set then it returns
    immediately.

    This is a coroutine.

class ThreadSafeFlag
--------------------

.. class:: ThreadSafeFlag()

    Create a new flag which can be used to synchronise a task with code running
    outside the asyncio loop, such as other threads, IRQs, or scheduler
    callbacks.  Flags start in the cleared state.

.. method:: ThreadSafeFlag.set()

    Set the flag.  If there is a task waiting on the flag, it will be scheduled
    to run.

.. method:: ThreadSafeFlag.clear()

    Clear the flag. This may be used to ensure that a possibly previously-set
    flag is clear before waiting for it.

.. method:: ThreadSafeFlag.is_set()

    Returns ``True`` if the flag is set, ``False`` otherwise.

.. method:: ThreadSafeFlag.wait()

    Wait for the flag to be set.  If the flag is already set then it returns
    immediately.  The flag is automatically reset upon return from ``wait``.

    A flag may only be waited on by a single task at a time.

    This is a coroutine.

class Lock
----------

.. class:: Lock()

    Create a new lock which can be used to coordinate tasks.  Locks start in
    the unlocked state.

    In addition to the methods below, locks can be used in an ``async with`` statement.

.. method:: Lock.locked()

    Returns ``True`` if the lock is locked, otherwise ``False``.

.. method:: Lock.acquire()

    Wait for the lock to be in the unlocked state and then lock it in an atomic
    way.  Only one task can acquire the lock at any one time.

    This is a coroutine.

.. method:: Lock.release()

    Release the lock.  If any tasks are waiting on the lock then the next one in the
    queue is scheduled to run and the lock remains locked.  Otherwise, no tasks are
    waiting an the lock becomes unlocked.

class Queue
-----------

.. class:: Queue(maxsize=0)

    Create a new FIFO queue that can be used to coordinate producer/consumer
    tasks.  If *maxsize* is less than or equal to zero, the queue length is
    infinite.  Otherwise, when the queue reaches *maxsize* further calls to
    `Queue.put` will block until an item is removed with `Queue.get`.

.. method:: Queue.qsize()

    Returns the number of items currently in the queue.

.. method:: Queue.empty()

    Returns ``True`` if the queue is empty, ``False`` otherwise.

.. method:: Queue.full()

    Returns ``True`` if there are *maxsize* items in the queue and
    *maxsize* is greater than zero, otherwise ``False``.

.. method:: Queue.put(item, /)

    Put *item* onto the queue.  If the queue is full then wait for space to
    be available before adding the item.

    This is a coroutine.

.. method:: Queue.put_nowait(item, /)

    Put *item* into the queue without blocking.  If no space is available
    raise `QueueFull`.

.. method:: Queue.get()

    Remove and return an item from the queue.  If the queue is empty, wait
    until an item is available.

    This is a coroutine.

.. method:: Queue.get_nowait()

    Remove and return an item from the queue without blocking.  If no item
    is available, raise `QueueEmpty`.

.. method:: Queue.task_done()

    Indicate that a previously retrieved item has been fully processed.
    Used together with `Queue.join`.  Raises ``ValueError`` if called more
    times than there were items placed in the queue.

.. method:: Queue.join()

    Block until every item that has been put into the queue has been
    processed by a call to `Queue.task_done`.

    This is a coroutine.

.. exception:: QueueEmpty

    Raised by `Queue.get_nowait` when the queue is empty.

.. exception:: QueueFull

    Raised by `Queue.put_nowait` when the queue is full.

TCP stream connections
----------------------

.. function:: open_connection(host, port, ssl=None)

    Open a TCP connection to the given *host* and *port*.  The *host* address will be
    resolved using `socket.getaddrinfo`, which is currently a blocking call.
    If *ssl* is a `ssl.SSLContext` object, this context is used to create the transport;
    if *ssl* is ``True``, a default context is used.

    Returns a pair of streams: a reader and a writer stream.
    Will raise a socket-specific ``OSError`` if the host could not be resolved or if
    the connection could not be made.

    This is a coroutine.

.. function:: start_server(callback, /, host, port, backlog=5, ssl=None)

    Start a TCP server on the given *host* and *port*.  The *callback* will be
    called with incoming, accepted connections, and be passed 2 arguments: reader
    and writer streams for the connection.

    If *ssl* is a `ssl.SSLContext` object, this context is used to create the transport.

    Returns a `Server` object.

    This is a coroutine.

.. class:: Stream()

    This represents a TCP stream connection.  To minimise code this class implements
    both a reader and a writer, and both ``StreamReader`` and ``StreamWriter`` alias to
    this class.

.. method:: Stream.get_extra_info(v, /)

    Get extra information about the stream, given by *v*.  The valid values for *v* are:
    ``peername``.

.. method:: Stream.close()

    Close the stream.

.. method:: Stream.wait_closed()

    Wait for the stream to close.

    This is a coroutine.

.. method:: Stream.read(n=-1, /)

    Read up to *n* bytes and return them.  If *n* is not provided or -1 then read all
    bytes until EOF.  The returned value will be an empty bytes object if EOF is
    encountered before any bytes are read.

    This is a coroutine.

.. method:: Stream.readinto(buf, /)

    Read up to n bytes into *buf* with n being equal to the length of *buf*.

    Return the number of bytes read into *buf*.

    This is a coroutine, and a MicroPython extension.

.. method:: Stream.readexactly(n, /)

    Read exactly *n* bytes and return them as a bytes object.

    Raises an ``EOFError`` exception if the stream ends before reading *n* bytes.

    This is a coroutine.

.. method:: Stream.readline()

    Read a line and return it.

    This is a coroutine.

.. method:: Stream.write(buf, /)

    Accumulated *buf* to the output buffer.  The data is only flushed when
    `Stream.drain` is called.  It is recommended to call `Stream.drain` immediately
    after calling this function.

.. method:: Stream.drain()

    Drain (write) all buffered output data out to the stream.

    This is a coroutine.

.. class:: Server()

    This represents the server class returned from `start_server`.  It can be used
    in an ``async with`` statement to close the server upon exit.

.. method:: Server.close()

    Close the server.

.. method:: Server.wait_closed()

    Wait for the server to close.

    This is a coroutine.

Event Loop
----------

.. function:: get_event_loop()

    Return the event loop used to schedule and run tasks.  See `Loop`.

.. function:: new_event_loop()

    Reset the event loop and return it.

    Note: since MicroPython only has a single event loop this function just
    resets the loop's state, it does not create a new one.

.. class:: Loop()

    This represents the object which schedules and runs tasks.  It cannot be
    created, use `get_event_loop` instead.

.. method:: Loop.create_task(coro, /)

    Create a task from the given *coro* and return the new `Task` object.

.. method:: Loop.run_forever()

    Run the event loop until `stop()` is called.

.. method:: Loop.run_until_complete(awaitable, /)

    Run the given *awaitable* until it completes.  If *awaitable* is not a task
    then it will be promoted to one.

.. method:: Loop.stop()

    Stop the event loop.

.. method:: Loop.close()

    Close the event loop.

.. method:: Loop.set_exception_handler(handler, /)

    Set the exception handler to call when a Task raises an exception that is not
    caught.  The *handler* should accept two arguments: ``(loop, context)``.

.. method:: Loop.get_exception_handler()

    Get the current exception handler.  Returns the handler, or ``None`` if no
    custom handler is set.

.. method:: Loop.default_exception_handler(context, /)

    The default exception handler that is called.

.. method:: Loop.call_exception_handler(context, /)

    Call the current exception handler.  The argument *context* is passed through and
    is a dictionary containing keys: ``'message'``, ``'exception'``, ``'future'``.

Profiling
---------

The optional ``asyncio.profile`` module measures how long each task step and each
I/O readiness poll takes.  It is not part of the default ``asyncio`` frozen module
and must be frozen in or copied to the filesystem.  A manifest enables it with
``include("$(MPY_DIR)/extmod/asyncio", profile=True)``.

Nothing is measured, and the normal event loop is unchanged, until the profiler is
enabled.  It replaces the loop with a profiled copy for later runs, so call
:func:`profile.enable` before :func:`asyncio.run` or ``Loop.run_forever()``::

    import asyncio, asyncio.profile

    asyncio.profile.enable(threshold_us=1000)
    asyncio.run(main())
    asyncio.profile.report()

Each step of a task (one ``send`` or ``throw`` of its coroutine) is timed with
:func:`time.ticks_us` and added to the count, total and maximum of the coroutine's
function name.  Each poll is timed separately for the ``select`` call and for
the handling of the streams it reported ready.  The report separates elapsed
time in zero-timeout calls from calls with a positive or open-ended timeout.
These measurements include polling and any stream callbacks, and do not measure
CPU time, idle time or wake-up latency.  The report also shows task and dispatch
time and the remaining wall time in the loop, including profiler overhead.
Wall time has millisecond resolution, so shares and the residual are approximate.

.. function:: profile.enable(threshold_us=0, tasks=32, ring=64)

    Use the profiled loop for the next run.  Task steps and polls taking at least
    *threshold_us* are also written, with a timestamp, to a ring of the last *ring*
    records; a poll's threshold uses select elapsed time plus dispatch time.
    Shorter events only update the counters.  Counters are kept for *tasks*
    names, the last slot holds all others as ``(other)``.  The threshold saves
    storage, not the cost of reading the clock twice per step.  The profiler does
    not allocate while the loop runs, except once for each new coroutine to look up
    its name.  Step times of such a coroutine started with the heap locked are
    counted under ``(other)``.

.. function:: profile.disable()

    Use the normal loop for the next run.  The measurements are kept.

.. function:: profile.reset()

    Clear the counters and the ring.

.. function:: profile.report(file=None, ring=False)

    Print the tables to *file* (default ``sys.stdout``), and the ring records if
    *ring* is true.

.. function:: profile.stats()
              profile.poll_stats()
              profile.records()
              profile.wall_ms()

    The measurements as Python objects: ``(name, count, total_us, max_us)`` for
    each task name, the poll counters as a dictionary, the ring records and the
    milliseconds spent in the profiled loop.  The poll dictionary provides
    ``sweeps``, ``sweep_us`` and ``sweep_max`` for zero-timeout select calls;
    ``waits``, ``wait_us`` and ``wait_max`` for positive or open-ended calls;
    and ``dispatches``, ``dispatch_us``, ``dispatch_max`` and ``ready`` for
    handling ready streams.  Times and maxima are in microseconds.

    Ring records are ``(timestamp_ms, duration_us, kind, what, extra)``.
    For task steps, ``what`` is the task name and ``extra`` is zero.  For
    polls, ``kind`` is ``sweep`` or ``wait``, ``duration_us`` is the select
    elapsed time, ``what`` is the number of streams still registered after
    dispatch, and ``extra`` is dispatch time in microseconds.

Times use ``ticks_us``, so ring timestamps wrap after about 18 minutes.
