// Training mode with more than one connection open (phoenix_nest_mars#3,
// carried asks).
//
// gale-web and the kiosk can each hold a connection while the operator turns
// training on, off or reloads it. Before this test, a call still running on
// the practice station while another connection turned training off found
// that station torn down under it, and the core crashed.
//
// Calls and data are made up.
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/keys.h"
#include "../src/link_monitor.h"
#include "../src/loopback_modem.h"
#include "../src/ops.h"
#include "../src/station.h"
#include "../src/station_view.h"
#include "check.h"
#include "order_question.h"
#include "services_fixture.h"

#include <poll.h>
#include <sqlite3.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace pna;
namespace fs = std::filesystem;

static std::string line_of(std::initializer_list<std::pair<std::string, std::string>> kv) {
    std::string line = "{";
    bool first = true;
    for (auto& [k, v] : kv) {
        if (!first) line += ",";
        first = false;
        line += "\"" + k + "\":\"" + v + "\"";
    }
    return line + "}";
}
static JsonValue call(Core& c, std::initializer_list<std::pair<std::string, std::string>> kv) {
    JsonValue v;
    parse_json(ApiServer::handle(c, line_of(kv)), v);
    return v;
}
static JsonValue resend(Core& c, order::Fields f) { return order::reply(c, order::asked(c, f)); }
static bool ok(const JsonValue& v) {
    const JsonValue* o = v.get("ok");
    return o && o->type == JsonValue::Type::Bool && o->b;
}

struct Station {
    std::unique_ptr<Core> core;
    LoopbackModem* far = nullptr;
    std::unique_ptr<LoopbackModem> far_owner;
    std::atomic<size_t> heard{0};
};

static void make_station(const fs::path& dir, Station& s, const std::string& scanner_socket = "") {
    std::string base = (dir / "STA-T").string();
    auto radio = std::make_unique<LoopbackModem>(0);
    s.far_owner = std::make_unique<LoopbackModem>(0);
    LoopbackModem::connect(*radio, *s.far_owner);
    s.far = s.far_owner.get();
    s.far->start({[&s](const std::string& b) { s.heard += b.size(); }, nullptr, nullptr, nullptr});
    CoreConfig cfg{"STA-T", base + ".db", 3, 1, true};
    cfg.rx_service = "mars";  // a channel-less test link: MARS traffic
    s.core = std::make_unique<Core>(cfg, std::move(radio));
    s.core->set_services(test_services());
    auto kr = std::make_shared<keys::Keyring>(base + ".keys");
    std::string err;
    kr->load(&err);
    s.core->set_keyring(kr);
    s.core->set_ops(std::make_shared<Ops>("STA-T", base + ".db"));
    auto id = std::make_shared<station::Identity>();
    CHECK(station::make_identity("STA-T", static_cast<int64_t>(std::time(nullptr)), *id, &err) &&
          station::save_identity(base + ".id", *id, &err));
    s.core->set_identity(id, base + ".id");
    if (!scanner_socket.empty()) s.core->set_link_monitor(std::make_shared<LinkMonitor>(scanner_socket, 200));
    start_released(*s.core);
}

