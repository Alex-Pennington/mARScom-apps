// The message form interface: what a service's own rules decide about a
// message. src/ holds ACP as written; a service's departures from it are in a
// module (modules/<name>/) behind this interface.
//
// It covers reading (received traffic and the digest check) and writing:
// describe (the forms and their fields), write (the text of a message) and
// seal (the digest line). The defaults of the writing calls are ACP as written.
// The built-in rules serve every service.
#pragma once

#include "acp126.h"
#include "acp127.h"
#include "received.h"

#include <string>
#include <vector>

namespace pna {

struct Service;  // services.h

namespace msgform {

// The digest line of a message and how it compares with the text.
enum class DigestState {
    Absent,      // no digest line
    Malformed,   // a digest line that cannot be read
    Unverified,  // read, and not compared with the text
    Wrong,       // does not match the text
    Correct      // matches the text
};

struct Digest {
    DigestState state = DigestState::Absent;
    std::string value;  // as written, when Unverified, Wrong or Correct
};

// The service message that asks for a garbled message again.
struct RepeatRequest {
    std::string form;  // the template to fill
    std::string refs;  // how it names the message
    std::string text;
};

// The rules of one service. The line rules come from acp127::ReadRules,
// acp127::WriteRules and acp126::WriteRules, whose defaults are the
// publications as written.
class Rules : public acp126::WriteRules {
public:
    // Reads one message in any form the service's stations send (received.h).
    virtual bool read(const std::string& raw, received::Message& out, std::string* error) const = 0;
    // The template that composed a message read() took.
    virtual std::string procedure(const received::Message& m) const = 0;
    // The key indicator of a codress message, from the words of format line 5
    // (its first dtg_words are the date-time group) and of the line after it;
    // "" when the message carries none.
    virtual std::string key_indicator(const std::vector<std::string>& line5, size_t dtg_words,
                                      const std::vector<std::string>& next) const = 0;
    // The digest line of a message and its state.
    virtual Digest digest(const std::string& message) const = 0;
    // The digest a message's text should carry, "" when the rules have none.
    virtual std::string digest_of(const std::string& message) const = 0;
    // The service message to offer for a message whose digest is wrong; false
    // when the rules have none. id names a message that has no serial.
    virtual bool repeat_request(const received::Message& m, const std::string& id, RepeatRequest& out) const = 0;

    // ---- writing ----

    // Format line 5 of a codress message. As written: the date-time group.
    virtual std::string codress_line5(const std::string& dtg, const std::string& indicator) const {
        (void)indicator;
        return dtg;
    }
    // A built message with the service's closing lines put on it. As written:
    // nothing stands between the closing BT and NNNN but what was built.
    virtual std::string seal(const std::string& message) const { return message; }
};

// The rules of a service; nullptr for a caller that has none in hand.
const Rules& rules_for(const Service* service);

// The built-in rules. Defined by the module linked into the program.
const Rules& built_in_rules();

}  // namespace msgform
}  // namespace pna
