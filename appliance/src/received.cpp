// Reading received traffic. See received.h.
#include "received.h"

#include "acp201.h"
#include "codress.h"
#include "msg_form.h"

namespace pna {
namespace received {

const char* form_name(Form f) {
    switch (f) {
        case Form::Acp127: return "acp127";
        case Form::Acp127Folded: return "acp127-folded";
        case Form::Acp126: return "acp126";
    }
    return "";
}

std::string procedure(const Message& m, const Service* service) {
    return msgform::rules_for(service).procedure(m);
}

std::string text_of(const Message& m) {
    std::string out;
    for (size_t i = 0; i < m.text.size(); ++i) out += (i ? "\n" : "") + m.text[i];
    return out;
}

bool parse(const std::string& raw, Message& m, std::string* error, const Service* service) {
    return msgform::rules_for(service).read(raw, m, error);
}

std::string format_of(const std::string& body, const Service* service) {
    if (codress::is_codress(body, service)) return "ACP127_CODRESS";
    Message m;
    if (parse(body, m, nullptr, service)) return procedure(m, service);
    acp201::Chat c;
    const std::string first = body.substr(0, body.find_first_of("\r\n"));
    if (acp201::parse(first, c, nullptr)) return "ACP201_CHAT";
    return "";
}

}  // namespace received
}  // namespace pna
