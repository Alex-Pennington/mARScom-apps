/*
 * A TEST module only: NOT A CIPHER. fixed_module.c in the text form
 * (PNA_CIPHER_TEXT): the same bytes, written as hex, so that test_golden can
 * record traffic that a text-form module puts on the air. Built for the
 * tests; never installed, never shipped.
 */
#define pna_cipher_module_v1 fixed_bytes_entry
#include "fixed_module.c"
#undef pna_cipher_module_v1

#include <stdio.h>

#define PER_LINE 16
#define MOST 4096

static int text_encrypt(const char* ind, const unsigned char* ready, size_t rl, const char* dtg,
                        const unsigned char* text, size_t tl, unsigned char* out, size_t* ol, char* err, size_t cap) {
    unsigned char raw[MOST];
    size_t n = sizeof raw, at = 0;
    if (tl + MAC > MOST) return say(err, cap, "too long for the test module", PNA_CIPHER_FAILED);
    int rc = encrypt(ind, ready, rl, dtg, text, tl, raw, &n, err, cap);
    if (rc != PNA_CIPHER_OK) return rc;
    size_t need = 2 * n + (n + PER_LINE - 1) / PER_LINE;
    if (*ol < need) {
        *ol = need;
        return PNA_CIPHER_SHORT;
    }
    for (size_t i = 0; i < n; ++i) {
        const char* hex = "0123456789ABCDEF";
        out[at++] = (unsigned char)hex[raw[i] >> 4];
        out[at++] = (unsigned char)hex[raw[i] & 15];
        if ((i + 1) % PER_LINE == 0 || i + 1 == n) out[at++] = '\n';
    }
    *ol = at;
    return PNA_CIPHER_OK;
}

static int digit(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int text_decrypt(const char* ind, const unsigned char* ready, size_t rl, const char* dtg,
                        const unsigned char* in, size_t il, unsigned char* text, size_t* tl, char* err, size_t cap) {
    unsigned char raw[MOST];
    size_t n = 0;
    int high = -1;
    for (size_t i = 0; i < il; ++i) {
        int d = digit(in[i]);
        if (d < 0) continue;
        if (high < 0) {
            high = d;
            continue;
        }
        if (n == MOST) return say(err, cap, "too long for the test module", PNA_CIPHER_REFUSED);
        raw[n++] = (unsigned char)(high << 4 | d);
        high = -1;
    }
    return decrypt(ind, ready, rl, dtg, raw, n, text, tl, err, cap);
}

static const pna_cipher_module kTextModule = {PNA_CIPHER_ABI, "test-fixed-text", "1", PNA_CIPHER_TEXT, KEY,
                                              load_key,       key_check,         text_encrypt, text_decrypt};

__attribute__((visibility("default"))) const pna_cipher_module* pna_cipher_module_v1(void) { return &kTextModule; }
