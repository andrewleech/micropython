# Host-side BLE support for run-multitests.py.
#
# Lets one side of a multitest run on this Linux host using the bleak library
# (BlueZ backend) instead of a MicroPython device. The host instance is driven
# by the runner through the same PyInstance interface as a device (readline,
# write, start_file, stop), so the runner needs no special-casing beyond
# choosing this instance for one slot.
#
# Protocol (identical to the device-side multitest shim in run-multitests.py):
#   SET name = repr   -> inject a global into the device instances
#   NEXT              -> barrier: this phase is done
#   BROADCAST msg     -> send msg to every other instance
#   <msg>             -> wait for another instance to broadcast msg
#   OUTPUT_METRIC x   -> record a metric
#   SKIP              -> skip the test
#
# The host test body lives in a companion file <test>.host.py defining
# host_instance(mt, ble), written in plain host Python. mt is a synchronous
# facade over the line protocol; ble is a small async-friendly GATT helper.
# See host_bridge.py for the runner-side wiring.

import asyncio
import socket
import sys

try:
    from bleak import BleakClient, BleakScanner
except ImportError:
    BleakClient = None
    BleakScanner = None


class HostTestError(Exception):
    pass


def _repr(value):
    # Match the repr() the device-side multitest.globals shim uses so SET lines
    # are consistent between host and device instances.
    if isinstance(value, tuple):
        inner = ", ".join(_repr(v) for v in value)
        return "(" + inner + ("," if len(value) == 1 else "") + ")"
    if isinstance(value, list):
        return "[" + ", ".join(_repr(v) for v in value) + "]"
    if isinstance(value, str):
        return "'" + value + "'"
    return repr(value)


def bdaddr_to_bleak(bdaddr):
    # The device emits ble.config("mac") as (addr_type, addr_bytes), with the
    # address bytes in big-endian order (the stacks reverse Zephyr's LE to BE
    # for MicroPython; gap_connect expects the same BE order). bleak and BlueZ
    # use a colon string of the BE MAC, so no byte reversal is needed.
    addr_type, addr = bdaddr
    if len(addr) != 6:
        raise HostTestError("invalid BDADDR length {}".format(len(addr)))
    return ":".join("{:02X}".format(b) for b in bytes(addr))


class HostMultitest:
    # Synchronous facade used by host_instance(). Output goes to stdout (the
    # runner reads it); blocking waits resolve when the runner writes the
    # matching broadcast line to stdin.

    def __init__(self, loop, stdin_reader, stdout_writer):
        self._loop = loop
        self._stdin = stdin_reader
        self._stdout = stdout_writer
        self._waits = {}

    def _emit(self, line):
        self._stdout.write(line + "\n")
        self._stdout.flush()

    def print(self, *args):
        self._emit(" ".join(str(a) for a in args))

    def flush(self):
        pass

    def next(self):
        self._emit("NEXT")

    def skip(self):
        self._emit("SKIP")
        raise HostTestError("skip")

    def globals(self, **kwargs):
        for name, value in kwargs.items():
            self._emit("SET {} = {}".format(name, _repr(value)))

    def broadcast(self, msg):
        self._emit("BROADCAST " + msg)

    def wait(self, msg):
        # Called from the worker thread. Schedule the wait coroutine on the
        # loop and block until the runner feeds the matching broadcast.
        return asyncio.run_coroutine_threadsafe(self._wait(msg), self._loop).result()

    async def _wait(self, msg):
        fut = self._loop.create_future()
        self._waits[msg] = fut
        try:
            return await fut
        finally:
            self._waits.pop(msg, None)

    def output_metric(self, data):
        self._emit("OUTPUT_METRIC " + str(data))

    def get_network_ip(self):
        return "127.0.0.1"

    def feed(self, line):
        # Called from the stdin thread when the runner forwards a broadcast.
        # The runner writes the full line "BROADCAST <msg>", so strip the
        # prefix to match the bare message stored by wait().
        msg = line.rstrip("\r\n")
        if msg.startswith("BROADCAST "):
            msg = msg[len("BROADCAST ") :]
        fut = self._waits.get(msg)
        if fut is not None and not fut.done():
            fut.set_result(msg)


