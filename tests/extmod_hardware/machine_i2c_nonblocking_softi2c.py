# Test that machine.SoftI2C does not support non-blocking mode or the I2C stream
# protocol, on ports that build the non-blocking I2C API. SoftI2C only needs two
# pins with pull-ups; a target on the bus is not required.
# requires: target-wiring

try:
    import errno
    import select
    import sys
    from machine import SoftI2C

    try:
        from target_wiring import i2c_loopback_controller_kwargs as soft_kwargs
    except ImportError as er:
        # SEEED_ARCH_MIX: J3_16 (SCL) and J3_17 (SDA), the LPI2C1 pins.
        if "ARCH MIX" not in sys.implementation._machine:
            raise er
        soft_kwargs = {"scl": "J3_16", "sda": "J3_17"}
except ImportError:
    print("SKIP")
    raise SystemExit

i2c = SoftI2C(**soft_kwargs)

# Without the feature the non-blocking methods do not exist.
if not hasattr(i2c, "setblocking"):
    print("SKIP")
    raise SystemExit


def expect_unsupported(call):
    try:
        call()
    except OSError as er:
        return er.errno == errno.EOPNOTSUPP
    return False


def blocking_results():
    # Results of blocking operations on the bus, whether or not a target answers.
    results = [i2c.scan()]
    for call in (
        lambda: i2c.writeto(0x42, b""),
        lambda: i2c.readfrom(0x2A, 1),
        lambda: i2c.readfrom_mem(0x42, 0, 1),
    ):
        try:
            results.append(call())
        except OSError as er:
            results.append(er.errno)
    return results


before = blocking_results()

# Non-blocking mode is refused; blocking mode is the only mode and can be "set".
assert expect_unsupported(lambda: i2c.setblocking(False))
assert i2c.setblocking(True) is None
print("setblocking(False) unsupported")

# The refused request leaves blocking transfers unchanged.
assert blocking_results() == before
print("blocking transfers unchanged")

# Stream-only methods are either no-ops or refuse, and the object is not a stream.
assert i2c.flush() is None
assert expect_unsupported(i2c.irq)
assert expect_unsupported(lambda: i2c.irq(lambda dev: None))
try:
    select.poll().register(i2c, select.POLLIN)
    raise AssertionError("SoftI2C registered with poll")
except OSError:
    pass
print("stream operations unsupported")
