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

// Zephyr's keys.c, with bond keys that are stored with _IRQ_GET_SECRET and _IRQ_SET_SECRET in
// place of Zephyr's settings subsystem. Compile this file and not keys.c. See
// CONFIG_BT_SETTINGS in include/zephyr/autoconf.h.

#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>

// Don't register the functions that load the keys, they are called from here.
#undef SETTINGS_STATIC_HANDLER_DEFINE_WITH_CPRIO
#define SETTINGS_STATIC_HANDLER_DEFINE_WITH_CPRIO(...) BUILD_ASSERT(true)

// The part of a setting's name after the address is the identity. There is only the default one.
#define settings_name_next(name, next) (*(next) = NULL)

#include "host/keys.c"

#include "extmod/modbluetooth.h"
#include "bond_keys.h"

// The value of a secret is the identity address and identity, then the keys.
#define SECRET_HDR_SIZE (sizeof(bt_addr_le_t) + 1)

int bt_settings_store_keys(uint8_t id, const bt_addr_le_t *addr, const void *value, size_t val_len) {
    uint8_t buf[SECRET_HDR_SIZE + BT_KEYS_STORAGE_LEN];
    if (SECRET_HDR_SIZE + val_len > sizeof(buf)) {
        return -EINVAL;
    }
    memcpy(buf, addr, sizeof(bt_addr_le_t));
    buf[sizeof(bt_addr_le_t)] = id;
    memcpy(buf + SECRET_HDR_SIZE, value, val_len);
    return mp_bluetooth_gap_on_set_secret(MP_BLUETOOTH_ZEPHYR_SECRET_KEYS, (const uint8_t *)addr, sizeof(bt_addr_le_t),
        buf, SECRET_HDR_SIZE + val_len) ? 0 : -EIO;
}

int bt_settings_delete_keys(uint8_t id, const bt_addr_le_t *addr) {
    // There is only one identity, so the address is enough.
    (void)id;
    return mp_bluetooth_gap_on_set_secret(MP_BLUETOOTH_ZEPHYR_SECRET_KEYS, (const uint8_t *)addr, sizeof(bt_addr_le_t),
        NULL, 0) ? 0 : -EIO;
}

// The name of a setting has the peer's address as text. Here the name is the secret.
int bt_settings_decode_key(const char *key, bt_addr_le_t *addr) {
    memcpy(addr, key, sizeof(*addr));
    return 0;
}

typedef struct _secret_t {
    const uint8_t *value;
    size_t len;
} secret_t;

// Returns the full length, keys_set() refuses keys that are too long.
static ssize_t secret_read(void *arg, void *data, size_t len) {
    const secret_t *secret = arg;
    memcpy(data, secret->value + SECRET_HDR_SIZE, MIN(len, secret->len - SECRET_HDR_SIZE));
    return secret->len - SECRET_HDR_SIZE;
}

void mp_bluetooth_zephyr_load_keys(void) {
    secret_t secret;
    for (uint8_t i = 0; i < CONFIG_BT_MAX_PAIRED; ++i) {
        if (!mp_bluetooth_gap_on_get_secret(MP_BLUETOOTH_ZEPHYR_SECRET_KEYS, i, NULL, 0, &secret.value, &secret.len)) {
            break;
        }
        if (secret.len > SECRET_HDR_SIZE) {
            // Also converts keys that were stored by older versions of Zephyr.
            keys_set((const char *)secret.value, secret.len, secret_read, &secret);
        }
    }
    // Let the controller resolve the peers' private addresses.
    keys_commit();
}
