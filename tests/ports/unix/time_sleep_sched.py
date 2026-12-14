# Test time.sleep() handling of scheduled callbacks and negative values.

try:
    import micropython

    micropython.schedule
    # The duration check below passes a float sleep length.
    50 / 1000
except (ImportError, AttributeError, TypeError):
    print("SKIP")
    raise SystemExit

import time

# A negative sleep raises ValueError. Which numeric branch this exercises
# (float or integer) depends on the build's float support.
try:
    time.sleep(-1)
    print("FAIL: no ValueError")
except ValueError:
    print("ValueError")

# A callback scheduled before the sleep is processed during the sleep call.
result = []
micropython.schedule(lambda _: result.append(1), None)
time.sleep(0)
print("callback:", result)

# Sleep still sleeps for the requested duration. Allow one tick of slack on the
# lower bound: ticks_ms() has 1 ms resolution, so a 50 ms sleep measured across
# a tick boundary can read 49 ms even though the sleep waited the full duration.
# Compute the float from integers at runtime as some builds lack float literals.
start = time.ticks_ms()
time.sleep(50 / 1000)
elapsed = time.ticks_diff(time.ticks_ms(), start)
if 49 <= elapsed < 500:
    print("timing ok")
else:
    print("timing FAIL:", elapsed, "ms")
