Zephyr BLE stack
================

This directory runs Zephyr's Bluetooth host, and on nRF52 also its link layer controller, as
the implementation of the `bluetooth` module. It does not need the Zephyr RTOS. The sources in
`lib/zephyr` are compiled as they are, with Zephyr's own headers and kernel objects, on
MicroPython's scheduler and one stack.

`ports/zephyr` uses only `modbluetooth_zephyr.c` from here, on the real Zephyr kernel.

How it works
------------

- Work queues are run by a function, `mp_zephyr_poll()`, from the MicroPython scheduler. An
  interrupt from the controller calls `mp_zephyr_poll_now()` to schedule it. Python callbacks
  (`BLE.irq()`) are called from work handlers, so they also run in the scheduler.
- A Zephyr function that waits, for example for the response to an HCI command, stays on the
  stack and polls until it is woken. While a work handler waits, the other work queues can run
  on top of it. See the rules in `kernel/sched.c` and `kernel/work.c`.
- `BLE.active(False)` from a callback is done after the callback has returned.
- The options come from Zephyr's Kconfig files and the `.conf` files in `kconfig/`. To change
  one, add a `.conf` file to `ZEPHYR_BLE_CONF` in the board or variant. The build stops if
  Kconfig does not accept a value. The result is in `zephyr_ble/autoconf.h` in the build
  directory.
- `kconfig/gen_headers.py` makes the other headers that a Zephyr build generates.

Build with `ZEPHYR_BLE_DEBUG=1` for debug output of the binding. Builds with `DEBUG=1` enable
Zephyr's `__ASSERT()`.

Files
-----

- `modbluetooth_zephyr.c`: the binding.
- `mp_zephyr_port.h`: the functions that a port supplies, and can use.
- `poll.c`, `soft_timer.c`: connect the host to the scheduler and to time.
- `kernel/`: the scheduler for Zephyr's kernel files.
- `include/`: replacements for a few of Zephyr's headers.
- `h4.c`: the HCI driver for external controllers. The port supplies its transport, see `h4.h`.
- `bond_keys.c`: storage of bonds with `_IRQ_GET_SECRET` and `_IRQ_SET_SECRET`.
- `gatt_alloc.c`: memory for the GATT server on ports without a C heap.
- `*_wrapper.c`: include a source of Zephyr to change something in it, see each file.
- `crypto/`: the PSA functions that the host uses, on TinyCrypt.
- `controller/`: interrupts, clocks, devices and flash access for the on-core controller.
- `sources.txt`, `sources_controller.txt`: the sources, for `zephyr_ble.mk` and
  `zephyr_ble.cmake`.

Adding a port
-------------

1. Set `MICROPY_PY_BLUETOOTH = 1` and `MICROPY_BLUETOOTH_ZEPHYR = 1`. This includes
   `zephyr_ble.mk`. With CMake include `zephyr_ble.cmake` and link the target
   `micropy_extmod_zephyr_ble`. The stack runs on one thread, so `MICROPY_PY_THREAD` must be 0.
2. Add `INCLUDE iterable_sections.ld` to the `.data` section of the linker script. Zephyr
   collects objects in arrays there. They are not constant, so they must be in initialised RAM.
3. Write the port functions in `mp_zephyr_port.h`, and those in `h4.h` that open, close, read
   and write the transport of the controller.
   `ports/unix/variants/zephyr_ble/mpzephyrport_unix.c` is an example that reads whole
   packets, and `ports/stm32/mpzephyrport.c` one for a UART.
4. Without soft timers set `ZEPHYR_BLE_SOFT_TIMER = 0` and write `mp_zephyr_port_poll_in_ms()`.
5. Without `malloc()` set `MICROPY_BLUETOOTH_ZEPHYR_GATT_POOL` to 1.
