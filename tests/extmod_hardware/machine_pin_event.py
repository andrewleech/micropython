# Requires a wired GPIO loopback using the first encoder loopback pair.
# requires: target-wiring

try:
    from machine import Pin, PinEvent
    from target_wiring import encoder_loopback_out_pins, encoder_loopback_in_pins
except ImportError:
    print("SKIP")
    raise SystemExit

import asyncio
import gc
import select
import time

out = Pin(encoder_loopback_out_pins[0], Pin.OUT, value=0)
pin = Pin(encoder_loopback_in_pins[0], Pin.IN)
time.sleep_ms(10)


def drive(value):
    out.value(value)
    time.sleep_ms(10)


def busy(fn):
    try:
        fn()
    except OSError:
        return True
    return False


# Existing IRQ ownership is preserved in both directions.
old_irq = pin.irq(lambda p: None, trigger=Pin.IRQ_RISING)
assert busy(lambda: PinEvent(pin))
pin.irq(handler=None)
event = PinEvent(pin, Pin.IRQ_RISING | Pin.IRQ_FALLING)
assert busy(lambda: PinEvent(pin))
assert busy(lambda: pin.irq(lambda p: None))
assert busy(lambda: pin.irq(handler=None))
assert busy(lambda: old_irq.trigger(Pin.IRQ_FALLING))

poll = select.poll()
poll.register(event, select.POLLIN)
assert not poll.poll(0)
drive(1)
assert poll.poll(0)
assert poll.poll(0)  # Poll must not consume readiness.
assert event.take() == 1
assert not poll.poll(0)
drive(0)
drive(1)
drive(0)
assert event.read(1) == b"\x00"
assert event.take() is None
poll.unregister(event)
event.deinit()
event.deinit()

# Edges latched before registration remain visible after registration.
drive(0)
event = PinEvent(pin, Pin.IRQ_RISING)
drive(1)
poll.register(event, select.POLLIN)
assert poll.poll(0)
assert event.take() == 1
drive(0)
assert not poll.poll(0)
poll.unregister(event)
event.deinit()


# Stream callbacks receive the Python subclass wrapper, not the native base.
class SubPinEvent(PinEvent):
    pass


drive(0)
event = SubPinEvent(pin, Pin.IRQ_RISING | Pin.IRQ_FALLING)
poll.register(event, select.POLLIN)
assert not poll.poll(0)
drive(1)
assert poll.poll(0)
assert event.read(1) == b"\x01"
assert not poll.poll(0)
drive(0)
assert poll.poll(0)
assert event.take() == 0
event.deinit()
assert poll.poll(0)[0][1] & select.POLLHUP
poll.unregister(event)


async def exercise():
    drive(0)
    edge = asyncio.PinEvent(pin, Pin.IRQ_RISING | Pin.IRQ_FALLING)
    drive(1)
    assert await edge.wait_edge() == 1

    waiting = asyncio.create_task(edge.wait_edge())
    await asyncio.sleep_ms(0)
    second = asyncio.create_task(edge.wait_edge())
    try:
        await second
        assert False
    except RuntimeError:
        pass
    waiting.cancel()
    try:
        await waiting
    except asyncio.CancelledError:
        pass
    drive(0)
    assert await edge.wait_edge() == 0

    waiting = asyncio.create_task(edge.wait_edge())
    await asyncio.sleep_ms(0)
    gc.collect()
    drive(1)
    assert await waiting == 1
    waiting = asyncio.create_task(edge.wait_edge())
    await asyncio.sleep_ms(0)
    edge.deinit()
    try:
        await waiting
        assert False
    except OSError:
        pass


asyncio.run(exercise())
event = PinEvent(pin)
event.deinit()
print("PASS")
