#!/usr/bin/env python3
# host_bridge.py - run the host side of a multitest on this Linux host.
#
# Launched by run-multitests.py (PyInstanceBleakHost) as:
#     python3 host_bridge.py <test_file>
#
# The runner writes, to this process's stdin, first a block of injected globals
# (the SET lines the device instances emitted before the barrier), then the
# broadcast lines the runner forwards. This script:
#   1. reads the injected-globals block,
#   2. loads host_instance() from the test file,
#   3. runs it on a worker thread with a synchronous multitest facade,
#   4. pumps an asyncio loop on the main thread for stdin and bleak GATT ops.
#
# host_instance() is plain host Python and may call:
#   multitest.print/next/globals/broadcast/wait/skip/output_metric
#   ble.<async GATT ops via the sync wrappers below>
#
# Output protocol matches the device-side multitest shim (see host_ble.py).

import asyncio
import sys
import threading

from host_ble import HostBle, HostMultitest, HostTestError, _repr, bdaddr_to_bleak


class SyncBle:
    # Synchronous wrapper around HostBle's coroutines so host_instance() can be
    # plain (non-async) Python. Each call is scheduled on the main-thread loop.

    def __init__(self, loop, ble):
        self._loop = loop
        self._ble = ble

    def _run(self, coro):
        return asyncio.run_coroutine_threadsafe(coro, self._loop).result()

    def active(self, on):
        return self._run(self._ble.active(on))

    async def connect(self, address, timeout=10.0):
        return await self._ble.connect(address, timeout=timeout)

    def connect_sync(self, address, timeout=10.0):
        return self._run(self.connect(address, timeout))

    async def scan(self, duration_s, filter_address=None):
        return await self._ble.scan(duration_s, filter_address=filter_address)

    def scan_sync(self, duration_s, filter_address=None):
        return self._run(self.scan(duration_s, filter_address))

    async def discover_characteristic(self, service_uuid, char_uuid):
        return await self._ble.discover_characteristic(service_uuid, char_uuid)

    def discover_characteristic_sync(self, service_uuid, char_uuid):
        return self._run(self.discover_characteristic(service_uuid, char_uuid))

    async def read(self):
        return await self._ble.read()

    def read_sync(self):
        return self._run(self.read())

    async def write(self, data, response=True):
        return await self._ble.write(data, response=response)

    def write_sync(self, data, response=True):
        return self._run(self.write(data, response))

    async def start_notify(self):
        return await self._ble.start_notify()

    def start_notify_sync(self):
        return self._run(self.start_notify())

    async def wait_notify(self, timeout=5.0):
        return await self._ble.wait_notify(timeout=timeout)

    def wait_notify_sync(self, timeout=5.0):
        return self._run(self.wait_notify(timeout))

    async def disconnect(self):
        return await self._ble.disconnect()

    def disconnect_sync(self):
        return self._run(self.disconnect())

    def wait_disconnected_sync(self, timeout=10.0):
        return self._run(self._ble.wait_disconnected(timeout=timeout))


GLOBALS_BEGIN = "@GLOBALS"
GLOBALS_END = "@ENDGLOBALS"


def load_host_instance(test_file, ns):
    # Extract the host_instance() function from the test file and exec it in
    # ns, the namespace main() provides (multitest, ble, injected globals).
    # The rest of the file is MicroPython and is not run. Uses ast so the
    # function can appear anywhere in the file.
    import ast

    with open(test_file) as f:
        source = f.read()
    tree = ast.parse(source)
    func_node = None
    for node in ast.walk(tree):
        if isinstance(node, ast.FunctionDef) and node.name == "host_instance":
            func_node = node
            break
    if func_node is None:
        raise HostTestError("no host_instance() in " + test_file)
    func_src = ast.get_source_segment(source, func_node)
    exec(compile(func_src, test_file, "exec"), ns)
    if "host_instance" not in ns:
        raise HostTestError("host_instance not defined in " + test_file)
    return ns["host_instance"]


def read_globals_block():
    # Read the injected-globals block the runner writes to stdin before the
    # worker starts: @GLOBALS, assignment lines, @ENDGLOBALS. Returns a dict.
    line = sys.stdin.readline()
    while line and line.strip() != GLOBALS_BEGIN:
        line = sys.stdin.readline()
    if not line:
        return {}
    globs_src = []
    while True:
        line = sys.stdin.readline()
        if not line or line.strip() == GLOBALS_END:
            break
        globs_src.append(line)
    g = {}
    if globs_src:
        exec("".join(globs_src), g)
    return g


def stdin_thread(loop, mt):
    # Dedicated thread: blocking readline is fine here. Dispatch broadcast
    # lines to the facade on the loop thread.
    while True:
        line = sys.stdin.readline()
        if not line:
            break
        loop.call_soon_threadsafe(mt.feed, line)


def main():
    if len(sys.argv) < 2:
        print("usage: host_bridge.py <test_file> [address]", file=sys.stderr)
        sys.exit(2)
    test_file = sys.argv[1]
    fixed_address = sys.argv[2] if len(sys.argv) > 2 else None

    # Read injected globals (BDADDR etc.) before anything else.
    injected = read_globals_block()

    loop = asyncio.new_event_loop()
    asyncio.set_event_loop(loop)

    mt = HostMultitest(loop, sys.stdin, sys.stdout)
    mt.injected = injected
    ble = HostBle()
    if fixed_address:
        ble.fixed_address = fixed_address
    sync_ble = SyncBle(loop, ble)
    ns = {"HostTestError": HostTestError, "bdaddr_to_bleak": bdaddr_to_bleak}
    ns.update(injected)
    ns["multitest"] = mt
    ns["ble"] = sync_ble
    host_instance = load_host_instance(test_file, ns)

    def worker():
        try:
            host_instance()
        except HostTestError as e:
            print("HOST ERROR:", e, file=sys.stderr)
        except Exception as e:
            print("HOST ERROR:", type(e).__name__, e, file=sys.stderr)
        finally:
            sys.stdout.flush()
            loop.call_soon_threadsafe(loop.stop)

    t = threading.Thread(target=worker, daemon=True)
    t.start()
    threading.Thread(target=stdin_thread, args=(loop, mt), daemon=True).start()
    loop.run_forever()


if __name__ == "__main__":
    main()
