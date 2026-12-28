// The cipher and key that one service uses for codress (docs/cipher-slot.md,
// "A published key").
//
// A service's rules (msg_form.h) may give a published key: a cipher built into
// the program, one fixed key indicator and a key that everyone can read. That
// service uses it for sending and reading, and nothing else. Each other
// service uses the station's cipher slot and keyring. No service takes the
// cipher of another in its place, in either direction, also after an error.
#pragma once

#include "cipher_slot.h"
#include "keys.h"

#include <memory>
#include <string>

namespace pna {
struct Service;  // services.h
namespace cipher {

struct Published {
    std::shared_ptr<Slot> slot;
    std::string indicator;  // a key tape cannot hold it (keys.h, key numbers start at 01)
    std::string key;
    std::string net;        // what a key list shows in the place of a net name
    bool notice = true;     // the key is published: screens and replies say so
};

constexpr const char* kPublishedNotice = "This key is published. The message is not secret.";

// The published key of the service's rules, or null: station slot and keyring.
const Published* published_for(const Service* service);
// The slot the service enciphers and deciphers with.
std::shared_ptr<Slot> slot_for(const Service* service, std::shared_ptr<Slot> station);
// The key to send with under `indicator`, or false with *error.
bool send_key_for(const Service* service, keys::Keyring* ring, const std::string& indicator, std::string& secret,
                  std::string* error);
// The key to read traffic sent under `indicator`, when the service has it.
bool receive_key_for(const Service* service, keys::Keyring* ring, const std::string& indicator, std::string& secret);

}  // namespace cipher
}  // namespace pna
