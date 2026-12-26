// See acp126.h.
#include "acp126.h"

#include "msg_form.h"

#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace pna {
namespace acp126 {

namespace {

const char* kMonths[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

std::string address_text(const acp127::Address& a) {
    if (a.ri.empty()) return a.plain;
    if (a.plain.empty()) return a.ri;
    return a.ri + "/" + a.plain;
}

bool check_address(const acp127::Address& a, const std::string& what, const WriteRules& rules, std::string* error) {
    char bad = 0;
    if (a.ri.empty() && a.plain.empty()) return error && (*error = what + ": empty address", false);
    if (!a.ri.empty() && !a.plain.empty() && !rules.joins_address())
        return error && (*error = what + ": write a routing indicator or a name, not both", false);
    if (!a.ri.empty() && !rules.routing_indicator(a.ri)) return error && (*error = what + ": bad routing indicator", false);
    if (!acp127::valid_chars(a.plain, &bad) || a.plain.find('/') != std::string::npos) {
        if (error) *error = what + ": character not allowed in the address";
        return false;
    }
    return true;
}

}  // namespace

std::string build(const Message& m, std::string* error) { return build(m, error, msgform::rules_for(nullptr)); }

namespace {

struct Parts {
    std::vector<std::string> head, text, tail;
    size_t counted = 0;  // where the lines counted into pages start (409.b)
};

bool parts_of(const Message& m, const WriteRules& rules, Parts& out, std::string* error) {
    auto bad = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    std::vector<std::string> L;
    char b[64];

    if (rules.opens_transmission()) L.push_back("     ");  // 104.a
    std::string line1, line1_error;
    if (!rules.line1(m, line1, &line1_error)) return bad(line1_error);
    if (!line1.empty()) L.push_back(line1);
    if (rules.opens_transmission()) {
        if (m.dtg.hour < 0 || m.dtg.hour > 23 || m.dtg.minute < 0 || m.dtg.minute > 59)
            return bad("time of transmission out of range");
        std::snprintf(b, sizeof b, "%02d%02dZ", m.dtg.hour, m.dtg.minute);
        L.push_back(b);  // 302
    }

    if (m.calls.empty()) return bad("call-up: at least one called station");
    std::string call;
    for (auto& c : m.calls) {
        if (!rules.routing_indicator(c)) return bad("call-up: '" + c + "' must be 3 to 12 of A-Z, 0-9 and -");
        call += c + " ";
    }
    if (!rules.routing_indicator(m.station)) return bad("call-up: calling station must be 3 to 12 of A-Z, 0-9 and -");
    if (m.serial < 1 || m.serial > 999) return bad("call-up: NR must be 1 to 999");
    std::snprintf(b, sizeof b, "DE %s NR %03d", m.station.c_str(), m.serial);
    std::string line = call + b;
    if (!rules.one_serial_for_all_calls())
        for (size_t i = 1; i < m.calls.size(); ++i) {
            const int n = i <= m.more_serials.size() ? m.more_serials[i - 1]
                                                     : (m.serial + static_cast<int>(i) - 1) % 999 + 1;
            if (n < 1 || n > 999) return bad("call-up: NR must be 1 to 999");
            std::snprintf(b, sizeof b, " NR %03d", n);
            line += b;
        }
    L.push_back(line);
    out.counted = L.size();

    bool plain = m.procedure == Message::Procedure::Plaindress;
    bool has_fm = !m.from.ri.empty() || !m.from.plain.empty();
    if (!plain && (has_fm || !m.to.empty()))
        return bad("SIMPLE has no FM or TO; use PLAINDRESS for an addressed message");
    if (plain && (!has_fm || m.to.empty())) return bad("PLAINDRESS needs FM and at least one TO");
    if (plain) {
        const acp127::Dtg& d = m.dtg;
        if (!acp127::prec_name(m.prec)[0]) return bad("precedence must be Z, O, P or R");
        if (d.day < 1 || d.day > 31 || d.hour < 0 || d.hour > 23 || d.minute < 0 || d.minute > 59 || d.month < 1 ||
            d.month > 12 || d.zone < 'A' || d.zone > 'Z' || d.zone == 'J' || (d.year && (d.year < 1000 || d.year > 9999)))
            return bad("date-time group out of range");
        std::snprintf(b, sizeof b, "%c %02d%02d%02d%c %s", m.prec, d.day, d.hour, d.minute, d.zone, kMonths[d.month - 1]);
        std::string l = b;
        if (d.year) l += " " + std::to_string(d.year);
        L.push_back(l);
    }
    std::string err;
    if (has_fm) {
        if (!check_address(m.from, "FM", rules, &err)) return bad(err);
        L.push_back("FM " + address_text(m.from));
    }
    for (size_t i = 0; i < m.to.size(); ++i) {
        if (!check_address(m.to[i], "TO", rules, &err)) return bad(err);
        L.push_back((i ? "" : "TO ") + address_text(m.to[i]));
    }

    L.push_back("BT");
    const acp127::Marking* marking = acp127::find_marking(m.marking, rules);
    if (!marking) return bad("unknown marking '" + m.marking + "'");
    const size_t text_head = L.size();
    if (m.unclas_line || !rules.may_omit_marking()) L.push_back(marking->text);
    size_t text_start = L.size();
    std::istringstream paras(m.text);
    bool words_seen = false;
    for (std::string para; std::getline(paras, para);) {
        if (rules.text_as_written()) {
            for (char& c : para)
                if (c == '\r' || c == '\t') c = ' ';
            char c = 0;
            if (!acp127::valid_chars(para, &c)) return bad("text: character '" + std::string(1, c) + "' not allowed");
            if (para.find_first_not_of(' ') != std::string::npos) words_seen = true;
            if (!acp127::wrap_as_written(para, m.limit_lines, L)) return bad("text: a word is longer than 69 characters");
            continue;
        }
        std::istringstream ws(para);
        std::string line;
        for (std::string w; ws >> w;) {
            char c = 0;
            if (!acp127::valid_chars(w, &c))
                return bad("text: character '" + std::string(1, c) + "' not allowed");
            if (m.limit_lines && w.size() > acp127::kMaxLine) return bad("text: a word is longer than 69 characters");
            if (line.empty()) line = w;
            else if (!m.limit_lines || line.size() + 1 + w.size() <= acp127::kMaxLine) line += " " + w;
            else {
                L.push_back(line);
                line = w;
            }
        }
        if (!line.empty()) L.push_back(line);
    }
    if (L.size() == text_start || (rules.text_as_written() && !words_seen)) return bad("text: no text");
    out.head.assign(L.begin(), L.begin() + static_cast<long>(text_head));
    out.text.assign(L.begin() + static_cast<long>(text_head), L.end());
    out.tail = {"BT"};
    for (auto& l : L)
        if (m.limit_lines && l.size() > acp127::kMaxLine) return bad("line over 69 characters: " + l.substr(0, 20) + "...");
    return true;
}

}  // namespace

std::vector<std::string> build_sections(const Message& m, std::string* error, const WriteRules& rules) {
    if (!rules.unusable().empty()) {
        if (error) *error = rules.unusable();
        return {};
    }
    Parts first;
    if (!parts_of(m, rules, first, error)) return {};
    const acp127::Marking* marking = acp127::find_marking(m.marking, rules);
    const bool paged = rules.pages();
    const bool marked = m.unclas_line || !rules.may_omit_marking();
    const std::vector<std::vector<std::string>> texts =
        paged ? acp127::sections(first.text, marked ? marking->text : "", first.head.size() - first.counted)
              : std::vector<std::vector<std::string>>{first.text};
    const size_t per = rules.one_serial_for_all_calls() ? 1 : m.calls.size();
    auto number = [&](size_t k) {
        if (!k) return m.serial;
        return k <= m.more_serials.size() ? m.more_serials[k - 1] : (m.serial + static_cast<int>(k) - 1) % 999 + 1;
    };
    std::vector<std::string> out;
    for (size_t i = 0; i < texts.size(); ++i) {
        // 410.d.(2): the same heading with serials of its own.
        Message s = m;
        s.serial = number(i * per);
        s.more_serials.clear();
        for (size_t c = 1; c < per; ++c) s.more_serials.push_back(number(i * per + c));
        if (i) {
            s.channel_serial = i <= m.more_channel_serials.size()
                                   ? m.more_channel_serials[i - 1]
                                   : (m.channel_serial + static_cast<int>(i) - 1) % 999 + 1;
        }
        Parts p;
        if (!parts_of(s, rules, p, error)) return {};
        std::vector<std::string> L = p.head;
        L.insert(L.end(), texts[i].begin(), texts[i].end());
        const size_t end = L.size();
        L.insert(L.end(), p.tail.begin(), p.tail.end());
        // 409.e: page, originating station and serial, and the marking.
        std::string id;
        if (paged && end - p.counted > acp127::kPageLines) {
            char nr[16];
            std::snprintf(nr, sizeof nr, "%03d", s.serial);
            id = s.station + " NR " + nr + (marked ? std::string(" ") + marking->text : std::string());
        }
        out.push_back(acp127::joined(L, p.counted, end, id));
    }
    if (error) error->clear();
    return out;
}

std::string build(const Message& m, std::string* error, const WriteRules& rules) {
    const std::vector<std::string> out = build_sections(m, error, rules);
    if (out.size() > 1 && error)
        *error = "the text needs " + std::to_string(out.size()) + " transmission sections (410.a)";
    return out.size() == 1 ? out[0] : std::string();
}

bool parse(const std::string& raw, Message& m, std::string* error) {
    auto bad = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    m = Message();
    std::vector<std::string> L;
    std::vector<size_t> gap;
    acp127::received_lines(raw, L, gap);
    auto words = [](const std::string& s) {
        std::istringstream in(s);
        std::vector<std::string> w;
        for (std::string x; in >> x;) w.push_back(x);
        return w;
    };
    auto digits = [](const std::string& s) { return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos; };
    size_t i = 0;
    if (i < L.size() && L[i].compare(0, 5, "VZCZC") == 0) ++i;
    // The time of transmission (302).
    if (i < L.size() && L[i].size() == 5 && L[i][4] == 'Z' && digits(L[i].substr(0, 4))) ++i;
    if (i >= L.size()) return bad("call-up: nothing to read");
    const auto call = words(L[i++]);
    size_t de = 0;
    while (de < call.size() && call[de] != "DE") ++de;
    if (de == 0 || de + 3 >= call.size() || call[de + 2] != "NR" || !digits(call[de + 3]))
        return bad("call-up: stations, DE, the calling station and NR");
    m.calls.assign(call.begin(), call.begin() + static_cast<long>(de));
    m.station = call[de + 1];
    m.serial = std::atoi(call[de + 3].c_str());
    for (size_t k = de + 4; k < call.size(); k += 2) {
        if (k + 1 >= call.size() || call[k] != "NR" || !digits(call[k + 1])) return bad("call-up: NR and a number");
        m.more_serials.push_back(std::atoi(call[k + 1].c_str()));
    }

    const auto dtg = i < L.size() ? words(L[i]) : std::vector<std::string>();
    if (!dtg.empty() && dtg[0].size() == 1 && acp127::prec_name(dtg[0][0])[0]) {
        m.procedure = Message::Procedure::Plaindress;
        m.prec = dtg[0][0];
        if (!acp127::parse_dtg(dtg, 1, m.dtg, error)) return false;
        ++i;
        auto address = [](const std::string& s) {
            return msgform::rules_for(nullptr).routing_indicator(s) ? acp127::Address{s, ""} : acp127::Address{"", s};
        };
        if (i >= L.size() || L[i].compare(0, 3, "FM ") != 0) return bad("FM missing");
        m.from = address(L[i++].substr(3));
        if (i >= L.size() || L[i].compare(0, 3, "TO ") != 0) return bad("TO missing");
        m.to.push_back(address(L[i++].substr(3)));
        while (i < L.size() && L[i] != "BT") m.to.push_back(address(L[i++]));
    }
    if (i >= L.size() || L[i] != "BT") return bad("BT missing");
    ++i;
    char nr[32];
    std::snprintf(nr, sizeof nr, "%03d", m.serial);
    bool first = true, ended = false;
    std::string text;
    size_t lines = 0;
    for (; i < L.size() && !ended; ++i) {
        const auto w = words(L[i]);
        if (w.size() >= 5 && w[0] == "PAGE" && digits(w[1]) && w[2] == m.station && w[3] == "NR" && w[4] == nr) continue;
        for (size_t k = 0; k < gap[i]; ++k) text += lines++ ? "\n" : "";
        if (L[i] == "BT") {
            ended = true;
            continue;
        }
        if (first) {
            // The marking's line, with any section label, is not text.
            first = false;
            size_t len = 0;
            for (const acp127::Marking& k : acp127::markings()) {
                const std::string t = k.text;
                if (t.size() > len && (L[i] == t || L[i].compare(0, t.size() + 1, t + " ") == 0)) {
                    len = t.size();
                    m.marking = k.name;
                }
            }
            if (len) {
                if (L[i].size() > len) {
                    text = L[i].substr(len + 1);
                    ++lines;
                }
                continue;
            }
        }
        if (lines++) text += "\n";
        text += L[i];
    }
    if (!ended) return bad("closing BT missing");
    m.text = text;
    if (error) error->clear();
    return true;
}

const char* procedure_name(Message::Procedure p) {
    return p == Message::Procedure::Plaindress ? "ACP126_PLAINDRESS" : "ACP126_SIMPLE";
}

bool procedure_from(const std::string& s, Message::Procedure& p) {
    std::string u;
    for (char c : s) u += static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    if (u == "PLAINDRESS" || u == "ACP126_PLAINDRESS") p = Message::Procedure::Plaindress;
    else if (u == "SIMPLE" || u == "ACP126_SIMPLE") p = Message::Procedure::Simple;
    else return false;
    return true;
}

}  // namespace acp126
}  // namespace pna
