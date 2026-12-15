# Test the optional C profiling helpers directly.
try:
    import _asyncio, io, select, micropython

    Profile = _asyncio.Profile
    poll = select.poll()
    poll.profile
    poll.profile_stats
    io.IOBase
    micropython.schedule
except (ImportError, AttributeError):
    print("SKIP")
    raise SystemExit


def worker():
    try:
        yield "first"
    except ValueError as exc:
        yield str(exc)
    return "done"


def count_ok(stats, counts):
    return [row[0] for row in stats] == counts and all(
        0 <= maximum <= total for count, total, maximum in stats
    )


profile = Profile(3, 3, 0)
coro = worker()
print("yield", profile.step(coro, None, 0) == "first")
print("caught", profile.step(coro, ValueError("caught"), 1) == "caught")
try:
    profile.step(coro, None, 2)
except StopIteration as exc:
    print("return", exc.value == "done")
else:
    print("return", False)
print("counts", count_ok(profile.stats(), [1, 1, 1]))
records = profile.records()
print(
    "records",
    [r[2] for r in records] == [0, 1, 2] and all(r[0] >= 0 and r[1] >= 0 for r in records),
)

coro = worker()
profile.step(coro, None, 2)
try:
    profile.step(coro, RuntimeError("escape"), 0)
except RuntimeError as exc:
    print("throw", str(exc) == "escape")
else:
    print("throw", False)
print("throw counts", count_ok(profile.stats(), [2, 1, 2]))
print("wrap", [r[2] for r in profile.records()] == [2, 2, 0])
profile.reset()
print("reset", profile.stats() == [(0, 0, 0)] * 3 and profile.records() == [])
coro = worker()
profile.step(coro, None, 1)
print(
    "after reset",
    count_ok(profile.stats(), [0, 1, 0]) and [r[2] for r in profile.records()] == [1],
)
coro.close()

for args in ((-1, 0, 0), (1, -1, 0), (1, 0, -1)):
    try:
        Profile(*args)
    except ValueError:
        pass
    else:
        print("bad constructor", args)

empty = Profile(0, 0, 0)
print("empty", empty.stats() == [] and empty.records() == [])
for slot in (-1, 3):
    coro = worker()
    try:
        profile.step(coro, None, slot)
    except IndexError:
        pass
    else:
        print("bad slot", slot)
    coro.close()
print("invalid unchanged", count_ok(profile.stats(), [0, 1, 0]))

no_ring = Profile(1, 0, 0)
coro = worker()
no_ring.step(coro, None, 0)
coro.close()
print("no ring", count_ok(no_ring.stats(), [1]) and no_ring.records() == [])
filtered = Profile(1, 2, 1 << 29)
coro = worker()
filtered.step(coro, None, 0)
coro.close()
print("threshold", count_ok(filtered.stats(), [1]) and filtered.records() == [])


class Stream(io.IOBase):
    def __init__(self):
        self.ready = False

    def ioctl(self, request, arg):
        if request == 3:
            return arg & select.POLLIN if self.ready else 0
        return -1


keys = (
    "sweep_count",
    "sweep_us",
    "wait_count",
    "wait_us",
    "pending_count",
    "pending_us",
    "loop_count",
    "loop_us",
)
stream = Stream()
poll.register(stream, select.POLLIN)
zero = {key: 0 for key in keys}
print("poll initial", poll.profile_stats() == zero)
print("poll off result", poll.poll(0) == [] and poll.profile_stats() == zero)
poll.profile(True)
print("poll zero", poll.poll(0) == [])
s = poll.profile_stats()
print(
    "poll zero stats",
    s["sweep_count"] >= 1 and s["loop_count"] >= 1 and all(s[k] >= 0 for k in keys),
)
stream.ready = True
print("poll ready", poll.poll(0) == [(stream, select.POLLIN)])
s2 = poll.profile_stats()
print(
    "poll accumulation",
    s2["sweep_count"] > s["sweep_count"]
    and s2["loop_count"] > s["loop_count"]
    and all(s2[k] >= s[k] for k in keys),
)
print("poll snapshot", poll.profile_stats(reset=True) == s2 and poll.profile_stats() == zero)
stream.ready = False
print("poll timeout", poll.poll(2) == [])
s = poll.profile_stats()
print(
    "poll timeout stats",
    s["sweep_count"] >= 1 and s["loop_count"] >= 1 and all(s[k] >= 0 for k in keys),
)
poll.profile(False)
poll.poll(0)
print("poll disabled", poll.profile_stats() == s)
print("poll reset disabled", poll.profile_stats(True) == s and poll.profile_stats() == zero)
poll.profile(True)
poll.poll(0)
print("poll re-enabled", poll.profile_stats()["loop_count"] >= 1)
poll.unregister(stream)


# Schedule immediately before entering poll so dispatch occurs in its pending
# handler.  Nested calls include their time in the outer pending/loop totals.
nested_poll = select.poll()
nested_poll.profile(True)


class CallbackStream(io.IOBase):
    def __init__(self):
        self.raise_error = False

    def ioctl(self, request, arg):
        if request == 3:
            if self.raise_error:
                raise ValueError("callback")
            return arg & select.POLLIN
        return -1


callback_stream = CallbackStream()
nested_poll.register(callback_stream, select.POLLIN)
callback_results = []


def scheduled_callback(_):
    before = nested_poll.profile_stats()
    callback_results.append(before["pending_count"] == 1)
    callback_stream.raise_error = True
    try:
        nested_poll.poll(0)
    except ValueError as exc:
        callback_results.append(str(exc) == "callback")
    else:
        callback_results.append(False)
    callback_stream.raise_error = False
    after_error = nested_poll.profile_stats()
    callback_results.append(
        after_error["loop_count"] > before["loop_count"]
        and after_error["sweep_count"] > before["sweep_count"]
        and after_error["pending_count"] == 1
    )
    callback_results.append(nested_poll.poll(0) == [(callback_stream, select.POLLIN)])
    snapshot = nested_poll.profile_stats(reset=True)
    callback_results.append(snapshot["pending_count"] == 1 and nested_poll.profile_stats() == zero)
    callback_results.append(nested_poll.poll(0) == [(callback_stream, select.POLLIN)])
    # Resetting counters must not clear the active-dispatch guard.
    callback_results.append(nested_poll.profile_stats()["pending_count"] == 0)


micropython.schedule(scheduled_callback, None)
nested_poll.poll(0)
print("nested callbacks", callback_results == [True] * 7)
after_callback = nested_poll.profile_stats()
print(
    "nested reset",
    after_callback["loop_count"] >= 2
    and after_callback["sweep_count"] >= 2
    and after_callback["pending_count"] == 0
    and all(after_callback[k] >= 0 for k in keys),
)
nested_poll.poll(0)
print("pending recovered", nested_poll.profile_stats()["pending_count"] == 1)
nested_poll.unregister(callback_stream)
