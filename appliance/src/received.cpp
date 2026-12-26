// Reading received traffic. See received.h.
#include "received.h"

#include "acp201.h"
#include "codress.h"
#include "msg_form.h"

#include <algorithm>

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

bool same_message(const Message& a, const Message& b) {
    return a.sections > 1 && a.sections == b.sections && a.form == b.form && a.originator == b.originator &&
           a.routing == b.routing && a.has_dtg == b.has_dtg && (!a.has_dtg || a.dtg == b.dtg) &&
           a.time_filed == b.time_filed && a.enciphered == b.enciphered && a.key_indicator == b.key_indicator &&
           a.from == b.from && a.to == b.to && a.info == b.info;
}

bool join(std::vector<Message> parts, Message& whole, std::string* error) {
    auto bad = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (parts.empty()) return bad("no sections");
    for (const Message& p : parts)
        if (!same_message(parts[0], p)) return bad("not sections of one message");
    if (parts[0].enciphered) return bad("enciphered sections are deciphered before they are joined");
    std::stable_sort(parts.begin(), parts.end(),
                     [](const Message& a, const Message& b) { return a.section < b.section; });
    std::vector<Message> one;
    for (const Message& p : parts) {
        if (!one.empty() && one.back().section == p.section) {
            // A section heard twice counts once.
            if (one.back().text != p.text) return bad("section " + std::to_string(p.section) + " came twice, differing");
            continue;
        }
        if (p.section != static_cast<int>(one.size()) + 1)
            return bad("section " + std::to_string(one.size() + 1) + " is missing");
        one.push_back(p);
    }
    if (static_cast<int>(one.size()) != parts[0].sections)
        return bad("section " + std::to_string(one.size() + 1) + " is missing");
    whole = one[0];
    for (size_t i = 1; i < one.size(); ++i) {
        whole.text.insert(whole.text.end(), one[i].text.begin(), one[i].text.end());
        if (!one[i].correction.empty()) whole.correction = one[i].correction;
        if (!one[i].signature.empty()) whole.signature = one[i].signature;
    }
    whole.section = whole.sections = 0;
    whole.group_count = -1;
    if (error) error->clear();
    return true;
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
    if (acp201::parse(first, c, nullptr, service)) return "ACP201_CHAT";
    return "";
}

}  // namespace received
}  // namespace pna
