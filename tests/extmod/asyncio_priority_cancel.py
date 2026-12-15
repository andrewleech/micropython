# Test cancelling tasks of different priority levels while they are queued.
# requires: async

try:
    import asyncio

    asyncio.HIGH
except (ImportError, AttributeError):
    # No asyncio, or MICROPY_PY_ASYNCIO_PRIORITY is disabled.
    print("SKIP")
    raise SystemExit

LEVELS = (asyncio.HIGH, asyncio.NORMAL, asyncio.LOW)
NAMES = "HNL"


async def task(log, name, wait=None, started=None):
    try:
        log.append(name + " start")
        if started is not None:
            started.set()
        if wait is None:
            await asyncio.sleep_ms(0)
        else:
            await wait()
        log.append(name + " done")
    except asyncio.CancelledError as exc:
        log.append(name + " cancelled")
        raise exc


async def wait_cancelled(t):
    try:
        await t
    except asyncio.CancelledError:
        pass


async def main():
    # Cancel tasks that are ready to run, one per level.  The other tasks of
    # each level still run, in order.
    log = []
    ts = [
        asyncio.create_task(task(log, NAMES[p] + str(i)), priority=LEVELS[p])
        for i in range(2)
        for p in (2, 1, 0)
    ]
    for i in range(1, len(ts), 2):
        ts[i].cancel()
    await ts[0]
    print(*log, sep="\n")

    # Cancel tasks that sleep, one per level.
    log = []
    started = asyncio.Event()
    ts = [
        asyncio.create_task(
            task(log, NAMES[p], lambda: asyncio.sleep_ms(10000), started if p == 2 else None),
            priority=LEVELS[p],
        )
        for p in (2, 1, 0)
    ]
    await started.wait()
    for t in ts:
        t.cancel()
    for t in ts:
        await wait_cancelled(t)
    print(*log, sep="\n")

    # Cancel tasks that wait for an Event, and one that the Event has already
    # woken but that has not run yet.
    log = []
    e = asyncio.Event()
    started = asyncio.Event()
    ts = [
        asyncio.create_task(
            task(log, NAMES[p], e.wait, started if p == 2 else None), priority=LEVELS[p]
        )
        for p in (2, 1, 0)
    ]
    await started.wait()
    ts[0].cancel()
    e.set()
    ts[1].cancel()
    await wait_cancelled(ts[0])
    print(*log, sep="\n")

    # The queue still works for new tasks at every level.
    log = []
    ts = [asyncio.create_task(task(log, NAMES[p]), priority=LEVELS[p]) for p in (2, 1, 0)]
    for t in ts:
        await t
    print(*log, sep="\n")


asyncio.run(main())
