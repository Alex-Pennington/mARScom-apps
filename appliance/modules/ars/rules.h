// The amateur service's message rules (messages.module "ars"): ACP 126 and ACP
// 127 messages with amateur call signs, files, chat, the receipt, service
// messages, free text and plain text, as this program has sent them for that
// service. It has no 16L form, no template from MARS samples and no "UNCLAS
// FOUO" marking.
//
// Not derived from mars::Rules: what this service takes from that module is
// written out here, one override each, so that a change to the MARS rules does
// not reach ARS unseen.
#pragma once

#include "msg_form.h"

#include "../mars/rules.h"
#include "cipher.h"

namespace pna {
namespace ars {

class Rules : public msgform::Rules {
public:
    // Call signs in the ACP 127 routing line (204.a permits routing indicators
    // only).
    bool routing_indicator(const std::string& s) const override { return mars_.routing_indicator(s); }
    std::string routing_indicator_form() const override { return mars_.routing_indicator_form(); }
    bool call_sign(const std::string& s) const override { return mars_.call_sign(s); }
    std::string call_sign_form() const override { return mars_.call_sign_form(); }
    bool text_as_written() const override { return mars_.text_as_written(); }
    bool pages() const override { return mars_.pages(); }
    Line3 line3(const std::string& serial, const std::string& filed, acp127::Message& m,
                std::string* error) const override {
        return mars_.line3(serial, filed, m, error);
    }
    Line3 write_line3(const acp127::Message& m, std::string& line, std::string* error) const override {
        return mars_.write_line3(m, line, error);
    }
    bool service_line3(const std::string& asked) const override { return mars_.service_line3(asked); }
    bool closing_line(const std::string& line) const override { return mars_.closing_line(line); }
    // "UNCLAS FOUO" is read, and is not among the markings to send (the
    // markings are those of the edition).
    size_t marking_words(const std::vector<std::string>& words) const override { return mars_.marking_words(words); }
    std::string line1_end(const std::string& prosign) const override { return mars_.line1_end(prosign); }
    bool repeats_routing() const override { return mars_.repeats_routing(); }
    bool mixes_designators() const override { return mars_.mixes_designators(); }
    // Alex's ruling of 2026-11-29 (ACP 127 202.a asks for channel letters).
    bool bare_heading() const override { return mars_.bare_heading(); }
    bool line1(const acp126::Message& m, std::string& line, std::string* error) const override {
        return mars_.line1(m, line, error);
    }
    bool one_serial_for_all_calls() const override { return mars_.one_serial_for_all_calls(); }
    bool opens_transmission() const override { return mars_.opens_transmission(); }
    bool may_omit_marking() const override { return mars_.may_omit_marking(); }
    bool joins_address() const override { return mars_.joins_address(); }
    bool chat_needs_time() const override { return mars_.chat_needs_time(); }

    // Codress goes under the published key (cipher.h).
    const cipher::Published* published_cipher() const override { return &published(); }

    // Reading takes what it took before, also a 16L message.
    bool read(const std::string& raw, received::Message& out, std::string* error) const override {
        return mars_.read(raw, out, error);
    }
    std::string procedure(const received::Message& m) const override { return mars_.procedure(m); }
    std::string key_indicator(const std::vector<std::string>& lines, size_t line5,
                              size_t dtg_words) const override {
        return mars_.key_indicator(lines, line5, dtg_words);
    }
    bool indicator_in_text() const override { return mars_.indicator_in_text(); }
    std::string codress_line5(const std::string& dtg, const std::string& indicator) const override {
        return mars_.codress_line5(dtg, indicator);
    }

    msgform::Digest digest(const std::string& message) const override { return mars_.digest(message); }
    std::string digest_of(const std::string& message) const override { return mars_.digest_of(message); }
    std::string seal(const std::string& message) const override { return mars_.seal(message); }
    // As MARS asks, with no "#" before the serial: an ACP 127 message carries
    // none (134.b).
    bool repeat_request(const received::Message& m, const std::string& id,
                        msgform::RepeatRequest& out) const override;

    void describe(compose::Catalog& catalog) const override { msgform::acp_templates(catalog); }

    // Lines go as written; no advice on the channel letters.
    compose::Field wrap_field() const override { return mars_.wrap_field(); }
    void check_channel(compose::Checker& c, const std::string& letters) const override {
        mars_.check_channel(c, letters);
    }

private:
    const mars::Rules mars_;
};

}  // namespace ars
}  // namespace pna
