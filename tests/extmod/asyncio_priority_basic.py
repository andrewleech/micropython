# Test asyncio task priority levels: API and the order in which tasks run.
# requires: async

try:
    import asyncio

    asyncio.HIGH
except (ImportError, AttributeError):
    # No asyncio, or MICROPY_PY_ASYNCIO_PRIORITY is disabled.
    print("SKIP")
    raise SystemExit

print(asyncio.HIGH, asyncio.NORMAL, asyncio.LOW)

LEVELS = (asyncio.HIGH, asyncio.NORMAL, asyncio.LOW)
NAMES = "HNL"


async def step(log, name, n=1):
    for _ in range(n):
        log.append(name)
        await asyncio.sleep_ms(0)


async def main():
    # The default level is NORMAL, the level can be read back.
    async def nop():
        pass

    print(asyncio.create_task(nop()).prio, asyncio.create_task(nop(), priority=asyncio.HIGH).prio)
    print(asyncio.create_task(nop(), priority=asyncio.LOW).prio)
    await asyncio.sleep_ms(0)

    # Invalid levels are rejected.
    for prio in (3, -1):
        try:
            asyncio.create_task(nop(), priority=prio)
        except ValueError:
            print("ValueError")

    # Tasks run most urgent level first, whatever the creation order.
    for perm in ((0, 1, 2), (0, 2, 1), (1, 0, 2), (1, 2, 0), (2, 0, 1), (2, 1, 0)):
        log = []
        ts = [asyncio.create_task(step(log, NAMES[p]), priority=LEVELS[p]) for p in perm]
        for t in ts:
            await t
        print("".join(NAMES[p] for p in perm), "->", "".join(log))

    # Tasks of one level run in the order they were created.
    log = []
    ts = []
    for p, name in ((2, "l1"), (1, "n1"), (0, "h1"), (2, "l2"), (1, "n2"), (0, "h2")):
        ts.append(asyncio.create_task(step(log, name), priority=LEVELS[p]))
    for t in ts:
        await t
    print(*log)

    # Tasks of one level that yield repeatedly take turns.
    for p in range(3):
        log = []
        ts = [asyncio.create_task(step(log, i, 3), priority=LEVELS[p]) for i in range(3)]
        for t in ts:
            await t
        print(NAMES[p], *log)

    # A level only runs while no more urgent task is runnable.  This is strict
    # priority: LOW tasks wait for the whole of the HIGH and NORMAL work.
    log = []
    ts = [
        asyncio.create_task(step(log, "L", 3), priority=asyncio.LOW),
        asyncio.create_task(step(log, "N", 3)),
        asyncio.create_task(step(log, "H", 3), priority=asyncio.HIGH),
    ]
    for t in ts:
        await t
    print(*log)


asyncio.run(main())
