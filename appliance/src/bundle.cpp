// Startup bundles. See bundle.h and docs/crypto.md.
#include "bundle.h"
#include "forms.h"
#include "parts.h"

#include "compose.h"
#include "crypto.h"
#include "keys.h"
#include "sha256.h"

#include <algorithm>
#include <cstring>
#include <cerrno>
#include <fcntl.h>
#include <sstream>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace pna {
namespace bundle {

namespace {

const char* kHead = "PNA STARTUP BUNDLE 1";
const char* kEnd = "END BUNDLE";
const char* kFreqHead = "PNA SEALED PLAN 1";
constexpr size_t kLine = 69;  // ACP 127's line

bool fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string upper(std::string s) {
    for (auto& c : s)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
}

std::string simplified(const std::string& s) {
    std::string o;
    bool gap = false;
    for (char c : s) {
        if (space(c)) {
            gap = !o.empty();
        } else {
            if (gap) o += ' ';
            gap = false;
            o += c;
        }
    }
    return o;
}

std::vector<std::string> lines_of(const std::string& t) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : t) {
        if (c == '\n') {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

bool starts(const std::string& s, const char* p) { return s.compare(0, std::strlen(p), p) == 0; }

// "KEY rest" -> rest, when the line's first word is key.
bool field(const std::string& l, const char* key, std::string& rest) {
    size_t n = std::strlen(key);
    if (l.compare(0, n, key) != 0) return false;
    if (l.size() == n) {
        rest.clear();
        return true;
    }
    if (l[n] != ' ') return false;
    rest = l.substr(n + 1);
    return true;
}

// Free text cut into lines of KEY + up to kLine, at spaces.
void text_lines(std::vector<std::string>& out, const std::string& key, const std::string& text) {
    size_t room = kLine - key.size() - 1;
    std::string cur, word;
    auto flush = [&] {
        if (!cur.empty()) out.push_back(key + " " + cur);
        cur.clear();
    };
    std::string t = text + " ";
    for (char c : t) {
        if (c != ' ') {
            word += c;
            continue;
        }
        if (word.empty()) continue;
        if (word.size() > room) word.resize(room);
        if (!cur.empty() && cur.size() + 1 + word.size() > room) flush();
        cur += (cur.empty() ? "" : " ") + word;
        word.clear();
    }
    flush();
}

std::string tag_of(const std::vector<std::string>& lines) {
    std::string t;
    for (auto& l : lines) t += l + "\n";
    return upper(sha256_hex(t).substr(0, 8));
}

std::string signed_text(const std::vector<std::string>& body) {
    std::string t = "PNA BUNDLE 1|";
    for (auto& l : body) t += l + "\n";
    return t;
}

// '@' is an ALE wildcard but not a radio character: it travels as '/'.
std::string ale_out(std::string s) {
    std::replace(s.begin(), s.end(), '@', '/');
    return s;
}
std::string ale_in(std::string s) {
    std::replace(s.begin(), s.end(), '/', '@');
    return s;
}

std::string yn(bool b) { return b ? "Y" : "N"; }

std::string hhmm(int minutes) {
    char b[24];
    std::snprintf(b, sizeof b, "%02d%02d", minutes / 60 % 100, minutes % 60);
    return b;
}

bool same_entry(const BookEntry& a, const BookEntry& b) {
    return a.name == b.name && a.kind == b.kind && a.call == b.call && a.ri == b.ri && a.ale == b.ale &&
           a.members == b.members && a.note == b.note;
}

}  // namespace

std::string radio_text(const std::string& s) {
    std::string o;
    for (char c : upper(s)) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '?' ||
                  c == ':' || c == '(' || c == ')' || c == '.' || c == ',' || c == '/';
        o += ok ? c : ' ';
    }
    return simplified(o);
}

Bundle collect(Ops& ops, const std::vector<std::pair<std::string, std::string>>& links, const std::string& label,
               std::vector<std::string>* changed, const std::string& service) {
    auto note = [&](const std::string& s) {
        if (changed) changed->push_back(s);
    };
    // A name must come through the radio unchanged, or the entry is left out.
    auto name_ok = [&](const std::string& what, const std::string& n) {
        if (radio_text(n) == simplified(upper(n)) && n.size() + 9 <= kLine) return true;
        note(what + " " + n + " left out: its name has a character the radio can't send, or is too long");
        return false;
    };
    // Free text is made radio-safe.
    auto prose = [&](const std::string& what, const std::string& s) {
        std::string r = radio_text(s);
        if (r != simplified(upper(s))) note(what + ": text changed to the radio's characters");
        return r;
    };
    Bundle b;
    b.label = radio_text(label);
    for (auto& e : ops.book_list()) {
        if (e.world != service) continue;  // a bundle is one service's: never another's entries
        if (!name_ok("book entry", e.name)) continue;
        BookEntry o = e;
        o.ale = ale_out(e.ale);
        bool bad = false;
        for (auto* f : {&o.call, &o.ri, &o.ale})
            if (radio_text(*f) != *f) bad = true;
        for (auto& m : o.members)
            if (radio_text(m) != m) bad = true;
        if (bad) {
            note("book entry " + e.name + " left out: a call, RI, ALE address or member has a character the radio can't send");
            continue;
        }
        o.note = prose("book entry " + e.name + " note", e.note);
        b.book.push_back(o);
    }
    for (auto& c : ops.channels().list()) {
        // A bundle is one service's: another service's channel never goes in it.
        if (c.world != service) continue;
        if (!name_ok("channel", c.name)) continue;
        Channel o;
        o.name = c.name;
        o.use = prose("channel " + c.name + " use", c.use);
        // Labels only: no frequency and no mode go in (the station controller's).
        b.channels.push_back(o);
    }
    for (auto& s : ops.sched_list()) {
        if (!name_ok("schedule", s.name)) continue;
        NetSchedule o = s;
        o.note = prose("schedule " + s.name + " note", s.note);
        o.last_start = 0;
        o.last_net.clear();
        bool bad = radio_text(o.ncs) != o.ncs || radio_text(o.channel) != o.channel;
        for (auto& r : o.roster) bad = bad || radio_text(r) != r || r.size() + 7 > kLine;
        if (bad) {
            note("schedule " + s.name + " left out: its net control, channel or roster has a character the radio can't send");
            continue;
        }
        b.schedules.push_back(o);
    }
    for (auto& l : links) {
        std::string st = radio_text(l.first);
        if (st != l.first || (l.second != "plain" && l.second != "pna1")) continue;
        b.links.push_back(l);
    }
    return b;
}

std::string format(const Bundle& b, const station::Identity& signer, const station::Card* to) {
    station::Card card = station::card_of(signer);
    std::string for_station = to ? to->station : b.for_station;
    std::string sealed;
    if (to && !b.freqs.empty()) {
        std::string plain = b.plan_service + "\n";
        for (auto& f : b.freqs) plain += f.first + " " + std::to_string(f.second) + "\n";
        std::string err;
        if (!station::seal_block(kFreqHead, {}, plain, signer, *to, sealed, &err)) sealed.clear();
        crypto::wipe(plain);
        if (sealed.empty()) return {};
    }
    std::vector<std::string> L = {kHead};
    if (!b.label.empty()) L.push_back("LABEL " + b.label.substr(0, kLine - 6));
    L.push_back("BY " + signer.station);
    L.push_back("MADE " + keys::time_text(b.made));
    L.push_back("SIGNER " + signer.station + " " + station::fingerprint(card));
    if (!for_station.empty()) L.push_back("FOR " + for_station);
    std::vector<std::string> steps = {"STEP 1 CHECK THE SIGNER FINGERPRINT ABOVE BY VOICE OR IN PERSON.",
                                      "STEP 2 LOAD THIS BUNDLE ON YOUR APPLIANCE (BUNDLE LOAD).",
                                      "STEP 3 LOADING IT CHANGES NO CARD, KEY OR KEYMASTER."};
    if (!sealed.empty()) {
        steps.push_back("STEP 4 THE FREQUENCIES ARE SEALED BELOW TO " + for_station + ".");
        steps.push_back("STEP 5 THEY OPEN ONLY ON THE BOX OF " + for_station + ".");
    } else if (!for_station.empty() && !to) {
        steps.push_back("STEP 4 NO FREQUENCIES: SEND YOUR CARD TO " + signer.station + " (CARD SEND) AND");
        steps.push_back("STEP 5 CHECK IT BY VOICE, FOR A BUNDLE WITH THEM SEALED TO YOU.");
    } else {
        steps.push_back("STEP 4 CHANNELS ARE NAMED BY DESIGNATOR ONLY. LOAD YOUR");
        steps.push_back("STEP 5 FREQUENCY CARD FOR ANY CHANNEL YOUR BOX DOES NOT HOLD.");
    }
    for (auto& s : steps) L.push_back(radio_text(s).substr(0, kLine));
    for (auto& e : b.book) {
        L.push_back("BOOK " + e.name);
        L.push_back(std::string("KIND ") + (e.kind == "collective" ? "COLLECTIVE" : "STATION"));
        if (!e.call.empty() && e.call != e.name) L.push_back("CALL " + e.call);
        if (!e.ri.empty()) L.push_back("RI " + e.ri);
        if (!e.ale.empty()) L.push_back("ALE " + e.ale);
        for (auto& m : e.members) L.push_back("MEMBER " + m);
        if (!e.note.empty()) text_lines(L, "NOTE", e.note);
    }
    for (auto& c : b.channels) {
        L.push_back("CHANNEL " + c.name);
        if (!c.use.empty()) text_lines(L, "USE", c.use);
    }
    for (auto& s : b.schedules) {
        L.push_back("SCHEDULE " + s.name);
        L.push_back("DAYS " + s.days);
        L.push_back("START " + hhmm(s.start));
        L.push_back("MINUTES " + std::to_string(s.minutes));
        if (!s.channel.empty()) L.push_back("CHAN " + s.channel);
        if (!s.ncs.empty()) L.push_back("NCS " + s.ncs);
        L.push_back("EXERCISE " + yn(s.exercise));
        L.push_back("AUTO " + yn(s.auto_open));
        for (auto& r : s.roster) L.push_back("ROSTER " + r);
        if (!s.note.empty()) text_lines(L, "NOTE", s.note);
    }
    for (auto& l : b.links) L.push_back("LINK " + l.first + " " + upper(l.second));
    for (auto& [id, text] : b.forms) {
        // _ can't go in plaindress: the id travels with - (form ids hold no -).
        std::string sent = id;
        std::replace(sent.begin(), sent.end(), '_', '-');
        L.push_back("FORM " + sent);
        for (auto& d : forms::pack(text)) L.push_back("FORMDATA " + d);
    }
    for (auto& l : lines_of(sealed))
        if (!simplified(l).empty()) L.push_back(simplified(l));
    for (auto& l : lines_of(station::format_card(signer)))
        if (!simplified(l).empty()) L.push_back(simplified(l));
    std::string sig = upper(crypto::to_hex(crypto::ed25519_sign(signer.sign_priv, signed_text(L))));
    std::string out;
    for (auto& l : L) out += l + "\n";
    out += "SIG " + sig.substr(0, 64) + "\nSIG " + sig.substr(64) + "\n" + kEnd + "\n";
    return out;
}

bool parse(const std::string& text, Bundle& out, std::string* error) {
    out = Bundle{};
    std::vector<std::string> L;
    bool in = false, ended = false;
    for (auto& raw : lines_of(upper(text))) {
        std::string l = simplified(raw);
        if (!in) {
            if (l == kHead) {
                in = true;
                L.push_back(l);
            }
            continue;
        }
        if (l.empty()) continue;
        if (l == kEnd) {
            ended = true;
            break;
        }
        L.push_back(l);
    }
    if (!in) return fail(error, std::string("no startup bundle in the text (it starts ") + kHead + ")");
    if (!ended || L.size() < 6 || !starts(L[L.size() - 1], "SIG ") || !starts(L[L.size() - 2], "SIG "))
        return fail(error, "the bundle is cut off or damaged");
    std::string sig;
    if (!crypto::from_hex(L[L.size() - 2].substr(4) + L[L.size() - 1].substr(4), sig) || sig.size() != 64)
        return fail(error, "the bundle's signature is damaged");
    std::vector<std::string> body(L.begin(), L.end() - 2);
    std::vector<std::string> all = L;
    all.push_back(kEnd);
    out.tag = tag_of(all);

    // The signer's card: the block at the end of the body.
    size_t card_at = body.size();
    for (size_t i = 0; i < body.size(); ++i)
        if (body[i] == "PNA STATION CARD 1") card_at = i;
    if (card_at == body.size()) return fail(error, "the bundle carries no signer's card");
    std::string ct;
    for (size_t i = card_at; i < body.size(); ++i) ct += body[i] + "\n";
    station::Card card;
    if (!station::parse_card(ct, card, error)) return false;
    out.signer_card = station::card_text(ct);
    out.signer_fp = station::fingerprint(card);

    enum { NONE, BOOK, CHAN, SCHED, FORMREC } cur = NONE;
    std::vector<std::vector<std::string>> form_data;
    std::string v;
    for (size_t i = 1; i < card_at; ++i) {
        const std::string& l = body[i];
        if (l == kFreqHead) {
            if (!out.sealed_freqs.empty()) return fail(error, "the bundle carries two sealed frequency blocks");
            size_t j = i;
            for (; j < card_at; ++j) {
                out.sealed_freqs += body[j] + "\n";
                if (body[j] == "END") break;
            }
            if (j == card_at) return fail(error, "the bundle's sealed frequencies are cut off");
            i = j;
            cur = NONE;
            continue;
        }
        if (field(l, "BOOK", v)) {
            BookEntry e;
            e.name = v;
            out.book.push_back(e);
            cur = BOOK;
        } else if (field(l, "CHANNEL", v)) {
            Channel c;
            c.name = v;
            out.channels.push_back(c);
            cur = CHAN;
        } else if (field(l, "SCHEDULE", v)) {
            NetSchedule s;
            s.name = v;
            s.minutes = 60;
            out.schedules.push_back(s);
            cur = SCHED;
        } else if (field(l, "FORM", v)) {
            std::replace(v.begin(), v.end(), '-', '_');
            out.forms.push_back({v, ""});
            form_data.emplace_back();
            cur = FORMREC;
        } else if (cur == FORMREC && field(l, "FORMDATA", v)) {
            form_data.back().push_back(v);
        } else if (field(l, "LINK", v)) {
            size_t sp = v.find(' ');
            if (sp != std::string::npos) {
                std::string f = v.substr(sp + 1);
                for (auto& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                out.links.emplace_back(v.substr(0, sp), f);
            }
            cur = NONE;
        } else if (cur == NONE) {
            if (field(l, "LABEL", v)) out.label = v;
            else if (field(l, "BY", v)) out.by = v;
            else if (field(l, "MADE", v)) keys::parse_time(v, out.made);
            else if (field(l, "FOR", v)) out.for_station = v;
            else if (field(l, "SIGNER", v)) {
                if (v.compare(0, out.by.size() + 1, out.by + " ") != 0 || v.substr(out.by.size() + 1) != out.signer_fp)
                    return fail(error, "the bundle's SIGNER line doesn't match the card inside it");
            }
        } else if (cur == BOOK) {
            BookEntry& e = out.book.back();
            if (field(l, "KIND", v)) e.kind = v == "COLLECTIVE" ? "collective" : "station";
            else if (field(l, "CALL", v)) e.call = v;
            else if (field(l, "RI", v)) e.ri = v;
            else if (field(l, "ALE", v)) e.ale = ale_in(v);
            else if (field(l, "MEMBER", v)) e.members.push_back(v);
            else if (field(l, "NOTE", v)) e.note += (e.note.empty() ? "" : " ") + v;
        } else if (cur == CHAN) {
            Channel& c = out.channels.back();
            if (field(l, "MODE", v)) {
                // An older bundle's mode: the station controller's, left unread.
            } else if (field(l, "USE", v)) c.use += (c.use.empty() ? "" : " ") + v;
        } else if (cur == SCHED) {
            NetSchedule& s = out.schedules.back();
            if (field(l, "DAYS", v)) s.days = v;
            else if (field(l, "START", v)) parse_hhmm(v, &s.start);
            else if (field(l, "MINUTES", v)) s.minutes = std::atoi(v.c_str());
            else if (field(l, "CHAN", v)) s.channel = v;
            else if (field(l, "NCS", v)) s.ncs = v;
            else if (field(l, "EXERCISE", v)) s.exercise = v == "Y";
            else if (field(l, "AUTO", v)) s.auto_open = v == "Y";
            else if (field(l, "ROSTER", v)) s.roster.push_back(v);
            else if (field(l, "NOTE", v)) s.note += (s.note.empty() ? "" : " ") + v;
        }
    }
    for (size_t i = 0; i < out.forms.size(); ++i)
        if (!forms::unpack(form_data[i], out.forms[i].second))
            return fail(error, "form " + out.forms[i].first + " in the bundle is damaged");
    for (auto& e : out.book)
        if (e.kind == "station" && e.call.empty()) e.call = e.name;
    if (out.by.empty() || out.made == 0 || card.station != out.by)
        return fail(error, "the bundle's heading is damaged, or its card isn't the signer's");
    bool signer_line = false;
    for (size_t i = 1; i < card_at; ++i) signer_line = signer_line || starts(body[i], "SIGNER ");
    if (!signer_line) return fail(error, "the bundle has no SIGNER line");
    if (!crypto::ed25519_verify(card.sign_pub, signed_text(body), sig))
        return fail(error, "the bundle's signature does not check against " + out.by +
                               "'s card in it: it was changed or damaged");
    if (!out.sealed_freqs.empty()) {
        std::string to, from, w;
        for (auto& l : lines_of(out.sealed_freqs)) {
            if (field(l, "TO", w) && to.empty()) to = w;
            else if (field(l, "FROM", w) && from.empty()) from = w;
        }
        if (to != out.for_station || from != out.by)
            return fail(error, "the bundle's sealed frequencies aren't for its FOR station, or not from its signer");
    }
    return true;
}

namespace {
struct File {
    int fd;
    explicit File(int n) : fd(n) {}
    File(const File&) = delete;
    ~File() { if (fd >= 0) close(fd); }
    bool owned(bool directory) const {
        struct stat st{};
        return fd >= 0 && fstat(fd, &st) == 0 && st.st_uid == geteuid() &&
               (st.st_mode & 0777) == (directory ? 0700 : 0600) &&
               (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode) && st.st_nlink == 1);
    }
};

bool token(const std::string& s) {
    return !s.empty() && s.size() <= 64 &&
           s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
}

bool read_private(int dir, const std::string& name, std::string& data) {
    File f(openat(dir, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!f.owned(false)) return false;
    char buf[1024];
    while (data.size() <= 16384) {
        auto n = read(f.fd, buf, sizeof buf);
        if (n <= 0) return n == 0 && !data.empty() && data.size() <= 16384;
        data.append(buf, n);
    }
    return false;
}

bool parse_plan(Bundle& b, const std::string& plain) {
    std::istringstream lines(plain);
    std::string row;
    std::set<std::string> seen;
    while (std::getline(lines, row)) {
        std::istringstream fields(row);
        std::string label, number, extra;
        if (!(fields >> label >> number) || fields >> extra || !token(label) ||
            !seen.insert(label).second || number.size() > 8 ||
            number.find_first_not_of("0123456789") != std::string::npos ||
            std::none_of(b.channels.begin(), b.channels.end(), [&](const Channel& c) { return c.name == label; }))
            return false;
        auto hz = std::stoll(number);
        if (hz < 100000 || hz > 60000000) return false;
        b.freqs.emplace_back(label, hz);
    }
    return !seen.empty();
}
}  // namespace

bool read_plan(Bundle& b, const std::string& db, const std::string& service) {
    if (!token(service) || !token(b.for_station)) return false;
    b.plan_service = service;
    File dir(open((db + ".plans").c_str(), O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC));
    std::string input;
    bool ok = dir.owned(true) && read_private(dir.fd, service + "." + b.for_station + ".source", input) &&
              parse_plan(b, input);
    crypto::wipe(input);
    return ok;
}

bool install_plan(Bundle& b, const station::Identity& me, const std::string& db,
                  const std::string& service, FreqApplied& result) {
    if (!token(service) || !token(me.station) || me.station != b.for_station) return false;
    station::Card signer;
    if (!station::parse_card(b.signer_card, signer, nullptr)) return false;
    std::string plain, from;
    if (!station::open_block(kFreqHead, b.sealed_freqs, me,
                             [&](const std::string& c) -> std::optional<station::Card> {
                                 if (c == signer.station) return signer;
                                 return std::nullopt;
                             }, plain, from, "sealed frequency block", nullptr))
        return false;
    const auto prefix = service + "\n";
    bool ok = plain.compare(0, prefix.size(), prefix) == 0 && parse_plan(b, plain.substr(prefix.size()));
    crypto::wipe(plain);
    if (!ok) return false;
    const auto path = db + ".plans";
    if (mkdir(path.c_str(), 0700) && errno != EEXIST) return false;
    File dir(open(path.c_str(), O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC));
    if (!dir.owned(true)) return false;
    std::string name = service + "." + me.station + ".plan", temp = name + ".new";
    std::string plan = "record", existing;
    for (auto& f : b.freqs) {
        plan += " " + std::to_string(f.second) + ":" + f.first;
        f.second = 0;
    }
    plan += "\n";
    if (plan.size() > 16384) return false;
    if (read_private(dir.fd, name, existing)) {
        if (existing != plan) return false;
        result.same = b.freqs.size();
        return true;
    }
    File f(openat(dir.fd, temp.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600));
    if (f.fd < 0) return false;
    ok = write(f.fd, plan.data(), plan.size()) == static_cast<ssize_t>(plan.size()) &&
         fsync(f.fd) == 0 && linkat(dir.fd, temp.c_str(), dir.fd, name.c_str(), 0) == 0;
    if (unlinkat(dir.fd, temp.c_str(), 0) || !ok || fsync(dir.fd)) return false;
    result.added = b.freqs.size();
    return true;
}

std::vector<std::string> split(const std::string& bundle_text, size_t max_body) {
    std::vector<std::string> L;
    bool in = false;
    for (auto& raw : lines_of(upper(bundle_text))) {
        std::string l = simplified(raw);
        if (!in && l != kHead) continue;
        in = true;
        if (l.empty()) continue;
        L.push_back(l);
        if (l == kEnd) break;
    }
    std::string text;
    for (auto& l : L) text += l + "\n";
    return parts::split("BUNDLE", tag_of(L), text, max_body);
}

bool part_head(const std::string& text, std::string& tag, int& n, int& of) {
    parts::Head h;
    if (!parts::head(text, h) || h.kind != "BUNDLE") return false;
    tag = h.tag;
    n = h.n;
    of = h.of;
    return true;
}

std::string part_body(const std::string& text) { return parts::body(text); }

Applied apply(const Bundle& b, Ops& ops, const std::string& source, const std::string& service) {
    Applied a;
    // The book and the schedules are in the database: one transaction, so a
    // database error stores none of them. An entry that fails a check is
    // reported and skipped. The channel plan is a file of its own: it is
    // written after the commit.
    ops.atomic([&] {
        for (auto e : b.book) {
            auto old = ops.book_get(e.name);
            e.source = source;
            // A bundle's entries are of its service; one this station keeps for
            // another service is left as it is.
            if (old && old->world != service) {
                a.problems.push_back("book entry " + e.name + ": kept, it is of the " + old->world + " service");
                continue;
            }
            e.world = service;
            std::string err;
            if (old && same_entry(*old, e)) {
                ++a.book_same;
                continue;
            }
            if (!ops.book_put(e, &err)) {
                a.problems.push_back("book entry " + e.name + ": " + err);
                continue;
            }
            ++(old ? a.book_replaced : a.book_added);
        }
        for (auto s : b.schedules) {
            auto have = ops.sched_get(s.name);
            if (have) {
                if (have->days == s.days && have->start == s.start && have->minutes == s.minutes &&
                    have->roster == s.roster && have->exercise == s.exercise && have->ncs == s.ncs &&
                    have->note == s.note && have->auto_open == s.auto_open && have->channel == s.channel) {
                    ++a.schedules_same;
                    continue;
                }
                // The sitting this box last opened stays, so a reload doesn't open it twice.
                s.last_start = have->last_start;
                s.last_net = have->last_net;
            }
            std::string err;
            if (!ops.sched_put(s, &err)) {
                a.problems.push_back("schedule " + s.name + ": " + err);
                continue;
            }
            ++(have ? a.schedules_replaced : a.schedules_added);
        }
    });
    for (auto& c : b.channels) {
        auto have = ops.channels().get(c.name);
        Channel n;
        if (!have) {
            // A channel this box does not hold: added by its label entry, in the bundle's service.
            n.name = c.name;
            n.world = service;
            n.use = c.use;
            n.source = source;
        } else {
            if (have->world != service) continue;  // kept for another service: this bundle leaves it
            n = *have;
            if (!c.use.empty()) n.use = c.use;
            if (n.use == have->use) continue;
        }
        std::string err;
        if (ops.channels().put(n, &err)) ++a.channels_updated;
        else a.problems.push_back("channel " + c.name + ": " + err);
    }
    return a;
}

}  // namespace bundle
}  // namespace pna
