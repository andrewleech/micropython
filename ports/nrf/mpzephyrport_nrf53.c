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

// Port functions for the Zephyr BLE host on the nRF5340 application core. The controller,
// Zephyr's hci_ipc, runs on the network core. HCI goes over shared RAM:
//  - network core start/stop,
//  - an endpoint compatible with Zephyr's "zephyr,ipc-icmsg" backend
//    (subsys/ipc/ipc_service/lib/icmsg.c and pbuf.c, "unbound" disabled, no
//    "dcache-alignment"),
//  - a random generator seeded from the controller, as the application core has
//    no RNG peripheral.

#include "py/mpconfig.h"

#if MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include "py/misc.h"
#include "nrfx.h"
#include "nrf_clock.h"
#include "nrf_dppi.h"
#include "nrf_gpio.h"
#include "nrf_ipc.h"
#include "nrf_oscillators.h"
#include "nrf_reset.h"
#include "nrf_spu.h"
#include <tinycrypt/aes.h>

#include "extmod/zephyr_ble/h4.h"
#include "extmod/zephyr_ble/mp_zephyr_port.h"
#include "mpzephyrport_nrf53.h"

// Shared RAM, reserved from the application by boards/nrf5340_netcore_shm.ld
// and described by the devicetree overlay of the network core image.
#define SHM_APP_TO_NET      (0x20070000)
#define SHM_NET_TO_APP      (0x20078000)
#define SHM_SIZE            (0x8000)

#define IPC_CH_TO_NET       (0)
#define IPC_CH_FROM_NET     (1)
// RTC pretick (nRF53 anomaly 165) channels, expected by the network core image.
#define IPC_CH_PRETICK_FROM_NET (10)
#define IPC_CH_PRETICK_TO_NET   (11)
#define DPPI_CH_PRETICK     (31)
#define IPC_IRQ_PRIORITY    (6)

#define BOOT_TIMEOUT_MS     (3000)
#define RESPONSE_TIMEOUT_MS (1000)
#define TX_TIMEOUT_MS       (100)
#define TIMEOUT_STEP_US     (100)
#define TIMEOUT_STEPS(ms)   ((ms) * 1000 / TIMEOUT_STEP_US)

// Layout of a pbuf without handshake word and cache alignment.
#define PBUF_DATA_LEN       (SHM_SIZE - 2 * sizeof(uint32_t))
#define PBUF_HDR_LEN        (sizeof(uint32_t))

typedef struct {
    volatile uint32_t rd_idx;
    volatile uint32_t wr_idx;
    uint8_t data[PBUF_DATA_LEN];
} shm_pbuf_t;

#define TX_PBUF ((shm_pbuf_t *)SHM_APP_TO_NET)
#define RX_PBUF ((shm_pbuf_t *)SHM_NET_TO_APP)

static const uint8_t icmsg_magic[] = {
    0x45, 0x6d, 0x31, 0x6c, 0x31, 0x4b, 0x30, 0x72, 0x6e, 0x33, 0x6c, 0x69, 0x34
};

// Local copies of the indices owned by this side.
static uint32_t tx_wr_idx;
static uint32_t rx_rd_idx;

// Largest packet from the controller: H4 type, event header and 255 parameters.
static uint8_t rx_packet[1 + 2 + 255];
// Length of the packet in rx_packet, or 0 if the host has received it.
static size_t rx_packet_len;

static uint32_t pbuf_wrap(uint32_t idx) {
    return idx >= PBUF_DATA_LEN ? idx - PBUF_DATA_LEN : idx;
}

static uint32_t pbuf_align(uint32_t len) {
    return (len + 3) & ~3u;
}

