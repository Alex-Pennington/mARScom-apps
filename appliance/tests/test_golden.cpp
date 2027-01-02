// The bytes the program puts on the air, and what it reads from traffic,
// compared with the files in tests/golden and tests/golden-mars (the MARS
// cases and read results, golden_mars.h) and tests/golden-ars (the amateur
// service's forms, golden_ars.h).
//
//   test_golden                 compare (what ctest runs; writes no golden)
//   test_golden --record DIR    write the golden files into DIR, and those of
//                               golden-mars into DIR/mars and golden-ars into
//                               DIR/ars
//
// Recording is never done by the test run. Record only when a change to the
// bytes is intended, and review the difference.
//
// The clock, the signature key and the cipher are fixed here, in the test
// program only: time() and clock_gettime() are defined below and take the
// place of the C library's for this executable, the keypair is a constant,
// and tests/modules/fixed_module.c fills the cipher slot. Every call, routing
// indicator and key is invented.
#include "../src/acp127.h"
#include "../src/acp201.h"
#include "../src/api_server.h"
#include "../src/bbs.h"
#include "../src/cipher_slot.h"
#include "../src/compose.h"
#include "../src/core.h"
#include "../src/crypto.h"
#include "../src/digest.h"
#include "../src/codress.h"
#include "../modules/ars/cipher.h"
#include "../src/filemsg.h"
#include "../src/gale_key.h"
#include "../src/json.h"
#include "../src/keys.h"
#include "../src/loopback_modem.h"
#include "../src/msg_form.h"
#include "../src/ops.h"
#include "../src/parts.h"
#include "../src/received.h"
#include "../src/s5066_client.h"
#include "../src/station.h"
#include "../src/store.h"
#include "check.h"
#include "services_fixture.h"
#include "order_question.h"

#include <sqlite3.h>

#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <tuple>

// ---- the fixed clock -------------------------------------------------------
// Wall-clock time stands still; the monotonic clocks run as usual, so waits
// and timeouts still work.
namespace {
constexpr long long kNow = 1795348800;  // a day in November 2026, 12:00:00 UTC
constexpr long kNowNs = 123000000;
}  // namespace

extern "C" time_t time(time_t* out) noexcept {
    if (out) *out = static_cast<time_t>(kNow);
    return static_cast<time_t>(kNow);
}

extern "C" int clock_gettime(clockid_t id, struct timespec* ts) noexcept {
    if (id == CLOCK_REALTIME || id == CLOCK_REALTIME_COARSE) {
        ts->tv_sec = static_cast<time_t>(kNow);
        ts->tv_nsec = kNowNs;
        return 0;
    }
    return static_cast<int>(syscall(SYS_clock_gettime, id, ts));
}

using namespace pna;
namespace fs = std::filesystem;