// Other connections keep calling while one turns training on, off and
// reloads it. Nothing may crash, and every reply must be a whole one.
static void toggle_with_others_open(Station& s) {
    Core& core = *s.core;
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));  // fills the practice store once
    // Training never writes the station's own files (asks 33, 34).
    {
        JsonValue r = call(core, {{"cmd", "settings_set"}, {"key", "world"}, {"value", "mars"}});
        CHECK(!ok(r) && r.get("error") && r.get("error")->s.find("training") != std::string::npos);
    }
    // Ask 39: identity_set in training checks the addresses and writes
    // nothing: the amateur address file is the whole box's.
    {
        // The one service whose table names an identity file (the fixture's amateur).
        const fs::path own = fs::path(sv::paths().gale_dir) / "amateur/own_address.txt";
        fs::create_directories(own.parent_path());
        { std::ofstream f(own); f << "K0TEST\n"; }
        JsonValue r = call(core, {{"cmd", "identity_set"}, {"addresses", "n0call, N0CALL@"}});
        CHECK(ok(r) && r.get("written") && !r.get("written")->b && r.get("training") && r.get("training")->b);
        CHECK(r.get("addresses") && r.get("addresses")->arr.size() == 2);
        r = call(core, {{"cmd", "identity_set"}, {"addresses", "N0CALL/P"}});
        CHECK(!ok(r));  // checked as the real call checks
        std::ifstream f(own);
        std::string body((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(body == "K0TEST\n");
    }
    std::atomic<bool> run{true};
    std::atomic<long> calls{0}, bad{0};
    std::vector<std::thread> others;
    for (int i = 0; i < 3; ++i)
        others.emplace_back([&, i] {
            const char* cmds[] = {"status", "list", "pending"};
            while (run) {
                JsonValue r = call(core, {{"cmd", cmds[i % 3]}});
                if (!r.is_object() || !r.get("ok")) ++bad;
                ++calls;
            }
        });
    // The run ends when the work is done, not after a set time: a slow computer
    // does less of it in a second. The counts are what 4 s gave on a fast one.
    // The hour only ends a run that has failed.
    constexpr int kToggles = 6;
    constexpr long kCalls = 90000;
    const auto limit = std::chrono::steady_clock::now() + std::chrono::hours(1);
    int toggles = 0;
    while ((toggles < kToggles || calls < kCalls) && std::chrono::steady_clock::now() < limit) {
        CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
        CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));
        if (toggles % 5 == 4) CHECK(ok(call(core, {{"cmd", "training"}, {"reload", "Y"}})));
        ++toggles;
    }
    run = false;
    for (auto& t : others) t.join();
    std::cerr << "  " << toggles << " toggles, " << calls.load() << " calls from other connections\n";
    CHECK(toggles >= kToggles && calls.load() >= kCalls && bad.load() == 0);
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
}

// Training must not be turned off under a call that is still on the practice
// station. The order of the two threads is set by the test hook, not by luck:
// one call is held where it has its station and has not used it yet, until the
// turn-off either waits for it (right) or returns without it (the fault).
namespace held {
std::mutex mu;
std::condition_variable cv;
thread_local bool hold_this_thread = false;
bool in_call = false, off_waits = false, off_returned = false, off_too_soon = false;

void hook(const char* where) {
    std::unique_lock<std::mutex> l(mu);
    if (std::string(where) == "wait") {
        off_waits = true;
        cv.notify_all();
        return;
    }
    if (!hold_this_thread) return;
    in_call = true;
    cv.notify_all();
    // The 20 s only ends a run that has failed.
    cv.wait_for(l, std::chrono::seconds(20), [] { return off_waits || off_returned; });
    off_too_soon = off_returned;
    // The practice station is gone: the call must not go on into it.
    if (off_too_soon) throw std::runtime_error("the practice station was torn down under this call");
}
}  // namespace held

static void off_waits_for_a_running_call(Station& s) {
    Core& core = *s.core;
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));
    ApiServer::training_hook = held::hook;
    JsonValue answered;
    std::thread caller([&] {
        held::hold_this_thread = true;
        answered = call(core, {{"cmd", "status"}});
    });
    {
        std::unique_lock<std::mutex> l(held::mu);
        CHECK(held::cv.wait_for(l, std::chrono::seconds(20), [] { return held::in_call; }));
    }
    JsonValue off = call(core, {{"cmd", "training"}, {"on", "N"}});
    {
        std::lock_guard<std::mutex> l(held::mu);
        held::off_returned = true;
        held::cv.notify_all();
    }
    caller.join();
    ApiServer::training_hook = nullptr;
    CHECK(held::off_waits);
    CHECK(!held::off_too_soon);
    CHECK(ok(off));
    CHECK(ok(answered) && answered.get("training") && answered.get("training")->b);
}

static std::string str(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::String ? x->s : std::string();
}

