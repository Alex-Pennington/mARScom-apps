// See cipher.h. The cipher itself is pna-aes's (modules/pna_aes.cpp): this file
// only decides which key loads.
#include "cipher.h"

#include "../pna_aes.h"

#include <cstring>
#include <string>

namespace pna {
namespace ars {

namespace {

constexpr size_t kKey = 32;

int say(char* err, size_t cap, const char* why, int code) {
    if (err && cap) {
        std::strncpy(err, why, cap - 1);
        err[cap - 1] = '\0';
    }
    return code;
}

int load_key(const char* indicator, const unsigned char* key, size_t key_len, unsigned char* ready,
             size_t* ready_len, char* err, size_t err_cap) {
    if (!indicator || std::strlen(indicator) != 5)
        return say(err, err_cap, "the key indicator is not 5 characters", PNA_CIPHER_FAILED);
    if (key_len != kKey) return say(err, err_cap, "the published key is 32 bytes", PNA_CIPHER_BAD_KEY);
    for (size_t i = 0; i < key_len; ++i)
        if (key[i] != 0)
            return say(err, err_cap, "ars-null takes only the published key, which is all zeros", PNA_CIPHER_BAD_KEY);
    if (*ready_len < kKey) {
        *ready_len = kKey;
        return PNA_CIPHER_SHORT;
    }
    *ready_len = kKey;
    std::memcpy(ready, key, kKey);
    return PNA_CIPHER_OK;
}

const cipher::Published* g_replaced = nullptr;

}  // namespace

const pna_cipher_module* null_module() {
    const pna_cipher_module* aes = pna_aes_module();
    static const pna_cipher_module m = {PNA_CIPHER_ABI, kCipherName,    "1",          PNA_CIPHER_BYTES, kKey,
                                        load_key,       aes->key_check, aes->encrypt, aes->decrypt};
    return &m;
}

const cipher::Published& published() {
    static const cipher::Published p = [] {
        cipher::Published out;
        out.slot = cipher::Slot::from_table(null_module(), "built in", nullptr);
        out.indicator = kKeyIndicator;
        out.key.assign(kKey, '\0');
        out.net = "PUBLISHED KEY NOT SECRET";
        return out;
    }();
    return g_replaced ? *g_replaced : p;
}

void replace_published_for_test(const cipher::Published* other) { g_replaced = other; }

}  // namespace ars
}  // namespace pna
