// The message form interface: what a service's own rules decide about a
// message. src/ holds ACP as written; a service's departures from it are in a
// module (modules/<name>/) behind this interface.
//
// It covers reading (received traffic and the digest check) and writing:
// describe (the forms and their fields), write (the text of a message) and
// seal (the digest line). The defaults of the writing calls are ACP as written.
// Each service has its own rules: the module its table names (messages.module)
// or claims it, else ACP as written.
#pragma once

#include "acp126.h"
#include "acp127.h"
#include "compose_form.h"
#include "received.h"

#include <memory>
#include <string>
#include <vector>

namespace pna {

struct Service;  // services.h
class Services;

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
    // The module's name, as a service table and the store write it.
    virtual std::string name() const { return "acp"; }
    // Reads one message in any form the service's stations send (received.h).
    // As written: ACP 127 plaindress, abbreviated plaindress and codress, and
    // ACP 126 plaindress and abbreviated plaindress.
    virtual bool read(const std::string& raw, received::Message& out, std::string* error) const;
    // The template that composed a message read() took.
    virtual std::string procedure(const received::Message& m) const;
    // The key indicator of a codress message whose format line 5 is
    // lines[line5] (its first dtg_words words after the prosign's own are the
    // date-time group); "" when the message carries none. As written (no
    // publication on file places one): the first group of the text, after any
    // section and cryptopart designation.
    virtual std::string key_indicator(const std::vector<std::string>& lines, size_t line5, size_t dtg_words) const;
    // Whether a codress message carries its key indicator in the text, as
    // above; else codress_line5 places it.
    virtual bool indicator_in_text() const { return true; }
    // The digest line of a message and its state. As written: there is none.
    virtual Digest digest(const std::string& message) const {
        (void)message;
        return {};
    }
    // The digest a message's text should carry, "" when the rules have none.
    virtual std::string digest_of(const std::string& message) const {
        (void)message;
        return "";
    }
    // The service message to offer for a message whose digest is wrong; false
    // when the rules have none. id names a message that has no serial.
    virtual bool repeat_request(const received::Message& m, const std::string& id, RepeatRequest& out) const {
        (void)m;
        (void)id;
        (void)out;
        return false;
    }

    // ---- writing ----

    // describe: what these rules add to ACP's forms, and change in them.
    virtual void describe(compose::Catalog& catalog) const { (void)catalog; }
    // The envelope fields of a procedure describe() added; false for any other.
    virtual bool envelope(const compose::ProcInfo& proc, char prec, std::vector<compose::Field>& fields) const {
        (void)proc;
        (void)prec;
        (void)fields;
        return false;
    }
    // The "break lines at 69" field. As written (138.f): Y.
    virtual compose::Field wrap_field() const;
    // The procedure to offer for a message that a chat line cannot carry.
    virtual std::string message_procedure() const { return "ACP127_PLAINDRESS"; }
    // Added to the fix of a character a procedure cannot carry, and to the fix
    // of a message that could not be built, when the rules have another form.
    virtual std::string characters_hint() const { return ""; }
    virtual std::string build_hint() const { return ""; }
    // Advice on the channel letters of an ACP 127 message. As written (203.e):
    // avoid H and U in the transmission identification where practicable, so
    // this advises and never refuses.
    virtual void check_channel(compose::Checker& c, const std::string& letters) const;
    // Further checks of a field of stations, and of the heading.
    virtual void check_stations(compose::Checker& c, const compose::Field& f, const std::vector<std::string>& stations,
                                const compose::ProcInfo& proc) const {
        (void)c;
        (void)f;
        (void)stations;
        (void)proc;
    }
    virtual void check_heading(compose::Checker& c, const compose::ProcInfo& proc, const compose::Values& values,
                               const compose::Context& ctx) const {
        (void)c;
        (void)proc;
        (void)values;
        (void)ctx;
    }

    // write: the text of a message in a procedure describe() added, with the
    // counters of its serials set in result. "" with *error when it cannot.
    virtual std::string write(const compose::Writing& w, compose::Result& result, std::string* error) const {
        (void)w;
        (void)result;
        if (error) *error = "no rules write this form";
        return "";
    }

    // Format line 5 of a codress message. As written: the date-time group.
    virtual std::string codress_line5(const std::string& dtg, const std::string& indicator) const {
        (void)indicator;
        return dtg;
    }
    // The cipher lines of a codress message in pages (208.a to 208.d), under
    // heading (format lines 1 to 4). As written: pages where pages() says so.
    // False with *error when they need more than one transmission (208.e).
    virtual bool codress_pages(std::string& body, const std::vector<std::string>& heading, const std::string& eol,
                               std::string* error) const;
    // A built message with the service's closing lines put on it. As written:
    // nothing stands between the closing BT and NNNN but what was built.
    virtual std::string seal(const std::string& message) const { return message; }
};

// A rules module in the program. services lists the service names whose tables
// were in use before a table could name its module: such a table with no
// messages.module keeps this module's rules.
struct Module {
    const Rules* rules;
    std::vector<std::string> services;
};
// The modules linked into the program, the first of them the station's default.
// Defined by modules/.
const std::vector<Module>& built_in_modules();

// ACP as written: the rules with no module.
const Rules& acp_rules();
// The rules of a service: its messages.module ("acp" is ACP as written); with
// none, the module that claims the service's name, else ACP. A named module
// that is not there gives ACP for reading and refuses to write (unusable()).
// nullptr, for a caller with no service in hand: the first built-in module,
// else ACP.
const Rules& rules_for(const Service* service);

// The service a stored message is read as: the named service of the tables,
// with the rules module that wrote or read the message (the store's module
// column; "" for a row older than the column, which follows the table).
const Service* stored_service(const Service* service, const std::string& module);
// The same for a row of the store, from the tables.
const Service* stored_service(const Services* all, const std::string& world,
                              const std::string& module);

}  // namespace msgform
}  // namespace pna