// A practice store that an earlier program filled says so, until a reload.
static void old_samples(Station& s, const fs::path& dir) {
    Core& core = *s.core;
    auto old = [&] {
        const JsonValue r = call(core, {{"cmd", "training_status"}});
        const JsonValue* x = r.get("samples_old");
        CHECK(ok(r) && x && x->type == JsonValue::Type::Bool);
        return x && x->b;
    };
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));
    CHECK(!old());
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
    // The marker of an earlier program: the count alone.
    CHECK(fs::exists(dir / "STA-T.training" / "filled"));
    std::ofstream(dir / "STA-T.training" / "filled") << "3\n";
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));
    CHECK(old());
    CHECK(ok(call(core, {{"cmd", "training"}, {"reload", "Y"}})));
    CHECK(!old());
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
}


// Every reply names its store; a front end that expected the other store is
// refused and nothing is done (phoenix_nest_mars#3, per-connection training).
static void store_mode(Station& s) {
    Core& core = *s.core;
    JsonValue st = call(core, {{"cmd", "status"}});
    CHECK(ok(st) && str(st, "store_mode") == "real");
    CHECK(ok(call(core, {{"cmd", "status"}, {"expect_store", "real"}})));
    JsonValue bad = call(core, {{"cmd", "status"}, {"expect_store", "sideways"}});
    CHECK(!ok(bad) && str(bad, "store_mode") == "real");
    // Another connection turns training on.
    JsonValue on = call(core, {{"cmd", "training"}, {"on", "Y"}});
    CHECK(ok(on) && str(on, "store_mode") == "training");
    // This one still thinks it is on the real store: its send is refused.
    const size_t real_before = core.list(1000).size();
    JsonValue r = call(core, {{"cmd", "send"}, {"service", "mars"}, {"to", "STA-X"}, {"body", "MEANT FOR THE AIR"}, {"expect_store", "real"}});
    CHECK(!ok(r) && str(r, "store_mode") == "training");
    CHECK(r.get("store_mismatch") && r.get("store_mismatch")->b);
    CHECK(core.list(1000).size() == real_before);
    JsonValue tl = call(core, {{"cmd", "list"}, {"expect_store", "training"}});
    CHECK(ok(tl) && str(tl, "store_mode") == "training");
    // Guide replies too.
    CHECK(str(call(core, {{"cmd", "status"}}), "store_mode") == "training");
    JsonValue off = call(core, {{"cmd", "training"}, {"on", "N"}});
    CHECK(ok(off) && str(off, "store_mode") == "real");
    r = call(core, {{"cmd", "list"}, {"expect_store", "training"}});
    CHECK(!ok(r) && str(r, "store_mode") == "real");
}

static long long num(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::Number ? static_cast<long long>(x->n) : -1;
}

// The expect_store stamp is checked and then taken off the request: handlers
// that take every field they're sent never see it (phoenix_nest_mars#3, the
// defect gale-web's real-core run found at 80f5721).
static void stamp_not_passed_on(Station& s) {
    Core& core = *s.core;
    // bbs_set treats every field but cmd and suffix as a setting.
    JsonValue r = call(core, {{"cmd", "bbs_set"}, {"purge_days", "45"}, {"expect_store", "real"}});
    CHECK(ok(r) && str(r, "store_mode") == "real");
    CHECK(num(call(core, {{"cmd", "bbs_get"}}), "purge_days") == 45);
    // A stamp for the other store is still refused, and nothing changes.
    r = call(core, {{"cmd", "bbs_set"}, {"purge_days", "46"}, {"expect_store", "training"}});
    CHECK(!ok(r) && r.get("store_mismatch") && r.get("store_mismatch")->b);
    CHECK(num(call(core, {{"cmd", "bbs_get"}}), "purge_days") == 45);
    // A bad stamp is refused as before.
    r = call(core, {{"cmd", "bbs_set"}, {"purge_days", "46"}, {"expect_store", "sideways"}});
    CHECK(!ok(r) && num(call(core, {{"cmd", "bbs_get"}}), "purge_days") == 45);
    // An empty stamp is no stamp: the call runs, and doesn't see the field.
    CHECK(ok(call(core, {{"cmd", "bbs_set"}, {"purge_days", "44"}, {"expect_store", ""}})));
    CHECK(num(call(core, {{"cmd", "bbs_get"}}), "purge_days") == 44);
    // Stamped for training while training is on: the practice station takes it,
    // and the real settings stay as they were.
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));
    r = call(core, {{"cmd", "bbs_set"}, {"purge_days", "47"}, {"expect_store", "training"}});
    CHECK(ok(r) && str(r, "store_mode") == "training");
    CHECK(num(call(core, {{"cmd", "bbs_get"}, {"expect_store", "training"}}), "purge_days") == 47);
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
    CHECK(num(call(core, {{"cmd", "bbs_get"}}), "purge_days") == 44);
    // A compose draft takes every field it's sent: the stamp isn't one of them.
    r = call(core, {{"cmd", "compose_check"}, {"template", "FREE_FORM"}, {"procedure", "ACP127_PLAINDRESS"},
                    {"prec", "R"}, {"to", "STA-X"}, {"text", "TEST"}, {"expect_store", "real"}});
    CHECK(ok(r));
    bool warned = false;
    if (const JsonValue* a = r.get("issues"))
        for (auto& i : a->arr) warned |= str(i, "field") == "expect_store";
    CHECK(!warned);
}

