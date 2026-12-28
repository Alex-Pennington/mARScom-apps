// The amateur service's cipher, ars-null: the method of pna-aes under one key
// that is published, 32 bytes of zeros (docs/ars-published-key.md). It takes
// no other key, so nobody can use it with a secret key by accident.
#pragma once

#include "../../sdk/pna_cipher.h"
#include "../../src/service_cipher.h"

namespace pna {
namespace ars {

constexpr const char* kCipherName = "ars-null";
constexpr const char* kKeyIndicator = "ARS00";  // key numbers on a tape start at 01

const pna_cipher_module* null_module();
// The published cipher, indicator and key.
const cipher::Published& published();
// For test_golden only: puts a fixed test module and key in the place of
// ars-null, so that the recorded bytes stay the same on each run. Null puts
// ars-null back. No call of the program or its API reaches it.
void replace_published_for_test(const cipher::Published* other);

}  // namespace ars
}  // namespace pna
