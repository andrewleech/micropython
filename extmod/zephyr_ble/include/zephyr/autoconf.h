/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2025 MicroPython Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

#ifndef MICROPY_INCLUDED_ZEPHYR_BLE_AUTOCONF_H
#define MICROPY_INCLUDED_ZEPHYR_BLE_AUTOCONF_H

// Zephyr's options: the generated file, see kconfig/gen_autoconf.py, and the options that
// Kconfig can't supply.

#include "zephyr_ble/autoconf.h"

// Zephyr gets the architecture from the board. Here the compiler knows it.
#if defined(__arm__)
#define CONFIG_ARM 1
#define CONFIG_CPU_CORTEX_M 1
#elif defined(__aarch64__)
#define CONFIG_ARM64 1
#elif defined(__i386__) || defined(__x86_64__)
#define CONFIG_X86 1
#endif
#if __SIZEOF_POINTER__ == 8
#define CONFIG_64BIT 1
#endif

// settings.c stores the bond keys, without Zephyr's settings subsystem. The value 0 is on
// purpose: `#if defined()` includes the code that calls it, and IS_ENABLED() leaves out the
// code that needs the subsystem.
#define CONFIG_BT_SETTINGS 0

// Leave out the controller's second receive thread. Kconfig always gives this
// stack a size, and the driver tests if it is defined.
#undef CONFIG_BT_CTLR_RX_PRIO_STACK_SIZE

// The port polls in place of the first one, so it needs no stack.
#undef CONFIG_BT_CTLR_RX_STACK_SIZE
#define CONFIG_BT_CTLR_RX_STACK_SIZE 1

// Newlib does not have this error code.
#include <errno.h>
#ifndef ESHUTDOWN
#define ESHUTDOWN (108)
#endif

#endif // MICROPY_INCLUDED_ZEPHYR_BLE_AUTOCONF_H