// Resend while training is on reaches the training store only: the real
// radio's far end hears nothing and the real store doesn't change
// (phoenix_nest_mars#3).
static void resend_in_training(Station& s) {
    Core& core = *s.core;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const size_t heard_before = s.heard.load();
    auto real_rows = [&] {
        std::string all;
        for (auto& m : core.list(1000)) all += m.id + ":" + m.state + ":" + std::to_string(m.attempts) + ";";
        return all;
    };
    const std::string real_before = real_rows();
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));
    JsonValue in = call(core, {{"cmd", "list"}, {"dir", "in"}, {"include_processed", "Y"}});
    std::vector<std::string> ids;
    if (const JsonValue* a = in.get("messages"))
        for (auto& m : a->arr) ids.push_back(str(m, "id"));
    CHECK(!ids.empty());
    int tried = 0;
    for (size_t i = 0; i < ids.size() && i < 3; ++i) {
        JsonValue r = resend(core, {{"cmd", "retransmit"}, {"service", "mars"}, {"id", ids[i]}, {"to", "STA-X"}, {"confirm", "Y"}});
        CHECK(str(r, "store_mode") == "training");
        tried += ok(r);
    }
    CHECK(tried > 0);
    // The out box's own resends, in training.
    JsonValue out = call(core, {{"cmd", "list"}});
    if (const JsonValue* a = out.get("messages"))
        for (auto& m : a->arr) call(core, {{"cmd", "requeue"}, {"id", str(m, "id")}});
    call(core, {{"cmd", "parts_queue_send"}, {"service", "mars"}, {"confirm", "Y"}});
    std::this_thread::sleep_for(std::chrono::seconds(2));
    CHECK(s.heard.load() == heard_before);  // 0 bytes on the real radio
    CHECK(real_rows() == real_before);      // the real store as it was
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK(s.heard.load() == heard_before);
    CHECK(real_rows() == real_before);
}

// A scanner's control socket that answers every request with its status.
struct FakeScanner {
    int fd = -1;
    std::atomic<bool> run{true};
    std::thread t;
    explicit FakeScanner(const fs::path& p) {
        fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        std::strncpy(a.sun_path, p.c_str(), sizeof a.sun_path - 1);
        ::unlink(p.c_str());
        CHECK(p.string().size() < sizeof a.sun_path);
        CHECK(::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && ::listen(fd, 4) == 0);
        t = std::thread([this] {
            while (run) {
                pollfd q{fd, POLLIN, 0};
                if (::poll(&q, 1, 50) <= 0) continue;
                int c = ::accept(fd, nullptr, nullptr);
                if (c < 0) continue;
                char buf[256];
                (void)::recv(c, buf, sizeof buf, 0);
                const std::string out = "{\"ok\":true,\"state\":\"scan\",\"plan\":\"day\",\"engine\":true}\n";
                (void)::send(c, out.data(), out.size(), MSG_NOSIGNAL);
                ::close(c);
            }
        });
    }
    ~FakeScanner() {
        run = false;
        t.join();
        ::close(fd);
    }
};