namespace {

// ---- the golden files ------------------------------------------------------

std::map<std::string, std::string> g_files;  // "mars/x" is tests/golden-mars/x
// Every message made or heard, for golden-mars/read.txt.
std::vector<std::pair<std::string, std::string>> g_messages;

// A release that leaves the event numbers in the golden files as they were:
// EMCON's own log lines, at the start and at the release, are taken out.
void release_quietly(Core& core) {
    release_emcon(core);
    sqlite3* db = nullptr;
    CHECK(sqlite3_open(core.db_path().c_str(), &db) == SQLITE_OK);
    sqlite3_busy_timeout(db, 5000);
    CHECK(sqlite3_exec(db, "DELETE FROM events WHERE text LIKE 'EMCON %'", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_exec(db, "UPDATE sqlite_sequence SET seq = (SELECT COALESCE(MAX(rowid), 0) FROM events) WHERE name = 'events'",
                 nullptr, nullptr, nullptr);
    sqlite3_close(db);
}

void keep(const std::string& name, const std::string& bytes) { g_messages.emplace_back(name, bytes); }

void add(const std::string& file, const std::string& name, const std::string& bytes) {
    g_files[file] += "### " + name + " [" + std::to_string(bytes.size()) + " bytes]\n" + bytes + "\n";
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// The name of the entry that holds byte `at`.
std::string entry_at(const std::string& s, size_t at) {
    size_t p = s.rfind("\n### ", at);
    p = p == std::string::npos ? 0 : p + 1;
    return s.substr(p, s.find('\n', p) - p);
}

void compare_dir(const std::string& sub, const std::string& prefix) {
    const fs::path dir = fs::path(PNA_SOURCE_DIR) / "tests" / sub;
    std::set<std::string> have;
    if (fs::exists(dir))
        for (auto& e : fs::directory_iterator(dir)) have.insert(e.path().filename().string());
    for (auto& [key, now] : g_files) {
        const size_t slash = key.find('/');
        if ((slash == std::string::npos ? std::string() : key.substr(0, slash + 1)) != prefix) continue;
        const std::string name = key.substr(prefix.size());
        if (!have.erase(name)) {
            std::cout << "golden file missing: " << sub << "/" << name << "\n";
            CHECK(false);
            continue;
        }
        const std::string was = slurp(dir / name);
        if (was == now) continue;
        size_t i = 0;
        while (i < was.size() && i < now.size() && was[i] == now[i]) ++i;
        std::cout << sub << "/" << name << " differs at byte " << i << "\n  recorded: " << entry_at(was, i)
                  << "\n  now:      " << entry_at(now, i) << "\n";
        CHECK(false);
    }
    for (auto& name : have) {
        std::cout << "golden file no test path makes: " << sub << "/" << name << "\n";
        CHECK(false);
    }
}

void compare() {
    compare_dir("golden", "");
    compare_dir("golden-mars", "mars/");
    compare_dir("golden-ars", "ars/");
}

// ---- composing without a station ---------------------------------------------

struct Variant {
    const char* name;
    const char* prefix;
    const char* channel;
};
const Variant kVariants[] = {{"bare", "", ""}, {"named", "TEST STATION", "ABC"}};

compose::Context context(const Variant& v) {
    compose::Context c;
    c.station = "AAR4XX";
    c.originator_prefix = v.prefix;
    c.channel_designator = v.channel;
    c.now = static_cast<std::time_t>(kNow);
    c.codress_keys = {{"QXR01", "TEST NET"}};
    return c;
}

const char* const kLong =
    "THIS IS A LONG TEST LINE THAT GOES ON PAST SIXTY NINE CHARACTERS SO THAT BREAKING AT SIXTY NINE HAS WORK TO DO";

// A value for a field, so that a filled form is a good one.
std::string filled(const compose::Field& f, const std::string& proc) {
    const std::string& k = f.kind;
    const bool chat = proc == "ACP201_CHAT";
    if (f.key == "originator") return proc.rfind("16L_RI", 0) == 0 ? "UHAAAC" : "AAR4XX";
    if (f.key == "to_station") return "AAR9AA";
    if (f.key == "routing") return "UHAAAA UHAAAB";
    if (f.key == "calls") return "AAR9AA AAR8BB";
    if (f.key == "call") return "AAR9AA";
    if (k == "prec") return "O";
    if (k == "choice") return f.choices.empty() ? f.def : f.choices.back();
    if (k == "yn") return "Y";
    if (k == "call") return "AAR4XX";
    if (k == "stations") return "UHAAAA UHAAAB";
    if (k == "address") return "UHAAAC/TEST ORIGIN";
    if (k == "addresses") return "UHAAAA/TEST ONE\nUHAAAB/TEST TWO";
    if (k == "dtg" || k == "dtg_or_dash") return "221200Z";
    if (k == "ddhhmm") return "221200";
    if (k == "datetime") return "202611221200Z";
    if (k == "state") return "OH";
    if (k == "number") return "7";
    if (k == "groups") return "AB12 CD34\nEF56 GH78";
    if (k == "metars") return "KAAA 221200Z 00000KT 10SM CLR 10/05 A3000";
    std::string s = f.example.empty() ? std::string("TEST VALUE") : f.example;
    // This example has a ';', which the capitals-only procedures refuse.
    if (f.key == "response") s = "THREE FACILITIES FOUND. DETAILS FOLLOW.";
    if (chat) return s.substr(0, s.find('\n'));
    if (k == "lines") s += std::string("\n") + kLong;
    return s;
}

std::string describe(const compose::Result& r) {
    std::string o = "ready=" + std::to_string(r.ready) + " procedure=" + r.procedure + " prec=" + std::string(1, r.prec) +
                    " to=" + r.to_station + " targets=";
    for (auto& t : r.to_targets) o += t + ",";
    o += " key=" + r.codress_key + " channel_counter=" + r.channel_counter + " serial_counter=" + r.serial_counter +
         " wrap=" + std::to_string(r.serial_wrap) + "\n";
    for (auto& i : r.issues) o += i.level + " " + i.field + "\n";
    return o + "---\n" + r.message;
}

void compose_matrix() {
    const compose::Serials serials{7, 42, 51};
    for (const auto& t : compose::templates())
        for (const auto& proc : t.procedures)
            for (const Variant& v : kVariants) {
                const compose::Context ctx = context(v);
                std::string err;
                const auto fields = compose::form(t.id, proc, ctx, &err);
                const std::string base = t.id + " " + proc + " " + v.name;
                if (fields.empty()) {
                    add("compose.txt", base, "no form: " + err);
                    continue;
                }
                bool has_wrap = false;
                for (auto& f : fields) has_wrap = has_wrap || f.key == "wrap";
                for (bool fill : {false, true})
                    for (const char* wrap : {"N", "Y"}) {
                        if (!has_wrap && std::string(wrap) == "Y") continue;
                        compose::Draft d{t.id, proc, {}};
                        if (fill)
                            for (auto& f : fields)
                                if (f.key != "channel" && f.key != "wrap") d.values[f.key] = filled(f, proc);
                        if (has_wrap) d.values["wrap"] = wrap;
                        const auto r = compose::check(d, ctx, serials);
                        add("compose.txt", base + (fill ? " filled" : " defaults") + " wrap=" + wrap, describe(r));
                        if (r.ready) keep("compose " + base + (fill ? " filled" : " defaults") + " wrap=" + wrap, r.message);
                        // A filled form must build, or the matrix proves nothing about it.
                        // A chat line refuses a template of several lines.
                        if (fill && std::string(wrap) == "N" && proc != "ACP201_CHAT" && !r.ready) {
                            std::cout << "filled form not ready: " << base << "\n";
                            for (auto& i : r.issues)
                                if (i.level == "error") std::cout << "  " << i.field << ": " << i.text << "\n";
                            CHECK(false);
                        }
                    }
            }
}

// Every marking at every precedence, once for each procedure.
void compose_markings() {
    for (const auto& p : compose::procedures()) {
        const compose::Template* t = compose::find_template("FREE_FORM");
        auto allows = [&](const compose::Template& x) {
            return std::find(x.procedures.begin(), x.procedures.end(), p.id) != x.procedures.end();
        };
        if (!t || !allows(*t))
            for (auto& x : compose::templates())
                if (allows(x)) {
                    t = &x;
                    break;
                }
        CHECK(t && allows(*t));
        if (!t || !allows(*t)) continue;
        for (const auto& mark : msgform::built_in_rules().markings())
            for (const char* prec : {"Z", "O", "P", "R"}) {
                const compose::Context ctx = context(kVariants[1]);
                compose::Draft d{t->id, p.id, {}};
                std::string err;
                for (auto& f : compose::form(t->id, p.id, ctx, &err)) {
                    if (f.key == "class") d.values[f.key] = mark.name;
                    else if (f.key == "prec") d.values[f.key] = prec;
                    else if (f.key == "channel" || f.key == "wrap") continue;
                    else d.values[f.key] = filled(f, p.id);
                }
                // The ACP 127 and ACP 126 plaindress forms put lower case in
                // capitals. Codress does not, and its builder refuses it. The
                // rest send lower case and symbols as written.
                if (d.values.count("text"))
                    d.values["text"] = p.id == "ACP127_CODRESS" ? "CAPITALS (TEST): LINE 1."
                                       : p.id.rfind("ACP12", 0) == 0 ? "Lower case (test): line 1."
                                                                      : "Lower case & symbols # \"here\"";
                const auto r = compose::check(d, ctx);
                CHECK(r.ready);
                add("markings.txt", p.id + " " + mark.name + " " + prec, describe(r));
                if (r.ready) keep("marking " + p.id + " " + mark.name + " " + prec, r.message);
            }
    }
}

// ---- a station -----------------------------------------------------------

std::string json_line(const std::map<std::string, std::string>& kv) {
    JsonWriter w;
    w.begin_object();
    for (auto& [k, v] : kv) w.field(k, v);
    w.end_object();
    return w.str();
}

long long seq_of(const std::string& id) {
    const size_t p = id.rfind('-');
    return p == std::string::npos ? 0 : std::atoll(id.c_str() + p + 1);
}

std::string row_text(Core& core, const Message& m) {
    std::string o = "id=" + m.id + " src=" + m.src + " dst=" + m.dst + " prec=" + std::string(1, m.prec) +
                    " state=" + m.state + " service=" + m.world + " link=" + m.link + " mode=" + m.payload_mode +
                    " transport=" + m.transport + " resend_of=" + m.resend_of + "\n---\n" + m.body;
    if (auto c = core.clear(m.id)) o += "\n--- clear, key " + c->second + "\n" + c->first;
    return o;
}

// One command; the reply and every message it queued, byte for byte.
struct Station {
    Core& core;
    std::string file;
    std::set<std::string> seen;

    std::vector<Message> fresh() {
        std::vector<Message> out;
        for (auto& m : core.list(1000))
            if (m.direction == "out" && seen.insert(m.id).second) out.push_back(m);
        std::sort(out.begin(), out.end(),
                  [](const Message& a, const Message& b) { return seq_of(a.id) < seq_of(b.id); });
        return out;
    }
    void record(const std::string& name, const Message& m) {
        add(file, name, row_text(core, m));
        keep(file + " " + name, m.body);
        if (auto c = core.clear(m.id)) keep(file + " " + name + " clear", c->first);
    }
    void queued(const std::string& name) {
        int n = 0;
        for (auto& m : fresh()) record(name + " queued " + std::to_string(++n), m);
    }
    std::string run(const std::string& name, const std::map<std::string, std::string>& req, int want = 1) {
        const std::string reply = ApiServer::handle(core, json_line(req));
        add(file, name + " reply", reply);
        const auto out = fresh();
        int n = 0;
        for (auto& m : out) record(name + " queued " + std::to_string(++n), m);
        if (want >= 0 && static_cast<int>(out.size()) != want) {
            std::cout << name << ": queued " << out.size() << ", expected " << want << ": " << reply << "\n";
            CHECK(false);
        }
        return reply;
    }
};

std::shared_ptr<station::Identity> fixed_identity(const std::string& call) {
    auto id = std::make_shared<station::Identity>();
    id->station = call;
    id->made = kNow - 86400;
    id->sign_priv = std::string(32, '\x11');
    id->seal_priv = std::string(32, '\x22');
    id->sign_pub = crypto::ed25519_public(id->sign_priv);
    id->seal_pub = crypto::x25519_public(id->seal_priv);
    return id;
}

keys::Tape fixed_tape() {
    keys::Tape t;
    t.net = "TEST NET";
    t.tape = "QXR";
    t.cipher = "test-fixed";
    t.made = kNow - 86400;
    t.period_hours = 24;
    for (int i = 0; i < 3; ++i) {
        keys::Key k;
        k.indicator = "QXR0" + std::to_string(i + 1);
        k.net = t.net;
        k.tape = t.tape;
        k.from = kNow - 43200 + i * 86400LL;
        k.until = k.from + 86400;
        k.secret = std::string(16, static_cast<char>('a' + i));
        k.cipher = t.cipher;
        t.keys.push_back(k);
    }
    return t;
}

// The services tables with the voice profiles the fixture doesn't offer.
std::shared_ptr<const Services> voice_services() {
    std::string mars = slurp(test_services_source_dir() + "/mars.json");
    const std::string at = R"("waveforms": ["110a"])";
    const size_t p = mars.find(at);
    CHECK(p != std::string::npos);
    mars.replace(p, at.size(), at + R"(, "payload_modes": ["1200S"], "voice_modes": ["codec2-700c", "melpe-1200"])");
    std::vector<std::string> refused;
    auto t = Services::from_texts({{"mars", mars}, {"amateur", slurp(test_services_source_dir() + "/amateur.json")}},
                                  &refused);
    CHECK(refused.empty());
    return t;
}

std::string traffic(const std::string& fl2, const std::string& de, int serial, const std::string& text) {
    char sn[8];
    std::snprintf(sn, sizeof sn, "%04d", serial);
    return "VZCZC\r\nRR " + fl2 + " DE " + de + " #" + sn + " 3261200\r\nBT\r\nUNCLAS\r\n" + text + "\r\nBT\r\nNNNN\r\n";
}

// A message as if it had been received, put straight into the store.
void received_row(Store& s, const std::string& id, const std::string& src, const std::string& dst,
                  const std::string& body, const std::string& service = "mars") {
    Message m;
    m.id = id;
    m.direction = "in";
    m.world = service;
    m.src = src;
    m.dst = dst;
    m.body = body;
    m.state = "received";
    m.created_at = m.updated_at = kNow;
    s.insert(m);
    s.log_event(id, "received");
}

void send_paths(const fs::path& dir) {
    const std::string db = (dir / "send.db").string();
    Core core(on_mars_link(CoreConfig{"AAM497", db, 3, 1, true}), std::make_unique<LoopbackModem>(0));
    core.set_services(test_services());
    release_quietly(core);
    core.set_ops(std::make_shared<Ops>(core.station(), core.db_path()));
    core.set_identity(fixed_identity("AAM497"), (dir / "send.id").string());
    auto ring = std::make_shared<keys::Keyring>((dir / "send.keys").string());
    std::string err;
    CHECK(ring->load(&err));
    core.set_keyring(ring);
    auto slot = cipher::Slot::open(std::string(PNA_BUILD_DIR) + "/test_fixed_module.so", &err);
    CHECK(slot);
    if (!slot) return;
    core.set_cipher(slot);
    CHECK(core.set_link_format("AAR6PL", "plain", &err));

    Station s{core, "send.txt", {}};
    s.run("key_import", {{"cmd", "key_import"}, {"text", keys::format_tape(fixed_tape())}}, 0);
    s.run("book station", {{"cmd", "book_put"}, {"service", "mars"}, {"name", "AAR8BB"}, {"kind", "station"}, {"call", "AAR8BB"}}, 0);
    s.run("book collective",
          {{"cmd", "book_put"}, {"service", "mars"}, {"name", "TESTGROUP"}, {"kind", "collective"}, {"members", "AAR9AA;AAR8BB"}}, 0);

    // compose_send: each procedure, signed and unsigned; codress is signed inside.
    for (const auto& p : compose::procedures()) {
        const bool plain = p.id == "PLAIN";
        const std::string tmpl = plain ? "PLAIN" : "FREE_FORM";
        for (const char* sign : {"Y", "N"}) {
            std::map<std::string, std::string> req = {{"cmd", "compose_send"}, {"service", "mars"}, {"template", tmpl},
                                                      {"procedure", p.id}, {"to_station", "AAR9AA"},
                                                      {"text", "TEST MESSAGE"}, {"sign", sign}};
            if (p.id.rfind("16L_RI", 0) == 0) req["originator"] = "UHAAAC";
            if (p.id.rfind("16L", 0) == 0 || p.id == "ACP127_PLAINDRESS" || p.id == "ACP127_CODRESS")
                req["routing"] = "UHAAAA";
            if (p.id == "ACP127_PLAINDRESS" || p.id == "ACP127_CODRESS" || p.id == "ACP126_PLAINDRESS" ||
                p.id == "16L_P2P_FULL" || p.id == "16L_RI_FULL")
                req["to"] = "UHAAAA/TEST ONE";
            if (p.id.rfind("ACP126", 0) == 0) req["calls"] = "AAR9AA";
            if (p.id == "ACP201_CHAT") req["call"] = "AAR9AA";
            if (p.id == "ACP127_CODRESS") req["key"] = "QXR01";
            s.run("compose_send " + p.id + " sign=" + sign, req);
        }
    }
    const std::map<std::string, std::string> base = {{"cmd", "compose_send"}, {"service", "mars"},
                                                     {"template", "FREE_FORM"}, {"procedure", "ACP127_PLAINDRESS"},
                                                     {"routing", "UHAAAA"}, {"to", "UHAAAA/TEST ONE"},
                                                     {"text", "TEST MESSAGE"}};
    auto with = [&](std::map<std::string, std::string> extra) {
        extra.insert(base.begin(), base.end());
        return extra;
    };
    s.run("compose_send collective", with({{"to_station", "TESTGROUP"}}), 2);
    s.run("compose_send collective codress", with({{"to_station", "TESTGROUP"}, {"procedure", "ACP127_CODRESS"},
                                                   {"key", "QXR01"}}), 2);
    // A value given to `with` wins over the one in `base`.
    s.run("compose_send held", with({{"to_station", "AAR9AA"}, {"hold", "Y"}}));
    s.run("compose_send broadcast", with({{"to_station", "ALL"}}));

    // The direct commands.
    const std::map<std::string, std::string> d127 = {
        {"cmd", "send_acp127"},      {"service", "mars"},          {"to_station", "AAR9AA"},
        {"routing", "UHAAAA UHAAAB"}, {"originator_ri", "AAM497"}, {"from", "UHAAAC/TEST ORIGIN"},
        {"to", "UHAAAA/TEST ONE"},   {"text", "TEST LINE ONE\nTEST LINE TWO"}};
    s.run("send_acp127 short", d127);
    auto full = d127;
    full["prec"] = "Z";
    full["manual"] = "true";
    full["channel"] = "ABC";
    full["transmission"] = "T";
    full["info"] = "UHAAAB/TEST TWO";
    full["xmt"] = "UHAAAD/TEST THREE";
    full["line10"] = "GR 4";
    full["fl3"] = "edition";
    s.run("send_acp127 full", full);
    auto file = d127;
    file["cmd"] = "send_file";
    file["file_name"] = "test.bin";
    file["file_b64"] = "AAECAwQKDf+AdGVzdA==";
    s.run("send_file", file);

    const std::map<std::string, std::string> d126 = {
        {"cmd", "send_acp126"}, {"service", "mars"}, {"to_station", "AAR9AA"}, {"calls", "AAR9AA AAR8BB"},
        {"station", "AAM497"},  {"text", "TEST LINE ONE\nTEST LINE TWO"}};
    s.run("send_acp126 simple", d126);
    auto p126 = d126;
    p126["procedure"] = "plaindress";
    p126["from"] = "TEST ORIGIN";
    p126["to"] = "TEST ONE\nTEST TWO";
    p126["channel"] = "ABC";
    p126["prec"] = "P";
    p126["unclas"] = "false";
    s.run("send_acp126 plaindress", p126);

    s.run("send_chat", {{"cmd", "send_chat"}, {"service", "mars"}, {"to_station", "AAR9AA"}, {"call", "AAR9AA"},
                        {"station", "AAM497"}, {"text", "TEST CHAT"}});
    s.run("send_chat plain link", {{"cmd", "send_chat"}, {"service", "mars"}, {"to_station", "AAR6PL"},
                                   {"call", "AAR6PL"}, {"station", "AAM497"}, {"text", "TEST CHAT"}});

    s.run("net_open", {{"cmd", "net_open"}, {"name", "TEST NET"}, {"roster", "AAR9AA,AAR8BB"}}, 0);
    s.run("net_callup missing", {{"cmd", "net_callup"}, {"service", "mars"}});
    s.run("net_callup all", {{"cmd", "net_callup"}, {"service", "mars"}, {"who", "all"}, {"prec", "P"},
                             {"text", "TEST NET CALL"}, {"unclas", "true"}, {"channel", "ABC"}});

    const std::map<std::string, std::string> raw = {{"cmd", "send"}, {"service", "mars"}, {"to", "AAR9AA"}};
    auto raw_with = [&](const std::string& body, const std::string& prec) {
        auto r = raw;
        r["body"] = body;
        r["prec"] = prec;
        return r;
    };
    s.run("send raw CRLF", raw_with("LINE ONE\r\nLINE TWO\r\n", "R"));
    s.run("send raw LF", raw_with("LINE ONE\nLINE TWO", "O"));
    auto group = raw_with("TO THE GROUP", "P");
    group["to"] = "TESTGROUP";
    s.run("send raw collective", group, 2);

    s.run("card_send", {{"cmd", "card_send"}, {"service", "mars"}, {"to", "AAR9AA"}});

    // Retransmit, receipts and reply commands on received traffic.
    Store inbox(db);
    received_row(inbox, "IN-1", "AAR9AA", "AAM497",
                 traffic("AAM497", "AAR9AA", 31, "LINE ONE\r\nLINE TWO\r\nLINE THREE"));
    received_row(inbox, "IN-2", "AAR7ZZ", "AAM497", traffic("AAM497", "AAR7ZZ", 32, "PLEASE RECEIPT"));
    received_row(inbox, "IN-3", "AAR9AA", "AAM497",
                 "VZCZC\r\nRR AAM497\r\nDE AAR9AA #0033 3261200\r\nZNR UUUUU\r\nR 221200Z NOV 2026\r\n"
                 "FM AAR9AA\r\nTO AAM497\r\nBT\r\nUNCLAS\r\nSEND THIS ON\r\nBT\r\nNNNN\r\n");
    s.run("retransmit", order::asked(core, {{"cmd", "retransmit"}, {"id", "IN-1"}, {"confirm", "Y"}, {"to", "AAR9AA"}}));
    s.run("retransmit lines", order::asked(core, {{"cmd", "retransmit"}, {"id", "IN-1"}, {"confirm", "Y"}, {"to", "AAR9AA"},
                               {"lines", "5-6"}, {"prec", "O"}}));
    s.run("retransmit with key", order::asked(core, {{"cmd", "retransmit"}, {"id", "IN-3"}, {"confirm", "Y"}, {"to", "AAR9AA"},
                                  {"key", "QXR01"}}));
    s.run("receipt", {{"cmd", "qsl"}, {"id", "IN-2"}, {"send", "Y"}});
}

void voice_paths(const fs::path& dir) {
    Core core(on_mars_link(CoreConfig{"AAM497", (dir / "voice.db").string(), 3, 1, true}),
              std::make_unique<LoopbackModem>(0));
    core.set_services(voice_services());
    release_quietly(core);
    // A station controller link, never started: nothing keys.
    SisLinkConfig sc;
    sc.dir = dir.string();
    auto gk = std::make_shared<GaleKey>(std::make_shared<GaleKeySocket>((dir / "gk.sock").string(), 200),
                                        (dir / "outbox").string());
    gk->set_sis(std::make_shared<SisControllerLink>(sc));
    core.set_gale_key(gk);
    Station s{core, "voice.txt", {}};
    const std::string codec2("\xc0\xde\xc2\x01\x00\x08\x00\x01\x02\x03\x04", 11);
    std::string melpe("MELP\x01\x01", 6);
    for (int i = 0; i < 11; ++i) melpe += static_cast<char>(i * 23);
    for (auto& [profile, clip] : {std::pair<std::string, std::string>{"codec2-700c", codec2}, {"melpe-1200", melpe}})
        s.run("send_voice " + profile, {{"cmd", "send_voice"}, {"service", "mars"}, {"to", "AAR9AA"},
                                        {"profile", profile}, {"clip_b64", filemsg::base64(clip)}});
}

void bbs_paths(const fs::path& dir) {
    const std::string db = (dir / "bbs.db").string();
    Core core(on_mars_link(CoreConfig{"AAM499", db, 3, 1, true}), std::make_unique<LoopbackModem>(0));
    core.set_services(test_services());
    release_quietly(core);
    core.set_ops(std::make_shared<Ops>(core.station(), core.db_path()));
    Station s{core, "bbs.txt", {}};
    s.run("bbs_set", {{"cmd", "bbs_set"}, {"machine_mode", "true"}, {"accept", "all"},
                      {"commands_ct_only", "false"}, {"ack_delay_ms", "0"}}, 0);
    bbs::Engine& engine = bbs::engine(core);
    Store inbox(db);
    int n = 0;
    auto hear = [&](const std::string& name, const std::string& src, const std::string& dst, const std::string& body) {
        received_row(inbox, "IN-" + std::to_string(++n), src, dst, body);
        for (int i = 0; i < 3; ++i) engine.pump();
        s.queued(name);
    };
    hear("traffic held", "AAR7ZZ", "AAM499", traffic("AAM499 AAR9AA", "AAR7ZZ", 41, "HELD FOR A MEMBER"));
    auto command = [&](const std::string& words) {
        hear("command " + words, "AAR9AA", "AAM499", "AAM499-CM DE AAR9AA // " + words + " // 1200Z K");
    };
    command("VER");
    command("QRU U,A");
    command("ZEE 1");
    command("QSL 1");
    command("QRU U,A");
    command("NOSUCHCOMMAND");
    CHECK(s.seen.size() >= 4);
    // The engines are filed by the core's address: release it, or a later core
    // at that address takes this one.
    bbs::stop(core);
}

// Traffic held for this station: the automatic QSL it gets, and forwarding
// by a routing rule.
void forward_paths(const fs::path& dir) {
    const std::string db = (dir / "forward.db").string();
    Core core(on_mars_link(CoreConfig{"AAM499", db, 3, 1, true}), std::make_unique<LoopbackModem>(0));
    core.set_services(test_services());
    release_quietly(core);
    core.set_ops(std::make_shared<Ops>(core.station(), core.db_path()));
    Station s{core, "forward.txt", {}};
    s.run("bbs_set", {{"cmd", "bbs_set"}, {"machine_mode", "true"}, {"accept", "all"}, {"ack", "auto"},
                      {"routing", "true"}, {"ack_delay_ms", "0"}}, 0);
    s.run("route_set", {{"cmd", "route_set"}, {"match", "AAR8BB"}, {"route", "AAR9AA"}, {"ale", "AAR9AA"}, {"service", "mars"}}, -1);
    bbs::Engine& engine = bbs::engine(core);
    Store inbox(db);
    auto hear = [&](const std::string& name, const std::string& id, const std::string& src, const std::string& body) {
        received_row(inbox, id, src, "AAM499", body);
        for (int i = 0; i < 3; ++i) engine.pump();
        s.queued(name);
    };
    hear("plain traffic for us", "PLAIN-1", "AAR7ZZ", traffic("AAM499", "AAR7ZZ", 51, "QSL THIS ONE"));
    hear("plain traffic to route", "PLAIN-2", "AAR7ZZ", traffic("AAM499 AAR8BB", "AAR7ZZ", 52, "SEND THIS ON"));
    hear("framed traffic to route", "IN-9", "AAR7ZZ", traffic("AAR8BB", "AAR7ZZ", 53, "AND THIS ONE"));
    add("forward.txt", "routing", ApiServer::handle(core, json_line({{"cmd", "route_list"}})));
    CHECK(s.seen.size() >= 2);
    bbs::stop(core);
}

// A part set: the receiver asks for the part it lacks, and the sender sends
// that part again.
void parts_paths(const fs::path& dir) {
    const std::string db = (dir / "parts.db").string();
    Core core(on_mars_link(CoreConfig{"AAM497", db, 3, 1, true}), std::make_unique<LoopbackModem>(0));
    core.set_services(test_services());
    release_quietly(core);
    core.set_identity(fixed_identity("AAM497"), (dir / "parts.id").string());
    Station s{core, "parts.txt", {}};
    Store store(db);
    std::string text;
    for (int i = 0; i < 40; ++i) text += "LINE " + std::to_string(i) + " OF A BLOCK THAT GOES IN PARTS\n";
    const auto pieces = parts::split("TAPE", parts::tag_of(text), text, 400);
    CHECK(pieces.size() > 2);
    if (pieces.size() <= 2) return;
    // A part travels in a message its sender signs.
    const auto sender = fixed_identity("AAR9AA");
    received_row(store, "IN-1", "AAR9AA", "AAM497", station::sign(traffic("AAM497", "AAR9AA", 61, pieces[0]), *sender));
    received_row(store, "IN-2", "AAR9AA", "AAM497", station::sign(traffic("AAM497", "AAR9AA", 63, pieces[2]), *sender));
    s.run("parts_request", {{"cmd", "parts_request"}, {"id", "IN-1"}, {"service", "mars"}});
    Message m;
    m.id = "OUT-1";
    m.direction = "out";
    m.world = "mars";
    m.src = "AAM497";
    m.dst = "AAR9AA";
    m.body = station::sign(traffic("AAR9AA", "AAM497", 62, pieces[1]), *fixed_identity("AAM497"));
    m.state = "acked";
    m.created_at = m.updated_at = kNow;
    store.insert(m);
    s.seen.insert(m.id);
    s.run("parts_resend", {{"cmd", "parts_resend"}, {"to", "AAR9AA"}, {"tag", parts::tag_of(text)},
                           {"parts", "2"}, {"service", "mars"}});
}

// A module that writes its own on-air text: codress out, and its plain copy
// read back from what went out.
void text_module_paths(const fs::path& dir) {
    const std::string db = (dir / "text.db").string();
    Core core(on_mars_link(CoreConfig{"AAM497", db, 3, 1, true}), std::make_unique<LoopbackModem>(0));
    core.set_services(test_services());
    release_quietly(core);
    auto ring = std::make_shared<keys::Keyring>((dir / "text.keys").string());
    std::string err;
    CHECK(ring->load(&err));
    core.set_keyring(ring);
    auto slot = cipher::Slot::open(std::string(PNA_BUILD_DIR) + "/test_fixed_text_module.so", &err);
    CHECK(slot);
    if (!slot) return;
    core.set_cipher(slot);
    keys::Tape tape = fixed_tape();
    tape.cipher = "test-fixed-text";
    for (auto& k : tape.keys) k.cipher = tape.cipher;
    Station s{core, "text_module.txt", {}};
    s.run("key_import", {{"cmd", "key_import"}, {"text", keys::format_tape(tape)}}, 0);
    const std::string reply =
        s.run("compose_send codress", {{"cmd", "compose_send"}, {"service", "mars"}, {"template", "FREE_FORM"},
                                       {"procedure", "ACP127_CODRESS"}, {"to_station", "AAR9AA"},
                                       {"routing", "UHAAAA"}, {"to", "UHAAAA/TEST ONE"}, {"text", "TEST MESSAGE"},
                                       {"key", "QXR01"}});
    for (auto& m : core.list(10))
        if (m.direction == "out") {
            Store store(db);
            received_row(store, "IN-1", "AAR9AA", "AAM497", m.body);
        }
    add("text_module.txt", "parse_traffic", ApiServer::handle(core, json_line({{"cmd", "parse_traffic"}, {"id", "IN-1"}})));
}

// A modem that keeps what it is given to send and takes what the test hands it.
class TapeModem : public ModemDriver {
public:
    void start(Callbacks cb) override { cb_ = std::move(cb); }
    void stop() override {}
    bool ready() const override { return true; }
    bool busy() const override { return false; }
    bool send(const std::string& bytes) override {
        std::lock_guard<std::mutex> g(mu_);
        sent_.push_back(bytes);
        return true;
    }
    std::string describe() const override { return "test tape"; }
    void hear(const std::string& bytes) { cb_.on_rx(bytes); }
    // The next send, or "" after `tries` times 20 ms (ten seconds); the send is
    // then said done.
    std::string next(int tries = 500) {
        for (int i = 0; i < tries; ++i) {
            std::string out;
            {
                std::lock_guard<std::mutex> g(mu_);
                if (taken_ < sent_.size()) out = sent_[taken_++];
            }
            if (!out.empty()) {
                cb_.on_tx_done(true, "");
                return out;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return "";
    }

private:
    Callbacks cb_;
    std::mutex mu_;
    std::vector<std::string> sent_;
    size_t taken_ = 0;
};

void air_paths(const fs::path& dir) {
    auto modem = std::make_unique<TapeModem>();
    TapeModem* tape = modem.get();
    CoreConfig cfg{"AAM497", (dir / "air.db").string(), 3, 1, true};
    cfg.loose_quiet_s = 1;
    Core core(on_mars_link(cfg), std::move(modem));
    core.set_services(test_services());
    core.start();
    release_quietly(core);
    acp201::Chat c;
    c.to = "AAM497";
    c.from = "AAR9AA";
    c.text = "TEST CHAT";
    c.hour = 12;
    c.minute = 0;
    c.day = 22;
    c.cp_id = "ABC123";
    std::string err;
    const std::string line = acp201::build(c, &err);
    CHECK(!line.empty());
    tape->hear(line + "\r\n");
    const std::string ack = tape->next();
    CHECK(ack.rfind("ack|", 0) == 0);
    add("air.txt", "chat heard", line);
    add("air.txt", "CP ack", ack);
    keep("air chat heard", line);
    keep("air CP ack", ack);
    tape->hear("chat|ABC124|AAM497 DE AAR9AA // CUT SHORT");
    const std::string nack = tape->next();
    CHECK(nack.rfind("nack|", 0) == 0);
    add("air.txt", "CP nack", nack);
    keep("air CP nack", nack);
    core.stop();
}

// Every fixture, as received traffic: how it is read, listed and answered.
void receive_paths(const fs::path& dir) {
    const std::string db = (dir / "receive.db").string();
    Core core(on_mars_link(CoreConfig{"AAM497", db, 3, 1, true}), std::make_unique<LoopbackModem>(0));
    core.set_services(test_services());
    release_quietly(core);
    Store inbox(db);
    std::vector<fs::path> files;
    for (const char* set : {"mars-samples", "mars-samples-b2"})
        for (auto& e : fs::directory_iterator(fs::path(PNA_SOURCE_DIR) / "tests" / "fixtures" / set))
            if (e.path().extension() == ".txt") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    CHECK(files.size() > 50);
    int n = 0;
    for (auto& f : files) {
        const std::string id = "FIX-" + std::to_string(++n);
        const std::string name = f.parent_path().filename().string() + "/" + f.filename().string();
        received_row(inbox, id, "AAR9AA", "AAM497", slurp(f));
        for (const char* cmd : {"parse_traffic", "get", "reply_draft"})
            add("receive.txt", name + " " + cmd, ApiServer::handle(core, json_line({{"cmd", cmd}, {"id", id}})));
    }
    add("receive.txt", "list", ApiServer::handle(core, json_line({{"cmd", "list"}, {"dir", "in"}, {"limit", "1000"}})));
}

#include "golden_mars.h"
#include "golden_ars.h"

}  // namespace

int main(int argc, char** argv) {
    const bool record = argc == 3 && std::string(argv[1]) == "--record";
    if (argc != 1 && !record) {
        std::cout << "usage: test_golden [--record DIR]\n";
        return 2;
    }
    // The fixed clock must be the one the program reads, or nothing below means anything.
    CHECK(std::time(nullptr) == kNow);
    CHECK(now_utc() == kNow);

    const fs::path dir = fs::path(PNA_BUILD_DIR) / ("golden-work-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    compose_matrix();
    compose_markings();
    send_paths(dir);
    voice_paths(dir);
    bbs_paths(dir);
    forward_paths(dir);
    parts_paths(dir);
    text_module_paths(dir);
    air_paths(dir);
    receive_paths(dir);
    mars_compose_cases();
    mars_chat_cases();
    mars_station_cases(dir);
    mars_bbs_cases(dir);
    mars_stream_cases(dir);
    mars_read_results();
    ars_compose_cases();
    ars_station_cases(dir);
    fs::remove_all(dir);

    if (record) {
        fs::create_directories(fs::path(argv[2]) / "mars");
        fs::create_directories(fs::path(argv[2]) / "ars");
        for (auto& [name, bytes] : g_files) {
            std::ofstream out(fs::path(argv[2]) / name, std::ios::binary);
            out << bytes;
            CHECK(static_cast<bool>(out));
            std::cout << "recorded " << name << ": " << bytes.size() << " bytes\n";
        }
    } else {
        compare();
    }
    return check::report("test_golden");
}