// Write one packet and notify the network core. Returns false if it doesn't fit.
static bool pbuf_write(const uint8_t *data, size_t len) {
    uint32_t rd_idx = TX_PBUF->rd_idx;
    uint32_t wr_idx = tx_wr_idx;
    uint32_t occupied = rd_idx > wr_idx ? PBUF_DATA_LEN - (rd_idx - wr_idx) : wr_idx - rd_idx;
    if (PBUF_DATA_LEN - occupied - sizeof(uint32_t) < len + PBUF_HDR_LEN) {
        return false;
    }

    // Header: big-endian 16-bit length followed by two zero bytes.
    TX_PBUF->data[wr_idx] = len >> 8;
    TX_PBUF->data[wr_idx + 1] = len;
    TX_PBUF->data[wr_idx + 2] = 0;
    TX_PBUF->data[wr_idx + 3] = 0;
    wr_idx = pbuf_wrap(wr_idx + PBUF_HDR_LEN);

    size_t tail = MIN(len, PBUF_DATA_LEN - wr_idx);
    memcpy(&TX_PBUF->data[wr_idx], data, tail);
    memcpy(&TX_PBUF->data[0], data + tail, len - tail);

    tx_wr_idx = pbuf_wrap(pbuf_align(wr_idx + len));
    __DMB();
    TX_PBUF->wr_idx = tx_wr_idx;
    __DSB();
    nrf_ipc_task_trigger(NRF_IPC, nrf_ipc_send_task_get(IPC_CH_TO_NET));
    return true;
}

// Read a packet. Returns its length, or 0 if there is none.
static size_t pbuf_read(uint8_t *data, size_t size) {
    for (;;) {
        uint32_t wr_idx = RX_PBUF->wr_idx;
        uint32_t rd_idx = rx_rd_idx;
        if (rd_idx == wr_idx || wr_idx >= PBUF_DATA_LEN || (wr_idx & 3)) {
            return 0;
        }
        __DMB();
        size_t len = (RX_PBUF->data[rd_idx] << 8) | RX_PBUF->data[rd_idx + 1];
        uint32_t occupied = rd_idx > wr_idx ? PBUF_DATA_LEN - (rd_idx - wr_idx) : wr_idx - rd_idx;
        if (occupied < len + PBUF_HDR_LEN) {
            return 0;
        }
        rd_idx = pbuf_wrap(rd_idx + PBUF_HDR_LEN);

        // A packet larger than the caller's buffer is discarded.
        bool fits = len <= size;
        if (fits) {
            size_t tail = MIN(len, PBUF_DATA_LEN - rd_idx);
            memcpy(data, &RX_PBUF->data[rd_idx], tail);
            memcpy(data + tail, &RX_PBUF->data[0], len - tail);
        }
        rx_rd_idx = pbuf_wrap(pbuf_align(rd_idx + len));
        __DMB();
        RX_PBUF->rd_idx = rx_rd_idx;
        if (fits) {
            return len;
        }
    }
}

int mp_zephyr_port_hci_write(const uint8_t *data, size_t len) {
    for (int i = 0; i < TIMEOUT_STEPS(TX_TIMEOUT_MS); i++) {
        if (pbuf_write(data, len)) {
            return 0;
        }
        NRFX_DELAY_US(TIMEOUT_STEP_US);
    }
    return -ENOMEM;
}

struct net_buf *mp_zephyr_port_hci_read(void) {
    if (rx_packet_len == 0) {
        rx_packet_len = pbuf_read(rx_packet, sizeof(rx_packet));
    }
    return mp_zephyr_h4_to_buf(rx_packet, &rx_packet_len);
}

// --- Random generator: AES-128 in counter mode, seeded from HCI LE Rand ---

static uint8_t drbg_key[TC_AES_KEY_SIZE];
static uint8_t drbg_v[TC_AES_BLOCK_SIZE];
static bool drbg_seeded;

static void drbg_block(const struct tc_aes_key_sched_struct *sched, uint8_t *out) {
    for (size_t i = 0; i < sizeof(drbg_v) && ++drbg_v[i] == 0; i++) {
    }
    tc_aes_encrypt(out, drbg_v, (TCAesKeySched_t)sched);
}