// training_status counts the real station's written messages, and in training
// scanner_status shows the real station's scanner (the practice one has none).
static void real_written_and_scanner(const fs::path& dir) {
    FakeScanner scanner(dir / "scan.sock");
    Station s;
    make_station(dir, s, (dir / "scan.sock").string());
    CHECK(s.core->link_monitor() != nullptr);
    s.core->link_monitor()->poll_once();
    Core& core = *s.core;
    // A written message on the real station (not keyed yet), as the controller's link leaves it.
    {
        sqlite3* db = nullptr;
        CHECK(sqlite3_open((dir / "STA-T.db").string().c_str(), &db) == SQLITE_OK);
        sqlite3_busy_timeout(db, 2000);
        const std::string now = std::to_string(static_cast<long long>(std::time(nullptr)));
        CHECK(sqlite3_exec(db, ("INSERT INTO messages(id, direction, src, dst, prec, body, state, created_at, updated_at,"
                                " world) VALUES('STA-T-W1','out','STA-T','STA-B','R','WRITTEN','written'," + now + "," +
                                now + ",'mars')").c_str(),
                           nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(db);
    }
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));
    JsonValue ts = call(core, {{"cmd", "training_status"}});
    const JsonValue* real = ts.get("real");
    const JsonValue* w = real ? real->get("written") : nullptr;
    CHECK(w && w->type == JsonValue::Type::Number && w->n == 1);
    JsonValue sc = call(core, {{"cmd", "scanner_status"}});
    const JsonValue* src = sc.get("source");
    const JsonValue* tr = sc.get("training");
    if (str(sc, "view") != "scanning") std::cout << "  scanner_status in training: " << str(sc, "view") << "\n";
    CHECK(ok(sc) && src && src->type == JsonValue::Type::Bool && src->b);
    CHECK(str(sc, "view") == "scanning");
    CHECK(tr && tr->type == JsonValue::Type::Bool && tr->b);
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
    s.core->stop();
    s.far->stop();
}

// The practice starts on a station set up with any mix of services, and the
// member can read a known practice message, without a radio
// (mARScom-apps#64, #52). The practice stations have addresses of their own:
// the station's identity files name the real station, not them.
struct Setup {
    const char* name;
    std::map<std::string, std::string> tables;  // service name, table text
    std::string call;
    std::string own;       // what each identity file holds, "" for no file
    bool enciphered;       // the exercise has its enciphered message
};

static std::string table_text(const std::string& dir, const std::string& name) {
    std::ifstream in(std::string(PNA_SOURCE_DIR) + "/tests/fixtures/" + dir + "/" + name + ".json");
    const std::string t{std::istreambuf_iterator<char>(in), {}};
    CHECK(!t.empty());
    return t;
}
static std::string replaced(std::string t, const std::string& from, const std::string& to) {
    const size_t at = t.find(from);
    CHECK(at != std::string::npos);
    if (at != std::string::npos) t.replace(at, from.size(), to);
    return t;
}

// The word stands alone: a practice key tape is thousands of random letters
// and digits, in groups of 8, and one can hold any 4 letters by chance.
static bool has_word(const std::string& text, const std::string& word) {
    const auto joins = [&](size_t i) { return i < text.size() && std::isalnum(static_cast<unsigned char>(text[i])); };
    for (size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1))
        if (!(at > 0 && joins(at - 1)) && !joins(at + word.size())) return true;
    return false;
}

static std::string rows_of(Core& core) {
    std::string all;
    for (auto& m : core.list(1000)) all += m.id + ":" + m.state + ";";
    return all;
}

static JsonValue call_of(Core& c, const std::map<std::string, std::string>& req) {
    JsonWriter w;
    w.begin_object();
    for (auto& [k, v] : req) w.field(k, v);
    w.end_object();
    JsonValue r;
    parse_json(ApiServer::handle(c, w.str()), r);
    return r;
}

static std::string state_of(Core& core, const std::string& id) {
    const JsonValue l = call(core, {{"cmd", "list"}, {"limit", "1000"}});
    if (const JsonValue* a = l.get("messages"))
        for (auto& m : a->arr)
            if (str(m, "id") == id) return str(m, "state");
    return "";
}

