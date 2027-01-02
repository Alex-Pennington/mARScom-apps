// The parts a message form is made of, for compose.cpp and for the rules that
// add to it (msg_form.h): the catalog of procedures and templates, the checks'
// issue list, and what a service's own form is written from. compose.h is the
// interface for everyone else.
#pragma once

#include "compose.h"

#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace pna {
namespace msgform {
class Rules;  // msg_form.h
}
namespace compose {

using Values = std::map<std::string, std::string>;

// How a procedure is written. Service: a form that the service's rules add
// (msgform::Rules::describe) and write (msgform::Rules::write).
enum class Env { Acp127, Acp126Plain, Acp126Simple, Chat, Codress, Plain, Service };

struct ProcInfo {
    Procedure p;
    Env env;
};

// The message text before the envelope goes round it.
struct Body {
    std::vector<std::string> lines;
    std::set<size_t> keep_whole;  // strips: never wrapped
    bool svc = false;             // "UNCLAS SVC"
};

struct RenderCtx {
    std::string serial;  // MSGID serial
};

struct TemplateDef {
    Template t;
    std::vector<Field> fields;
    std::function<Body(const Values&, const RenderCtx&)> render;
};

// The procedures and templates of one set of rules, in the order shown.
struct Catalog {
    std::vector<ProcInfo> procedures;
    std::vector<TemplateDef> templates;
};

struct Checker {
    std::vector<Issue> issues;
    void add(const std::string& field, const std::string& level, const std::string& text, const std::string& fix,
             const std::string& example = "") {
        issues.push_back(Issue{field, level, text, fix, example});
    }
    bool errors() const {
        for (auto& i : issues)
            if (i.level == "error") return true;
        return false;
    }
};

// What a service's own form is written from, once the draft has no errors.
struct Writing {
    const ProcInfo& proc;
    const TemplateDef& def;
    const Values& values;  // the fields, defaults filled in
    const Serials& serials;
    std::tm time;  // UTC
    char prec;
    bool limit_lines;  // break lines at 69
};

// The catalog of one set of rules, and of a caller with no service in hand
// (form_port.cpp).
const Catalog& catalog(const msgform::Rules& rules);
const Catalog& station_catalog();
const ProcInfo* find_proc(const Catalog& c, const std::string& id);
const TemplateDef* find_def(const Catalog& c, const std::string& id);

Field F(const std::string& key, const std::string& label, const std::string& kind, bool required,
        const std::string& def, const std::string& hint, const std::string& example,
        std::vector<std::string> choices = {});
// Envelope fields that more than one procedure has.
Field f_prec(char prec);
Field f_from();
Field f_to();
Field f_info();
Field f_to_station();
Field f_class(const msgform::Rules& rules);  // the optional classification

std::string trim(const std::string& s);
std::vector<std::string> words(const std::string& s);
// Lines of a multi-line value: trailing spaces gone, blank lines at the start
// and end dropped, blank lines inside kept.
std::vector<std::string> lines_of(const std::string& s);
std::string join(const std::vector<std::string>& v, const std::string& sep);
std::string two(int v);
std::string pad(int v, int width);
// The value of a key, "" when it has none.
std::string v(const Values& m, const std::string& k);

}  // namespace compose
}  // namespace pna
