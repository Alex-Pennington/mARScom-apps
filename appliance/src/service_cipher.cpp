// See service_cipher.h.
#include "service_cipher.h"

#include "msg_form.h"
#include "services.h"

namespace pna {
namespace cipher {

const Published* published_for(const Service* service) {
    return service ? msgform::rules_for(service).published_cipher() : nullptr;
}

std::shared_ptr<Slot> slot_for(const Service* service, std::shared_ptr<Slot> station) {
    const Published* p = published_for(service);
    return p ? p->slot : station;
}

bool send_key_for(const Service* service, keys::Keyring* ring, const std::string& indicator, std::string& secret,
                  std::string* error) {
    secret.clear();
    if (const Published* p = published_for(service)) {
        if (indicator == p->indicator) {
            secret = p->key;
            return true;
        }
        if (error)
            *error = "the " + shown_service(service->name) + " service sends only with its published key " +
                     p->indicator;
        return false;
    }
    if (!ring) {
        if (error) *error = "this station has no keyring";
        return false;
    }
    return ring->send_key(indicator, secret, error);
}

bool receive_key_for(const Service* service, keys::Keyring* ring, const std::string& indicator, std::string& secret) {
    secret.clear();
    if (const Published* p = published_for(service)) {
        if (indicator != p->indicator) return false;
        secret = p->key;
        return true;
    }
    return ring && ring->receive_key(indicator, secret);
}

}  // namespace cipher
}  // namespace pna