// The member's answer to the welcome, with what gale-web sends (Compose.tsx):
// the reply draft, the form's defaults, the check, the send; and the service's
// first payload mode, and the transport when one is picked. Both need the
// station controller, which practice does not have (nor does this station).
static void answer_as_the_screen_does(Core& core, const std::string& welcome, const std::string& service,
                                      bool acked) {
    std::string mode;
    const JsonValue l = call(core, {{"cmd", "services_list"}});
    if (const JsonValue* a = l.get("services"))
        for (auto& x : a->arr)
            if (const JsonValue* m = x.get("payload_modes"); str(x, "service") == service && m && !m->arr.empty())
                mode = m->arr[0].s;
    const JsonValue d = call(core, {{"cmd", "reply_draft"}, {"id", welcome}});
    CHECK(ok(d));
    const std::string tmpl = str(d, "template"), procedure = str(d, "procedure");
    const JsonValue f = call(core, {{"cmd", "compose_form"}, {"template", tmpl}, {"procedure", procedure},
                                    {"service", service}});
    CHECK(ok(f));
    std::map<std::string, std::string> req = {{"template", tmpl}};
    if (const JsonValue* a = f.get("fields"))
        for (auto& x : a->arr) req[str(x, "key")] = str(x, "default");
    if (const JsonValue* v = d.get("values"))
        for (auto& [k, x] : v->obj)
            if (k != "template" && k != "cmd") req[k] = x.s;
    for (const char* k : {"routing", "to"})
        if (req.count(k)) req[k] = "TRAIN-NCS";
    for (const char* k : {"subj", "subject"})  // the welcome has none to answer: the member types one
        if (req.count(k)) req[k] = "PRACTICE";
    for (const char* k : {"remarks", "text"})
        if (req.count(k)) req[k] = "PRACTICE REPLY";
    if (!procedure.empty()) req["procedure"] = procedure;
    req["service"] = service;
    if (!mode.empty()) req["payload_mode"] = mode;
    for (const char* transport : {"", "arq"}) {
        if (*transport) req["transport"] = transport;
        req["cmd"] = "compose_check";
        const JsonValue chk = call_of(core, req);
        CHECK(ok(chk) && chk.get("ready") && chk.get("ready")->b);
        if (!ok(chk)) std::cout << "    check refused: " << str(chk, "error") << "\n";
        req["cmd"] = "compose_send";
        const JsonValue sent = call_of(core, req);
        CHECK(ok(sent));
        if (!ok(sent)) {
            std::cout << "    send refused: " << str(sent, "error") << "\n";
            continue;
        }
        // Acknowledged by the practice net control, as the check-in says.
        std::string state;
        for (int i = 0; i < 500 && state != "acked"; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            state = state_of(core, str(sent, "id"));
        }
        CHECK(state == (acked ? "acked" : "sent"));
        if (state != (acked ? "acked" : "sent")) std::cout << "    reply state: " << state << "\n";
    }
    // And the welcome takes its QSL, which it asks for first.
    const JsonValue q = call(core, {{"cmd", "qsl"}, {"id", welcome}, {"send", "Y"}});
    CHECK(ok(q));
    if (!ok(q)) std::cout << "    qsl refused: " << str(q, "error") << "\n";
}

