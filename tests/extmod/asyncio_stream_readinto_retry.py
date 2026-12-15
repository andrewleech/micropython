# Test that StreamReader.readinto() retries when the stream reports ready but
# readinto() returns None (no data available yet).
# requires: async slice

try:
    import asyncio
    import io
except ImportError:
    print("SKIP")
    raise SystemExit

if not hasattr(asyncio, "StreamReader"):
    print("SKIP")
    raise SystemExit


class Source(io.IOBase):
    def __init__(self, not_ready):
        self.not_ready = not_ready
        self.calls = 0

    def readinto(self, buf):
        self.calls += 1
        if self.calls <= self.not_ready:
            return None
        buf[:3] = b"abc"
        return 3

    def ioctl(self, request, arg):
        if request == 3:  # MP_STREAM_POLL
            return arg & 1  # always readable
        return 0


async def main():
    for not_ready in (0, 1, 3):
        source = Source(not_ready)
        reader = asyncio.StreamReader(source)
        buf = bytearray(8)
        n = await reader.readinto(buf)
        print(not_ready, n, buf[:n], source.calls)


asyncio.run(main())
