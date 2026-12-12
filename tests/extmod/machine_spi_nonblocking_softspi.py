# Test that machine.SoftSPI does not support non-blocking mode or the SPI stream
# protocol, on ports that build the non-blocking SPI API.
# Most boards use the first PWM loopback pair; H563 uses SPI1 loopback pins
# because PD0 and PD1 are connected to the CAN fixture.
# requires: target-wiring

try:
    import errno
    import select
    import sys
    from machine import Pin, SoftSPI
    from target_wiring import pwm_loopback_pins
except ImportError:
    print("SKIP")
    raise SystemExit

if "NUCLEO_H563ZI" in sys.implementation._machine:
    sck, mosi, miso = "A5", "B5", "G9"
else:
    sck, mosi = pwm_loopback_pins[0]
    miso = mosi
spi = SoftSPI(100000, sck=Pin(sck), mosi=Pin(mosi), miso=Pin(miso))

# Without the feature the non-blocking methods do not exist.
if not hasattr(spi, "setblocking"):
    print("SKIP")
    raise SystemExit


def expect_unsupported(call):
    try:
        call()
    except OSError as er:
        return er.errno == errno.EOPNOTSUPP
    return False


# Non-blocking mode is refused; blocking mode is the only mode and can be "set".
assert expect_unsupported(lambda: spi.setblocking(False))
assert spi.setblocking(True) is None
print("setblocking(False) unsupported")

# The refused request leaves blocking transfers unchanged.
assert spi.write(b"abc") is None
assert len(spi.read(3)) == 3
assert spi.readinto(bytearray(3)) is None
assert spi.write_readinto(b"abc", bytearray(3)) is None
print("blocking transfers unchanged")

# Stream-only methods are either no-ops or refuse, and the object is not a stream.
assert spi.flush() is None
assert spi.cancel_read() is None
assert expect_unsupported(spi.irq)
assert expect_unsupported(lambda: spi.irq(lambda dev: None))
try:
    select.poll().register(spi, select.POLLIN)
    raise AssertionError("SoftSPI registered with poll")
except OSError:
    pass
assert spi.close() is None
print("stream operations unsupported")
