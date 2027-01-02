// ACP 127(G) message format. See acp127.h for the edition and the conventions.
#include "acp127.h"

#include "msg_form.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace pna {
namespace acp127 {

namespace {

const char* kMonths[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

bool fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

bool all_upper(const std::string& s) {
    for (char c : s)
        if (c < 'A' || c > 'Z') return false;
    return !s.empty();
}

bool all_digits(const std::string& s) {
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return !s.empty();
}


// 129: a station serial number, optionally with one letter suffix (107A).
bool valid_serial(const std::string& s) {
    if (s.empty() || s.size() > 5) return false;
    size_t n = s.size();
    if (std::isalpha(static_cast<unsigned char>(s.back()))) {
        if (s.back() < 'A' || s.back() > 'Z') return false;
        --n;
    }
    return n > 0 && all_digits(s.substr(0, n));
}

std::string two(int v) {
    char b[8];
    std::snprintf(b, sizeof b, "%02d", v);
    return b;
}

std::string address_text(const Address& a) {
    if (a.ri.empty()) return a.plain;
    if (a.plain.empty()) return a.ri;
    return a.ri + "/" + a.plain;
}

bool check_address(const Address& a, const std::string& what, const ReadRules& rules, std::string* error) {
    if (a.ri.empty() && a.plain.empty()) return fail(error, what + ": empty address");
    if (!a.ri.empty() && !rules.routing_indicator(a.ri)) return fail(error, what + ": routing indicator must be " + rules.routing_indicator_form());
    char bad = 0;
    if (!valid_chars(a.plain, &bad)) return fail(error, what + ": character '" + std::string(1, bad) + "' not allowed");
    if (a.plain.find('/') != std::string::npos) return fail(error, what + ": '/' only separates the RI");
    return true;
}

Address parse_address(const std::string& s, const ReadRules& rules) {
    Address a;
    size_t slash = s.find('/');
    std::string head = slash == std::string::npos ? s : s.substr(0, slash);
    if (slash != std::string::npos && rules.routing_indicator(head)) {
        a.ri = head;
        a.plain = s.substr(slash + 1);
    } else {
        a.plain = s;
    }
    return a;
}

std::vector<std::string> split_ws(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream in(s);
    for (std::string w; in >> w;) out.push_back(w);
    return out;
}

bool starts_with(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }

}  // namespace

namespace {

// A call sign: one group of 3 to 12 letters and digits (and '-') with at least
// one of each. A designation in words or in letters alone is plain language.
bool call_sign(const std::string& s) {
    if (s.size() < 3 || s.size() > 12) return false;
    bool letter = false, digit = false;
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') letter = true;
        else if (c >= '0' && c <= '9') digit = true;
        else if (c != '-') return false;
    }
    return letter && digit;
}

}  // namespace

// ACP 127(G) takes routing indicators from the ACP 117 series (204.a), all
// letters.
bool ReadRules::routing_indicator(const std::string& s) const {
    if (s.size() < 3 || s.size() > 12) return false;
    for (char c : s)
        if (c < 'A' || c > 'Z') return false;
    return true;
}

bool ReadRules::call_sign(const std::string& s) const {
    if (s.size() < 3 || s.size() > 12) return false;
    bool letter = false;
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') letter = true;
        else if (c < '0' || c > '9') return false;
    }
    return letter;
}

bool valid_ri(const std::string& s) { return msgform::rules_for(nullptr).routing_indicator(s); }

const std::vector<Marking>& markings() { return msgform::rules_for(nullptr).markings(); }

const Marking* find_marking(const std::string& name, const WriteRules& rules) {
    const std::vector<Marking>& all = rules.markings();
    if (name.empty()) return &all.front();
    for (const Marking& k : all)
        if (name == k.name) return &k;
    return nullptr;
}

const Marking* find_marking(const std::string& name) { return find_marking(name, msgform::rules_for(nullptr)); }

size_t marking_words(const std::vector<std::string>& words) {
    return msgform::rules_for(nullptr).marking_words(words);
}

const char* prec_name(char p) {
    switch (p) {
        case 'Z': return "FLASH";
        case 'O': return "IMMEDIATE";
        case 'P': return "PRIORITY";
        case 'R': return "ROUTINE";
        default: return "";
    }
}

bool valid_chars(const std::string& s, char* bad) {
    for (char c : s) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '?' ||
                  c == ':' || c == '(' || c == ')' || c == '.' || c == ',' || c == '/';
        if (!ok) {
            if (bad) *bad = c;
            return false;
        }
    }
    return true;
}