// Request 8 random bytes from the controller. Only used before the Bluetooth
// host is attached to the link, so the response can't belong to anyone else.
static int hci_le_rand(uint8_t *out) {
    static const uint8_t cmd[] = { 0x01, 0x18, 0x20, 0x00 };
    int err = mp_zephyr_port_hci_write(cmd, sizeof(cmd));
    if (err) {
        return err;
    }
    for (int i = 0; i < TIMEOUT_STEPS(RESPONSE_TIMEOUT_MS); i++) {
        // H4 type, event code, length, num packets, opcode, status, 8 bytes.
        uint8_t evt[15];
        size_t len = pbuf_read(evt, sizeof(evt));
        if (len == sizeof(evt) && evt[0] == 0x04 && evt[1] == 0x0e
            && evt[4] == 0x18 && evt[5] == 0x20) {
            if (evt[6] != 0) {
                return -EIO;
            }
            memcpy(out, &evt[7], 8);
            return 0;
        }
        if (len == 0) {
            NRFX_DELAY_US(TIMEOUT_STEP_US);
        }
    }
    return -ETIMEDOUT;
}

static int drbg_seed(void) {
    uint8_t seed[TC_AES_KEY_SIZE + TC_AES_BLOCK_SIZE];
    for (size_t i = 0; i < sizeof(seed); i += 8) {
        int err = hci_le_rand(&seed[i]);
        if (err) {
            return err;
        }
    }
    for (size_t i = 0; i < sizeof(drbg_key); i++) {
        drbg_key[i] ^= seed[i];
        drbg_v[i] ^= seed[sizeof(drbg_key) + i];
    }
    drbg_seeded = true;
    return 0;
}

int mp_bluetooth_zephyr_port_rand(void *buf, size_t len) {
    if (!drbg_seeded) {
        // Bluetooth has not been active yet: run the controller just long
        // enough to get a seed.
        int err = mp_zephyr_port_hci_open();
        if (err) {
            return err;
        }
        mp_zephyr_port_hci_close(false);
    }

    struct tc_aes_key_sched_struct sched;
    uint8_t block[TC_AES_BLOCK_SIZE];
    tc_aes128_set_encrypt_key(&sched, drbg_key);
    for (uint8_t *p = buf; len > 0;) {
        size_t n = MIN(len, sizeof(block));
        drbg_block(&sched, block);
        memcpy(p, block, n);
        p += n;
        len -= n;
    }
    // Replace the key so earlier output can't be recovered.
    drbg_block(&sched, drbg_key);
    return 0;
}

// --- Network core control ---

void mp_bluetooth_zephyr_nrf53_lfxo_start(void) {
    // The network core's low frequency clock is the 32 kHz crystal, which only
    // the application core can set up.
    nrf_oscillators_lfxo_cap_set(NRF_OSCILLATORS, NRF_OSCILLATORS_LFXO_CAP_7PF);
    nrf_gpio_pin_control_select(0, NRF_GPIO_PIN_SEL_PERIPHERAL);
    nrf_gpio_pin_control_select(1, NRF_GPIO_PIN_SEL_PERIPHERAL);

    // Keep it running from the application core, so that each boot of the
    // network core doesn't wait a quarter of a second for it to start.
    nrf_clock_lf_src_set(NRF_CLOCK, NRF_CLOCK_LFCLK_XTAL);
    nrf_clock_task_trigger(NRF_CLOCK, NRF_CLOCK_TASK_LFCLKSTART);
}

