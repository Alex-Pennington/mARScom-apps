/*
 * A TEST module only: NOT A CIPHER. It gives the same bytes every time, so
 * that test_golden can record enciphered traffic. XOR with the key, then a
 * four byte check. Built for the tests; never installed, never shipped.
 */
#include "../../sdk/pna_cipher.h"

#include <string.h>

#define KEY 16
#define MAC 4

static int say(char* err, size_t cap, const char* why, int code) {
    if (cap) {
        strncpy(err, why, cap - 1);
        err[cap - 1] = 0;
    }
    return code;
}

static int load_key(const char* ind, const unsigned char* key, size_t key_len, unsigned char* ready,
                    size_t* ready_len, char* err, size_t cap) {
    (void)ind;
    if (key_len != KEY) return say(err, cap, "a test key is 16 bytes", PNA_CIPHER_BAD_KEY);
    if (*ready_len < KEY) {
        *ready_len = KEY;
        return PNA_CIPHER_SHORT;
    }
    memcpy(ready, key, KEY);
    *ready_len = KEY;
    return PNA_CIPHER_OK;
}

static int key_check(const char* ind, const unsigned char* ready, size_t rl, char* check, size_t* cl, char* err,
                     size_t cap) {
    (void)ind;
    if (rl != KEY) return say(err, cap, "not a ready test key", PNA_CIPHER_FAILED);
    if (*cl < 4) {
        *cl = 4;
        return PNA_CIPHER_SHORT;
    }
    for (int i = 0; i < 4; ++i) check[i] = (char)('A' + ready[i] % 26);
    *cl = 4;
    return PNA_CIPHER_OK;
}

/* FNV-1a over the indicator, the DTG, the key and the text. */
static void mac(const char* ind, const char* dtg, const unsigned char* key, const unsigned char* text, size_t n,
                unsigned char out[MAC]) {
    unsigned h = 2166136261u;
    for (const char* p = ind; *p; ++p) h = (h ^ (unsigned char)*p) * 16777619u;
    for (const char* p = dtg; *p; ++p) h = (h ^ (unsigned char)*p) * 16777619u;
    for (size_t i = 0; i < KEY; ++i) h = (h ^ key[i]) * 16777619u;
    for (size_t i = 0; i < n; ++i) h = (h ^ text[i]) * 16777619u;
    for (int i = 0; i < MAC; ++i) out[i] = (unsigned char)(h >> (24 - 8 * i));
}

static int encrypt(const char* ind, const unsigned char* ready, size_t rl, const char* dtg, const unsigned char* text,
                   size_t tl, unsigned char* out, size_t* ol, char* err, size_t cap) {
    if (rl != KEY) return say(err, cap, "not a ready test key", PNA_CIPHER_FAILED);
    if (*ol < tl + MAC) {
        *ol = tl + MAC;
        return PNA_CIPHER_SHORT;
    }
    for (size_t i = 0; i < tl; ++i) out[i] = (unsigned char)(text[i] ^ ready[i % KEY]);
    mac(ind, dtg, ready, text, tl, out + tl);
    *ol = tl + MAC;
    return PNA_CIPHER_OK;
}

static int decrypt(const char* ind, const unsigned char* ready, size_t rl, const char* dtg, const unsigned char* in,
                   size_t il, unsigned char* text, size_t* tl, char* err, size_t cap) {
    unsigned char m[MAC];
    if (rl != KEY) return say(err, cap, "not a ready test key", PNA_CIPHER_FAILED);
    if (il < MAC) return say(err, cap, "too short", PNA_CIPHER_REFUSED);
    if (*tl < il - MAC) {
        *tl = il - MAC;
        return PNA_CIPHER_SHORT;
    }
    for (size_t i = 0; i < il - MAC; ++i) text[i] = (unsigned char)(in[i] ^ ready[i % KEY]);
    mac(ind, dtg, ready, text, il - MAC, m);
    if (memcmp(m, in + il - MAC, MAC) != 0) return say(err, cap, "the test check does not match", PNA_CIPHER_REFUSED);
    *tl = il - MAC;
    return PNA_CIPHER_OK;
}

static const pna_cipher_module kModule = {PNA_CIPHER_ABI, "test-fixed", "1", PNA_CIPHER_BYTES, KEY,
                                          load_key,       key_check,    encrypt, decrypt};

__attribute__((visibility("default"))) const pna_cipher_module* pna_cipher_module_v1(void) { return &kModule; }