const std::vector<Marking>& WriteRules::markings() const {
    // UNCLAS first: it is the default and the outer warning of off-line traffic.
    static const std::vector<Marking> m = {
        // ACP 127(G) 124.a.(1), 124.b.(1), 209.c.
        {"UNCLAS", "UU", "ZNR UUUUU", "UNCLAS"},
        // ACP 127 US SUPP-1(K) Correction 1-1, addition to 203.A (the letter E);
        // no line 1 prosign under that supplement (203.b.(2)).
        {"UNCLAS EFTO", "", "ZNY EEEEE", "UNCLAS EFTO"},
        // ACP 127(G) 124.a.(2), 124.b.(2) to (5); 209.a: each letter separated
        // by a space.
        {"RESTRICTED", "HH", "ZNY RRRRR", "R E S T R I C T E D"},
        {"CONFIDENTIAL", "HH", "ZNY CCCCC", "C O N F I D E N T I A L"},
        {"SECRET", "HH", "ZNY SSSSS", "S E C R E T"},
        {"TOP SECRET", "HH", "ZNY TTTTT", "T O P S E C R E T"},
    };
    return m;
}

size_t ReadRules::marking_words(const std::vector<std::string>& words) const {
    std::vector<std::string> w;
    for (std::string s : words) {
        for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        w.push_back(s);
    }
    if (w.empty()) return 0;
    auto svc = [&](size_t n) { return n < w.size() && w[n] == "SVC" ? n + 1 : n; };
    if (w[0] == "UNCLAS") return svc(w.size() > 1 && w[1] == "EFTO" ? 2 : 1);
    // Letters one by one (209.a).
    std::string letters;
    for (size_t i = 0; i < w.size() && w[i].size() == 1; ++i) {
        letters += w[i];
        for (const char* k : {"UNCLASSIFIED", "RESTRICTED", "CONFIDENTIAL", "SECRET", "TOPSECRET"})
            if (letters == k) return svc(i + 1);
    }
    // A word, with any "//" caveats written onto it.
    auto head = [](const std::string& s) { return s.substr(0, s.find("//")); };
    if (w[0] == "TOP") return w.size() > 1 && head(w[1]) == "SECRET" ? svc(2) : 0;
    for (const char* k : {"UNCLASSIFIED", "RESTRICTED", "CONFIDENTIAL", "SECRET", "CUI", "EFTO", "CONTROLLED",
                          "CLEAR"})
        if (head(w[0]) == k) return svc(1);
    return 0;
}

bool chat_needs_time() { return msgform::rules_for(nullptr).chat_needs_time(); }

namespace {

const char* kUnits[] = {"ZERO",    "ONE",     "TWO",       "THREE",    "FOUR",     "FIVE",    "SIX",
                        "SEVEN",   "EIGHT",   "NINE",      "TEN",      "ELEVEN",   "TWELVE",  "THIRTEEN",
                        "FOURTEEN", "FIFTEEN", "SIXTEEN",  "SEVENTEEN", "EIGHTEEN", "NINETEEN"};
const char* kTens[] = {"TWENTY", "THIRTY", "FORTY", "FIFTY", "SIXTY", "SEVENTY", "EIGHTY", "NINETY"};

std::string number_words(int n) {
    if (n < 20) return kUnits[n];
    std::string s = kTens[n / 10 - 2];
    return n % 10 ? s + "-" + kUnits[n % 10] : s;
}

// A count in digits or words, 1 to 999; 0 when it is neither.
int number_of(const std::string& w) {
    if (all_digits(w)) return w.size() <= 3 ? std::stoi(w) : 0;
    for (int n = 1; n < 100; ++n)
        if (w == number_words(n)) return n;
    return 0;
}

}  // namespace

std::string section_designation(int section, int sections) {
    return (section < sections ? "SECTION " + std::to_string(section) + " OF " : "FINAL SECTION OF ") +
           std::to_string(sections);
}

std::string cryptopart_designation(int part, int parts) {
    return (part < parts ? "PART " + number_words(part) + " OF " : "FINAL PART OF ") + number_words(parts);
}

size_t read_designation(const std::vector<std::string>& w, size_t at, Designation& d) {
    // "<name> n OF m" or "FINAL <name> OF m".
    auto one = [&](size_t i, const char* name, int& n, int& of) -> size_t {
        if (i + 3 >= w.size()) return 0;
        const bool last = w[i] == "FINAL" && w[i + 1] == name;
        if ((!last && w[i] != name) || w[i + 2] != "OF") return 0;
        const int m = number_of(w[i + 3]);
        const int k = last ? m : number_of(w[i + 1]);
        if (!m || !k || k > m) return 0;
        n = k;
        of = m;
        return 4;
    };
    Designation got;
    const size_t a = one(at, "SECTION", got.section, got.sections);
    if (!a) return 0;
    const size_t b = one(at + a, "PART", got.part, got.parts);
    d = got;
    return a + b;
}

bool wrap_as_written(const std::string& line, bool limit, std::vector<std::string>& out) {
    std::string rest = line;
    auto trim_end = [](std::string& s) {
        while (!s.empty() && s.back() == ' ') s.pop_back();
    };
    trim_end(rest);
    while (limit && rest.size() > kMaxLine) {
        // The last space that leaves something before it on the line.
        const size_t first = rest.find_first_not_of(' ');
        const size_t cut = rest.rfind(' ', kMaxLine);
        if (cut == std::string::npos || cut <= first) return false;
        std::string head = rest.substr(0, cut);
        trim_end(head);
        out.push_back(head);
        rest.erase(0, rest.find_first_not_of(' ', cut));
    }
    out.push_back(rest);
    return true;
}

bool parse_dtg(const std::vector<std::string>& t, size_t i, Dtg& d, std::string* error) {
    if (i + 1 >= t.size()) return fail(error, "format line 5: date-time group needs DDHHMMZ and month");
    const std::string& g = t[i];
    if (g.size() != 7 || !all_digits(g.substr(0, 6)) || g[6] < 'A' || g[6] > 'Z' || g[6] == 'J')
        return fail(error, "format line 5: date-time group must be DDHHMM and a zone letter");
    d.day = std::stoi(g.substr(0, 2));
    d.hour = std::stoi(g.substr(2, 2));
    d.minute = std::stoi(g.substr(4, 2));
    d.zone = g[6];
    d.month = 0;
    for (int m = 0; m < 12; ++m)
        if (t[i + 1] == kMonths[m]) d.month = m + 1;
    if (!d.month) return fail(error, "format line 5: month must be JAN to DEC");
    d.year = 0;
    if (i + 2 < t.size() && t[i + 2].size() == 4 && all_digits(t[i + 2])) d.year = std::stoi(t[i + 2]);
    if (d.day < 1 || d.day > 31 || d.hour > 23 || d.minute > 59)
        return fail(error, "format line 5: date-time group out of range");
    return true;
}

std::string build(const Message& m, std::string* error) { return build(m, error, msgform::rules_for(nullptr)); }

namespace {

// The lines of one transmission: the heading to the BT of format line 11, the
// text, and what closes it.
struct Parts {
    std::vector<std::string> head, text, tail;
    size_t fl5 = 0;  // where format line 5 is in head
};

bool parts_of(const Message& m, const WriteRules& rules, Parts& out, std::string* error) {
    std::string err;
    auto bad = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    std::vector<std::string> L;

    const Marking* marking = find_marking(m.marking, rules);
    if (!marking) return bad("unknown marking '" + m.marking + "'");
    const Marking& outer = m.off_line ? rules.markings().front() : *marking;
    if (!prec_name(m.prec)[0]) return bad("precedence must be Z, O, P or R");

    // Format line 1 (202.c, 138.a). No channel letters: a bare VZCZC, with no
    // TI, where the rules allow it (WriteRules::bare_heading; 202.a asks for a
    // TI in each message). The manual form (VV) keeps them.
    std::string fl1;
    if (m.channel.empty()) {
        if (!m.automatic) return bad("format line 1: a VV heading needs channel letters");
        if (!rules.bare_heading()) return bad("format line 1: channel letters are needed");
        fl1 = "VZCZC";
    } else {
        if (m.channel.size() != 3 || !all_upper(m.channel)) return bad("format line 1: channel must be 3 letters");
        if (m.channel_serial < 1 || m.channel_serial > 999)
            return bad("format line 1: channel serial must be 1 to 999");
        char serial[8];
        std::snprintf(serial, sizeof serial, "%03d", m.channel_serial);
        fl1 = m.automatic ? "VZCZC" + m.channel + serial : "VV   " + m.channel + serial;
    }
    fl1 += rules.line1_end(outer.line1);
    L.push_back(fl1);

    // Format line 2 (151, 204).
    if (m.routing.empty()) return bad("format line 2: at least one routing indicator");
    std::string fl2(2, m.prec);
    for (size_t i = 0; i < m.routing.size(); ++i) {
        const std::string& ri = m.routing[i];
        if (!rules.routing_indicator(ri)) return bad("format line 2: routing indicator '" + ri + "' must be " + rules.routing_indicator_form());
        const auto first = std::find(m.routing.begin(), m.routing.end(), ri);
        if (!rules.repeats_routing() && first != m.routing.begin() + static_cast<long>(i)) continue;
        fl2 += " " + ri;
    }
    L.push_back(fl2);

    // Format line 3.
    if (!rules.routing_indicator(m.originator_ri)) return bad("format line 3: originating routing indicator must be " + rules.routing_indicator_form());
    if (m.filing_hour < 0 || m.filing_hour > 23 || m.filing_minute < 0 || m.filing_minute > 59)
        return bad("format line 3: filing time out of range");
    std::string fl3;
    switch (rules.write_line3(m, fl3, &err)) {
        case ReadRules::Line3::Refused: return bad(err);
        case ReadRules::Line3::Taken: L.push_back(fl3); break;
        case ReadRules::Line3::Edition:
            if (!valid_serial(m.station_serial))
                return bad("format line 3: station serial must be digits, optionally a letter");
            if (m.filing_day < 1 || m.filing_day > 31) return bad("format line 3: filing time out of range");
            L.push_back("DE " + m.originator_ri + " " + m.station_serial + " " + two(m.filing_day) + "/" +
                        two(m.filing_hour) + two(m.filing_minute) + "Z");
            break;
    }

    // Format line 4 (203.a, 124.b.(1)).
    if (m.security_line) {
        std::string fl4 = outer.line4;
        if (!m.transmission_instructions.empty()) {
            char c = 0;
            if (!valid_chars(m.transmission_instructions, &c))
                return bad("format line 4: character '" + std::string(1, c) + "' not allowed");
            fl4 += " " + m.transmission_instructions;
        }
        L.push_back(fl4);
    } else if (!m.transmission_instructions.empty()) {
        return bad("format line 4: transmission instructions need the security line");
    }

    // Format line 5 (113).
    const Dtg& d = m.dtg;
    if (d.day < 1 || d.day > 31 || d.hour < 0 || d.hour > 23 || d.minute < 0 || d.minute > 59 || d.month < 1 ||
        d.month > 12 || d.zone < 'A' || d.zone > 'Z' || d.zone == 'J' || (d.year && (d.year < 1000 || d.year > 9999)))
        return bad("format line 5: date-time group out of range");
    std::string fl5 = std::string(1, m.prec) + " " + two(d.day) + two(d.hour) + two(d.minute) + d.zone + " " +
                      kMonths[d.month - 1];
    if (d.year) fl5 += " " + std::to_string(d.year);
    out.fl5 = L.size();
    L.push_back(fl5);

    // Format lines 6 to 9. Further addressees of one kind follow on lines of their own.
    auto put = [&](const char* prosign, const std::vector<Address>& list, const std::string& what) {
        for (size_t i = 0; i < list.size(); ++i) {
            if (!check_address(list[i], what, rules, &err)) return false;
            L.push_back((i == 0 ? std::string(prosign) + " " : std::string()) + address_text(list[i]));
        }
        return true;
    };
    if (!check_address(m.from, "format line 6 (FM)", rules, &err)) return bad(err);
    L.push_back("FM " + address_text(m.from));
    if (m.to.empty()) return bad("format line 7: at least one TO addressee");
    if (!put("TO", m.to, "format line 7 (TO)") || !put("INFO", m.info, "format line 8 (INFO)") ||
        !put("XMT", m.xmt, "format line 9 (XMT)"))
        return bad(err);

    // 205.a: the designator of an address is its plain language part, or its
    // routing indicator when that stands alone.
    if (!rules.mixes_designators()) {
        std::vector<Address> all = m.to;
        all.push_back(m.from);
        all.insert(all.end(), m.info.begin(), m.info.end());
        all.insert(all.end(), m.xmt.begin(), m.xmt.end());
        bool calls = false, plain = false;
        for (const Address& a : all) {
            if (call_sign(a.plain.empty() ? a.ri : a.plain)) calls = true;
            else if (!a.plain.empty()) plain = true;
        }
        if (calls && plain)
            return bad("format lines 6 to 9: plain language addresses and call signs can't go together (205.a)");
    }

    // Format line 10: group count only (see parse()).
    if (!m.line10.empty()) {
        auto t = split_ws(m.line10);
        if (t.size() != 2 || t[0] != "GR" || !all_digits(t[1]))
            return bad("format line 10: only a group count, GR and a number, is supported");
        L.push_back("GR " + t[1]);
    }

    // Format lines 11 to 13 (214, 209.c).
    L.push_back("BT");
    const size_t text_start = L.size();
    std::string text;
    for (char c : m.text) text += c == '\r' || c == '\t' ? ' ' : c;
    std::istringstream paras(text);
    bool first = true;
    size_t text_lines = 0;
    const bool exact = rules.text_as_written();
    for (std::string para; std::getline(paras, para);) {
        if (exact) {
            char c = 0;
            if (!valid_chars(para, &c))
                return bad("format line 12: character '" + std::string(1, c) +
                           "' not allowed (write PARA, QUOTE or UNQUOTE instead of other punctuation)");
            // The first line of text follows the marking on its line.
            const bool blank = para.find_first_not_of(' ') == std::string::npos;
            const std::string line = !first ? para : std::string(marking->text) + (blank ? "" : " " + para);
            std::vector<std::string> cut;
            if (!wrap_as_written(line, m.limit_lines, cut))
                return bad("format line 12: a word is longer than 69 characters");
            for (const std::string& l : cut) {
                L.push_back(l);
                if (!l.empty()) ++text_lines;
            }
            first = false;
            continue;
        }
        std::string line = first ? std::string(marking->text) : std::string();
        auto words = split_ws(para);
        if (words.empty() && !first) continue;
        for (auto& w : words) {
            char c = 0;
            if (!valid_chars(w, &c))
                return bad("format line 12: character '" + std::string(1, c) +
                           "' not allowed (write PARA, QUOTE or UNQUOTE instead of other punctuation)");
            if (m.limit_lines && w.size() > kMaxLine) return bad("format line 12: a word is longer than 69 characters");
            if (line.empty()) line = w;
            else if (!m.limit_lines || line.size() + 1 + w.size() <= kMaxLine) line += " " + w;
            else {
                L.push_back(line);
                ++text_lines;
                line = w;
            }
        }
        if (!line.empty()) {
            L.push_back(line);
            ++text_lines;
        }
        first = false;
    }
    if (first || text_lines == 0 || (text_lines == 1 && L.back() == marking->text)) return bad("format line 12: no text");
    // As written, empty lines may end the text: the marking alone is no text.
    if (exact && text_lines == 1) {
        for (size_t i = L.size(); i > 0; --i)
            if (!L[i - 1].empty()) {
                if (L[i - 1] == marking->text) return bad("format line 12: no text");
                break;
            }
    }
    out.head.assign(L.begin(), L.begin() + static_cast<long>(text_start));
    out.text.assign(L.begin() + static_cast<long>(text_start), L.end());
    out.tail = {"BT"};

    // Format line 15 (211.c).
    if (!m.correction.empty()) {
        char c = 0;
        if (!starts_with(m.correction, "C ")) return bad("format line 15: a correction starts with C");
        if (!valid_chars(m.correction, &c)) return bad("format line 15: character '" + std::string(1, c) + "' not allowed");
        out.tail.push_back(m.correction);
        L.push_back(m.correction);
    }

    for (auto& line : L)
        if (m.limit_lines && line.size() > kMaxLine) return bad("line over 69 characters: " + line.substr(0, 20) + "...");
    return true;
}

// The serial of section i, counted on from the first when none was given.
std::string section_serial(const Message& m, size_t i) {
    if (!i) return m.station_serial;
    if (i <= m.more_serials.size()) return m.more_serials[i - 1];
    return std::to_string((std::atoi(m.station_serial.c_str()) + static_cast<int>(i) - 1) % 9999 + 1);
}

}  // namespace

std::string joined(const std::vector<std::string>& lines, size_t first, size_t end, const std::string& page_id) {
    // Each line ends 2CR 1LF; 2CR 4LF between pages (208.d); the last before
    // NNNN ends 2CR 8LF.
    std::string out;
    size_t page = 1;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (!page_id.empty() && i > first && i < end && (i - first) % kPageLines == 0)
            out += "\n\n\nPAGE " + std::to_string(++page) + " " + page_id + "\r\r\n";
        out += lines[i] + (i + 1 < lines.size() ? "\r\r\n" : "\r\r\n\n\n\n\n\n\n\n");
    }
    return out + "NNNN";
}

std::vector<std::vector<std::string>> sections(const std::vector<std::string>& text, const std::string& marking,
                                               size_t head_lines) {
    // A page with part of the heading on it is not a page of text (208.e).
    const size_t capacity = ((head_lines + kPageLines - 1) / kPageLines + kTextPages) * kPageLines - head_lines;
    // A section is also one message on the station's link, 8192 bytes at most
    // (frame.h): full lines end it before the fifth page does, the text cut
    // at a point of 208.e.(1) all the same. The rest is room for the heading.
    constexpr size_t kSectionBytes = 7000;
    size_t bytes = 0;
    for (const std::string& l : text) bytes += l.size() + 3;
    if (text.size() <= capacity && bytes <= kSectionBytes) return {text};
    // The label goes after the marking, and after SVC, on the first line.
    std::string lead = marking;
    std::vector<std::string> body = text;
    if (!marking.empty() && !body.empty() && body[0].compare(0, marking.size(), marking) == 0) {
        std::string rest = body[0].substr(std::min(body[0].size(), marking.size() + 1));
        if (rest == "SVC") {
            lead += " SVC";
            rest.clear();
        }
        if (rest.empty()) body.erase(body.begin());
        else body[0] = rest;
    }
    std::vector<std::vector<std::string>> out;
    const size_t room = capacity - 1;
    for (size_t at = 0; at < body.size();) {
        size_t n = std::min(room, body.size() - at);
        for (size_t k = 0, used = 0; k < n; ++k) {
            used += body[at + k].size() + 3;
            if (used > kSectionBytes && k) {
                n = k;
                break;
            }
        }
        // 208.e.(1): end at the end of a sentence where one is near enough.
        if (at + n < body.size())
            for (size_t k = n; k > room / 2; --k) {
                const std::string& l = body[at + k - 1];
                if (!l.empty() && (l.back() == '.' || l.back() == '?')) {
                    n = k;
                    break;
                }
            }
        out.emplace_back(body.begin() + static_cast<long>(at), body.begin() + static_cast<long>(at + n));
        at += n;
    }
    for (size_t i = 0; i < out.size(); ++i) {
        const std::string label = section_designation(static_cast<int>(i) + 1, static_cast<int>(out.size()));
        out[i].insert(out[i].begin(), lead.empty() ? label : lead + " " + label);
    }
    return out;
}

std::vector<std::string> build_sections(const Message& m, std::string* error, const WriteRules& rules) {
    Parts first;
    if (!parts_of(m, rules, first, error)) return {};
    const Marking* marking = find_marking(m.marking, rules);
    // Off-line text is paged after it is enciphered (codress.cpp).
    const bool paged = rules.pages() && !m.off_line;
    const size_t head_lines = first.head.size() - first.fl5;
    const std::vector<std::vector<std::string>> texts =
        paged ? sections(first.text, marking->text, head_lines)
              : std::vector<std::vector<std::string>>{first.text};
    std::vector<std::string> out;
    for (size_t i = 0; i < texts.size(); ++i) {
        // 208.f: each section its own station serial, the same date-time group
        // and filing time. 208.g: its own group count.
        Message s = m;
        s.station_serial = section_serial(m, i);
        if (i)
            s.channel_serial = i <= m.more_channel_serials.size()
                                   ? m.more_channel_serials[i - 1]
                                   : (m.channel_serial + static_cast<int>(i) - 1) % 999 + 1;
        if (i + 1 < texts.size()) s.correction.clear();
        if (texts.size() > 1 && !m.line10.empty()) {
            size_t groups = 0;
            for (size_t k = 1; k < texts[i].size(); ++k) groups += split_ws(texts[i][k]).size();
            s.line10 = "GR " + std::to_string(groups);
        }
        Parts p;
        if (!parts_of(s, rules, p, error)) return {};
        std::vector<std::string> L = p.head;
        L.insert(L.end(), texts[i].begin(), texts[i].end());
        const size_t end = L.size();
        L.insert(L.end(), p.tail.begin(), p.tail.end());
        // 208.c: page, originator, serial, and the marking of plain text.
        const std::string id = paged && end - p.fl5 > kPageLines
                                   ? s.originator_ri + " " + s.station_serial + " " + marking->text
                                   : std::string();
        out.push_back(joined(L, p.fl5, end, id));
    }
    if (error) error->clear();
    return out;
}

std::string build(const Message& m, std::string* error, const WriteRules& rules) {
    const std::vector<std::string> out = build_sections(m, error, rules);
    if (out.size() > 1 && error)
        *error = "the text needs " + std::to_string(out.size()) + " transmission sections (208.e)";
    return out.size() == 1 ? out[0] : std::string();
}