static void practice_starts(const fs::path& root, const Setup& setup) {
    std::cout << "  practice on: " << setup.name << "\n";
    const fs::path dir = root / setup.name;
    fs::create_directories(dir);
    sv::Paths p;
    p.gale_dir = (dir / "gale").string();
    sv::set_paths(p);
    std::vector<std::string> refused;
    std::shared_ptr<const Services> services = Services::from_texts(setup.tables, &refused);
    CHECK(refused.empty());
    std::vector<fs::path> identity;
    for (const Service* x : services->all()) {
        if (x->identity_file.empty() || setup.own.empty()) continue;
        identity.push_back(fs::path(p.gale_dir) / x->identity_file);
        fs::create_directories(identity.back().parent_path());
        std::ofstream(identity.back()) << setup.own << "\n";
    }

    const std::string base = (dir / setup.call).string();
    auto radio = std::make_unique<LoopbackModem>(0);
    LoopbackModem far(0);
    LoopbackModem::connect(*radio, far);
    std::atomic<size_t> heard{0};
    far.start({[&heard](const std::string& b) { heard += b.size(); }, nullptr, nullptr, nullptr});
    CoreConfig cfg{setup.call, base + ".db", 3, 1, true};
    Core core(cfg, std::move(radio));
    core.set_services(services);
    auto kr = std::make_shared<keys::Keyring>(base + ".keys");
    std::string err;
    kr->load(&err);
    core.set_keyring(kr);
    core.set_ops(std::make_shared<Ops>(setup.call, base + ".db"));
    auto id = std::make_shared<station::Identity>();
    CHECK(station::make_identity(setup.call, static_cast<int64_t>(std::time(nullptr)), *id, &err));
    core.set_identity(id, base + ".id");
    start_released(core);
    const std::string before = rows_of(core);
    // The real station, with no controller, still refuses a transport.
    CHECK(!ok(call(core, {{"cmd", "compose_check"}, {"template", "FREE_FORM"}, {"to", "STA-X"}, {"transport", "arq"}})));

    const JsonValue on = call(core, {{"cmd", "training"}, {"on", "Y"}});
    CHECK(ok(on));
    if (!ok(on)) std::cout << "    refused: " << str(on, "error") << "\n";
    if (ok(on)) {
        bool welcome = false, secret = false, left_out = false, promised = false;
        std::string service, welcome_id;
        const JsonValue in = call(core, {{"cmd", "list"}, {"limit", "1000"}});
        // The samples are MARS traffic: a station without MARS hears none, and
        // nothing in its practice carries an agency's form or marking.
        size_t inbox = 0;
        bool marked = false;
        if (const JsonValue* a = in.get("messages"))
            for (auto& m : a->arr) {
                if (str(m, "direction") != "in") continue;
                ++inbox;
                const std::string body = str(m, "body");
                marked |= has_word(body, "MARS") || has_word(body, "FOUO");
            }
        if (setup.tables.count("mars")) CHECK(inbox > 50);
        else CHECK(!marked && inbox < 10);
        if (const JsonValue* a = in.get("messages"))
            for (auto& m : a->arr) {
                if (str(m, "direction") != "in" || str(m, "from") != "TRAIN-NCS") continue;
                const JsonValue r = call(core, {{"cmd", "parse_traffic"}, {"id", str(m, "id")}});
                const std::string text = str(r, "text");
                if (text.find("WELCOME TO TRAINING") != std::string::npos)
                    welcome = true, service = str(m, "service"), welcome_id = str(m, "id");
                left_out |= text.find("NO ENCIPHERED MESSAGE") != std::string::npos;
                promised |= text.find("ACKNOWLEDGED") != std::string::npos;
                // The practice net's own lines hold 69 characters at most (a
                // key tape's parts and a station signature are not its words).
                if (text.find("PNA TAPE") == std::string::npos) {
                    std::istringstream lines(text);
                    for (std::string line; std::getline(lines, line);) {
                        while (!line.empty() && line.back() == '\r') line.pop_back();
                        const bool words = !line.empty() && line.front() != '[';
                        CHECK(!words || line.size() <= 69);
                        if (words && line.size() > 69) std::cout << "    long line: " << line << "\n";
                    }
                }
                const JsonValue* c = r.get("codress");
                if (c && c->b && text.find("CAME ENCIPHERED") != std::string::npos) {
                    secret = true;
                    // Under the published key the text says that it hides nothing.
                    const bool published = !setup.tables.count("mars");
                    CHECK((text.find("HIDES NOTHING") != std::string::npos) == published);
                    CHECK((text.find("PRACTICE TAPE") != std::string::npos) == !published);
                }
            }
        CHECK(welcome);
        CHECK(secret == setup.enciphered);
        CHECK(left_out == !setup.enciphered);
        if (!welcome || secret != setup.enciphered || left_out == setup.enciphered)
            std::cout << "    welcome " << welcome << ", enciphered " << secret << ", says left out " << left_out << "\n";
        // No message promises an acknowledgement; a table without one gives none.
        const bool acked = std::string(setup.name) != "other-file";
        CHECK(!promised);
        answer_as_the_screen_does(core, welcome_id, service, acked);
        CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
    }
    // The real station is as it was: its store, its radio, its identity files.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(rows_of(core) == before);
    CHECK(heard.load() == 0);
    for (auto& f : identity) {
        std::ifstream in(f);
        CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == setup.own + "\n");
    }
    core.stop();
    far.stop();
}

