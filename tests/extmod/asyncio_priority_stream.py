# Test that a HIGH task waiting for a stream runs next when the stream becomes
# readable, even when NORMAL and LOW tasks are runnable.
# requires: async

try:
    import asyncio, io

    asyncio.HIGH
    io.IOBase
except (ImportError, AttributeError):
    # No asyncio or io.IOBase, or MICROPY_PY_ASYNCIO_PRIORITY is disabled.
    print("SKIP")
    raise SystemExit

_MP_STREAM_POLL = 3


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


async def spinner(log, name):
    while True:
        log.append(name)
        await asyncio.sleep_ms(0)


async def main():
    log = []
    stream = Stream()
    reader = asyncio.StreamReader(stream)

    async def high():
        print("read", await reader.read(1))
        log.append("H")

    async def trig():
        for _ in range(3):
            log.append("N")
            await asyncio.sleep_ms(0)
        log.append("T")
        stream.ready = True
        await asyncio.sleep_ms(0)

    h = asyncio.create_task(high(), priority=asyncio.HIGH)
    others = [
        asyncio.create_task(trig()),
        asyncio.create_task(spinner(log, "n")),
        asyncio.create_task(spinner(log, "l"), priority=asyncio.LOW),
    ]
    await h
    print("next task after trigger:", log[log.index("T") + 1])
    for t in others:
        t.cancel()
    await asyncio.sleep_ms(5)


asyncio.run(main())
