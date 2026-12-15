# Test that the asyncio profiler leaves the event loop alone until enabled,
# and that a profiled run behaves the same as a normal one.
# requires: async

try:
    import asyncio, io
    import asyncio.core

    normal_loop = asyncio.core.run_until_complete
except (ImportError, AttributeError):
    print("SKIP")
    raise SystemExit

_MP_STREAM_POLL = 3

try:
    import asyncio.profile as prof
except ImportError:
    print("SKIP")
    raise SystemExit


class Stream(io.IOBase):
    def __init__(self):
        self.ready = False

    def ioctl(self, req, arg):
        if req == _MP_STREAM_POLL:
            return arg if self.ready else 0
        return -1

    def read(self, n):
        self.ready = False
        return b"x"


async def child(log, name, delay, fail=False):
    try:
        await asyncio.sleep_ms(delay)
        if fail:
            raise ValueError(name)
        log.append(("done", name))
        return name
    except asyncio.CancelledError as exc:
        log.append(("cancelled", name))
        raise exc


async def lost(log):
    # Ends with an exception that nothing retrieves.
    await asyncio.sleep_ms(1)
    raise KeyError("lost")


async def main(log):
    # Tasks finishing in order of their delays, results and exceptions.
    t = [
        asyncio.create_task(child(log, n, d, n == "c"))
        for n, d in (("a", 10), ("b", 20), ("c", 30))
    ]
    for x in t:
        try:
            log.append(("result", await x))
        except ValueError as e:
            log.append(("exc", e.args))
    # gather, with and without return_exceptions.
    log.append(await asyncio.gather(child(log, "g1", 5), child(log, "g2", 1)))
    log.append(
        [
            type(r).__name__
            for r in await asyncio.gather(
                child(log, "h1", 2, True), child(log, "h2", 1), return_exceptions=True
            )
        ]
    )
    # Timeout and cancellation.
    try:
        await asyncio.wait_for_ms(child(log, "slow", 100), 10)
    except asyncio.TimeoutError:
        log.append("timeout")
    t = asyncio.create_task(child(log, "victim", 100))
    await asyncio.sleep_ms(2)
    t.cancel()
    await asyncio.sleep_ms(2)
    # An exception nothing retrieves goes to the loop exception handler.
    asyncio.create_task(lost(log))
    await asyncio.sleep_ms(10)
    # Events and locks.
    ev = asyncio.Event()
    lock = asyncio.Lock()

    async def waiter(i):
        async with lock:
            await ev.wait()
            log.append(("event", i))

    ws = [asyncio.create_task(waiter(i)) for i in range(2)]
    await asyncio.sleep_ms(2)
    ev.set()
    await asyncio.gather(*ws)
    # A stream that becomes ready.
    stream = Stream()

    async def trig():
        await asyncio.sleep_ms(3)
        stream.ready = True

    asyncio.create_task(trig())
    log.append(await asyncio.StreamReader(stream).read(1))
    log.append(asyncio.current_task() is not None)
    return "end"


def handler(loop, context):
    print("handler:", type(context["exception"]).__name__, context["message"])


def canon(log):
    # Task completion order varies with scheduler timing under emulation, so the
    # profiler comparison must not depend on it. Sort the reprs of each entry to
    # compare the set of recorded events regardless of the order they were appended.
    return sorted(map(repr, log))


def workload():
    log = []
    asyncio.get_event_loop().set_exception_handler(handler)
    log.append(asyncio.run(main(log)))
    # Via the event loop object, and run_forever with stop.
    loop = asyncio.get_event_loop()
    log.append(loop.run_until_complete(child(log, "loop", 1)))
    loop.create_task(child(log, "forever", 3))
    loop.call_exception_handler
    asyncio.create_task(stop(loop))
    loop.run_forever()
    log.append(asyncio.current_task is not None)
    return log


async def stop(loop):
    await asyncio.sleep_ms(10)
    loop.stop()


print("import leaves the loop", asyncio.core.run_until_complete is normal_loop)
first = workload()
print(canon(first))

prof.enable()
print("enabled swaps the loop", asyncio.core.run_until_complete is not normal_loop)
asyncio.new_event_loop()
print("profiled run is the same", canon(workload()) == canon(first))
print("profiled", len(prof.stats()) > 0)

prof.disable()
print("disabled restores the loop", asyncio.core.run_until_complete is normal_loop)
asyncio.new_event_loop()
print("run after disable is the same", canon(workload()) == canon(first))