void received_lines(const std::string& raw, std::vector<std::string>& L, std::vector<size_t>& gap) {
    // gap[i] counts the empty lines of text before L[i]. An empty line of text
    // ends 2CR 1LF like any line; a bare LF of a machine function does not,
    // unless the whole message is sent with LF alone.
    L.clear();
    gap.clear();
    {
        std::string cur;
        const bool crs = raw.find('\r') != std::string::npos;
        bool cr = false;
        size_t empty = 0;
        auto flush = [&] {
            while (!cur.empty() && cur.back() == ' ') cur.pop_back();
            if (!cur.empty()) {
                L.push_back(cur);
                gap.push_back(empty);
                empty = 0;
            } else if (cr || !crs) {
                ++empty;
            }
            cur.clear();
            cr = false;
        };
        for (char c : raw) {
            if (c == '\n') flush();
            else if (c == '\r') cr = true;
            else if (c != '\a') cur += c;
        }
        flush();
    }
}

bool parse(const std::string& raw, Message& m, std::string* error) {
    return parse(raw, m, error, msgform::rules_for(nullptr));
}

bool parse(const std::string& raw, Message& m, std::string* error, const ReadRules& rules) {
    m = Message();
    // Lines, with machine functions removed: CRs, BELs, blank lines (the 8 LFs).
    std::vector<std::string> L;
    std::vector<size_t> gap;
    received_lines(raw, L, gap);
    size_t i = 0;
    auto at = [&](size_t k) -> const std::string& {
        static const std::string empty;
        return k < L.size() ? L[k] : empty;
    };

    // Format line 1.
    std::string fl1 = at(i++);
    std::string ti;
    if (starts_with(fl1, "VZCZC")) {
        m.automatic = true;
        ti = fl1.substr(5);
    } else if (starts_with(fl1, "VV")) {
        m.automatic = false;
        ti = fl1.substr(2);
        size_t s = ti.find_first_not_of(' ');
        ti = s == std::string::npos ? "" : ti.substr(s);
    } else {
        return fail(error, "format line 1: must start VZCZC or VV");
    }
    // A bare VZCZC (no TI letters, see build()): nothing, or spaces, after it.
    const bool bare = m.automatic && (ti.empty() || ti[0] == ' ');
    if (bare && !rules.bare_heading())
        return fail(error, "format line 1: channel letters are needed (202.a)");
    if (!bare) {
        if (ti.size() < 6 || !all_upper(ti.substr(0, 3)) || !all_digits(ti.substr(3, 3)))
            return fail(error, "format line 1: transmission identification must be 3 letters and 3 digits");
        m.channel = ti.substr(0, 3);
        m.channel_serial = std::stoi(ti.substr(3, 3));
    } else {
        m.channel.clear();
        m.channel_serial = 0;
    }
    auto rest = split_ws(bare ? ti : ti.substr(6));
    if (!rest.empty()) {
        if (rest.size() != 1 || rest[0].size() != 2 || rest[0][0] != rest[0][1] || !all_upper(rest[0]))
            return fail(error, "format line 1: security warning must be one letter twice");
    }

    // Format line 2.
    auto t2 = split_ws(at(i++));
    if (t2.empty() || t2[0].size() != 2 || t2[0][0] != t2[0][1] || !prec_name(t2[0][0])[0])
        return fail(error, "format line 2: must start ZZ, OO, PP or RR");
    m.prec = t2[0][0];
    for (size_t k = 1; k < t2.size(); ++k) {
        if (!rules.routing_indicator(t2[k])) return fail(error, "format line 2: '" + t2[k] + "' is not a routing indicator");
        m.routing.push_back(t2[k]);
    }
    if (m.routing.empty()) return fail(error, "format line 2: no routing indicator");

    // Format line 3.
    auto t3 = split_ws(at(i++));
    if (t3.size() != 4 || t3[0] != "DE") return fail(error, "format line 3: must be DE, RI, serial, filing time");
    if (!rules.routing_indicator(t3[1])) return fail(error, "format line 3: bad originating routing indicator");
    m.originator_ri = t3[1];
    const std::string& ft = t3[3];
    const ReadRules::Line3 other = rules.line3(t3[2], ft, m, error);
    if (other == ReadRules::Line3::Refused) return false;
    if (other == ReadRules::Line3::Edition) {
        if (!valid_serial(t3[2])) return fail(error, "format line 3: bad station serial");
        if (ft.size() != 8 || ft[2] != '/' || ft[7] != 'Z' || !all_digits(ft.substr(0, 2)) ||
            !all_digits(ft.substr(3, 4)))
            return fail(error, "format line 3: filing time must be DD/HHMMZ");
        m.mars_fl3 = false;
        m.station_serial = t3[2];
        m.filing_day = std::stoi(ft.substr(0, 2));
        m.filing_hour = std::stoi(ft.substr(3, 2));
        m.filing_minute = std::stoi(ft.substr(5, 2));
    }

    // Page identification (208.c) is no part of the message.
    if (rules.pages())
        for (size_t k = i; k < L.size();) {
            auto w = split_ws(L[k]);
            if (w.size() >= 4 && w[0] == "PAGE" && all_digits(w[1]) && w[2] == m.originator_ri &&
                w[3] == m.station_serial) {
                L.erase(L.begin() + static_cast<long>(k));
                gap.erase(gap.begin() + static_cast<long>(k));
            } else {
                ++k;
            }
        }

    // Format line 4 (optional).
    m.security_line = false;
    if (starts_with(at(i), "ZNR ") || starts_with(at(i), "ZNY ")) {
        auto t4 = split_ws(at(i));
        if (t4.size() < 2 || t4[1].size() != 5 || t4[1] != std::string(5, t4[1][0]))
            return fail(error, "format line 4: classification must be one letter five times");
        m.security_line = true;
        std::string instr;
        for (size_t k = 2; k < t4.size(); ++k) instr += (instr.empty() ? "" : " ") + t4[k];
        m.transmission_instructions = instr;
        ++i;
    }

    // Format line 5.
    auto t5 = split_ws(at(i++));
    if (t5.empty() || t5[0].size() != 1 || t5[0][0] != m.prec)
        return fail(error, "format line 5: must start with the precedence of format line 2");
    if (!parse_dtg(t5, 1, m.dtg, error)) return false;

    // Format lines 6 to 9.
    if (!starts_with(at(i), "FM ")) return fail(error, "format line 6: FM missing");
    m.from = parse_address(at(i++).substr(3), rules);
    if (!starts_with(at(i), "TO ")) return fail(error, "format line 7: TO missing");
    std::vector<Address>* list = &m.to;
    m.to.push_back(parse_address(at(i++).substr(3), rules));
    for (;; ++i) {
        const std::string& l = at(i);
        if (i >= L.size()) return fail(error, "message ends before BT");
        if (l == "BT") break;
        if (starts_with(l, "INFO ")) {
            if (list != &m.to) return fail(error, "format line 8: INFO out of order");
            list = &m.info;
            list->push_back(parse_address(l.substr(5), rules));
        } else if (starts_with(l, "XMT ")) {
            if (list == &m.xmt) return fail(error, "format line 9: XMT twice");
            list = &m.xmt;
            list->push_back(parse_address(l.substr(4), rules));
        } else if (starts_with(l, "GR ") && all_digits(l.substr(3)) && at(i + 1) == "BT") {
            m.line10 = l;
        } else {
            list->push_back(parse_address(l, rules));
        }
    }
    ++i;  // BT, format line 11

    // Format line 12, up to the BT of format line 13.
    std::string text;
    bool first = true;
    for (;; ++i) {
        if (i >= L.size()) return fail(error, "format line 13: closing BT missing");
        const std::string& l = at(i);
        const std::string empty_lines(rules.text_as_written() ? gap[i] : 0, '\n');
        if (l == "BT") {
            text += empty_lines;
            break;
        }
        if (first) {
            // The longest marking that starts the line.
            size_t len = 0;
            m.marking.clear();
            for (const Marking& k : markings()) {
                const std::string w = k.text;
                if (w.size() > len && (l == w || starts_with(l, w + " "))) {
                    len = w.size();
                    m.marking = k.name;
                }
            }
            text = empty_lines + (!len ? l : l.size() > len ? l.substr(len + 1) : "");
            first = false;
        } else {
            text += "\n" + empty_lines + l;
        }
    }
    if (first) return fail(error, "format line 12: no text");
    m.text = text;
    ++i;

    // Format line 15 (optional), then NNNN. The station's rules may pass over
    // one line here; this engine may add a [SIG:...] line after it (station.h).
    if (starts_with(at(i), "C ")) m.correction = at(i++);
    if (rules.closing_line(at(i))) ++i;
    if (starts_with(at(i), "[SIG:")) ++i;  // a station signature (station.h)
    if (at(i) != "NNNN") return fail(error, "format line 16: NNNN missing");
    if (i + 1 != L.size()) return fail(error, "text after NNNN");
    if (error) error->clear();
    return true;
}

}  // namespace acp127
}  // namespace pna
