# Test the asyncio profiler: task step and poll sweep statistics, the ring of
# slow records, report() and reset().  Only loose time bounds are checked.
# requires: async

try:
    import asyncio, io, time
    import asyncio.profile as prof
except ImportError:
    # No asyncio, no asyncio.profile or no io.IOBase.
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


class TimedStream(io.IOBase):
    # Ready 20 ms after creation, as seen by the poll.
    def __init__(self):
        self.t0 = time.ticks_ms()

    def ioctl(self, req, arg):
        if req == _MP_STREAM_POLL:
            return arg if time.ticks_diff(time.ticks_ms(), self.t0) >= 20 else 0
        return -1

    def read(self, n):
        return b"x"


def spin_us(us):
    t = time.ticks_us()
    while time.ticks_diff(time.ticks_us(), t) < us:
        pass


async def busy(n):
    for _ in range(n):
        spin_us(3000)
        await asyncio.sleep_ms(0)


async def sleeper():
    for _ in range(3):
        await asyncio.sleep_ms(20)


async def worker():
    await asyncio.sleep_ms(0)


async def reader(stream):
    await asyncio.StreamReader(stream).read(1)


async def trigger(stream):
    await asyncio.sleep_ms(5)
    stream.ready = True


async def main():
    # Sleeps with nothing else running: the wait time is mostly idle time.
    await asyncio.create_task(sleeper())
    # Steps with a known minimum duration, and one name for several tasks.
    await asyncio.gather(busy(4), worker(), worker(), worker())
    # A stream that becomes ready.
    stream = Stream()
    await asyncio.gather(reader(stream), trigger(stream))


prof.enable(threshold_us=2000)
asyncio.run(main())

rows = {r[0]: r[1:] for r in prof.stats()}
print(sorted(rows))
# A task with n awaits takes n + 1 steps; steps of tasks sharing a name add up.
print("counts", rows["busy"][0], rows["sleeper"][0], rows["worker"][0], rows["reader"][0])
print("busy total", rows["busy"][1] >= 4 * 3000, rows["busy"][1] < 2000000)
print("busy max", 3000 <= rows["busy"][2] <= rows["busy"][1])
print("sleeper short", rows["sleeper"][1] < rows["busy"][1])

p = prof.poll_stats()
idle = p["wait_us"] - p["overshoot_us"]
print("sweeps", p["sweeps"] >= 4, p["waits"] >= 3)
print("idle", 45000 <= idle < 2000000, 0 <= p["overshoot_us"] <= p["wait_us"])
print("dispatch", p["dispatches"] >= 1, p["ready"] >= 1, p["dispatch_max"] <= p["dispatch_us"])
print("sweep max", 0 <= p["sweep_max"] <= p["sweep_us"])

# Shares of the wall time.
wall = prof.wall_ms() * 1000
used = sum(r[2] for r in prof.stats())
used += p["sweep_us"] + p["dispatch_us"] + p["wait_us"]
print("wall", 60000 <= wall < 2000000, used <= wall + 2000)

# Only steps at or above the threshold are in the ring.
recs = prof.records()
tasks = [r for r in recs if r[2] == "task"]
print("records", all(r[1] >= 2000 for r in recs), [r[3] for r in tasks].count("busy"))
print("times", [r[0] for r in recs] == sorted(r[0] for r in recs))

# The report prints the task and poll rows and the shares.
out = io.StringIO()
prof.report(out, ring=True)
text = out.getvalue()
for word in (
    "task",
    "busy",
    "worker",
    "poll",
    "sweep",
    "dispatch",
    "wall",
    "tasks",
    "idle",
    "other",
):
    print(word, word in text)

# reset() clears everything.
prof.reset()
p = prof.poll_stats()
print("reset", prof.stats(), prof.records(), set(p.values()), prof.wall_ms())

# The ring keeps the newest records only.
prof.enable(threshold_us=0, tasks=8, ring=4)
asyncio.run(busy(10))
recs = prof.records()
print("ring", len(recs), recs[-1][2:4] == ("task", "busy"))

# A wait with no timer, only a stream to wait for, has no overshoot.
prof.enable(threshold_us=1 << 30)
asyncio.run(asyncio.StreamReader(TimedStream()).read(1))
p = prof.poll_stats()
print(
    "open wait",
    p["waits"] >= 1,
    15000 <= p["wait_us"] < 2000000,
    p["overshoot_us"],
    p["overshoot_max"],
)

# Names beyond the table size are summed under "(other)".
prof.enable(threshold_us=1 << 30, tasks=3)
asyncio.run(asyncio.gather(worker(), busy(1), sleeper()))
rows = {r[0]: r[1] for r in prof.stats()}
print(sorted(rows), rows["worker"], rows["(other)"])
print("none", prof.records())

prof.disable()