class HostBle:
    # GATT helper mirroring the subset of the MicroPython central API the tests
    # use. Methods are coroutines; host_instance() awaits them.

    SERVICE_READ = "read"
    SERVICE_WRITE = "write"

    def __init__(self):
        self._client = None
        self._char = None
        self._notify_data = asyncio.Queue()
        self._disconnected = asyncio.Event()
        self._disconnect_watcher = None
        self.fixed_address = None

    async def active(self, on):
        # bleak has no explicit active(); this is a no-op placeholder so test
        # bodies that call ble.active(1)/ble.active(0) still run.
        pass

    async def scan(self, duration_s, filter_address=None):
        # Active scan for duration_s. Returns a list of
        # (addr_type, addr_bytes, adv_type, rssi, adv_data) tuples matching the
        # device-side _IRQ_SCAN_RESULT data layout, so a host_instance() can
        # reuse the device-side scan-result handling. filter_address narrows to
        # one peripheral as a colon-string MAC; None scans everything.
        if BleakScanner is None:
            raise HostTestError("bleak is not installed")
        results = []

        def on_detection(device, adv):
            addr_bytes = bytes(int(b, 16) for b in device.address.split(":"))
            # Device-side reports the MAC big-endian; bleak gives the same BE
            # string, so no byte reversal is needed. addr_type 1 = random, which
            # is what the MicroPython peripheral uses.
            results.append((1, addr_bytes, 0, adv.rssi, adv.service_data or {}))

        scanner = BleakScanner(detection_callback=on_detection, scanning_mode="active")
        await scanner.start()
        await asyncio.sleep(duration_s)
        await scanner.stop()
        if filter_address is not None:
            results = [
                r for r in results if ":".join("{:02X}".format(b) for b in r[1]) == filter_address
            ]
        return results

    async def wait_for_address(self, address, timeout=15.0):
        # Block until the peripheral is visible again. After a disconnect the
        # peripheral needs a few seconds to resume advertising, so a bare
        # BleakClient.connect() can race that and raise BleakDeviceNotFoundError.
        if BleakScanner is None:
            return
        dev = await BleakScanner.find_device_by_address(address, timeout=timeout)
        if dev is None:
            raise HostTestError("peripheral {} not visible within {}s".format(address, timeout))

    async def connect(self, address, timeout=10.0):
        if BleakClient is None:
            raise HostTestError("bleak is not installed")
        if self.fixed_address:
            address = self.fixed_address
        await self.wait_for_address(address)
        self._client = BleakClient(address, timeout=timeout)
        self._disconnected.clear()
        self._client.disconnected_callback = self._on_disconnected
        await self._client.connect()
        return self._client

    def _on_disconnected(self, client):
        self._disconnected.set()

    async def wait_disconnected(self, timeout=10.0):
        # bleak's disconnected_callback can miss a fast peer-initiated
        # disconnect (the callback never fires even though is_connected goes
        # False), so poll the client state as well as waiting on the event.
        deadline = asyncio.get_event_loop().time() + timeout
        while True:
            if self._disconnected.is_set():
                return
            if self._client is not None and not self._client.is_connected:
                self._disconnected.set()
                return
            remaining = deadline - asyncio.get_event_loop().time()
            if remaining <= 0:
                raise asyncio.TimeoutError()
            try:
                # Wake periodically to re-check is_connected even if the
                # callback never fires.
                await asyncio.wait_for(self._disconnected.wait(), timeout=min(remaining, 0.2))
            except asyncio.TimeoutError:
                pass

    async def discover_characteristic(self, service_uuid, char_uuid):
        for service in self._client.services:
            if str(service.uuid).lower() == service_uuid.lower():
                for char in service.characteristics:
                    if str(char.uuid).lower() == char_uuid.lower():
                        self._char = char
                        return char
        raise HostTestError(
            "characteristic {} not found in service {}".format(char_uuid, service_uuid)
        )

    async def read(self):
        return bytes(await self._client.read_gatt_char(self._char))

    async def write(self, data, response=True):
        await self._client.write_gatt_char(self._char, data, response=response)

    async def start_notify(self):
        await self._client.start_notify(self._char, self._on_notify)

    async def stop_notify(self):
        await self._client.stop_notify(self._char)

    def _on_notify(self, char, data):
        self._notify_data.put_nowait(bytes(data))

    async def wait_notify(self, timeout=5.0):
        return await asyncio.wait_for(self._notify_data.get(), timeout=timeout)

    async def disconnect(self):
        # Return True when a live connection was torn down, mirroring the
        # device-side gap_disconnect() return value the .exp files expect.
        if self._client is not None and self._client.is_connected:
            await self._client.disconnect()
            self._client = None
            return True
        self._client = None
        return False

    @property
    def mtu(self):
        return self._client.mtu_size if self._client else 23


# --- L2CAP helper (AF_BLUETOOTH) ---
#
# Mirrors the subset of the MicroPython L2CAP API the tests use, over Linux
# native L2CAP sockets. bind/connect take a colon-string address, e.g.
# "9C:B6:D0:DF:3B:30" (verified on this host; the 6-tuple form fails).
#
# Note: a single Bluetooth controller cannot loop L2CAP back to itself, so this
# is for host<->external-device L2CAP tests, not same-host loopback.


class HostL2cap:
    def __init__(self, address=None):
        self._address = address
        self._sock = None

    def active(self, on):
        if on:
            self._sock = socket.socket(
                socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP
            )
            if self._address is not None:
                self._sock.bind((self._address, 0))
        else:
            self.close()

    def listen(self, backlog=1):
        self._sock.listen(backlog)

    def accept(self):
        conn, _addr = self._sock.accept()
        return HostL2capChannel(conn)

    def connect(self, address, psm):
        self._sock.connect((address, psm))
        return HostL2capChannel(self._sock)

    @property
    def psm(self):
        return self._sock.getsockname()[1] if self._sock else None

    def close(self):
        if self._sock is not None:
            self._sock.close()
            self._sock = None


class HostL2capChannel:
    def __init__(self, sock):
        self._sock = sock

    def send(self, data):
        self._sock.send(data)

    def recv(self, bufsize=512):
        return self._sock.recv(bufsize)

    def recv_into(self, buf):
        data = self._sock.recv(len(buf))
        buf[: len(data)] = data
        return len(data)

    def close(self):
        self._sock.close()
