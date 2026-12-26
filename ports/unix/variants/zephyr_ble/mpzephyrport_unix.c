/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2026 Andrew Leech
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

// Port functions for the Zephyr BLE host. HCI goes over a Linux HCI user channel, which gives
// this process exclusive raw access to a Bluetooth controller.

#include "py/mpconfig.h"

#if MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "py/runtime.h"
#include "py/mphal.h"
#include "extmod/modbluetooth.h"
#include "extmod/zephyr_ble/h4.h"
#include "extmod/zephyr_ble/mp_zephyr_port.h"
#include <zephyr/kernel.h>
#include <zephyr/net_buf.h>

// From the kernel's hci_sock.h, which has no uapi header.
#define BTPROTO_HCI 1
#define HCI_CHANNEL_USER 1
#define HCIDEVDOWN _IOW('H', 202, int)

struct sockaddr_hci {
    sa_family_t hci_family;
    unsigned short hci_dev;
    unsigned short hci_channel;
};

// Largest packet from the controller: H4 type, ACL header and 1024 bytes.
#define HCI_RX_PACKET_SIZE (1 + 4 + 1024)

#define HCI_TICK_US (1000)
#define HCI_OPEN_TIMEOUT_MS (3000)

static int hci_fd = -1;
static uint8_t rx_packet[HCI_RX_PACKET_SIZE];
// Length of the packet in rx_packet, or 0 if the host has received it.
static size_t rx_packet_len;

// SIGALRM stands in for the interrupt that drives BLE on bare-metal ports. It
// schedules the BLE task, and makes blocking system calls return so that it runs.
// It repeats because a signal arriving just before a system call can't wake it.
static void hci_tick_handler(int signum) {
    (void)signum;
    mp_zephyr_poll_now();
}

// Unwind when terminated, so that the user channel is closed cleanly.
static void hci_term_handler(int signum) {
    (void)signum;
    mp_sched_keyboard_interrupt();
}

static void hci_tick_set(suseconds_t interval_us) {
    struct itimerval it = {
        .it_interval.tv_usec = interval_us,
        .it_value.tv_usec = interval_us,
    };
    setitimer(ITIMER_REAL, &it, NULL);
}

mp_uint_t mp_unix_zephyr_ble_atomic_begin(void) {
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGALRM);
    sigprocmask(SIG_BLOCK, &set, &old);
    return sigismember(&old, SIGALRM);
}

void mp_unix_zephyr_ble_atomic_end(mp_uint_t was_blocked) {
    if (!was_blocked) {
        sigset_t set;
        sigemptyset(&set);
        sigaddset(&set, SIGALRM);
        sigprocmask(SIG_UNBLOCK, &set, NULL);
    }
}

int mp_bluetooth_zephyr_port_rand(void *buf, size_t len) {
    return getentropy(buf, len) == 0 ? 0 : -errno;
}

struct net_buf *mp_zephyr_port_hci_read(void) {
    if (rx_packet_len == 0) {
        // Each read returns one whole H4 packet.
        ssize_t ret = recv(hci_fd, rx_packet, sizeof(rx_packet), MSG_DONTWAIT);
        if (ret <= 0) {
            return NULL;
        }
        rx_packet_len = ret;
    }
    return mp_zephyr_h4_to_buf(rx_packet, &rx_packet_len);
}

void mp_zephyr_port_hci_close(bool failed) {
    (void)failed;
    hci_tick_set(0);
    if (hci_fd >= 0) {
        // The kernel resets the controller here. A signal would interrupt that, and
        // then bluetoothd's attempt to power the controller up again fails.
        sigset_t set, old;
        sigfillset(&set);
        sigprocmask(SIG_BLOCK, &set, &old);
        close(hci_fd);
        sigprocmask(SIG_SETMASK, &old, NULL);
        hci_fd = -1;
    }
}

// The host doesn't close the driver at exit, or if it was interrupted.
__attribute__((destructor))
static void hci_exit(void) {
    mp_zephyr_port_hci_close(true);
}

static void hci_signals_init(void) {
    // Without SA_RESTART, so that system calls are interrupted.
    struct sigaction sa = { .sa_handler = hci_tick_handler };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGALRM, &sa, NULL);

    // A second SIGTERM terminates immediately.
    sa.sa_handler = hci_term_handler;
    sa.sa_flags = SA_RESETHAND;
    sigaction(SIGTERM, &sa, NULL);
}

int mp_zephyr_port_hci_open(void) {
    mp_zephyr_port_hci_close(true);
    hci_signals_init();
    const char *env = getenv("MICROPYBTHCI");
    int dev_id = env == NULL ? 0 : atoi(env);

    int fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    int err = fd < 0 ? errno : 0;
    if (!err) {
        struct sockaddr_hci addr = {
            .hci_family = AF_BLUETOOTH,
            .hci_dev = dev_id,
            .hci_channel = HCI_CHANNEL_USER,
        };
        // A user channel needs the device to be down. bluetoothd may be bringing it
        // up, or another process closing its user channel, so keep trying.
        mp_uint_t start = mp_hal_ticks_ms();
        for (;;) {
            ioctl(fd, HCIDEVDOWN, dev_id);
            if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
                break;
            }
            err = errno;
            if ((err != EBUSY && err != EUSERS) || mp_hal_ticks_ms() - start > HCI_OPEN_TIMEOUT_MS) {
                close(fd);
                break;
            }
            err = 0;
            k_sleep(K_MSEC(20));
        }
    }
    if (err) {
        mp_printf(&mp_plat_print, "HCI ERROR: cannot open hci%d: %s\n", dev_id, strerror(err));
        return -err;
    }

    hci_fd = fd;
    rx_packet_len = 0;
    hci_tick_set(HCI_TICK_US);
    return 0;
}

int mp_zephyr_port_hci_write(const uint8_t *packet, size_t len) {
    ssize_t ret;
    do {
        ret = write(hci_fd, packet, len);
    } while (ret < 0 && errno == EINTR);
    return ret < 0 ? -errno : 0;
}

void mp_zephyr_port_poll_in_ms(uint32_t ms) {
    // The tick polls more often than this.
    (void)ms;
}

#endif // MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR
