# Test TLS poll readiness over TCP, including scheduler wakeup.

try:
    import select
    import socket
    import ssl
    import time

    select.poll
except (ImportError, AttributeError):
    print("SKIP")
    raise SystemExit
try:
    import _thread
    import micropython

    micropython.schedule
except (ImportError, AttributeError):
    _thread = None


PORT = 8000

with open("ec_cert.der", "rb") as f:
    cert = f.read()
with open("ec_key.der", "rb") as f:
    key = f.read()


def instance0():
    multitest.globals(IP=multitest.get_network_ip())
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(socket.getaddrinfo("0.0.0.0", PORT)[0][-1])
    listener.listen(1)
    multitest.next()
    transport, _ = listener.accept()
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    stream = context.wrap_socket(transport, server_side=True)
    for command in (b"B", b"N"):
        assert stream.read(1) == command
        assert stream.write(b"abcdef") == 6
    command = stream.read(1)
    if command == b"C":
        assert stream.write(b"abcdef") == 6
        command = stream.read(1)
    assert command == b"Q"
    stream.close()
    listener.close()
    print("server done")


def instance1():
    multitest.next()
    transport = socket.socket()
    transport.connect(socket.getaddrinfo(IP, PORT)[0][-1])
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.load_verify_locations(cadata=cert)
    stream = context.wrap_socket(transport, server_hostname="micropython.local")
    poller = select.poll()
    poller.register(stream, select.POLLIN)

    for blocking, command in ((True, b"B"), (False, b"N")):
        stream.setblocking(blocking)
        assert poller.poll(0) == []
        start = time.ticks_ms()
        assert poller.poll(100) == []
        elapsed = time.ticks_diff(time.ticks_ms(), start)
        assert 80 <= elapsed < 2000
        assert stream.write(command) == 1
        assert poller.poll(2000)[0][1] & select.POLLIN
        assert stream.read(3) == b"abc"
        assert poller.poll(0)[0][1] & select.POLLIN
        assert stream.read(3) == b"def"
        assert poller.poll(0) == []
    print("buffered and deadlines")

    if _thread is not None:
        called = []

        def callback(_):
            called.append(1)
            assert stream.write(b"C") == 1

        def worker():
            time.sleep_ms(100)
            micropython.schedule(callback, None)

        _thread.start_new_thread(worker, ())
        start = time.ticks_ms()
        ready = poller.poll(2000)
        elapsed = time.ticks_diff(time.ticks_ms(), start)
        assert called == [1]
        assert ready and ready[0][1] & select.POLLIN
        assert elapsed < 1500
        assert stream.read(6) == b"abcdef"

    assert stream.write(b"Q") == 1
    ready = poller.poll(2000)
    assert ready and ready[0][1] & (select.POLLIN | select.POLLHUP | select.POLLERR)
    try:
        assert stream.read(1) == b""
    except OSError:
        assert poller.poll(0)[0][1] & 0x20  # MP_STREAM_POLL_NVAL
    print("peer closed")
    stream.close()
