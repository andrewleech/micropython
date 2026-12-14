try:
    import io
    import select

    extra_coverage
    select.select
except (ImportError, AttributeError, NameError):
    print("SKIP")
    raise SystemExit

try:
    SelectSignalStream
except NameError:
    pass
else:
    print("SKIP")
    raise SystemExit


class Stream(io.IOBase):
    def __init__(self):
        self.requests = []

    def ioctl(self, request, arg):
        self.requests.append(request)
        return arg if request == 3 else -1


s = Stream()
p = select.poll()
p.register(s, select.POLLIN)
assert 13 not in s.requests
assert p.poll(0) == [(s, select.POLLIN)]
p.unregister(s)
assert 13 not in s.requests
print("feature off ok")
