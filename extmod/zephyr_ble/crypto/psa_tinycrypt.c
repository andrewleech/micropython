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

// The part of the PSA Crypto API that Zephyr's Bluetooth host uses, on TinyCrypt.
//
// The host has at most one key at a time, so there is one place for a key, and all
// key identifiers are the same. A new key replaces the old one, because the host
// doesn't always destroy a key after an error.

#include <string.h>

#include <tinycrypt/aes.h>
#include <tinycrypt/cmac_mode.h>
#include <tinycrypt/constants.h>
#include <tinycrypt/ecc.h>
#include <tinycrypt/ecc_dh.h>

#include "psa/crypto.h"
#include "extmod/zephyr_ble/mp_zephyr_port.h"

#define KEY_ID (1)

// First byte of a public key that has both coordinates.
#define POINT_UNCOMPRESSED (0x04)

static union {
    struct {
        uint8_t data[TC_AES_KEY_SIZE];
        struct tc_aes_key_sched_struct sched;
    } aes;
    struct {
        uint8_t private[NUM_ECC_BYTES];
        uint8_t public[2 * NUM_ECC_BYTES];
    } ecc;
} key_store;

static int tinycrypt_rand(uint8_t *out, unsigned int size) {
    return mp_bluetooth_zephyr_port_rand(out, size) == 0;
}

static bool public_key_is_valid(const uint8_t *data, size_t len) {
    return len == 1 + 2 * NUM_ECC_BYTES && data[0] == POINT_UNCOMPRESSED
           && uECC_valid_public_key(data + 1, uECC_secp256r1()) == 0;
}

psa_status_t psa_crypto_init(void) {
    return PSA_SUCCESS;
}

psa_status_t psa_generate_random(uint8_t *out, size_t out_size) {
    if (mp_bluetooth_zephyr_port_rand(out, out_size) != 0) {
        return PSA_ERROR_INSUFFICIENT_ENTROPY;
    }
    return PSA_SUCCESS;
}

psa_status_t psa_generate_key(const psa_key_attributes_t *attr, psa_key_id_t *key) {
    (void)attr;
    uECC_set_rng(tinycrypt_rand);
    if (!uECC_make_key(key_store.ecc.public, key_store.ecc.private, uECC_secp256r1())) {
        return PSA_ERROR_INSUFFICIENT_ENTROPY;
    }
    *key = KEY_ID;
    return PSA_SUCCESS;
}

psa_status_t psa_import_key(const psa_key_attributes_t *attr, const uint8_t *data, size_t len, psa_key_id_t *key) {
    if (attr->type == PSA_KEY_TYPE_AES && len == sizeof(key_store.aes.data)) {
        memcpy(key_store.aes.data, data, len);
    } else if (attr->type == PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1) && len == sizeof(key_store.ecc.private)) {
        memcpy(key_store.ecc.private, data, len);
    } else if (attr->type == PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1) && public_key_is_valid(data, len)) {
        // The host only imports a public key to check it.
    } else {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    *key = KEY_ID;
    return PSA_SUCCESS;
}

psa_status_t psa_export_key(psa_key_id_t key, uint8_t *out, size_t out_size, size_t *out_len) {
    (void)key;
    (void)out_size;
    *out_len = sizeof(key_store.ecc.private);
    memcpy(out, key_store.ecc.private, *out_len);
    return PSA_SUCCESS;
}

psa_status_t psa_export_public_key(psa_key_id_t key, uint8_t *out, size_t out_size, size_t *out_len) {
    (void)key;
    (void)out_size;
    out[0] = POINT_UNCOMPRESSED;
    memcpy(out + 1, key_store.ecc.public, sizeof(key_store.ecc.public));
    *out_len = 1 + sizeof(key_store.ecc.public);
    return PSA_SUCCESS;
}

psa_status_t psa_destroy_key(psa_key_id_t key) {
    (void)key;
    memset(&key_store, 0, sizeof(key_store));
    return PSA_SUCCESS;
}

psa_status_t psa_cipher_encrypt(psa_key_id_t key, psa_algorithm_t alg, const uint8_t *in, size_t in_len, uint8_t *out, size_t out_size, size_t *out_len) {
    (void)key;
    (void)alg;
    (void)in_len;
    (void)out_size;
    // One block, these functions only fail for a NULL argument.
    tc_aes128_set_encrypt_key(&key_store.aes.sched, key_store.aes.data);
    tc_aes_encrypt(out, in, &key_store.aes.sched);
    *out_len = TC_AES_BLOCK_SIZE;
    return PSA_SUCCESS;
}

psa_status_t psa_mac_compute(psa_key_id_t key, psa_algorithm_t alg, const uint8_t *in, size_t in_len, uint8_t *out, size_t out_size, size_t *out_len) {
    (void)key;
    (void)alg;
    (void)out_size;
    // These functions only fail for a NULL argument.
    struct tc_cmac_struct state;
    tc_cmac_setup(&state, key_store.aes.data, &key_store.aes.sched);
    tc_cmac_update(&state, in, in_len);
    tc_cmac_final(out, &state);
    *out_len = TC_AES_BLOCK_SIZE;
    return PSA_SUCCESS;
}

psa_status_t psa_raw_key_agreement(psa_algorithm_t alg, psa_key_id_t key, const uint8_t *peer, size_t peer_len, uint8_t *out, size_t out_size, size_t *out_len) {
    (void)alg;
    (void)key;
    (void)out_size;
    if (!public_key_is_valid(peer, peer_len)
        || !uECC_shared_secret(peer + 1, key_store.ecc.private, out, uECC_secp256r1())) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    *out_len = NUM_ECC_BYTES;
    return PSA_SUCCESS;
}
