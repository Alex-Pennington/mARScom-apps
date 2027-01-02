// The port and its front: every function that takes a Service and needs that
// service's rules (form_port.h).
#include "form_port.h"

#include "acp201.h"
#include "cipher_slot.h"
#include "codress.h"
#include "digest.h"
#include "services.h"

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>

namespace pna {
namespace form {

const Port& port_for(const Service* service) {
    const msgform::Rules& rules = msgform::rules_for(service);
    static std::mutex mu;
    static std::map<const msgform::Rules*, std::unique_ptr<Port>> made;
    std::lock_guard<std::mutex> lock(mu);
    std::unique_ptr<Port>& p = made[&rules];
    if (!p) p = std::make_unique<Port>(rules);
    return *p;
}

std::vector<compose::Field> Port::form(const std::string& template_id, const std::string& procedure,
                                       const compose::Context& ctx, std::string* error) const {
    return compose::form(template_id, procedure, ctx, rules_, error);
}

compose::Result Port::check(const compose::Draft& d, const compose::Context& ctx,
                            const compose::Serials& serials) const {
    return compose::check(d, ctx, serials, rules_);
}

bool Port::read(const std::string& raw, received::Message& out, std::string* error) const {
    return rules_.read(raw, out, error);
}

std::string Port::procedure(const received::Message& m) const { return rules_.procedure(m); }

std::string Port::key_indicator(const std::string& raw) const { return codress::indicator_of(raw, rules_); }

msgform::Digest Port::digest(const std::string& raw) const { return rules_.digest(raw); }

}  // namespace form

// ---------------------------------------------------------------- compose.h

namespace compose {

// The station's catalog, for a caller with no service in hand.
const Catalog& station_catalog() { return form::port_for(nullptr).catalog(); }

std::vector<Field> form(const std::string& template_id, const std::string& procedure, const Context& ctx,
                        std::string* error) {
    return form::port_for(ctx.service).form(template_id, procedure, ctx, error);
}

Result check(const Draft& d, const Context& ctx, const Serials& serials) {
    return form::port_for(ctx.service).check(d, ctx, serials);
}

const std::vector<Procedure>& procedures() {
    static const std::vector<Procedure> p = [] {
        std::vector<Procedure> out;
        for (auto& i : station_catalog().procedures) out.push_back(i.p);
        return out;
    }();
    return p;
}

const std::vector<Template>& templates() {
    static const std::vector<Template> t = [] {
        std::vector<Template> out;
        for (auto& d : station_catalog().templates) out.push_back(d.t);
        return out;
    }();
    return t;
}

const Procedure* find_procedure(const std::string& id) {
    const ProcInfo* i = find_proc(station_catalog(), id);
    return i ? &i->p : nullptr;
}

bool needs_encipherment(const std::string& procedure) {
    const Procedure* p = find_procedure(procedure);
    return p && p->enciphered;
}

bool service_has_procedure(const Service& service, const std::string& procedure) {
    const form::Port& port = form::port_for(&service);
    return port.rules().refusal().empty() && find_proc(port.catalog(), procedure);
}

bool service_has_template(const Service& service, const std::string& template_id) {
    const form::Port& port = form::port_for(&service);
    return port.rules().refusal().empty() && find_def(port.catalog(), template_id);
}

std::vector<std::string> service_template_procedures(const Service& service, const std::string& template_id) {
    const form::Port& port = form::port_for(&service);
    const TemplateDef* d = port.rules().refusal().empty() ? find_def(port.catalog(), template_id) : nullptr;
    return d ? d->t.procedures : std::vector<std::string>{};
}

std::string service_template_usual(const Service& service, const std::string& template_id) {
    const form::Port& port = form::port_for(&service);
    const TemplateDef* d = port.rules().refusal().empty() ? find_def(port.catalog(), template_id) : nullptr;
    return d ? d->t.procedure : std::string();
}

bool hears_samples(const Service& service) { return form::port_for(&service).rules().hears_samples(); }

std::string format_refusal(const std::string& procedure, const Service& service) {
    if (!service.encryption && needs_encipherment(procedure))
        return procedure + " is enciphered by definition; the " + shown_service(service.name) + " service is locked to plaintext";
    if (service.formats) {
        // Raw text with no recognized procedure is plain text.
        const std::string id = procedure.empty() ? "PLAIN" : procedure;
        const auto& formats = *service.formats;
        if (std::find(formats.begin(), formats.end(), id) == formats.end())
            return id + " is not listed in messages.formats for the " + shown_service(service.name) + " service";
    }
    return "";
}

const Template* find_template(const std::string& id) {
    const TemplateDef* d = find_def(station_catalog(), id);
    return d ? &d->t : nullptr;
}

bool own_call(const std::string& call) {
    return call != "ALL" && form::port_for(nullptr).rules().call_sign(call);
}

}  // namespace compose

// ---------------------------------------------------------------- received.h

namespace received {

std::string procedure(const Message& m, const Service* service) { return form::port_for(service).procedure(m); }

bool parse(const std::string& raw, Message& m, std::string* error, const Service* service) {
    return form::port_for(service).read(raw, m, error);
}

std::string format_of(const std::string& body, const Service* service) {
    if (codress::is_codress(body, service)) return "ACP127_CODRESS";
    Message m;
    if (parse(body, m, nullptr, service)) return procedure(m, service);
    acp201::Chat c;
    const std::string first = body.substr(0, body.find_first_of("\r\n"));
    if (acp201::parse(first, c, nullptr, true)) return "ACP201_CHAT";
    return "";
}

}  // namespace received

// ---------------------------------------------------------------- digest.h

namespace digest {

Check check(const std::string& message, const Service* service) {
    switch (form::port_for(service).digest(message).state) {
        case msgform::DigestState::Correct: return Check::Pass;
        case msgform::DigestState::Wrong: return Check::Fail;
        default: return Check::None;
    }
}

std::string append(const std::string& message, const Service* service) {
    return form::port_for(service).rules().seal(message);
}

}  // namespace digest

// ---------------------------------------------------------------- codress.h

namespace codress {

std::string indicator_of(const std::string& text, const Service* service) {
    return form::port_for(service).key_indicator(text);
}

bool encipher_sections(const cipher::Slot& slot, const std::string& plaindress, const std::string& indicator,
                       const std::string& key, std::vector<std::string>& out, std::string* error,
                       const Service* service, const Sections& how) {
    return encipher_sections(slot, plaindress, indicator, key, out, error, form::port_for(service).rules(), how);
}

bool encipher(const cipher::Slot& slot, const std::string& plaindress, const std::string& indicator,
              const std::string& key, std::string& out, std::string* error, const Service* service) {
    out.clear();
    std::vector<std::string> all;
    if (!encipher_sections(slot, plaindress, indicator, key, all, error, service)) return false;
    if (all.size() != 1) {
        if (error)
            *error = "the message needs " + std::to_string(all.size()) + " transmission sections (208.e)";
        return false;
    }
    out = all[0];
    return true;
}

bool encipher(const std::string& plaindress, const std::string& indicator, const std::string& key,
              std::string& out, std::string* error) {
    return encipher(*cipher::Slot::builtin(), plaindress, indicator, key, out, error);
}

bool decipher(const cipher::Slot& slot, const std::string& codress, const std::string& key, std::string& plaindress,
              std::string* error, std::string* raw, const Service* service) {
    return decipher(slot, codress, key, plaindress, error, raw, form::port_for(service).rules());
}

bool decipher(const std::string& codress, const std::string& key, std::string& plaindress, std::string* error) {
    return decipher(*cipher::Slot::builtin(), codress, key, plaindress, error);
}

}  // namespace codress
}  // namespace pna
