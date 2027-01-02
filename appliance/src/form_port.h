// The port: how the program asks for the form work of one service. The
// functions of compose.h, received.h, digest.h and codress.h that take a
// Service are its front (form_port.cpp); the kit under it takes the rules as
// an argument.
//
// A port is in process: it runs the rules of the service (msg_form.h) in the
// program.
#pragma once

#include "compose.h"
#include "compose_form.h"
#include "msg_form.h"
#include "received.h"

#include <string>
#include <vector>

namespace pna {
struct Service;  // services.h

namespace form {

class Port {
public:
    explicit Port(const msgform::Rules& rules) : rules_(rules) {}

    const msgform::Rules& rules() const { return rules_; }
    const compose::Catalog& catalog() const { return compose::catalog(rules_); }

    std::vector<compose::Field> form(const std::string& template_id, const std::string& procedure,
                                     const compose::Context& ctx, std::string* error) const;
    compose::Result check(const compose::Draft& d, const compose::Context& ctx, const compose::Serials& serials) const;

    // One message as received or as sent.
    bool read(const std::string& raw, received::Message& out, std::string* error) const;
    std::string procedure(const received::Message& m) const;
    std::string key_indicator(const std::string& raw) const;  // "" when it is not codress
    msgform::Digest digest(const std::string& raw) const;

private:
    const msgform::Rules& rules_;
};

// The port of a service; of no service, that of the rules a table with no
// messages.module has (msgform::rules_for).
const Port& port_for(const Service* service);

}  // namespace form
}  // namespace pna
