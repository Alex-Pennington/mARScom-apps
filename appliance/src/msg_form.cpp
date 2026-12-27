// Which rules a service reads by. See msg_form.h.
#include "msg_form.h"

#include "acp201.h"
#include "services.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>

namespace pna {
namespace msgform {

namespace {

// messages.module null: ACP as written, with what the program did before the
// column taken out.
class Acp : public Rules {
public:
    bool signs() const override { return false; }
    bool cp_chat() const override { return false; }
    void receipt(acp201::Chat& c) const override {
        c.kind = acp201::Kind::Text;
        c.text = "R";
    }
    void describe(compose::Catalog& catalog) const override { acp_templates(catalog); }
};

// A table that names a module the program does not have. Nothing is composed.
// Received traffic is still read, by ACP as written, and says so.
class Missing : public Acp {
public:
    explicit Missing(std::string why) : why_(std::move(why)) {}
    std::string refusal() const override { return why_; }
    bool read(const std::string& raw, received::Message& out, std::string* error) const override {
        if (!Rules::read(raw, out, error)) return false;
        out.warnings.push_back("read as ACP as written: " + why_);
        return true;
    }

private:
    std::string why_;
};

}  // namespace

const Rules& rules_for(const Service* service) {
    if (!service || !service->module) return built_in_rules();
    static const Acp as_written;
    const std::string& name = *service->module;
    if (name.empty()) return as_written;
    for (const Module& m : built_in_modules())
        if (name == m.name) return *m.rules;
    const std::string why = "the " + shown_service(service->name) + " service's table names the module `" + name +
                            "`, which this program does not have, so it composes nothing for that service";
    static std::mutex mu;
    static std::map<std::string, std::unique_ptr<Missing>> made;
    std::lock_guard<std::mutex> lock(mu);
    std::unique_ptr<Missing>& r = made[why];
    if (!r) r = std::make_unique<Missing>(why);
    return *r;
}

void acp_templates(compose::Catalog& catalog) {
    auto& t = catalog.templates;
    t.erase(std::remove_if(t.begin(), t.end(),
                           [](const compose::TemplateDef& d) {
                               return d.t.id != "FREE_FORM" && d.t.id != "SVC" && d.t.id != "PLAIN";
                           }),
            t.end());
}

// ---------------------------------------------------------------- reading ACP's forms

namespace {

using Words = std::vector<std::string>;

Words words_of(const std::string& s) {
    std::istringstream in(s);
    Words w;
    for (std::string x; in >> x;) w.push_back(x);
    return w;
}

bool digits(const std::string& s) { return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos; }

std::string joined_words(const Words& w, size_t from) {
    std::string s;
    for (size_t i = from; i < w.size(); ++i) s += (i > from ? " " : "") + w[i];
    return s;
}

bool is_bt(const Words& w) { return w.size() == 1 && w[0] == "BT"; }

// ACP 127 codress and countable traffic: "GR 37" or "GR37".
int group_count_of(const Words& w) {
    std::string n;
    if (w.size() == 2 && w[0] == "GR") n = w[1];
    if (w.size() == 1 && w[0].compare(0, 2, "GR") == 0) n = w[0].substr(2);
    return digits(n) && n.size() <= 5 ? std::atoi(n.c_str()) : -1;
}

// A doubled precedence prosign, format line 2.
bool prec_pair(const std::string& t) { return t.size() == 2 && t[0] == t[1] && acp127::prec_name(t[0])[0]; }

// ACP 126(C) 302 and the time group of its line 14: "1234Z", "29/1405Z".
bool time_group(const Words& w) {
    if (w.size() != 1) return false;
    std::string t = w[0];
    if (t.size() == 8 && t[2] == '/' && digits(t.substr(0, 2))) t = t.substr(3);
    return t.size() == 5 && t[4] == 'Z' && digits(t.substr(0, 4));
}

// Format line 3's filing time (115): "11/1215Z", or the Julian date, hour and
// minute with no zone.
bool filing_time(const std::string& t) {
    if (t.size() == 7) return digits(t);
    return t.size() == 8 && t[2] == '/' && t[7] == 'Z' && digits(t.substr(0, 2)) && digits(t.substr(3, 4));
}

bool station_serial(const std::string& s) {
    size_t n = s.size();
    if (n && s.back() >= 'A' && s.back() <= 'Z') --n;
    return n > 0 && s.size() <= 5 && digits(s.substr(0, n));
}

// Transmission identification (202.a): three letters and a number.
bool channel_of(const std::string& t, received::Message& m) {
    if (t.size() < 4 || t.size() > 7) return false;
    for (size_t i = 0; i < 3; ++i)
        if (t[i] < 'A' || t[i] > 'Z') return false;
    if (!digits(t.substr(3))) return false;
    m.channel = t.substr(0, 3);
    m.channel_serial = std::atoi(t.substr(3).c_str());
    return true;
}

// The groups of a codress text: the words from format line 12 to the closing
// BT, page identification taken out, with the line each stands on.
struct Text {
    Words words;
    std::vector<size_t> line;
};

Text text_words(const std::vector<std::string>& lines, size_t bt) {
    Text t;
    for (size_t i = bt + 1; i < lines.size(); ++i) {
        const Words w = words_of(lines[i]);
        if (is_bt(w) || (w.size() == 1 && w[0] == "NNNN")) break;
        if (!w.empty() && w[0] == "PAGE") continue;
        for (const std::string& x : w) {
            t.words.push_back(x);
            t.line.push_back(i);
        }
    }
    return t;
}

bool indicator_shape(const std::string& s) {
    if (s.size() != 5 || !digits(s.substr(3))) return false;
    for (size_t i = 0; i < 3; ++i)
        if (s[i] < 'A' || s[i] > 'Z') return false;
    return true;
}

}  // namespace

std::string Rules::key_indicator(const std::vector<std::string>& lines, size_t line5, size_t dtg_words) const {
    if (line5 >= lines.size() || words_of(lines[line5]).size() != dtg_words) return "";
    // 146.a: a codress heading carries no address, and its text is countable.
    size_t bt = line5 + 1;
    bool counted = false;
    for (; bt < lines.size(); ++bt) {
        const Words w = words_of(lines[bt]);
        if (is_bt(w)) break;
        if (w.empty()) continue;
        if (w[0] == "FM" || w[0] == "TO" || w[0] == "INFO") return "";
        if (group_count_of(w) >= 0) counted = true;
    }
    if (!counted || bt >= lines.size()) return "";
    const Text t = text_words(lines, bt);
    acp127::Designation d;
    const size_t at = acp127::read_designation(t.words, 0, d);
    return at < t.words.size() && indicator_shape(t.words[at]) ? t.words[at] : std::string();
}

bool Rules::read(const std::string& raw, received::Message& m, std::string* error) const {
    auto bad = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    m = received::Message();
    auto& warn = m.warnings;
    std::vector<std::string> L;
    std::vector<size_t> gap;
    acp127::received_lines(raw, L, gap);
    auto at = [&](size_t i) { return i < L.size() ? words_of(L[i]) : Words(); };
    size_t i = 0;

    // Before the call: the time of transmission (ACP 126 302), format line 1.
    if (time_group(at(i))) ++i;
    bool line1 = false;
    if (i < L.size() && (L[i].compare(0, 5, "VZCZC") == 0 || at(i)[0] == "VV")) {
        const bool manual = at(i)[0] == "VV";
        Words w = words_of(L[i].substr(manual ? 2 : 5));
        const bool bare = !manual && L[i].compare(0, 5, "VZCZC") == 0 && (L[i].size() == 5 || L[i][5] == ' ');
        if (bare && !bare_heading()) return bad("format line 1: channel letters are needed (202.a)");
        if (!bare && (w.empty() || !channel_of(w[0], m)))
            return bad("format line 1: transmission identification must be 3 letters and a number");
        line1 = true;
        ++i;
    } else if (i + 1 < L.size() && !at(i + 1).empty() && prec_pair(at(i + 1)[0])) {
        // Example 217: the identification alone, "AEA 147".
        const Words w = at(i);
        if (!w.empty() && channel_of(w.size() > 1 ? w[0] + w[1] : w[0], m)) {
            line1 = true;
            ++i;
        }
    }
    if (time_group(at(i))) ++i;

    // The heading, to the BT of format line 11.
    size_t bt = i;
    while (bt < L.size() && !is_bt(at(bt))) ++bt;
    if (bt == L.size()) return bad("format line 11: no BT");
    Words before, after;
    size_t de = i;
    for (; de < bt; ++de) {
        const Words w = at(de);
        size_t k = 0;
        while (k < w.size() && w[k] != "DE") ++k;
        before.insert(before.end(), w.begin(), w.begin() + static_cast<long>(k));
        if (k == w.size()) continue;
        after.assign(w.begin() + static_cast<long>(k) + 1, w.end());
        break;
    }
    if (de == bt) return bad("format line 3: no DE");
    bool numbered = false;
    for (const std::string& w : after) numbered = numbered || w == "NR";
    const bool tape = line1 && !numbered && !before.empty() && prec_pair(before[0]);
    m.form = tape ? received::Form::Acp127 : received::Form::Acp126;

    // Who may stand in format lines 2, 3 and 6 to 9: routing indicators in
    // ACP 127 (204.a), station designations in ACP 126 (301.a).
    auto station = [&](const std::string& s) { return tape ? routing_indicator(s) : call_sign(s); };
    size_t k = 0;
    if (!before.empty() && prec_pair(before[0])) {
        m.prec = before[0][0];
        k = 1;
    }
    for (; k < before.size(); ++k) {
        if (!station(before[k]))
            return bad("format line 2: '" + before[k] + "' is not a routing indicator or call sign");
        m.routing.push_back(before[k]);
    }
    if (m.routing.empty()) return bad("format line 2: no station called");
    if (after.empty() || !station(after[0])) return bad("format line 3: no calling station after DE");
    m.originator = after[0];
    if (tape) {
        size_t a = 1;
        if (a < after.size() && station_serial(after[a])) m.serial = after[a++];
        if (a < after.size() && filing_time(after[a])) m.time_filed = after[a++];
        if (a != after.size()) return bad("format line 3: serial and filing time expected after the station");
    } else if (after.size() > 1) {
        for (size_t a = 1; a < after.size(); a += 2) {
            if (after[a] != "NR" || a + 1 >= after.size() || !station_serial(after[a + 1]))
                return bad("format line 3: NR and a number");
            if (a == 1) m.serial = after[a + 1];
        }
    }

    // Format lines 4 to 10.
    std::vector<acp127::Address>* list = nullptr;
    auto address = [&](const std::string& s) {
        acp127::Address a;
        const size_t slash = s.find('/');
        if (slash != std::string::npos && station(s.substr(0, slash))) {
            a.ri = s.substr(0, slash);
            a.plain = s.substr(slash + 1);
        } else {
            a.plain = s;
        }
        return a;
    };
    size_t line5 = 0, dtg_count = 0;
    for (size_t j = de + 1; j < bt; ++j) {
        const Words w = at(j);
        if (w.empty()) continue;
        const std::string rest = joined_words(w, 1);
        // "P 022320Z MAR", "P022320Z MAR", or the group alone (107.a).
        Words d = w;
        char prec = 0;
        if (d[0].size() == 1 && acp127::prec_name(d[0][0])[0]) {
            prec = d[0][0];
            d.erase(d.begin());
        } else if (d[0].size() == 8 && acp127::prec_name(d[0][0])[0]) {
            prec = d[0][0];
            d[0] = d[0].substr(1);
        }
        acp127::Dtg dtg;
        if ((w[0] == "ZNR" || w[0] == "ZNY") && w.size() >= 2) {
            m.security = w[0] + " " + w[1];
        } else if (w[0] == "ZEK") {
            m.zek = true;
            m.zek_line = L[j];
        } else if (!m.has_dtg && !list && acp127::parse_dtg(d, 0, dtg, nullptr)) {
            m.has_dtg = true;
            m.dtg = dtg;
            line5 = j;
            dtg_count = d.size() > 2 && d[2].size() == 4 && digits(d[2]) ? 4 : 3;
            if (prec && m.prec && prec != m.prec) warn.push_back("format line 5 precedence differs from format line 2");
            if (prec) m.prec = prec;
        } else if (group_count_of(w) >= 0) {
            m.group_count = group_count_of(w);
            list = nullptr;
        } else if (w.back() == "GRNC") {
            list = nullptr;  // line 10: an accounting symbol, groups not counted
        } else if (w[0] == "FM") {
            m.from = address(rest);
            list = nullptr;
        } else if (w[0] == "TO") {
            list = &m.to;
            list->push_back(address(rest));
        } else if (w[0] == "INFO") {
            list = &m.info;
            list->push_back(address(rest));
        } else if (w[0] == "XMT") {
            list = &m.xmt;
            list->push_back(address(rest));
        } else if (list) {
            list->push_back(address(joined_words(w, 0)));
        } else if (w[0] == "T" || (w.size() > 1 && w[1] == "T")) {
            // Format line 4: transmission instructions.
        } else {
            warn.push_back("header line not placed: " + L[j].substr(0, 20));
        }
    }

    // Codress: countable groups and no address; the key indicator says so.
    if (tape && m.has_dtg && m.group_count >= 0 && m.from.ri.empty() && m.from.plain.empty() && m.to.empty())
        m.key_indicator = key_indicator(L, line5, dtg_count);
    m.enciphered = !m.key_indicator.empty();

    // Format line 12, to the closing BT. Page identification (208.c, ACP 126
    // 409.e) is no part of the text.
    auto page_line = [&](const Words& w) {
        if (!pages() || w.size() < 4 || w[0] != "PAGE" || !digits(w[1]) || w[2] != m.originator) return false;
        if (tape) return w[3] == m.serial;
        return w.size() >= 5 && w[3] == "NR" && digits(w[4]) && std::atoi(w[4].c_str()) == std::atoi(m.serial.c_str());
    };
    std::vector<std::string> T;
    size_t e = bt + 1;
    for (; e < L.size() && !is_bt(at(e)); ++e) {
        // An enciphered page line carries no marking and the station's serial.
        if (page_line(at(e))) continue;
        if (text_as_written())
            for (size_t g = 0; g < gap[e]; ++g) T.push_back("");
        T.push_back(L[e]);
    }
    if (e == L.size()) return bad("format line 13: closing BT missing");
    if (text_as_written())
        for (size_t g = 0; g < gap[e]; ++g) T.push_back("");
    if (T.empty()) return bad("format line 12: no text");
    acp127::Designation section;
    if (m.enciphered) {
        const Text t = text_words(L, bt);
        const size_t took = acp127::read_designation(t.words, 0, section);
        // 208.g: the cryptopart designation is counted, the section's is not.
        const size_t section_words = took ? 4 : 0;
        const size_t groups = t.words.size() - section_words;
        if (static_cast<int>(groups) != m.group_count)
            warn.push_back("GR " + std::to_string(m.group_count) + " but " + std::to_string(groups) + " groups received");
    } else {
        // The marking heads the text (ACP 127 209.a, ACP 126 112 line 12).
        Words w = words_of(T[0]);
        size_t take = marking_words(w);
        if (take && take < w.size() && w[0] == "CLEAR") take = 0;
        if (!take) {
            warn.push_back("no UNCLAS line");
        } else {
            size_t from = T[0].find_first_not_of(' '), end = from;
            for (size_t n = 0; n < take; ++n) end = T[0].find(w[n], end) + w[n].size();
            m.class_line = T[0].substr(from, end - from);
            if (end >= T[0].size()) T.erase(T.begin());
            else T[0].erase(0, end + 1);
        }
        // 208.e.(2): the section's designation.
        if (!T.empty()) {
            w = words_of(T[0]);
            const size_t took = acp127::read_designation(w, 0, section);
            if (took == w.size() && took) T.erase(T.begin());
            else if (took) T[0] = joined_words(w, took);
        }
    }
    m.section = section.section;
    m.sections = section.sections;
    m.part = section.part;
    m.parts = section.parts;
    m.text = T;

    // After the closing BT, to NNNN.
    size_t n = e + 1;
    for (; n < L.size() && L[n] != "NNNN"; ++n) {
        const Words w = at(n);
        if (w.empty() || closing_line(L[n])) continue;
        if (w[0] == "C") {
            m.correction = L[n];
        } else if (L[n].compare(0, 5, "[SIG:") == 0 && L[n].back() == ']') {
            m.signature = L[n].substr(5, L[n].size() - 6);
        } else if (!time_group(w)) {
            warn.push_back("line after the closing BT not placed");
        }
    }
    if (n == L.size()) return bad("format line 16: NNNN missing");
    if (n + 1 != L.size()) return bad("text after NNNN");
    if (error) error->clear();
    return true;
}

std::string Rules::procedure(const received::Message& m) const {
    if (m.enciphered) return "ACP127_CODRESS";
    if (m.form != received::Form::Acp126) return "ACP127_PLAINDRESS";
    const bool addressed = m.has_dtg || !m.from.ri.empty() || !m.from.plain.empty();
    return addressed ? "ACP126_PLAINDRESS" : "ACP126_SIMPLE";
}

}  // namespace msgform
}  // namespace pna
