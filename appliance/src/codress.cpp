// ACP 127 codress. See codress.h and docs/crypto.md.
#include "codress.h"

#include "cipher_slot.h"
#include "crypto.h"
#include "digest.h"
#include "msg_form.h"

#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>

#include <cstdint>
#include <memory>
#include <vector>

namespace pna {
namespace codress {

namespace {

constexpr size_t kGroupBytes = 5;

bool fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

struct Lines {
    std::vector<std::string> v;
    std::string eol;
};

Lines split(const std::string& t) {
    Lines L;
    L.eol = t.find("\r\r\n") != std::string::npos ? "\r\r\n" : t.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::string cur;
    for (char c : t) {
        if (c == '\n') {
            while (!cur.empty() && cur.back() == '\r') cur.pop_back();
            L.v.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    while (!cur.empty() && cur.back() == '\r') cur.pop_back();
    L.v.push_back(cur);
    return L;
}

std::vector<std::string> words(const std::string& s) {
    std::vector<std::string> w;
    std::string cur;
    for (char c : s) {
        if (c == ' ' || c == '\t') {
            if (!cur.empty()) w.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) w.push_back(cur);
    return w;
}

bool digits(const std::string& s, size_t n) {
    if (s.size() != n) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}

bool letters(const std::string& s, size_t n) {
    if (s.size() != n) return false;
    for (char c : s)
        if (c < 'A' || c > 'Z') return false;
    return true;
}

// Format line 5 words: prec, DDHHMMz, MON, optional YYYY. Returns the count
// of DTG words (3 or 4), or 0 if the line is not one.
size_t dtg_words(const std::vector<std::string>& w) {
    if (w.size() < 3) return 0;
    if (w[0].size() != 1 || std::string("ZOPRWY").find(w[0][0]) == std::string::npos) return 0;
    if (w[1].size() != 7 || !digits(w[1].substr(0, 6), 6) || w[1][6] < 'A' || w[1][6] > 'Z') return 0;
    if (!letters(w[2], 3)) return 0;
    return w.size() >= 4 && digits(w[3], 4) ? 4 : 3;
}

bool is_indicator(const std::string& s) { return s.size() == 5 && letters(s.substr(0, 3), 3) && digits(s.substr(3), 2); }

std::string join(const std::vector<std::string>& w, size_t from, size_t to) {
    std::string o;
    for (size_t i = from; i < to; ++i) o += (i > from ? " " : "") + w[i];
    return o;
}

bool is_bt(const std::string& l) {
    auto w = words(l);
    return !w.empty() && w[0] == "BT";
}

// Where format line 5 is: the first line after the header that reads as a
// date-time group. Format lines 1-4 never do.
size_t find_fl5(const Lines& L) {
    for (size_t i = 0; i < L.v.size(); ++i) {
        if (is_bt(L.v[i]) || L.v[i] == "NNNN") break;
        if (dtg_words(words(L.v[i]))) return i;
    }
    return std::string::npos;
}

const char* kDigits36 = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

std::string group_of(const unsigned char* b) {
    uint64_t v = 0;
    for (size_t i = 0; i < kGroupBytes; ++i) v = (v << 8) | b[i];
    std::string g(kGroupChars, 'A');
    for (int i = kGroupChars - 1; i >= 0; --i) {
        g[static_cast<size_t>(i)] = kDigits36[v % 36];
        v /= 36;
    }
    return g;
}

bool bytes_of(const std::string& g, std::string& out) {
    if (g.size() != static_cast<size_t>(kGroupChars)) return false;
    uint64_t v = 0;
    for (char c : g) {
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= '0' && c <= '9' ? c - '0' + 26 : -1;
        if (d < 0) return false;
        v = v * 36 + static_cast<uint64_t>(d);
    }
    if (v >> 40) return false;
    for (int i = static_cast<int>(kGroupBytes) - 1; i >= 0; --i) out += static_cast<char>((v >> (8 * i)) & 0xff);
    return true;
}

}  // namespace

std::vector<std::string> to_groups(const std::string& bytes) {
    std::vector<std::string> g;
    for (size_t i = 0; i + kGroupBytes <= bytes.size(); i += kGroupBytes)
        g.push_back(group_of(reinterpret_cast<const unsigned char*>(bytes.data()) + i));
    return g;
}

bool from_groups(const std::vector<std::string>& groups, std::string& bytes, std::string* error) {
    bytes.clear();
    for (size_t i = 0; i < groups.size(); ++i)
        if (!bytes_of(groups[i], bytes)) {
            crypto::wipe(bytes);
            return fail(error, "group " + std::to_string(i + 1) + " is garbled (" + groups[i] + ")");
        }
    return true;
}

std::string indicator_of(const std::string& text, const Service* service) {
    Lines L = split(text);
    size_t i = find_fl5(L);
    if (i == std::string::npos) return "";
    return msgform::rules_for(service).key_indicator(L.v, i, dtg_words(words(L.v[i])));
}

namespace {

// A plaindress message in the parts codress needs: its heading (format lines 1
// to 4), the date-time group, and the lines after format line 5 to NNNN.
struct Plain {
    Lines L;
    size_t i5 = 0;
    std::string dtg;
    std::vector<std::string> lines;
};

bool plain_of(const std::string& plaindress, Plain& p, std::string* error) {
    p.L = split(plaindress);
    const Lines& L = p.L;
    const size_t i5 = p.i5 = find_fl5(L);
    if (i5 == std::string::npos) return fail(error, "no date-time group line in the message");
    auto w5 = words(L.v[i5]);
    size_t n5 = dtg_words(w5);
    if (w5.size() != n5) return fail(error, "the date-time group line already carries a key indicator");
    p.dtg = join(w5, 0, n5);
    // The text after format line 5, up to NNNN, without the blank lines before NNNN.
    size_t end = L.v.size();
    while (end > i5 + 1 && L.v[end - 1] != "NNNN") --end;
    if (end <= i5 + 1) return fail(error, "NNNN missing");
    size_t last = end - 1;
    while (last > i5 + 1 && L.v[last - 1].find_first_not_of(' ') == std::string::npos) --last;
    p.lines.assign(L.v.begin() + static_cast<long>(i5) + 1, L.v.begin() + static_cast<long>(last));
    return true;
}

std::string ending(const std::string& eol) { return (eol == "\r\r\n" ? std::string("\r\r\n\n\n\n\n\n\n\n") : eol) + "NNNN"; }

std::string joined_text(const std::vector<std::string>& lines) {
    std::string s;
    for (size_t i = 0; i < lines.size(); ++i) s += (i ? "\n" : "") + lines[i];
    return s;
}

// The cipher lines of one cryptopart, and how many groups they hold.
bool cipher_lines(const cipher::Slot& slot, const std::string& indicator, const std::string& key,
                  const std::string& dtg, std::string& plain, const std::string& eol, std::string& body,
                  size_t& ngroups, std::string* error) {
    body.clear();
    ngroups = 0;
    std::string air;
    bool ok = slot.encrypt(indicator, key, dtg, plain, air, error);
    crypto::wipe(plain);
    if (!ok) return false;

    if (slot.info().text) {
        // The module's own text: its lines as they are, the count in words.
        std::string cur;
        for (char c : air + "\n") {
            if (c == '\n') {
                auto w = words(cur);
                if (!w.empty()) {
                    body += join(w, 0, w.size()) + eol;
                    ngroups += w.size();
                }
                cur.clear();
            } else {
                cur += c;
            }
        }
    } else {
        // Pad (0x80 then zeros) to whole groups.
        air += static_cast<char>(0x80);
        while (air.size() % kGroupBytes) air += '\0';
        ngroups = air.size() / kGroupBytes;
        for (size_t g = 0; g < ngroups; ++g) {
            body += group_of(reinterpret_cast<const unsigned char*>(air.data()) + g * kGroupBytes);
            bool line_end = (g + 1) % kGroupsPerLine == 0 || g + 1 == ngroups;
            body += line_end ? eol : " ";
        }
    }
    if (ngroups == 0) return fail(error, "the cipher gave no groups");
    return true;
}

// The lines of a section of cipher text before it is paged, from format line
// 12: five pages, less format line 5, the group count and BT (208.e).
constexpr size_t kSectionLines = (1 + acp127::kTextPages) * acp127::kPageLines - 3;

// The heading of section i: its own channel serial and station serial (208.f).
std::vector<std::string> section_heading(std::vector<std::string> heading, size_t i, const Sections& how) {
    std::pair<int, int> n{0, 0};
    if (i && how.numbers) n = how.numbers(i);
    if (!i) return heading;
    for (size_t k = 0; k < heading.size(); ++k) {
        std::string& l = heading[k];
        if (!k && l.size() >= 11 && l[0] == 'V' && std::isdigit(static_cast<unsigned char>(l[8]))) {
            const int serial = n.first ? n.first : (std::stoi(l.substr(8, 3)) + static_cast<int>(i) - 1) % 999 + 1;
            char b[8];
            std::snprintf(b, sizeof b, "%03d", serial);
            l.replace(8, 3, b);
        }
        auto w = words(l);
        if (w.size() >= 3 && w[0] == "DE") {
            w[2] = std::to_string(n.second ? n.second : (std::atoi(w[2].c_str()) + static_cast<int>(i) - 1) % 9999 + 1);
            l = join(w, 0, w.size());
        }
    }
    return heading;
}

}  // namespace

bool encipher_sections(const cipher::Slot& slot, const std::string& plaindress, const std::string& indicator,
                       const std::string& key, std::vector<std::string>& out, std::string* error,
                       const Service* service, const Sections& how) {
    out.clear();
    if (!slot.usable()) return fail(error, slot.why_unusable());
    if (!is_indicator(indicator)) return fail(error, "bad key indicator");
    const msgform::Rules& rules = msgform::rules_for(service);
    Plain p, whole;
    if (!plain_of(plaindress, p, error)) return false;
    if (!plain_of(how.sign ? how.sign(plaindress) : plaindress, whole, error)) return false;
    const std::string& eol = p.L.eol;
    const std::vector<std::string> heading(p.L.v.begin(), p.L.v.begin() + static_cast<long>(p.i5));

    struct Part {
        std::string designation, body;
        size_t groups = 0;
    };
    // The lines of each part: all of them in one, then cut where the whole
    // does not fit a transmission.
    std::vector<std::vector<std::string>> chunks{whole.lines};
    std::vector<Part> parts;
    for (size_t n = 1;;) {
        parts.clear();
        size_t longest = 0, total = 0;
        for (size_t i = 0; i < chunks.size(); ++i) {
            std::vector<std::string> chunk = chunks[i];
            if (n > 1 && how.sign) {
                // Each cryptopart is signed as it deciphers.
                std::string fragment;
                for (const std::string& l : heading) fragment += l + eol;
                fragment += p.dtg + eol;
                for (const std::string& l : chunk) fragment += l + eol;
                Plain f;
                const std::string signed_fragment = how.sign(fragment + ending(eol).substr(eol.size()));
                if (!plain_of(signed_fragment, f, error)) return false;
                chunk = f.lines;
            }
            Part part;
            std::string plain = joined_text(chunk);
            if (!cipher_lines(slot, indicator, key, p.dtg, plain, eol, part.body, part.groups, error)) return false;
            if (n > 1) {
                const int k = static_cast<int>(i) + 1, of = static_cast<int>(chunks.size());
                const std::string cryptopart = acp127::cryptopart_designation(k, of);
                part.designation = acp127::section_designation(k, of) + " " + cryptopart;
                part.groups += words(cryptopart).size();  // 208.g
            }
            size_t lines = (part.designation.empty() ? 0 : 1) + (rules.indicator_in_text() ? 1 : 0);
            for (size_t at = 0; (at = part.body.find(eol, at)) != std::string::npos; at += eol.size()) ++lines;
            longest = std::max(longest, lines);
            total += lines;
            parts.push_back(std::move(part));
        }
        if (!rules.pages() || longest <= kSectionLines) break;
        // Cut the text into n parts of about the same length, at the end of a
        // sentence where one is near (208.e.(1)).
        n = std::max(n + 1, total / (kSectionLines - 4) + 1);
        if (n > 99 || n > p.lines.size())
            return fail(error, "too long for one transmission, and it can't be cut into sections (208.e)");
        size_t size = 0;
        for (const std::string& l : p.lines) size += l.size() + 1;
        chunks.clear();
        size_t at = 0;
        for (size_t i = 0; i < n; ++i) {
            const size_t left = n - i;
            const size_t target = size / left;
            size_t end = at, got = 0;
            while (end < p.lines.size() - (left - 1) && (end == at || got < target)) got += p.lines[end++].size() + 1;
            if (left == 1) {
                while (end < p.lines.size()) got += p.lines[end++].size() + 1;
            } else {
                size_t back = got;
                for (size_t k = end; k > at + 1 && back > target / 2; back -= p.lines[--k].size() + 1) {
                    const std::string& l = p.lines[k - 1];
                    if (!l.empty() && (l.back() == '.' || l.back() == '?')) {
                        end = k;
                        got = back;
                        break;
                    }
                }
            }
            chunks.emplace_back(p.lines.begin() + static_cast<long>(at), p.lines.begin() + static_cast<long>(end));
            size -= got;
            at = end;
        }
    }

    for (size_t i = 0; i < parts.size(); ++i) {
        const std::vector<std::string> head = section_heading(heading, i, how);
        std::string body;
        if (!parts[i].designation.empty()) body += parts[i].designation + eol;
        size_t groups = parts[i].groups;
        if (rules.indicator_in_text()) {
            body += indicator + eol;
            ++groups;
        }
        body += parts[i].body;
        if (!rules.codress_pages(body, head, eol, error)) return false;
        std::string o;
        for (const std::string& l : head) o += l + eol;
        o += rules.codress_line5(p.dtg, indicator) + eol;
        o += "GR " + std::to_string(groups) + eol;
        o += "BT" + eol;
        o += body;
        o += "BT";
        // The same ending as the plaindress: its blank lines, then NNNN.
        o += ending(eol);
        out.push_back(rules.seal(o));
    }
    return true;
}

bool encipher(const cipher::Slot& slot, const std::string& plaindress, const std::string& indicator,
              const std::string& key, std::string& out, std::string* error, const Service* service) {
    out.clear();
    std::vector<std::string> parts;
    if (!encipher_sections(slot, plaindress, indicator, key, parts, error, service)) return false;
    if (parts.size() != 1)
        return fail(error, "the message needs " + std::to_string(parts.size()) + " transmission sections (208.e)");
    out = parts[0];
    return true;
}

bool encipher(const std::string& plaindress, const std::string& indicator, const std::string& key, std::string& out,
              std::string* error) {
    return encipher(*cipher::Slot::builtin(), plaindress, indicator, key, out, error);
}

bool decipher(const cipher::Slot& slot, const std::string& codress, const std::string& key, std::string& plaindress,
              std::string* error, std::string* raw, const Service* service) {
    plaindress.clear();
    if (raw) raw->clear();
    if (!slot.usable()) return fail(error, slot.why_unusable());
    Lines L = split(codress);
    size_t i5 = find_fl5(L);
    if (i5 == std::string::npos || i5 + 2 >= L.v.size()) return fail(error, "not a codress message");
    const msgform::Rules& rules = msgform::rules_for(service);
    const bool in_text = rules.indicator_in_text();
    auto w5 = words(L.v[i5]);
    size_t n5 = dtg_words(w5);
    std::string indicator = indicator_of(codress, service);
    if (indicator.empty() || !is_indicator(indicator))
        return fail(error, in_text ? "no key indicator heading the text" : "no key indicator after the date-time group");
    std::string dtg = join(w5, 0, n5);
    size_t i = i5 + 1;
    // Format line 10: "GR n", or "GRn" as the edition's examples have it.
    std::string count;
    for (; i < L.v.size() && !is_bt(L.v[i]); ++i) {
        auto gr = words(L.v[i]);
        if (gr.size() == 2 && gr[0] == "GR") count = gr[1];
        if (gr.size() == 1 && gr[0].compare(0, 2, "GR") == 0) count = gr[0].substr(2);
    }
    if (count.empty() || count.size() > 5 || count.find_first_not_of("0123456789") != std::string::npos)
        return fail(error, "no group count line");
    size_t want = static_cast<size_t>(std::stoul(count));
    if (i >= L.v.size()) return fail(error, "no BT before the groups");
    const bool text_form = slot.info().text;
    std::string air;
    size_t have = 0;
    // The words that head the text: the section and cryptopart designation
    // (208.e) and the key indicator, on one line or several.
    size_t skip = 0;
    if (in_text) {
        std::vector<std::string> head;
        for (size_t k = i + 1; k < L.v.size() && !is_bt(L.v[k]) && head.size() < 9; ++k) {
            auto w = words(L.v[k]);
            if (!w.empty() && w[0] == "PAGE") continue;
            head.insert(head.end(), w.begin(), w.end());
        }
        acp127::Designation d;
        const size_t designation = acp127::read_designation(head, 0, d);
        skip = designation + 1;
        have = designation > 4 ? designation - 4 + 1 : 1;  // 208.g
    }
    for (++i; i < L.v.size() && !is_bt(L.v[i]); ++i) {
        auto w = words(L.v[i]);
        if (w.empty()) continue;
        if (w[0] == "PAGE") continue;  // page heading of a long message
        if (skip) {
            const size_t taken = std::min(skip, w.size());
            w.erase(w.begin(), w.begin() + static_cast<long>(taken));
            skip -= taken;
            if (w.empty()) continue;
        }
        if (text_form) {
            air += join(w, 0, w.size()) + "\n";
            have += w.size();
            continue;
        }
        for (auto& g : w) {
            ++have;
            if (!bytes_of(g, air)) {
                crypto::wipe(air);
                return fail(error, "group " + std::to_string(have) + " is garbled (" + g + ")");
            }
        }
    }
    if (i >= L.v.size()) return fail(error, "no BT after the groups");
    if (have != want)
        return fail(error, "the count says GR " + std::to_string(want) + " but " + std::to_string(have) + " groups came");
    if (text_form) {
        if (!air.empty()) air.pop_back();
    } else {
        while (!air.empty() && air.back() == '\0') air.pop_back();
        if (air.empty() || static_cast<unsigned char>(air.back()) != 0x80) {
            crypto::wipe(air);
            return fail(error, "the groups do not end the way they should: damaged in transit, or from another cipher");
        }
        air.pop_back();
    }
    if (air.empty()) return fail(error, "too few groups");
    std::string plain;
    bool ok = slot.decrypt(indicator, key, dtg, air, plain, error);
    crypto::wipe(air);
    if (!ok) return false;
    if (raw) *raw = plain;

    std::string o;
    for (size_t k = 0; k < i5; ++k) o += L.v[k] + L.eol;
    o += dtg + L.eol;
    std::string cur;
    for (char c : plain) {
        if (c == '\n') {
            o += cur + L.eol;
            cur.clear();
        } else {
            cur += c;
        }
    }
    o += cur;
    o += L.eol == "\r\r\n" ? "\r\r\n\n\n\n\n\n\n\n" : L.eol;
    o += "NNNN";
    crypto::wipe(plain);
    crypto::wipe(cur);
    plaindress = o;
    return true;
}

bool decipher(const std::string& codress, const std::string& key, std::string& plaindress, std::string* error) {
    return decipher(*cipher::Slot::builtin(), codress, key, plaindress, error);
}

bool decipher_sections(const cipher::Slot& slot, const std::vector<std::string>& codress, const std::string& key,
                       std::string& plaindress, std::string* error, const Service* service) {
    plaindress.clear();
    std::vector<received::Message> read(codress.size());
    if (codress.size() == 1) {
        if (!received::parse(codress[0], read[0], error, service)) return false;
        if (!read[0].sections) return decipher(slot, codress[0], key, plaindress, error, nullptr, service);
    }
    std::map<int, size_t> order;
    for (size_t i = 0; i < codress.size(); ++i) {
        if (!received::parse(codress[i], read[i], error, service)) return false;
        if (!received::same_message(read[0], read[i])) return fail(error, "not sections of one message");
        order[read[i].section] = i;
    }
    if (order.empty() || static_cast<int>(order.size()) != read[0].sections || order.begin()->first != 1 ||
        order.rbegin()->first != read[0].sections)
        return fail(error, "a section is missing");
    std::string clear, text, raw, eol = "\n";
    for (const auto& kv : order) {
        if (!decipher(slot, codress[kv.second], key, clear, error, &raw)) return false;
        if (kv.first == 1) {
            // The heading and date-time group of the first section.
            const Lines L = split(clear);
            const size_t i5 = find_fl5(L);
            eol = L.eol;
            for (size_t k = 0; k <= i5 && k < L.v.size(); ++k) text += L.v[k] + eol;
        }
        for (char c : raw + "\n") {
            if (c == '\n') text += eol;
            else text += c;
        }
        crypto::wipe(raw);
        crypto::wipe(clear);
    }
    text.erase(text.size() - eol.size());
    plaindress = text + ending(eol);
    crypto::wipe(text);
    return true;
}

namespace {

// A second connection to the message store's file, for one statement.
struct RawDb {
    sqlite3* db = nullptr;
    RawDb(const std::string& path, int flags) {
        if (sqlite3_open_v2(path.c_str(), &db, flags, nullptr) == SQLITE_OK) sqlite3_busy_timeout(db, 5000);
    }
    ~RawDb() { sqlite3_close(db); }
};
using Query = std::unique_ptr<sqlite3_stmt, int (*)(sqlite3_stmt*)>;

Query query(sqlite3* db, const char* sql) {
    sqlite3_stmt* s = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &s, nullptr) != SQLITE_OK) s = nullptr;
    return Query(s, sqlite3_finalize);
}

}  // namespace

bool save_raw(const std::string& db_path, const std::string& id, const std::string& raw, std::string* error) {
    RawDb d(db_path, SQLITE_OPEN_READWRITE);
    if (sqlite3_exec(d.db,
                     "CREATE TABLE IF NOT EXISTS clear_raw (id TEXT PRIMARY KEY, bytes BLOB NOT NULL);"
                     "CREATE TRIGGER IF NOT EXISTS clear_raw_gone AFTER DELETE ON clear "
                     "BEGIN DELETE FROM clear_raw WHERE id = OLD.id; END",
                     nullptr, nullptr, nullptr) != SQLITE_OK)
        return fail(error, sqlite3_errmsg(d.db));
    Query s = query(d.db, "INSERT OR REPLACE INTO clear_raw(id, bytes) VALUES(?,?)");
    if (!s || sqlite3_bind_text(s.get(), 1, id.data(), static_cast<int>(id.size()), SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_bind_blob(s.get(), 2, raw.data(), static_cast<int>(raw.size()), SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_step(s.get()) != SQLITE_DONE)
        return fail(error, sqlite3_errmsg(d.db));
    return true;
}

std::optional<std::string> raw_of(const std::string& db_path, const std::string& id) {
    RawDb d(db_path, SQLITE_OPEN_READONLY);
    Query s = query(d.db, "SELECT bytes FROM clear_raw WHERE id = ?");
    if (!s || sqlite3_bind_text(s.get(), 1, id.data(), static_cast<int>(id.size()), SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_step(s.get()) != SQLITE_ROW)
        return std::nullopt;
    const void* b = sqlite3_column_blob(s.get(), 0);
    const int n = sqlite3_column_bytes(s.get(), 0);
    return b ? std::string(static_cast<const char*>(b), static_cast<size_t>(n)) : std::string();
}

}  // namespace codress
}  // namespace pna