static void every_setup(const fs::path& root) {
    CHECK(has_word("OF MARS TRAFFIC", "MARS") && has_word("X/FOUO", "FOUO") && has_word("MARS", "MARS"));
    CHECK(!has_word("AMARSB12 9QFOUO7K", "MARS") && !has_word("AMARSB12 9QFOUO7K", "FOUO"));
    // ARS as it ships: the fixture with the station table's message rules
    // and its encryption off.
    const std::string ars = replaced(table_text("services", "amateur"), "\"encryption\": false,",
                                     "\"encryption\": false,\n    \"module\": \"ars\",");
    const std::string ars_on = replaced(ars, "\"encryption\": false", "\"encryption\": true");
    // No identity file, encryption on; with payload modes, so the screen sends one.
    const std::string mars = replaced(table_text("services", "mars"), "\"waveforms\": [\"110a\"]",
                                      "\"waveforms\": [\"110a\"], \"payload_modes\": [\"600S\"]");
    const std::string mars_off = replaced(mars, "\"encryption\": true", "\"encryption\": false");
    const std::string mars_file = replaced(mars, "\"identity_file\": null", "\"identity_file\": \"mars/own_address.txt\"");
    const std::string other = table_text("test-services", "ars");  // another file, with its own call pattern
    const std::string three = "N0C", twelve = "N0CALLN0CALL";
    for (const Setup& s : std::vector<Setup>{
             {"ars-own-address", {{"amateur", ars}}, "N0CALL", "TESTZ", false},
             {"ars-address-is-call", {{"amateur", ars}}, "N0CALL", "N0CALL", false},
             {"ars-no-address", {{"amateur", ars}}, "N0CALL", "", false},
             {"ars-encrypting", {{"amateur", ars_on}}, "N0CALL", "TESTZ", true},
             {"ars-call-of-3", {{"amateur", ars}}, three, three, false},
             {"ars-call-of-12", {{"amateur", ars_on}}, twelve, "TESTZ", true},
             {"ars-and-mars", {{"amateur", ars}, {"mars", mars}}, "N0CALL", "TESTZ", true},
             {"ars-and-mars-encrypting", {{"amateur", ars_on}, {"mars", mars}}, "N0CALL", "TESTZ", true},
             {"mars", {{"mars", mars}}, "N0CALL", "", true},
             {"mars-encryption-off", {{"mars", mars_off}}, "N0CALL", "", false},
             {"mars-identity-file", {{"mars", mars_file}}, "N0CALL", "TESTZ", true},
             {"mars-call-of-12", {{"mars", mars}}, twelve, "", true},
             {"other-file", {{"ars", other}}, "N0CALL", "QQRAA1", false},
         })
        practice_starts(root, s);
}

int main() {
    fs::path dir = fs::temp_directory_path() / ("pna_training_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        sv::Paths p;
        p.gale_dir = (dir / "gale").string();
        sv::set_paths(p);
    }
    {
        Station s;
        make_station(dir, s);
        // First: it finds a lost reference every run. The test after it leaves
        // that to chance, and could crash before this one said why.
        off_waits_for_a_running_call(s);
        toggle_with_others_open(s);
        store_mode(s);
        stamp_not_passed_on(s);
        resend_in_training(s);
        old_samples(s, dir);
        s.core->stop();
        s.far->stop();
    }
    {
        fs::create_directories(dir / "w");
        real_written_and_scanner(dir / "w");
    }
    every_setup(dir / "setups");
    fs::remove_all(dir);
    return check::report("test_training");
}
