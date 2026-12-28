/*
 * A TEST module only: it takes the name of the built-in cipher with the
 * published key, so test_ars_cipher can see that cipher install refuses it.
 * It enciphers nothing.
 */
#include "../../sdk/pna_cipher.h"

static int load_key(const char* ind, const unsigned char* key, size_t key_len, unsigned char* ready,
                    size_t* ready_len, char* err, size_t cap) {
    (void)ind, (void)key, (void)key_len, (void)ready, (void)ready_len, (void)err, (void)cap;
    return PNA_CIPHER_FAILED;
}

static int key_check(const char* ind, const unsigned char* ready, size_t ready_len, char* check, size_t* check_len,
                     char* err, size_t cap) {
    (void)ind, (void)ready, (void)ready_len, (void)check, (void)check_len, (void)err, (void)cap;
    return PNA_CIPHER_FAILED;
}

static int crypt(const char* ind, const unsigned char* ready, size_t ready_len, const char* dtg,
                 const unsigned char* in, size_t in_len, unsigned char* out, size_t* out_len, char* err, size_t cap) {
    (void)ind, (void)ready, (void)ready_len, (void)dtg, (void)in, (void)in_len, (void)out, (void)out_len, (void)err,
        (void)cap;
    return PNA_CIPHER_FAILED;
}

static const pna_cipher_module kModule = {PNA_CIPHER_ABI, "ars-null", "1",   PNA_CIPHER_BYTES, 32,
                                          load_key,       key_check,  crypt, crypt};

__attribute__((visibility("default"))) const pna_cipher_module* pna_cipher_module_v1(void) { return &kModule; }
