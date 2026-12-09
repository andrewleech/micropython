# Test that a HIGH task runs next when the event it waits for happens, even
# when NORMAL and LOW tasks are runnable.
# requires: async

try:
    import asyncio

    asyncio.HIGH
except (ImportError, AttributeError):
    # No asyncio, or MICROPY_PY_ASYNCIO_PRIORITY is disabled.
    print("SKIP")
    raise SystemExit

import time

try:
    time.sleep_ms
except AttributeError:
    print("SKIP")
    raise SystemExit


async def spinner(log, name):
    while True:
        log.append(name)
        await asyncio.sleep_ms(0)


# A HIGH task waits for something.  A NORMAL task makes it happen while another
# NORMAL task and a LOW task are runnable.  The HIGH task must be the next task
# to run after the trigger, the trigger appends "T" to the log.
async def check(name, make):
    log = []
    wait, trigger = await make(log)

    async def high():
        await wait()
        log.append("H")

    async def trig():
        for _ in range(3):
            log.append("N")
            await asyncio.sleep_ms(0)
        trigger()
        await asyncio.sleep_ms(0)

    h = asyncio.create_task(high(), priority=asyncio.HIGH)
    others = [
        asyncio.create_task(trig()),
        asyncio.create_task(spinner(log, "n")),
        asyncio.create_task(spinner(log, "l"), priority=asyncio.LOW),
    ]
    await h
    print(name, "next task after trigger:", log[log.index("T") + 1])
    for t in others:
        t.cancel()
    # LOW tasks only run while main sleeps, let them handle the cancellation.
    await asyncio.sleep_ms(5)


async def make_event(log):
    e = asyncio.Event()

    def trigger():
        log.append("T")
        e.set()

    return e.wait, trigger


async def make_lock(log):
    lock = asyncio.Lock()
    await lock.acquire()

    def trigger():
        log.append("T")
        lock.release()

    return lock.acquire, trigger


async def make_flag(log):
    flag = asyncio.ThreadSafeFlag()

    def trigger():
        log.append("T")
        flag.set()

    return flag.wait, trigger


async def make_task(log):
    done = []

    async def child():
        while not done:
            await asyncio.sleep_ms(0)
        log.append("T")

    kid = asyncio.create_task(child())
    return (lambda: kid), (lambda: done.append(1))


async def main():
    await check("event", make_event)
    await check("lock", make_lock)
    await check("flag", make_flag)
    await check("task", make_task)

    # Sleep expiry: a blocking NORMAL task makes the HIGH timer overdue while a
    # NORMAL task and a LOW task are runnable.  The HIGH task runs before the
    # LOW task that was already runnable when the timer expired.
    log = []

    async def high():
        await asyncio.sleep_ms(50)
        log.append("H")

    async def blocker(name):
        log.append(name)
        time.sleep_ms(80)
        await asyncio.sleep_ms(0)

    h = asyncio.create_task(high(), priority=asyncio.HIGH)
    asyncio.create_task(blocker("N"))
    asyncio.create_task(blocker("L"), priority=asyncio.LOW)
    await h
    print("sleep", *log)


asyncio.run(main())
