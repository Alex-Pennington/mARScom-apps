// The built-in message rules: MARS and MSC departures from ACP, on reading and
// writing (../../src/msg_form.h).
#pragma once

#include "msg_form.h"

namespace pna {
namespace mars {

class Rules : public msgform::Rules {
public:
    std::string name() const override { return "mars"; }
    bool routing_indicator(const std::string& s) const override;
    bool text_as_written() const override;
    bool pages() const override;
    Line3 line3(const std::string& serial, const std::string& filed, acp127::Message& m,
                std::string* error) const override;
    bool closing_line(const std::string& line) const override;
    size_t marking_words(const std::vector<std::string>& words) const override;
    const std::vector<acp127::Marking>& markings() const override;
    std::string line1_end(const std::string& prosign) const override;
    bool repeats_routing() const override;
    bool mixes_designators() const override;
    bool bare_heading() const override;
    Line3 write_line3(const acp127::Message& m, std::string& line, std::string* error) const override;
    bool service_line3(const std::string& asked) const override;
    bool line1(const acp126::Message& m, std::string& line, std::string* error) const override;
    bool one_serial_for_all_calls() const override;
    bool opens_transmission() const override;
    bool may_omit_marking() const override;
    bool joins_address() const override;
    bool read(const std::string& raw, received::Message& out, std::string* error) const override;
    std::string procedure(const received::Message& m) const override;
    std::string key_indicator(const std::vector<std::string>& lines, size_t line5,
                              size_t dtg_words) const override;
    bool indicator_in_text() const override;
    bool chat_needs_time() const override;
    msgform::Digest digest(const std::string& message) const override;
    std::string digest_of(const std::string& message) const override;
    bool repeat_request(const received::Message& m, const std::string& id,
                        msgform::RepeatRequest& out) const override;

    void describe(compose::Catalog& catalog) const override;
    bool envelope(const compose::ProcInfo& proc, char prec, std::vector<compose::Field>& fields) const override;
    compose::Field wrap_field() const override;
    std::string message_procedure() const override;
    std::string characters_hint() const override;
    std::string build_hint() const override;
    void check_channel(compose::Checker& c, const std::string& letters) const override;
    void check_stations(compose::Checker& c, const compose::Field& f, const std::vector<std::string>& stations,
                        const compose::ProcInfo& proc) const override;
    void check_heading(compose::Checker& c, const compose::ProcInfo& proc, const compose::Values& values,
                       const compose::Context& ctx) const override;
    std::string write(const compose::Writing& w, compose::Result& result, std::string* error) const override;

    std::string codress_line5(const std::string& dtg, const std::string& indicator) const override;
    std::string seal(const std::string& message) const override;
};

// The amateur service's module: what that service has sent and read so far,
// which is the MARS rules as they stand. The bare VZCZC is Alex's ruling of
// 2026-11-29; the rest is kept so that no byte changes.
class AmateurRules : public Rules {
public:
    std::string name() const override { return "amateur"; }
};

}  // namespace mars
}  // namespace pna
