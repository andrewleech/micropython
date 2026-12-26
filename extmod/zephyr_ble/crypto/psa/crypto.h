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
// The part of the PSA Crypto API that Zephyr's Bluetooth host uses. The values are
// those of the specification. See psa_tinycrypt.c.
//
// Mbed TLS has headers with the same names, and needs its own. So this directory is
// not in the include path of all files, and the build adds this header to Zephyr's
// files with -include. The macros here are those that Mbed TLS uses to include its
// headers once, so that they are then empty.
#ifndef PSA_CRYPTO_H
#define PSA_CRYPTO_H
#define PSA_CRYPTO_STRUCT_H
#define PSA_CRYPTO_TYPES_H
#define PSA_CRYPTO_VALUES_H

#include <stddef.h>
#include <stdint.h>

typedef int32_t psa_status_t;
typedef uint32_t psa_key_id_t;
typedef uint32_t psa_algorithm_t;
typedef uint32_t psa_key_usage_t;
typedef uint16_t psa_key_type_t;

// The type implies the size, algorithm and use of a key.
typedef struct {
    psa_key_type_t type;
} psa_key_attributes_t;

#define PSA_SUCCESS ((psa_status_t)0)
#define PSA_ERROR_INVALID_ARGUMENT ((psa_status_t)-135)
#define PSA_ERROR_INSUFFICIENT_ENTROPY ((psa_status_t)-148)

#define PSA_KEY_ATTRIBUTES_INIT {0}
#define MBEDTLS_SVC_KEY_ID_INIT ((psa_key_id_t)0)

#define PSA_KEY_TYPE_AES ((psa_key_type_t)0x2400)
#define PSA_KEY_TYPE_ECC_PUBLIC_KEY(curve) ((psa_key_type_t)(0x4100 | (curve)))
#define PSA_KEY_TYPE_ECC_KEY_PAIR(curve) ((psa_key_type_t)(0x7100 | (curve)))
#define PSA_ECC_FAMILY_SECP_R1 (0x12)

#define PSA_ALG_CMAC ((psa_algorithm_t)0x03c00200)
#define PSA_ALG_ECB_NO_PADDING ((psa_algorithm_t)0x04404400)
#define PSA_ALG_ECDH ((psa_algorithm_t)0x09020000)

#define PSA_KEY_USAGE_EXPORT ((psa_key_usage_t)0x00000001)
#define PSA_KEY_USAGE_ENCRYPT ((psa_key_usage_t)0x00000100)
#define PSA_KEY_USAGE_SIGN_MESSAGE ((psa_key_usage_t)0x00000400)
#define PSA_KEY_USAGE_VERIFY_MESSAGE ((psa_key_usage_t)0x00000800)
#define PSA_KEY_USAGE_DERIVE ((psa_key_usage_t)0x00004000)

static inline void psa_set_key_type(psa_key_attributes_t *attr, psa_key_type_t type) {
    attr->type = type;
}

static inline void psa_set_key_bits(psa_key_attributes_t *attr, size_t bits) {
    (void)attr;
    (void)bits;
}

static inline void psa_set_key_usage_flags(psa_key_attributes_t *attr, psa_key_usage_t usage) {
    (void)attr;
    (void)usage;
}

static inline void psa_set_key_algorithm(psa_key_attributes_t *attr, psa_algorithm_t alg) {
    (void)attr;
    (void)alg;
}

static inline void psa_reset_key_attributes(psa_key_attributes_t *attr) {
    attr->type = 0;
}

psa_status_t psa_crypto_init(void);
psa_status_t psa_generate_random(uint8_t *out, size_t out_size);

psa_status_t psa_generate_key(const psa_key_attributes_t *attr, psa_key_id_t *key);
psa_status_t psa_import_key(const psa_key_attributes_t *attr, const uint8_t *data, size_t len, psa_key_id_t *key);
psa_status_t psa_export_key(psa_key_id_t key, uint8_t *out, size_t out_size, size_t *out_len);
psa_status_t psa_export_public_key(psa_key_id_t key, uint8_t *out, size_t out_size, size_t *out_len);
psa_status_t psa_destroy_key(psa_key_id_t key);

psa_status_t psa_cipher_encrypt(psa_key_id_t key, psa_algorithm_t alg, const uint8_t *in, size_t in_len, uint8_t *out, size_t out_size, size_t *out_len);
psa_status_t psa_mac_compute(psa_key_id_t key, psa_algorithm_t alg, const uint8_t *in, size_t in_len, uint8_t *out, size_t out_size, size_t *out_len);
psa_status_t psa_raw_key_agreement(psa_algorithm_t alg, psa_key_id_t key, const uint8_t *peer, size_t peer_len, uint8_t *out, size_t out_size, size_t *out_len);

#endif // PSA_CRYPTO_H
