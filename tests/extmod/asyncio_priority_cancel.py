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


async def task(log, name, wait=None):
    try:
        log.append(name + " start")
        if wait is None:
            await asyncio.sleep_ms(0)
        else:
            await wait()
        log.append(name + " done")
    except asyncio.CancelledError:
        log.append(name + " cancelled")
        raise


async def main():
    # Cancel tasks that are ready to run, one per level.  The other tasks of
    # each level still run, in order.
    log = []
    ts = [
        asyncio.create_task(task(log, NAMES[p] + str(i)), priority=LEVELS[p])
        for i in range(2)
        for p in (2, 1, 0)
    ]
    for t in ts[1::2]:
        t.cancel()
    await asyncio.sleep_ms(5)
    print(*log, sep="\n")

    # Cancel tasks that sleep, one per level.
    log = []
    ts = [
        asyncio.create_task(task(log, NAMES[p], lambda: asyncio.sleep_ms(60)), priority=LEVELS[p])
        for p in (2, 1, 0)
    ]
    await asyncio.sleep_ms(5)
    for t in ts[::2]:
        t.cancel()
    await asyncio.sleep_ms(120)
    print(*log, sep="\n")

    # Cancel tasks that wait for an Event, and one that the Event has already
    # woken but that has not run yet.
    log = []
    e = asyncio.Event()
    ts = [asyncio.create_task(task(log, NAMES[p], e.wait), priority=LEVELS[p]) for p in (2, 1, 0)]
    await asyncio.sleep_ms(5)
    ts[0].cancel()
    e.set()
    ts[1].cancel()
    await asyncio.sleep_ms(5)
    print(*log, sep="\n")

    # The queue still works for new tasks at every level.
    log = []
    ts = [asyncio.create_task(task(log, NAMES[p]), priority=LEVELS[p]) for p in (2, 1, 0)]
    for t in ts:
        await t
    print(*log, sep="\n")


asyncio.run(main())