static void netcore_prepare(void) {
    // Keep the network core in the secure domain so it can access shared RAM.
    nrf_spu_extdomain_set(NRF_SPU, 0, true, false);

    // RTC pretick: forward the network core's event back to it through DPPI.
    nrf_ipc_receive_config_set(NRF_IPC, IPC_CH_PRETICK_FROM_NET, 1u << IPC_CH_PRETICK_FROM_NET);
    nrf_ipc_send_config_set(NRF_IPC, IPC_CH_PRETICK_TO_NET, 1u << IPC_CH_PRETICK_TO_NET);
    nrf_ipc_publish_set(NRF_IPC, nrf_ipc_receive_event_get(IPC_CH_PRETICK_FROM_NET), DPPI_CH_PRETICK);
    nrf_ipc_subscribe_set(NRF_IPC, nrf_ipc_send_task_get(IPC_CH_PRETICK_TO_NET), DPPI_CH_PRETICK);
    nrf_dppi_channels_enable(NRF_DPPIC, 1u << DPPI_CH_PRETICK);

    nrf_ipc_send_config_set(NRF_IPC, IPC_CH_TO_NET, 1u << IPC_CH_TO_NET);
    nrf_ipc_receive_config_set(NRF_IPC, IPC_CH_FROM_NET, 1u << IPC_CH_FROM_NET);
}

// Wait for the network core's first notification, which follows its magic
// packet and the enabling of its receive interrupt.
static int icmsg_bond(void) {
    nrf_ipc_event_t event = nrf_ipc_receive_event_get(IPC_CH_FROM_NET);
    for (int i = 0; i < TIMEOUT_STEPS(BOOT_TIMEOUT_MS); i++) {
        if (nrf_ipc_event_check(NRF_IPC, event)) {
            nrf_ipc_event_clear(NRF_IPC, event);
            uint8_t magic[sizeof(icmsg_magic)];
            if (pbuf_read(magic, sizeof(magic)) == sizeof(magic)
                && memcmp(magic, icmsg_magic, sizeof(magic)) == 0) {
                // It only reads our magic on a notification, and the one sent
                // before it booted was lost.
                nrf_ipc_task_trigger(NRF_IPC, nrf_ipc_send_task_get(IPC_CH_TO_NET));
                return 0;
            }
        }
        NRFX_DELAY_US(TIMEOUT_STEP_US);
    }
    return -ETIMEDOUT;
}

int mp_zephyr_port_hci_open(void) {
    mp_zephyr_port_hci_close(false);
    netcore_prepare();

    // Reset both buffers while the network core is off: RAM survives resets and
    // stale indices must not be seen as new data.
    tx_wr_idx = 0;
    rx_rd_idx = 0;
    rx_packet_len = 0;
    TX_PBUF->rd_idx = 0;
    TX_PBUF->wr_idx = 0;
    RX_PBUF->rd_idx = 0;
    RX_PBUF->wr_idx = 0;
    pbuf_write(icmsg_magic, sizeof(icmsg_magic));

    nrf_ipc_event_clear(NRF_IPC, nrf_ipc_receive_event_get(IPC_CH_FROM_NET));
    nrf_reset_network_force_off(NRF_RESET, false);

    int err = icmsg_bond();
    if (!err) {
        err = drbg_seed();
    }
    if (err) {
        mp_zephyr_port_hci_close(false);
        return err;
    }

    NVIC_SetPriority(IPC_IRQn, IPC_IRQ_PRIORITY);
    NVIC_ClearPendingIRQ(IPC_IRQn);
    nrf_ipc_int_enable(NRF_IPC, 1u << IPC_CH_FROM_NET);
    NVIC_EnableIRQ(IPC_IRQn);
    return 0;
}

void mp_zephyr_port_hci_close(bool failed) {
    (void)failed;
    NVIC_DisableIRQ(IPC_IRQn);
    nrf_ipc_int_disable(NRF_IPC, 1u << IPC_CH_FROM_NET);
    nrf_reset_network_force_off(NRF_RESET, true);
}

// Only signals that data is pending; it is read from scheduler context.
void IPC_IRQHandler(void) {
    nrf_ipc_event_clear(NRF_IPC, nrf_ipc_receive_event_get(IPC_CH_FROM_NET));
    mp_zephyr_poll_now();
}

#endif // MICROPY_PY_BLUETOOTH && MICROPY_BLUETOOTH_ZEPHYR
