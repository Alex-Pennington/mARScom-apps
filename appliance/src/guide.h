// The operator guide, built into the box from day one. gale-term shows it
// with one key (?) on any screen, by that screen's id, and walks a new member
// from first start to the first message sent.
//
// Like the forms (forms.h), the guide is made of plain-text pages that can be
// changed on the box without a rebuild. A page reads:
//
//   ; The In Box.
//   PAGE MSG-INBOX
//   TITLE In Box
//   KIND screen
//   SCREENS MSG-INBOX
//   SEE MSG-VIEW MSG-PENDING
//   BEGIN_TEXT
//   Every message that came in, newest first. ...
//   END
//   BEGIN_EXAMPLE
//   A PRIORITY message from NCS-A arrives at 1412Z. ...
//   END
//
// Two kinds of page aren't written as pages: they are made from the
// templates they explain, so a changed template changes its page at once.
//   FORM-<ID>   one per form (forms/*.form): what it does, each field and its
//               help, what comes next. Screen id FORM-<ID>.
//   TYPE-<ID>   one per message type (compose templates): what it is for,
//               the procedures it goes in, each field and its hint.
//
// Written pages are KIND start (the first-start walkthrough), screen (one
// per gale-term screen) or topic. Lines are at most 78 characters, so a page
// fits 80 columns; a page never holds a frequency.
#pragma once

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pna {
namespace guide {

struct Page {
    std::string id, title, kind;      // start, screen, topic; form, type (made)
    std::vector<std::string> screens;  // the screen ids it answers ? on
    std::string help;                 // the screen's help line (line 24)
    std::string text, example;
    std::vector<std::string> see;     // other pages
    std::string source;               // made pages: the template it came from
    std::string written;              // written pages: the page as written
};

constexpr size_t kWidth = 78;     // longest line
constexpr size_t kMaxPage = 16384;  // longest page, as written

// Reads a written page. False with *error naming the line.
bool parse(const std::string& text, Page& out, std::string* error);

// The pages built into this program (guide/*.page in the source tree).
const std::vector<std::pair<std::string, std::string>>& builtin_texts(bool ste = false);

// SHA-256 of bytes in lower-case hex. The guide links no digest of its own:
// the station passes one in.
using Digest = std::function<std::string(const std::string&)>;

// The built-in pages, overlaid by pages kept in `dir` (changed on the box).
class Library {
public:
    explicit Library(std::string dir) : dir_(std::move(dir)) {}
    struct Entry {
        Page p;
        std::string origin;  // "built in", "edited here"
        bool builtin = false, changed = false;
    };
    std::vector<Entry> list() const;
    std::optional<Entry> get(const std::string& id) const;
    // Lays guide/ste/<ID>.page over the English page only if EN_SHA256 matches
    // the effective English page. A stale translation could hide a local
    // caution. False when the page stays English; stale when the mark differs.
    bool select_ste(Page& page, bool& stale, const Digest& sha256) const;
    // Checks and keeps a page. result: added, replaced or same.
    bool put(const std::string& text, std::string* result, std::string* id, std::string* error);
    // Back to the built-in. False when there was no local copy.
    bool reset(const std::string& id);
    const std::string& dir() const { return dir_; }

private:
    std::string dir_;
};

// One step of the first-start walkthrough, as the station stands now.
struct Step {
    std::string id, title, form, screen, how;
    bool done = false;
};

// The pages made from the forms, supplied by the forms engine (forms.h; its
// Library implements this), so the guide itself holds no forms code.
class FormPages {
public:
    struct Entry {
        Page page;
        std::string origin;  // "built in", "edited here", "from bundle NCS-A"
    };
    virtual ~FormPages() = default;
    virtual std::vector<Entry> guide_pages() const = 0;
    virtual std::optional<Entry> guide_page(const std::string& form_id) const = 0;
};

// What the guide needs from where it runs: a running station, or setup mode
// (no station yet: built-in pages and forms only, every step after SETUP
// still to do).
struct Context {
    Library* pages = nullptr;
    const FormPages* forms = nullptr;
    // Message types: (id, title, summary, procedures) and their fields
    // (label, hint, example), from compose. Empty in setup mode.
    std::function<std::vector<std::map<std::string, std::string>>()> types;
    std::function<std::vector<std::map<std::string, std::string>>(const std::string& type)> type_fields;
    // The walkthrough's steps, done or not.
    std::function<std::vector<Step>()> steps;
    bool training = false;  // say so on every page
    // The screen-profile setting ("new:ste"). The part after the colon is the
    // language of a request that names none.
    std::string profile;
    Digest sha256;  // for the STE cards' marks
};

// Handles guide_list, guide_get, guide_help, guide_start, guide_page_get,
// guide_page_put and guide_page_reset. nullopt for any other cmd.
std::optional<std::string> handle(const Context& ctx, const std::string& cmd, std::map<std::string, std::string>& req);

// The walkthrough's steps with nothing known about the station: only setup.
std::vector<Step> setup_steps(bool call_set);

// The ten operator steps, from the USB stick to the first message (docs/api.md,
// "The ten steps"). setup/steps.json is the model: the steps, the facts that
// complete each one and the texts. The host gives the facts as they are now and
// reply() gives each step its state. Nothing here stores, sends or permits
// anything: a state is made again from the facts at every request.
namespace walk {
// One fact now. state: yes, no, changed (a stored fact does not agree with the
// present one), not_applicable, or unknown; why says so for a person.
struct Fact {
    std::string state = "unknown", why;
};
struct Facts {
    std::string path = "unknown";  // transmit, receive_only or unknown
    bool training = false, emcon = false;
    std::map<std::string, Fact> facts;  // by the model's fact ids; one left out is unknown
    // What the person can confirm now: the fact, and the text log_add takes for it.
    std::vector<std::pair<std::string, std::string>> confirm;
    // The message the last steps look at: its id, the core's state for it, and
    // queued, sent, confirmed, timeout, failed or cancelled. "" for none.
    std::string message_id, message_state, message_stage;
};
// setup/steps.json, as it was built in.
const std::string& model_text();
// The `walk` member of setup_status: one JSON object.
std::string reply(const Facts& now);
}  // namespace walk

}  // namespace guide
}  // namespace pna
