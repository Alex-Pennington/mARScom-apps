// The built-in message rules: the line rules of the ACP 127 reader, the codress
// key indicator and the repeat request. See rules.h.
#include "rules.h"

#include <cctype>
#include <cstdio>
#include <sstream>

namespace pna {

namespace {

std::vector<std::string> words_of(const std::string& s) {
    std::istringstream in(s);
    std::vector<std::string> w;
    for (std::string x; in >> x;) w.push_back(x);
    return w;
}

bool all_digits(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}

bool starts_with(const std::string& s, const char* p) { return s.compare(0, std::char_traits<char>::length(p), p) == 0; }

bool refuse(std::string* error, const char* why) {
    if (error) *error = why;
    return false;
}

// How a service message names a message: "#0209 062310Z NOV 2019", as the
// SVC template asks.
std::string repeat_ref(const received::Message& m, const std::string& id) {
    static const char* kMon[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
    std::string r = m.serial.empty() ? id : "#" + m.serial;
    if (m.has_dtg && m.dtg.month >= 1 && m.dtg.month <= 12) {
        char b[40];
        std::snprintf(b, sizeof b, " %02d%02d%02d%c %s", m.dtg.day, m.dtg.hour, m.dtg.minute, m.dtg.zone,
                      kMon[m.dtg.month - 1]);
        r += b;
        if (m.dtg.year) r += " " + std::to_string(m.dtg.year);
    }
    return r;
}

}  // namespace

namespace mars {

// MARS stations also put call signs (AAR4MW), tactical calls (KAPPAMAIN),
// collectives (B7Q) and suffixed RIs (UHDJRKW-OP) where ACP 117 routing
// indicators go (traffic samples 02, 23, 26, 33), so this follows the samples:
// 3 to 12 of A-Z, 0-9 and '-', with at least one letter, not starting or
// ending with '-'.
bool Rules::routing_indicator(const std::string& s) const {
    if (s.size() < 3 || s.size() > 12 || s.front() == '-' || s.back() == '-') return false;
    bool letter = false;
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') letter = true;
        else if (!((c >= '0' && c <= '9') || c == '-')) return false;
    }
    return letter;
}

// Runs of spaces go as one and empty lines are left out, as this project has
// sent its plaindress and CODRESS; no MARS source shows either way.
bool Rules::text_as_written() const { return false; }

// No pages and no transmission sections: MSC samples have pages, but this
// project has sent none.
bool Rules::pages() const { return false; }

// "DE RI #0134 0330009": the serial as four digits after '#' and the time
// filed as Julian day, hour and minute.
Rules::Line3 Rules::line3(const std::string& serial, const std::string& filed, acp127::Message& m,
                          std::string* error) const {
    if (serial.size() != 5 || serial[0] != '#' || !all_digits(serial.substr(1))) return Line3::Edition;
    if (filed.size() != 7 || !all_digits(filed)) {
        refuse(error, "format line 3: time filed must be DDDHHMM");
        return Line3::Refused;
    }
    m.mars_fl3 = true;
    m.station_serial = serial.substr(1);
    m.filing_yday = std::stoi(filed.substr(0, 3));
    m.filing_hour = std::stoi(filed.substr(3, 2));
    m.filing_minute = std::stoi(filed.substr(5, 2));
    if (m.filing_yday < 1 || m.filing_yday > 366 || m.filing_hour > 23 || m.filing_minute > 59) {
        refuse(error, "format line 3: time filed out of range");
        return Line3::Refused;
    }
    return Line3::Taken;
}

// FOUO traffic as the 2014 guidance has it, ZNY EEEEE and "UNCLAS FOUO"
// ("ACP-127 Message Procedures - Expanded Training and Guidance", format lines
// 4 and 12), not ACP 127.
const std::vector<acp127::Marking>& Rules::markings() const {
    static const std::vector<acp127::Marking> m = [this] {
        std::vector<acp127::Marking> v = acp127::WriteRules::markings();
        v.insert(v.begin() + 2, {"UNCLAS FOUO", "", "ZNY EEEEE", "UNCLAS FOUO"});
        return v;
    }();
    return m;
}

// The same traffic read back: "UNCLAS FOUO", or "FOUO" alone.
size_t Rules::marking_words(const std::vector<std::string>& words) const {
    auto up = [&](size_t i) {
        std::string s = i < words.size() ? words[i] : std::string();
        for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return s;
    };
    auto svc = [&](size_t n) { return up(n) == "SVC" ? n + 1 : n; };
    if (up(0) == "UNCLAS" && up(1) == "FOUO") return svc(2);
    if (up(0).substr(0, up(0).find("//")) == "FOUO") return svc(1);
    return acp127::WriteRules::marking_words(words);
}

// The five spaces of 138.a go out only ahead of a prosign, as this project has
// sent UNCLAS EFTO and UNCLAS FOUO; no MARS source shows either way.
std::string Rules::line1_end(const std::string& prosign) const { return prosign.empty() ? "" : "     " + prosign; }

// A routing indicator goes in format line 2 as often as the operator wrote it:
// no MARS source shows either way.
bool Rules::repeats_routing() const { return true; }

// FM and TO go as the operator wrote them, call signs beside plain language: no
// MARS source shows either way.
bool Rules::mixes_designators() const { return true; }

// MARS stations send a bare VZCZC, with no transmission identification.
bool Rules::bare_heading() const { return true; }

// MARS practice (samples 10, 19, 25): DE RI #nnnn DDDHHMM, the station serial
// as four digits and the time filed as a Julian day.
Rules::Line3 Rules::write_line3(const acp127::Message& m, std::string& line, std::string* error) const {
    if (!m.mars_fl3) return Line3::Edition;
    if (m.station_serial.empty() || m.station_serial.size() > 4 || !all_digits(m.station_serial)) {
        refuse(error, "format line 3: station serial must be 1 to 4 digits");
        return Line3::Refused;
    }
    if (m.filing_yday < 1 || m.filing_yday > 366) {
        refuse(error, "format line 3: Julian day must be 1 to 366");
        return Line3::Refused;
    }
    char b[32];
    std::snprintf(b, sizeof b, "#%04d %03d%02d%02d", std::stoi(m.station_serial), m.filing_yday, m.filing_hour,
                  m.filing_minute);
    line = "DE " + m.originator_ri + " " + b;
    return Line3::Taken;
}

// MARS form unless the request asks for the edition's.
bool Rules::service_line3(const std::string& asked) const { return asked != "edition"; }

// MARS stations put the ACP 127 format line 1 before an ACP 126 call (samples
// 43 to 45), with channel letters or bare.
bool Rules::line1(const acp126::Message& m, std::string& line, std::string* error) const {
    if (m.channel.empty()) {
        line = "VZCZC";
        return true;
    }
    if (m.channel.size() != 3) return refuse(error, "format line 1: channel must be 3 letters");
    for (char c : m.channel)
        if (c < 'A' || c > 'Z') return refuse(error, "format line 1: channel must be 3 letters");
    if (m.channel_serial < 1 || m.channel_serial > 999)
        return refuse(error, "format line 1: channel serial must be 1 to 999");
    char b[64];
    std::snprintf(b, sizeof b, "VZCZC%s%03d", m.channel.c_str(), m.channel_serial);
    line = b;
    return true;
}

// MARS stations send nothing before VZCZC and no time group (samples 43, 44).
bool Rules::opens_transmission() const { return false; }

// One NR for every called station: no MARS source shows either way.
bool Rules::one_serial_for_all_calls() const { return true; }

// A net roster goes without UNCLAS (sample 44), and an address carries both
// the routing indicator and the name (sample 43).
bool Rules::may_omit_marking() const { return true; }
bool Rules::joins_address() const { return true; }

// MSC stations (and this engine) put a [DIGEST:...] line before NNNN: an error
// check over the text, not part of ACP 127.
bool Rules::closing_line(const std::string& line) const { return starts_with(line, "[DIGEST:"); }

// MARS codress puts its key indicator after the date-time group of format
// line 5 (batch 2 samples 02 and 03), five characters ("QXR01"), and a "GR n"
// line follows.
std::string Rules::key_indicator(const std::vector<std::string>& lines, size_t at, size_t dtg_words) const {
    if (at + 1 >= lines.size()) return "";
    const std::vector<std::string> line5 = words_of(lines[at]), next = words_of(lines[at + 1]);
    if (line5.size() != dtg_words + 1 || next.size() != 2 || next[0] != "GR") return "";
    const std::string& k = line5[dtg_words];
    if (k.size() != 5 || !all_digits(k.substr(3))) return "";
    for (size_t i = 0; i < 3; ++i)
        if (k[i] < 'A' || k[i] > 'Z') return "";
    return k;
}

// MARS codress carries no indicator in the text.
bool Rules::indicator_in_text() const { return false; }

// MARS chat lines end in the time and K (samples of batch 2).
bool Rules::chat_needs_time() const { return true; }

// The key indicator goes after the date-time group, as MARS codress has it.
std::string Rules::codress_line5(const std::string& dtg, const std::string& indicator) const {
    return dtg + " " + indicator;
}

bool Rules::repeat_request(const received::Message& m, const std::string& id, msgform::RepeatRequest& out) const {
    out.form = "SVC";
    out.refs = repeat_ref(m, id);
    out.text = "REQUEST REPEAT, DIGEST FAILED";
    return true;
}

}  // namespace mars

namespace msgform {

const std::vector<Module>& built_in_modules() {
    static const mars::Rules mars_rules;
    static const mars::AmateurRules amateur_rules;
    // The names under which tables without messages.module were shipped.
    static const std::vector<Module> modules = {
        {&mars_rules, {"mars", "shares", "cfars", "afmars", "amars", "ars"}},
        {&amateur_rules, {"amateur"}},
    };
    return modules;
}

}  // namespace msgform
}  // namespace pna
