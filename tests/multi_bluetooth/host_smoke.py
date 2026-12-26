# Plumbing smoke test for the host bridge: no BLE peer required.
#
# Models the real BLE test slot structure without touching a radio:
#   instance0     - device-side peripheral partner (protocol only)
#   instance1     - device-side central (protocol only)
#   host_instance - host-side central, mirrors instance1's output
#
# num_instances is 2 (from instance0/instance1). The host slot runs
# host_instance() instead of instance1() when the slot is a host instance, so:
#   -t unix -t unix  exercises instance0 + instance1
#   -t unix -t host  exercises instance0 + host_instance
# Both must produce identical output, validated against the .exp file.


def instance0():
    multitest.globals(DEVICE_VAL=42)
    multitest.next()
    multitest.broadcast("dev:ping")
    multitest.wait("host:pong")
    print("device done")


def instance1():
    multitest.next()
    print("central_start")
    print("DEVICE_VAL", DEVICE_VAL)
    multitest.wait("dev:ping")
    print("central got dev:ping")
    multitest.broadcast("host:pong")
    print("central_done")


def host_instance():
    multitest.next()
    multitest.print("central_start")
    multitest.print("DEVICE_VAL", multitest.injected.get("DEVICE_VAL"))
    msg = multitest.wait("dev:ping")
    multitest.print("central got dev:ping")
    multitest.broadcast("host:pong")
    multitest.print("central_done")
