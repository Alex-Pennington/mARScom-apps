// The ten steps of a real station (docs/api.md, "The ten steps"): setup_status
// with walk=Y. Each state is made from what the station, its controller and its
// log give now; what the person confirmed is a note in the station log and
// counts only while it agrees with the present. Asking keys nothing, and a
// station that starts again sends nothing again. First against a core in this
// program with a stand-in for the controller, then against appliance-core
// itself, killed and started again. Every call, name and channel is made up.
#include "../src/acp201.h"
#include "../src/gale_key.h"
#include "../src/net.h"
#include "../src/ops.h"
#include "../src/settings.h"
#include "../src/station_view.h"
#include "../src/web_server.h"
#include "radio_calls_fixture.h"
#include "walk_check.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <signal.h>
#include <sqlite3.h>
#include <sys/wait.h>

#include <chrono>
#include <set>

using namespace rc;

namespace {

const std::string kAsk = R"({"cmd":"setup_status","walk":"Y"})";

// What the controller answers, by its command; every request is kept.
struct Station {
    std::map<std::string, std::string> says;
    bool answer = true;
    std::atomic<int> slow_ms{0};  // how long each answer takes
    std::vector<std::string> got;
    std::mutex mu;

    Station() {
        radio("ft897d", "Codec");
        says["steps"] = steps(false, "null");
        channels({"NETA", "NETB"});
    }
    void radio(const std::string& name, const std::string& card, bool transmit = true) {
        says["status"] = R"({"ok":true,"keyer":{"state":"answering"},"radios":[{"radio":")" + name + R"(","transmit":)" +
                         (transmit ? "true" : "false") + R"(,"radioChannel":null,"service":null,"radioKeyed":false,"claim":null}]})";
        says["audio"] = R"({"ok":true,"radios":[{"radio":")" + name + R"(","kind":"card","card":")" + card + R"(","ok":true}]})";
    }
    static std::string steps(bool ok, const std::string& written) {
        const std::string o = ok ? "true" : "false";
        std::string s = R"({"ok":true,"ptt":"rts")";
        for (const char* k : {"dummy_load", "bench", "ptt_line", "first_on_air"})
            s += std::string(",\"") + k + R"(":{"ok":)" + o + R"(,"why":")" + (ok ? "" : "the step is not made") +
                 "\",\"" + (std::string(k) == "bench" ? "at" : "written") + "\":" + written + "}";
        return s + "}";
    }
    void channels(const std::vector<std::string>& names) {
        std::string s = R"({"ok":true,"record":"table of record","loaded_at":"2099-12-31T15:00:00.000Z","from":"test","channels":[)";
        for (auto& n : names) s += std::string(&n == &names[0] ? "" : ",") + R"({"label":")" + n + R"(","service":"amateur","mode":"DIG"})";
        says["channels"] = s + "]}";
    }
    std::string reply(const std::string& line) {
        if (slow_ms) std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms));
        std::lock_guard<std::mutex> g(mu);
        const std::string cmd = str(parsed(line), "cmd");
        got.push_back(cmd);
        return says.count(cmd) ? says[cmd] : R"({"ok":false,"reason":"unknown cmd"})";
    }
    std::set<std::string> asked() {
        std::lock_guard<std::mutex> g(mu);
        return {got.begin(), got.end()};
    }
};

class Link : public pna::GaleKeyLink {
public:
    explicit Link(Station& s) : s_(s) {}
    pna::GaleKeyReply call(const std::string& line) override {
        pna::GaleKeyReply r;
        if (!s_.answer) {
            r.reason = "the controller didn't answer";
            return r;
        }
        r.reached = true;
        r.answered = pna::parse_json(s_.reply(line), r.body);
        r.ok = okv(r.body);
        r.reason = str(r.body, "reason");
        return r;
    }
    std::string where() const override { return ""; }

private:
    Station& s_;
};

// A modem that counts what it is given to send.
struct CountingModem : pna::ModemDriver {
    int& sends;
    explicit CountingModem(int& n) : sends(n) {}
    void start(Callbacks) override {}
    void stop() override {}
    bool ready() const override { return true; }
    bool busy() const override { return false; }
    bool send(const std::string&) override { return ++sends, true; }
    std::string describe() const override { return "counting"; }
};

const pna::JsonValue& model() {
    static const pna::JsonValue m = wc::read("steps.json");
    return m;
}
// The walk, held to the model's rules each time.
pna::JsonValue checked(const std::string& reply) {
    const pna::JsonValue v = parsed(reply);
    CHECK(okv(v));
    const pna::JsonValue w = sub(v, "walk");
    for (auto& p : wc::check_walk(model(), w)) {
        std::printf("walk: %s\n", p.c_str());
        CHECK(false);
    }
    return w;
}
const pna::JsonValue& step(const pna::JsonValue& w, const std::string& id) {
    for (auto& s : sub(w, "steps").arr)
        if (str(s, "id") == id) return s;
    static pna::JsonValue none;
    return none;
}
std::string state(const pna::JsonValue& w, const std::string& id) { return str(step(w, id), "state"); }
std::string fact(const pna::JsonValue& w, const std::string& id, const char* k = "state") {
    for (auto& s : sub(w, "steps").arr)
        for (auto& f : sub(s, "facts").arr)
            if (str(f, "id") == id) return str(f, k);
    return "not there";
}
bool open_at(const pna::JsonValue& w, const std::string& id, const std::string& st) {
    const bool good = str(w, "open") == id && (id.empty() || state(w, id) == st);
    if (!good) std::printf("open is %s (%s): %s\n", str(w, "open").c_str(), state(w, str(w, "open")).c_str(),
                           str(step(w, str(w, "open")), "why").c_str());
    return good;
}
// The request the walk offers for a fact, as the screen sends it on; "" when it offers none.
std::string offer(const pna::JsonValue& w, const std::string& f) {
    for (auto& s : sub(w, "steps").arr)
        for (auto& c : sub(s, "confirm").arr)
            if (str(c, "fact") == f) {
                pna::JsonWriter q;
                q.begin_object().field("cmd", str(c, "cmd")).field("kind", str(c, "kind")).field("text", str(c, "text"));
                return q.end_object().str();
            }
    return "";
}

struct Box {
    fs::path dir;
    Station ctl;
    int sends = 0;
    std::unique_ptr<pna::Core> core;
    explicit Box(const fs::path& d) : dir(d) {
        pna::sv::Paths p;
        p.gale_dir = (dir / "gale").string();
        pna::sv::set_paths(p);
        pna::settings::Start st;
        st.db_dir = dir.string();
        pna::settings::init(st);
        make(false);
    }
    void make(bool controller) {
        core.reset();
        pna::CoreConfig c{"STA-A", (dir / "STA-A.db").string(), 3, 1, true};
        c.rx_service = "amateur";
        c.own_address_files["amateur"] = (dir / "gale/amateur/own_address.txt").string();
        core = std::make_unique<pna::Core>(c, std::make_unique<CountingModem>(sends));
        core->set_services(test_services());
        core->set_services_on({"amateur"});
        core->set_ops(std::make_shared<pna::Ops>("STA-A", c.db_path));
        if (controller) core->set_gale_key(std::make_shared<pna::GaleKey>(std::make_shared<Link>(ctl), (dir / "outbox").string()));
    }
    pna::JsonValue walk() { return checked(api(*core, kAsk)); }
    void confirm(const std::string& f) {
        const std::string q = offer(walk(), f);
        if (q.empty()) std::printf("nothing offered for %s\n", f.c_str());
        CHECK(!q.empty() && okv(parsed(api(*core, q))));
    }
    void sql(const std::string& text) {
        sqlite3* d = nullptr;
        CHECK(sqlite3_open((dir / "STA-A.db").c_str(), &d) == SQLITE_OK);
        sqlite3_busy_timeout(d, 5000);
        char* e = nullptr;
        CHECK(sqlite3_exec(d, text.c_str(), nullptr, nullptr, &e) == SQLITE_OK);
        if (e) std::printf("sql: %s\n", e);
        sqlite3_free(e);
        sqlite3_close(d);
    }
};

// Nothing that keys, prepares a key or asks for a permission was asked.
void only_reads(Station& s) {
    for (auto& c : s.asked()) {
        const bool read = c == "status" || c == "steps" || c == "audio" || c == "channels";
        if (!read) std::printf("the controller was asked %s\n", c.c_str());
        CHECK(read);
    }
}

void the_ten_steps(const fs::path& dir) {
    Box b(dir);
    // Without walk=Y the reply is as it was.
    CHECK(!has(parsed(api(*b.core, R"({"cmd":"setup_status"})")), "walk"));
    CHECK(!okv(parsed(api(*b.core, R"({"cmd":"setup_status","walk":"maybe"})"))));

    // No controller: what the setup did is unknown, and stops nothing.
    auto w = b.walk();
    CHECK(open_at(w, "identity", "next") && contains(str(step(w, "identity"), "why"), "no address"));
    for (const char* id : {"start", "disk", "install"}) CHECK(state(w, id) == "unknown" && !str(step(w, id), "why").empty());
    CHECK(fact(w, "service_keys") == "not_applicable");  // ARS needs no card, keymaster or key tape
    write(dir / "gale/amateur/own_address.txt", "TESTAPA\n");
    w = b.walk();
    CHECK(open_at(w, "radio", "next") && str(w, "path") == "unknown" && offer(w, "devices_confirmed").empty());

    // A service with its own keys adds them to step 4.
    b.core->set_services_on({"mars"});
    w = b.walk();
    CHECK(fact(w, "service_keys") == "no" && contains(fact(w, "service_keys", "why"), "keymaster"));
    b.core->set_services_on({"amateur"});

    // The radio control: silent, then there.
    b.make(true);
    b.ctl.answer = false;
    w = b.walk();
    CHECK(open_at(w, "radio", "next") && state(w, "install") == "done" && fact(w, "sound_card") == "unknown");
    b.ctl.answer = true;
    w = b.walk();
    CHECK(str(w, "path") == "transmit" && fact(w, "ptt_line") == "no" && fact(w, "radio_found") == "yes");
    CHECK(okv(parsed(api(*b.core, R"({"cmd":"settings_set","key":"ptt-line","value":"RTS"})"))));
    w = b.walk();
    CHECK(open_at(w, "radio", "next") && fact(w, "sound_card") == "yes" && fact(w, "devices_confirmed") == "no");
    CHECK(contains(offer(w, "devices_confirmed"), "PTT line RTS; radio ft897d transmit; sound card Codec for ft897d"));
    b.confirm("devices_confirmed");

    // Channels: none, not the same as the controller's, then confirmed.
    w = b.walk();
    CHECK(open_at(w, "channels", "next") && fact(w, "channels_present") == "no" && offer(w, "channels_confirmed").empty());
    auto put = [&](const char* name) {
        pna::Channel c;
        c.name = name;
        c.world = "amateur";
        std::string err;
        CHECK(b.core->ops()->channels().put(c, &err));
    };
    put("NETA");
    CHECK(fact(b.walk(), "channels_agree") == "no");
    put("NETB");
    w = b.walk();
    CHECK(fact(w, "channels_agree") == "yes" && fact(w, "channels_confirmed") == "no" && fact(w, "clock_confirmed") == "no");
    b.confirm("channels_confirmed");
    b.confirm("clock_confirmed");

    // Practice. What is confirmed inside TRAINING goes to the practice log.
    w = b.walk();
    CHECK(open_at(w, "practice", "next") && offer(w, "practice_done").empty());
    CHECK(okv(parsed(api(*b.core, R"({"cmd":"training","on":"Y"})"))));
    w = b.walk();
    CHECK(bl(w, "training") && open_at(w, "practice", "next") && offer(w, "practice_done").empty());
    CHECK(okv(parsed(api(*b.core, R"({"cmd":"log_add","kind":"note","text":"SETUP practice: complete"})"))));
    CHECK(okv(parsed(api(*b.core, R"({"cmd":"training","on":"N"})"))));
    CHECK(fact(b.walk(), "practice_done") == "no");
    b.confirm("practice_done");
    w = b.walk();
    CHECK(fact(w, "practice_done") == "yes" && fact(w, "receive_check") == "no");
    b.confirm("receive_check");

    // The transmit steps are the keying service's own. No note makes one.
    w = b.walk();
    CHECK(open_at(w, "ready", "next") && bl(step(w, "ready"), "can_key") && sub(step(w, "ready"), "confirm").arr.empty());
    for (const char* t : {"SETUP dummy_load: complete", "SETUP first_on_air: complete", "SETUP ready: complete"})
        CHECK(okv(parsed(api(*b.core, std::string(R"({"cmd":"log_add","kind":"note","text":")") + t + "\"}"))));
    CHECK(open_at(b.walk(), "ready", "next"));
    b.ctl.says["steps"] = Station::steps(true, "\"2099-12-31T15:00:00Z\"");

    // The other station, and the message.
    w = b.walk();
    CHECK(open_at(w, "message", "next") && fact(w, "peer") == "no");
    CHECK(okv(parsed(api(*b.core, R"({"cmd":"book_put","name":"TESTB","kind":"station","call":"TESTB","ale":"TESTB","service":"amateur"})"))));
    w = b.walk();
    CHECK(open_at(w, "message", "next") && fact(w, "peer") == "yes" && fact(w, "test_message") == "no");
    CHECK(w.get("message") && w.get("message")->type == pna::JsonValue::Type::Null);
    const auto sent = parsed(api(*b.core, R"({"cmd":"send","to":"TESTB","service":"amateur","body":"TEST ONE"})"));
    CHECK(okv(sent));
    const std::string id = str(sent, "id");
    w = b.walk();
    CHECK(open_at(w, "transmit", "next") && str(sub(w, "message"), "id") == id && str(sub(w, "message"), "stage") == "queued");
    auto put_state = [&](const std::string& s) { b.sql("UPDATE messages SET state = '" + s + "' WHERE id = '" + id + "'"); };
    put_state("sent");
    w = b.walk();
    CHECK(open_at(w, "transmit", "next") && str(sub(w, "message"), "stage") == "sent");
    // No confirmation, a failure and a cancel: a new message, never the same one again.
    for (auto& [s, stage] : std::map<std::string, std::string>{{"unacked", "timeout"}, {"failed", "failed"}, {"cancelled", "cancelled"}}) {
        put_state(s);
        w = b.walk();
        CHECK(open_at(w, "message", "next") && str(sub(w, "message"), "stage") == stage);
    }
    put_state("delivered");
    w = b.walk();
    CHECK(open_at(w, "", "") && str(w, "result") == "complete" && str(sub(w, "message"), "stage") == "confirmed");

    // Started again: the same answer, from the station as it is.
    b.make(true);
    CHECK(str(b.walk(), "result") == "complete");

    // Stale: another sound card. The steps after it wait, and the message
    // that arrived with the old one does not count.
    b.ctl.radio("ft897d", "Device");
    w = b.walk();
    CHECK(open_at(w, "radio", "check_again") && state(w, "transmit") == "blocked" && fact(w, "delivered") == "no");
    CHECK(contains(str(step(w, "radio"), "why"), "Gone: sound card Codec") && contains(str(step(w, "radio"), "why"), "New: sound card Device"));
    CHECK(fact(w, "practice_done") == "yes");  // the exercise stays complete
    b.ctl.radio("ft897d", "Codec");            // the old card is back
    CHECK(str(b.walk(), "result") == "complete");
    b.ctl.radio("ft897d", "Device");
    b.sql("UPDATE oplog SET at = at - 100 WHERE text LIKE 'SETUP %'");
    b.sql("UPDATE messages SET created_at = created_at - 50");
    b.confirm("devices_confirmed");
    w = b.walk();
    CHECK(open_at(w, "practice", "check_again") && fact(w, "receive_check") == "changed" && fact(w, "practice_done") == "yes");
    b.confirm("receive_check");
    CHECK(open_at(b.walk(), "message", "next"));

    // Stale: a channel the screen and the controller both have now; the clock
    // behind a confirmation; the dummy load record void.
    b.ctl.channels({"NETA", "NETB", "NETC"});
    put("NETC");
    w = b.walk();
    CHECK(open_at(w, "channels", "check_again") && fact(w, "channels_confirmed") == "changed");
    b.confirm("channels_confirmed");
    b.sql("UPDATE oplog SET at = at + 5000 WHERE text LIKE 'SETUP clock%'");
    CHECK(open_at(b.walk(), "channels", "check_again") && fact(b.walk(), "clock_confirmed") == "changed");
    b.sql("UPDATE oplog SET at = at - 5000 WHERE text LIKE 'SETUP clock%'");
    b.ctl.says["steps"] = Station::steps(false, "\"2099-12-31T15:00:00Z\"");
    w = b.walk();
    CHECK(open_at(w, "ready", "check_again") && state(w, "message") == "blocked");

    // The controller stops: unknown or no, never done from the log.
    b.ctl.answer = false;
    w = b.walk();
    CHECK(open_at(w, "radio", "next") && fact(w, "devices_confirmed") == "unknown" && fact(w, "channels_agree") == "unknown");

    only_reads(b.ctl);
    CHECK(b.sends == 0);
    CHECK(!contains(api(*b.core, kAsk), "MHz") && b.core->emcon());
}

void receive_only(const fs::path& dir) {
    Box b(dir);
    b.ctl.radio("sdr1", "Codec", false);
    b.make(true);
    auto w = b.walk();
    // No own address is necessary, and there is no PTT line.
    CHECK(str(w, "path") == "receive_only" && open_at(w, "radio", "next") && fact(w, "ptt_line") == "not_applicable");
    CHECK(state(w, "message") == "not_applicable" && state(w, "transmit") == "not_applicable");
    b.confirm("devices_confirmed");
    for (const char* n : {"NETA", "NETB"}) {
        pna::Channel c;
        c.name = n;
        c.world = "amateur";
        CHECK(b.core->ops()->channels().put(c, nullptr));
    }
    b.confirm("channels_confirmed");
    b.confirm("clock_confirmed");
    for (const char* on : {"Y", "N"}) CHECK(okv(parsed(api(*b.core, std::string(R"({"cmd":"training","on":")") + on + "\"}"))));
    b.confirm("practice_done");
    CHECK(open_at(b.walk(), "practice", "next"));
    b.confirm("receive_check");
    w = b.walk();
    CHECK(str(w, "open").empty() && str(w, "result") == "ready_receive_only" && state(w, "ready") == "done");
    for (auto& s : sub(w, "steps").arr) CHECK(!bl(s, "can_key"));
    only_reads(b.ctl);
    CHECK(!b.ctl.asked().count("steps") && b.sends == 0);
}

uint16_t free_port() {
    int s = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
    socklen_t n = sizeof a;
    ::getsockname(s, reinterpret_cast<sockaddr*>(&a), &n);
    ::close(s);
    return ntohs(a.sin_port);
}

// ---- What a review found: each of these gave a wrong answer ----

const std::string kMade = "\"2099-12-31T15:00:00Z\"";

// A station whose steps before `n` are complete.
struct Ready : Box {
    Ready(const fs::path& d, int n) : Box((fs::create_directories(d), d)) {
        write(dir / "gale/amateur/own_address.txt", "TESTAPA\n");
        make(true);
        ok(R"({"cmd":"settings_set","key":"ptt-line","value":"RTS"})");
        for (const char* name : {"NETA", "NETB"}) {
            pna::Channel c;
            c.name = name;
            c.world = "amateur";
            CHECK(core->ops()->channels().put(c, nullptr));
        }
        if (n > 5) confirm("devices_confirmed");
        if (n > 6) {
            confirm("channels_confirmed");
            confirm("clock_confirmed");
        }
        if (n > 7) {
            for (const char* on : {"Y", "N"}) ok(std::string(R"({"cmd":"training","on":")") + on + "\"}");
            confirm("practice_done");
            confirm("receive_check");
        }
        if (n > 8) ctl.says["steps"] = Station::steps(true, kMade);
        if (n > 9) ok(R"({"cmd":"book_put","name":"TESTB","kind":"station","call":"TESTB","ale":"TESTB","service":"amateur"})");
    }
    pna::JsonValue ok(const std::string& line) {
        const pna::JsonValue v = parsed(api(*core, line));
        if (!okv(v)) std::printf("%s: %s\n", line.c_str(), str(v, "error").c_str());
        CHECK(okv(v));
        return v;
    }
    void note(const std::string& text) { ok(R"({"cmd":"log_add","kind":"note","text":")" + text + "\"}"); }
    std::string send(const std::string& body = "TEST ONE") {
        return str(ok(R"({"cmd":"send","to":"TESTB","service":"amateur","body":")" + body + "\"}"), "id");
    }
    void state_of(const std::string& id, const std::string& s) {
        sql("UPDATE messages SET state = '" + s + "' WHERE id = '" + id + "'");
    }
    std::string stage() { return str(sub(walk(), "message"), "stage"); }
    bool emcon_order = false;  // the person's order for EMCON, which takes back each grant
    ~Ready() {
        if (!emcon_order) only_reads(ctl);  // no case here keys, prepares or grants
        CHECK(sends == 0);
    }
};

// 1: the clock was one day fast, and then it was corrected.
void a_corrected_clock(const fs::path& dir) {
    Ready b(dir, 10);
    b.sql("UPDATE oplog SET at = at + 86400 WHERE text LIKE 'SETUP %'");
    CHECK(open_at(b.walk(), "channels", "check_again") && fact(b.walk(), "clock_confirmed") == "changed");
    b.confirm("clock_confirmed");
    auto w = b.walk();
    CHECK(fact(w, "clock_confirmed") == "yes" && fact(w, "receive_check") == "yes");
    CHECK(open_at(w, "message", "next"));
    b.confirm("receive_check");  // and again, after the correction
    CHECK(fact(b.walk(), "receive_check") == "yes");
    const std::string id = b.send();
    w = b.walk();
    CHECK(str(sub(w, "message"), "id") == id && open_at(w, "transmit", "next"));
    b.state_of(id, "delivered");
    CHECK(str(b.walk(), "result") == "complete");
}

// 1, the other way round: an old result does not count, whatever its time
// says; and a receive check before the devices were confirmed again is old.
void an_old_result(const fs::path& dir) {
    Ready b(dir, 10);
    b.state_of(b.send(), "delivered");
    CHECK(str(b.walk(), "result") == "complete");
    b.ctl.radio("ft897d", "Device");
    b.confirm("devices_confirmed");
    b.ctl.radio("ft897d", "Codec");
    b.confirm("devices_confirmed");  // the first devices again, all in the same second
    b.sql("UPDATE messages SET created_at = created_at + 86400, updated_at = updated_at + 86400");
    auto w = b.walk();
    CHECK(open_at(w, "practice", "check_again") && fact(w, "receive_check") == "changed");
    CHECK(fact(w, "test_message") == "no" && fact(w, "delivered") == "no" && sub(w, "message").type == pna::JsonValue::Type::Null);
    b.confirm("receive_check");
    CHECK(open_at(b.walk(), "message", "next"));
}

// 2: only what the operator wrote to another station is the test message.
void only_the_operators_message(const fs::path& dir) {
    Ready b(dir, 10);
    auto none = [&](const char* what) {
        const auto w = b.walk();
        const bool good = open_at(w, "message", "next") && fact(w, "test_message") == "no" && fact(w, "delivered") == "no";
        if (!good) std::printf("it counted: %s\n", what);
        CHECK(good);
    };
    auto submit = [&](const std::string& to, const std::string& body, const char* format) {
        std::string err;
        const std::string id = b.core->submit(to, 'R', body, &err, pna::SendOpts::in("amateur", "", format));
        if (id.empty()) std::printf("not submitted to %s: %s\n", to.c_str(), err.c_str());
        CHECK(!id.empty());
        return id;
    };
    // A receipt for a message that came in.
    pna::acp201::Chat c;
    c.to = "TESTB-CM";
    c.from = "TESTAPA-CM";
    c.kind = pna::acp201::Kind::Receipt;
    c.prec = 'R';
    c.receipt_serial = "0001";
    c.receipt_time = "0021200";
    c.receipt_by.push_back("TESTAPA");
    c.hour = 1;
    c.minute = 2;
    std::string err;
    c.receipt_of = "TESTB";
    CHECK(contains(pna::acp201::build(c, &err), "QSL"));
    const std::string receipt = submit("TESTB", pna::acp201::build(c, &err), "ACP201_CHAT");
    none("a receipt that waits");
    b.state_of(receipt, "delivered");
    none("a receipt that arrived");
    // An automatic answer, as the message centre marks it; also when the
    // operator puts it in the queue again.
    const std::string answer = submit("TESTB", "TIME IS 1200Z", "");
    b.core->set_key_mode(answer, "machine");
    b.state_of(answer, "delivered");
    none("an automatic answer");
    b.sql("CREATE TABLE IF NOT EXISTS bbs_auto (at INTEGER NOT NULL, kind TEXT NOT NULL, msg_id TEXT NOT NULL)");
    b.sql("INSERT INTO bbs_auto (at, kind, msg_id) VALUES (1, 'DATE-TIME', '" + answer + "')");
    b.core->set_key_mode(answer, "");
    none("an automatic answer in the queue again");
    // What the station sends for itself.
    b.state_of(submit("TESTB", "PNA PARTS REQUEST 1", ""), "delivered");
    none("a request for parts");
    // To this station itself.
    for (const char* self : {"STA-A", "TESTAPA"}) {
        const std::string id = b.send();
        b.sql("UPDATE messages SET dst = '" + std::string(self) + "', state = 'delivered' WHERE id = '" + id + "'");
        none(self);
    }
    // The operator's own, and a receipt that comes back for it.
    const std::string id = b.send();
    CHECK(str(sub(b.walk(), "message"), "id") == id && open_at(b.walk(), "transmit", "next"));
    b.state_of(id, "unacked");
    CHECK(b.stage() == "timeout");
    b.sql("INSERT INTO out_receipts (out_id, receipt_msg_id, by, at) VALUES ('" + id + "', 'X-1', 'TESTB', 1)");
    CHECK(b.stage() == "confirmed" && str(b.walk(), "result") == "complete");
}

// The book holds this station too: it is not the other station.
void not_its_own_peer(const fs::path& dir) {
    Ready b(dir, 9);
    for (const char* e : {R"("name":"STA-A","call":"STA-A","ale":"TESTX")", R"("name":"OURS","call":"TESTY","ale":"TESTAPA")"}) {
        b.ok(std::string(R"({"cmd":"book_put","kind":"station","service":"amateur",)") + e + "}");
        CHECK(fact(b.walk(), "peer") == "no");
    }
    b.ok(R"({"cmd":"book_put","name":"TESTB","kind":"station","call":"TESTB","ale":"TESTB","service":"amateur"})");
    CHECK(fact(b.walk(), "peer") == "yes");
}

// 4: a note in the operator's own words is no confirmation.
void the_operators_own_notes(const fs::path& dir) {
    Ready b(dir, 7);
    for (const char* on : {"Y", "N"}) b.ok(std::string(R"({"cmd":"training","on":")") + on + "\"}");
    b.note("SETUP practice: not done yet");
    CHECK(fact(b.walk(), "practice_done") == "no");
    b.confirm("practice_done");
    CHECK(fact(b.walk(), "practice_done") == "yes" && fact(b.walk(), "clock_confirmed") == "yes");
    b.note("SETUP clock: wrong by 2 hours");
    CHECK(fact(b.walk(), "clock_confirmed") == "no");
    b.note("SETUP clock: the time is correct, I think");
    CHECK(fact(b.walk(), "clock_confirmed") == "no");
    b.confirm("clock_confirmed");
    CHECK(fact(b.walk(), "clock_confirmed") == "yes");
}

// 8: a station that works for a long time keeps its confirmations.
void a_long_log(const fs::path& dir) {
    Ready b(dir, 10);
    const std::string id = b.send();
    b.state_of(id, "delivered");
    CHECK(str(b.walk(), "result") == "complete");
    b.sql("WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 6000)"
          " INSERT INTO oplog (at, kind, text, net, exercise) SELECT 1, 'note', 'NOTE ' || i, '', 0 FROM c");
    CHECK(str(b.walk(), "result") == "complete");
    b.sql("WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 600)"
          " INSERT INTO messages (id, direction, src, dst, prec, body, state, created_at, updated_at)"
          " SELECT 'X-' || i, 'in', 'TESTB', 'STA-A', 'R', 'X', 'received', 4000000000, 4000000000 FROM c");
    const auto w = b.walk();
    CHECK(str(w, "result") == "complete" && str(sub(w, "message"), "id") == id);
}

// One text frame of the web port, or "" when none came in time.
struct Web {
    int fd = -1;
    std::string buf;
    explicit Web(uint16_t port) {
        const std::string at = "127.0.0.1:" + std::to_string(port);
        fd = pna::tcp_connect("127.0.0.1", port, 2000);
        pna::send_all(fd, "GET /ws HTTP/1.1\r\nHost: " + at + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                              "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nOrigin: http://" + at + "\r\n\r\n");
        while (buf.find("\r\n\r\n") == std::string::npos && pna::wait_readable(fd, 3000) == 1 && pna::read_some(fd, buf) > 0) {}
        buf.erase(0, buf.find("\r\n\r\n") + 4);
    }
    ~Web() { ::close(fd); }
    void send(const std::string& text) { pna::send_all(fd, pna::web::make_client_frame(1, text)); }
    pna::JsonValue read(int ms) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        for (;;) {
            if (buf.size() >= 4) {
                size_t len = static_cast<unsigned char>(buf[1]) & 0x7f, at = 2;
                bool have = len < 127;
                if (len == 126) {
                    len = static_cast<size_t>(static_cast<unsigned char>(buf[2]) << 8 | static_cast<unsigned char>(buf[3]));
                    at = 4;
                    have = true;
                }
                if (have && buf.size() >= at + len) {
                    const std::string p = buf.substr(at, len);
                    buf.erase(0, at + len);
                    return parsed(p);
                }
            }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
            if (left <= 0 || pna::wait_readable(fd, static_cast<int>(left)) != 1 || pna::read_some(fd, buf) <= 0) return {};
        }
    }
};

// 5: a radio in the table of the controller is not a radio that answers.
void a_silent_radio(const fs::path& dir) {
    Ready b(dir, 6);
    auto status = [&](const std::string& rows) {
        b.ctl.says["status"] = R"({"ok":true,"keyer":{"state":"answering"},"radios":[)" + rows + "]}";
        return b.walk();
    };
    const std::string off = R"({"radio":"ft897d","transmit":true,"radioChannel":null,"service":null,"driver":"gale-rx","why":"no CAT answer: the radio is off"})";
    const std::string open = R"({"radio":"ft897d","transmit":true,"radioChannel":null,"service":null,"driver":"gale-rx","why":""})";
    const std::string scanner = R"({"radio":"sdr1","transmit":false,"radioChannel":null,"service":null,"driver":"ale-scan","services":[],"why":"driven by ale-scan"})";
    auto w = status(off);
    CHECK(open_at(w, "radio", "next") && fact(w, "radio_found") == "no" && contains(fact(w, "radio_found", "why"), "does not answer"));
    // Another receiver is no radio that transmits.
    CHECK(fact(status(off + "," + scanner), "radio_found") == "no");
    w = status(open);
    CHECK(fact(w, "radio_found") == "yes" && fact(w, "radio_found", "why").empty() && open_at(w, "channels", "next"));
    // The row of the one main radio does not tell it: the words say so.
    b.ctl.radio("ft897d", "Codec");
    w = b.walk();
    CHECK(fact(w, "radio_found") == "yes" && contains(fact(w, "radio_found", "why"), "cannot tell if the radio answers"));
    w = status(scanner);
    CHECK(str(w, "path") == "receive_only" && fact(w, "radio_found") == "yes" && contains(fact(w, "radio_found", "why"), "cannot tell"));
}

// 6: one service that is ready is enough.
void another_service(const fs::path& dir) {
    Ready b(dir, 9);
    CHECK(open_at(b.walk(), "message", "next") && fact(b.walk(), "other_services") == "not_applicable");
    b.core->set_services_on({"amateur", "mars"});
    const auto w = b.walk();
    CHECK(open_at(w, "message", "next") && state(w, "identity") == "done");
    CHECK(fact(w, "own_address") == "yes" && fact(w, "service_keys") == "not_applicable");
    std::printf("%s\n", fact(w, "other_services", "why").c_str());
    CHECK(fact(w, "other_services") == "no" && contains(fact(w, "other_services", "why"), "mars: "));
    for (auto& f : sub(step(w, "identity"), "facts").arr)
        if (str(f, "id") == "other_services") CHECK(!bl(f, "required"));
    // None is ready: the step is open again.
    write(dir / "gale/amateur/own_address.txt", "");
    CHECK(open_at(b.walk(), "identity", "next") && fact(b.walk(), "service_keys") == "no");
}

// 7: a row that no reload can load is a remark. The channels of a service that
// is off do not count, and a channel that only the screen has does.
void the_channel_rows(const fs::path& dir) {
    Ready b(dir, 7);
    auto row = [&](const char* label, const char* service) {
        std::string& s = b.ctl.says["channels"];
        s.insert(s.rfind("]}"), std::string(R"(,{"label":")") + label + R"(","service":")" + service + R"(","mode":"DIG"})");
    };
    row("BAD NAME!", "amateur");
    auto w = b.walk();
    CHECK(fact(w, "channels_agree") == "yes" && contains(fact(w, "channels_agree", "why"), "BAD NAME!"));
    CHECK(open_at(w, "practice", "next") && !offer(w, "channels_confirmed").empty());
    row("MNETA", "mars");  // the controller has it, the screen does not
    w = b.walk();
    CHECK(fact(w, "channels_agree") == "yes" && fact(w, "channels_confirmed") == "yes");
    pna::Channel c;
    c.name = "MNETB";
    c.world = "mars";
    CHECK(b.core->ops()->channels().put(c, nullptr));
    w = b.walk();
    CHECK(fact(w, "channels_agree") == "yes" && fact(w, "channels_confirmed") == "yes");
    row("NETC", "amateur");  // one that a reload would load
    CHECK(fact(b.walk(), "channels_agree") == "no");
    c.name = "NETC";
    c.world = "amateur";
    CHECK(b.core->ops()->channels().put(c, nullptr));
    CHECK(fact(b.walk(), "channels_agree") == "yes" && fact(b.walk(), "channels_confirmed") == "changed");
    c.name = "NETD";  // only the screen has it
    CHECK(b.core->ops()->channels().put(c, nullptr));
    CHECK(fact(b.walk(), "channels_agree") == "no");
}

// 10: the operator reads these notes in his log.
void the_words_of_the_notes(const fs::path& dir) {
    Ready b(dir, 8);
    const auto w = b.walk();
    auto text = [&](const char* f) { return str(parsed(offer(w, f)), "text"); };
    CHECK(text("receive_check") == "SETUP receive: receive level correct");
    const std::string c = text("channels_confirmed"), head = "SETUP channels: channels confirmed (2 channels, check value ";
    std::printf("%s\n", c.c_str());
    CHECK(c.rfind(head, 0) == 0 && c.size() == head.size() + 17 && c.back() == ')');
    // Other words of the operator are no receive check.
    b.confirm("devices_confirmed");
    b.note("SETUP receive: no level yet");
    CHECK(fact(b.walk(), "receive_check") == "no");
}

// 11: no radio and no receiver. The person confirms it, and the setup goes on
// to the receive check, which says what is missing.
void no_receiver(const fs::path& dir) {
    Ready b(dir, 5);
    b.ctl.says["status"] = R"({"ok":true,"radios":[]})";
    for (const char* audio : {R"({"ok":true,"radios":[]})", R"({"ok":false,"reason":"no sound device"})"}) {
        b.ctl.says["audio"] = audio;
        const auto w = b.walk();
        CHECK(str(w, "path") == "receive_only" && open_at(w, "radio", "next"));
        CHECK(contains(str(step(w, "radio"), "why"), "confirm that this station has none"));
        CHECK(contains(offer(w, "devices_confirmed"), "SETUP devices: no radio and no receiver"));
    }
    b.confirm("devices_confirmed");
    CHECK(open_at(b.walk(), "channels", "next") && fact(b.walk(), "radio_found") == "not_applicable");
    b.confirm("channels_confirmed");
    b.confirm("clock_confirmed");
    for (const char* on : {"Y", "N"}) b.ok(std::string(R"({"cmd":"training","on":")") + on + "\"}");
    b.confirm("practice_done");
    auto w = b.walk();
    CHECK(open_at(w, "practice", "next") && contains(str(step(w, "practice"), "why"), "no receiver"));
    CHECK(offer(w, "receive_check").empty() && str(w, "result") == "not_complete");
    // A receiver comes: the devices changed.
    b.ctl.radio("sdr1", "Codec", false);
    w = b.walk();
    CHECK(open_at(w, "radio", "check_again") && contains(str(step(w, "radio"), "why"), "New: radio sdr1 receive"));
    b.confirm("devices_confirmed");
    b.confirm("receive_check");
    CHECK(str(b.walk(), "result") == "ready_receive_only");
}

// A message that is heard after the devices were confirmed is the receive
// check; one from before is not.
void a_message_heard(const fs::path& dir) {
    Ready b(dir, 7);
    for (const char* on : {"Y", "N"}) b.ok(std::string(R"({"cmd":"training","on":")") + on + "\"}");
    b.confirm("practice_done");
    auto hear = [&](const std::string& id) {
        b.sql("INSERT INTO messages (id, direction, src, dst, prec, body, state, created_at, updated_at)"
              " VALUES ('" + id + "', 'in', 'TESTB', 'STA-A', 'R', 'X', 'received', 1, 1)");
        b.sql("INSERT INTO events (ts, msg_id, text) VALUES (1, '" + id + "', 'received ROUTINE from TESTB')");
    };
    CHECK(open_at(b.walk(), "practice", "next") && fact(b.walk(), "receive_check") == "no");
    hear("TESTB-1");
    CHECK(open_at(b.walk(), "ready", "next") && fact(b.walk(), "receive_check") == "yes");
    b.ctl.radio("ft897d", "Device");
    b.confirm("devices_confirmed");
    CHECK(open_at(b.walk(), "practice", "next") && fact(b.walk(), "receive_check") == "no");
    hear("TESTB-2");
    CHECK(fact(b.walk(), "receive_check") == "yes");
}

// The facts that a wrong evaluator got past the tests with.
void each_fact_counts(const fs::path& dir) {
    Ready b(dir, 9);
    const auto good = b.ctl.says;
    CHECK(open_at(b.walk(), "message", "next") && fact(b.walk(), "keying_service") == "yes");
    // The sound card is there and is not ready.
    b.ctl.says["audio"] = R"({"ok":true,"radios":[{"radio":"ft897d","kind":"card","card":"Codec","ok":false}]})";
    CHECK(open_at(b.walk(), "radio", "next") && fact(b.walk(), "sound_card") == "no");
    b.ctl.says = good;
    // The keying service is silent, or the radio control does not say.
    for (auto& [said, is] : std::map<std::string, std::string>{{"not answering", "no"}, {"not known", "unknown"}}) {
        std::string& s = b.ctl.says["status"];
        s.replace(s.find("\"answering\""), 11, "\"" + said + "\"");
        const auto w = b.walk();
        CHECK(fact(w, "keying_service") == is && str(w, "open") == "ready" && state(w, "message") == "blocked");
        b.ctl.says = good;
    }
    // The PTT step proves its bench key: no second one is asked. Without the
    // PTT step the bench key counts for itself.
    auto steps = [&](bool bench, bool ptt) {
        auto one = [](bool ok) { return std::string(R"({"ok":)") + (ok ? "true" : "false") + R"(,"why":"not made","written":null})"; };
        b.ctl.says["steps"] = R"({"ok":true,"ptt":"rts","dummy_load":)" + one(true) + R"(,"bench":)" + one(bench) +
                              R"(,"ptt_line":)" + one(ptt) + R"(,"first_on_air":)" + one(true) + "}";
        return b.walk();
    };
    auto w = steps(false, true);
    CHECK(fact(w, "bench_key") == "yes" && open_at(w, "message", "next"));
    w = steps(false, false);
    CHECK(fact(w, "bench_key") == "no" && open_at(w, "ready", "next"));
    w = steps(true, false);
    CHECK(fact(w, "bench_key") == "yes" && fact(w, "ptt_confirmed") == "no" && open_at(w, "ready", "next"));
    b.ctl.says = good;
    // The practice messages are gone.
    fs::rename(dir / "STA-A.training", dir / "gone");
    w = b.walk();
    CHECK(open_at(w, "practice", "check_again") && fact(w, "practice_done") == "changed" && offer(w, "practice_done").empty());
}

// 9: many walks at a slow controller do not hold the other clients of the line port.
void many_walks(const fs::path& dir) {
    Ready b(dir, 9);
    for (const char* bad : {R"("maybe")", R"("N")", R"("y")", R"("")", "true"})
        CHECK(!okv(parsed(api(*b.core, std::string(R"({"cmd":"setup_status","walk":)") + bad + "}"))));
    const uint16_t port = free_port();
    pna::ApiServer server(*b.core, port);
    CHECK(server.start());
    auto ask = [port](const std::string& line) {
        const int s = pna::tcp_connect("127.0.0.1", port, 2000);
        std::string got;
        pna::send_all(s, line + "\n");
        while (got.find('\n') == std::string::npos && pna::wait_readable(s, 60000) == 1 && pna::read_some(s, got) > 0) {}
        ::close(s);
        return parsed(got);
    };
    b.ctl.slow_ms = 500;
    std::atomic<int> walks{0}, refused{0};
    std::vector<std::thread> many;
    for (int i = 0; i < 8; ++i)
        many.emplace_back([&] {
            const auto v = ask(kAsk);
            if (okv(v) && has(v, "walk")) ++walks;
            else if (contains(str(v, "error"), "Ask again")) ++refused;
        });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const auto start = std::chrono::steady_clock::now();
    const auto v = ask(R"({"cmd":"list","limit":"1"})");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    for (auto& t : many) t.join();
    std::printf("another client waited %lld ms; %d walks, %d refused\n", static_cast<long long>(ms), walks.load(), refused.load());
    CHECK(okv(v) && ms < 500);
    CHECK(walks >= 1 && walks + refused == 8);
    b.ctl.slow_ms = 0;
    CHECK(has(ask(kAsk), "walk"));
    server.stop();
}

// 3: the steps wait on a slow controller. The order for EMCON on the same
// socket does not wait behind them.
void emcon_at_once(const fs::path& dir) {
    Ready b(dir, 9);
    const uint16_t port = free_port();
    pna::WebServer web(port, (dir / "no-web-root").string(), [&b](const std::string& l) { return api(*b.core, l); });
    CHECK(web.start());
    Web s(port);
    // The person released EMCON before. Nothing waits to be sent.
    const std::string asked = str(parsed(api(*b.core, R"({"cmd":"emcon","on":"N"})")), "prepare_id");
    b.ok(R"({"cmd":"emcon","on":"N","confirm":"Y","prepare_id":")" + asked + "\"}");
    CHECK(!b.core->emcon());
    only_reads(b.ctl);
    b.emcon_order = true;
    b.ctl.slow_ms = 800;
    const auto start = std::chrono::steady_clock::now();
    auto ms = [&] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count(); };
    s.send(R"({"cmd":"setup_status","walk":"Y","rid":1})");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));  // the steps are being read
    s.send(R"({"cmd":"emcon","on":"Y","rid":2})");
    while (!b.core->emcon() && ms() < 20000) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto held = ms();
    // Its reply waits for one answer of the controller, which takes back the
    // grants, and not for the four answers of the steps.
    const auto first = s.read(20000);
    const auto at = ms();
    std::printf("EMCON was on after %lld ms\n", static_cast<long long>(held));
    CHECK(held < 500);
    std::printf("EMCON answered after %lld ms\n", static_cast<long long>(at));
    CHECK(nm(first, "rid") == 2 && okv(first) && bl(first, "emcon") && at < 2400);
    const auto second = s.read(20000);
    std::printf("the steps answered after %lld ms\n", static_cast<long long>(ms()));
    CHECK(nm(second, "rid") == 1 && okv(second) && has(second, "walk") && ms() >= 1600);
    b.ctl.slow_ms = 0;
    web.stop();
}

// ---- appliance-core itself ----

// The controller's socket for a program: each connection has its own thread, so
// the one the core keeps open for its messages holds up no question.
class Socket {
public:
    Socket(const std::string& path, Station& s) : s_(s) {
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        CHECK(path.size() < sizeof a.sun_path);
        std::strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
        fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        CHECK(::bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && ::listen(fd_, 8) == 0);
        accept_ = std::thread([this] {
            for (int c; (c = ::accept(fd_, nullptr, nullptr)) >= 0;) {
                std::lock_guard<std::mutex> g(mu_);
                open_.push_back(c);
                each_.emplace_back([this, c] { serve(c); });
            }
        });
    }
    ~Socket() {
        ::shutdown(fd_, SHUT_RDWR);
        accept_.join();
        for (int c : open_) ::shutdown(c, SHUT_RDWR);
        for (auto& t : each_) t.join();
        for (int c : open_) ::close(c);
        ::close(fd_);
    }

private:
    void serve(int c) {
        std::string in;
        char buf[4096];
        for (ssize_t n; (n = ::recv(c, buf, sizeof buf, 0)) > 0;) {
            in.append(buf, static_cast<size_t>(n));
            for (size_t nl; (nl = in.find('\n')) != std::string::npos; in.erase(0, nl + 1)) {
                const std::string out = s_.reply(in.substr(0, nl)) + "\n";
                ::send(c, out.data(), out.size(), MSG_NOSIGNAL);
            }
        }
        ::shutdown(c, SHUT_RDWR);
    }
    Station& s_;
    int fd_ = -1;
    std::mutex mu_;
    std::vector<int> open_;
    std::vector<std::thread> each_;
    std::thread accept_;
};

struct Program {
    pid_t pid = -1;
    uint16_t port = free_port();
    Program(const fs::path& dir, const std::string& socket) {
        const std::string tables = test_services_dir(), exe = std::string(PNA_BUILD_DIR) + "/appliance-core";
        std::vector<std::string> a = {exe, "--db-dir", dir.string(), "--api-port", std::to_string(port), "--link", "controller",
                                      "--captures", (dir / "captures").string(), "--services-dir", tables, "--services-unlocked",
                                      "--gale-dir", (dir / "gale").string(), "--services", "amateur",
                                      "--controller-socket", socket};
        pid = ::fork();
        if (pid == 0) {
            const int log = ::open((dir / "core.log").c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
            ::dup2(log, 1);
            ::dup2(log, 2);
            std::vector<char*> v;
            for (auto& s : a) v.push_back(const_cast<char*>(s.c_str()));
            v.push_back(nullptr);
            ::execv(exe.c_str(), v.data());
            _exit(127);
        }
    }
    ~Program() { kill(); }
    void kill() {  // as a power cut: no time to finish anything
        if (pid <= 0) return;
        ::kill(pid, SIGKILL);
        ::waitpid(pid, nullptr, 0);
        pid = -1;
    }
    std::string ask(const std::string& line, int tries = 200) {
        for (int i = 0; i < tries && ::waitpid(pid, nullptr, WNOHANG) == 0; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(50))) {
            int s = ::socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(port);
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            std::string got;
            if (::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
                const std::string out = line + "\n";
                ::send(s, out.data(), out.size(), MSG_NOSIGNAL);
                char buf[4096];
                ssize_t n;
                while (got.find('\n') == std::string::npos && (n = ::recv(s, buf, sizeof buf, 0)) > 0) got.append(buf, static_cast<size_t>(n));
            }
            ::close(s);
            if (!got.empty()) return got;
        }
        return "";
    }
};

void the_program(const fs::path& dir) {
    write(dir / "gale/amateur/own_address.txt", "TESTAPA\n");
    Station ctl;
    Socket socket((dir / "c.sock").string(), ctl);
    Program p(dir, (dir / "c.sock").string());
    // Setup mode: the steps are there before the station is.
    auto w = checked(p.ask(kAsk));
    CHECK(open_at(w, "identity", "next") && state(w, "install") == "unknown" && state(w, "radio") == "blocked");
    CHECK(!has(parsed(p.ask(R"({"cmd":"setup_status"})")), "walk"));
    CHECK(okv(parsed(p.ask(R"({"cmd":"setup_station","call":"STA-A"})"))));
    // The station takes the port over from the setup.
    CHECK(okv(parsed(p.ask(R"({"cmd":"status"})"))));
    for (int i = 0; i < 100 && state(w, "install") != "done" && check::failures() == 0; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(50)))
        w = checked(p.ask(kAsk));
    CHECK(open_at(w, "radio", "next"));
    CHECK(okv(parsed(p.ask(R"({"cmd":"settings_set","key":"ptt-line","value":"RTS"})"))));
    w = checked(p.ask(kAsk));
    const std::string devices = offer(w, "devices_confirmed");
    if (devices.empty())
        for (const char* f : {"controller", "radio_found", "sound_card", "ptt_line", "devices_confirmed"})
            std::printf("%s: %s %s\n", f, fact(w, f).c_str(), fact(w, f, "why").c_str());
    CHECK(!devices.empty());
    if (devices.empty()) return;  // an empty line gets no answer
    CHECK(okv(parsed(p.ask(devices))));
    CHECK(open_at(checked(p.ask(kAsk)), "channels", "next"));
    const auto sent = parsed(p.ask(R"({"cmd":"send","to":"TESTB","service":"amateur","body":"TEST ONE"})"));
    CHECK(okv(sent));

    // The power goes, two times. The steps are as they were, the message is the
    // same one, still waiting, and the station is in EMCON.
    for (int start = 0; start < 2; ++start) {
        p.kill();
        Program again(dir, (dir / "c.sock").string());
        for (int i = 0; i < 200 && !contains(again.ask(kAsk), "\"installed\",\"state\":\"yes\""); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        for (int i = 0; i < 5; ++i) {
            w = checked(again.ask(kAsk));
            CHECK(open_at(w, "channels", "next") && fact(w, "devices_confirmed") == "yes" && bl(w, "emcon"));
            CHECK(str(sub(w, "message"), "id") == str(sent, "id") && str(sub(w, "message"), "stage") == "queued");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        const auto s = parsed(again.ask(R"({"cmd":"status"})"));
        CHECK(bl(s, "emcon") && nm(s, "queued") == 1 && nm(s, "sent") == 0);
        CHECK(sub(parsed(again.ask(R"({"cmd":"list","limit":"50"})")), "messages").arr.size() == 1);
    }
    for (auto& c : ctl.asked()) {
        const bool keys = c == "key" || c == "step" || c == "step_prepare" || contains(c, "prepare") || contains(c, "grant") ||
                          contains(c, "ale_call");
        if (keys) std::printf("the controller was asked %s\n", c.c_str());
        CHECK(!keys);
    }
}

}  // namespace

int main() {
    Scratch s("walk");
    fs::create_directories(s.dir / "a");
    fs::create_directories(s.dir / "b");
    fs::create_directories(s.dir / "c");
    the_ten_steps(s.dir / "a");
    receive_only(s.dir / "b");
    the_program(s.dir / "c");
    a_corrected_clock(s.dir / "d");
    an_old_result(s.dir / "e");
    only_the_operators_message(s.dir / "f");
    not_its_own_peer(s.dir / "g");
    the_operators_own_notes(s.dir / "h");
    a_long_log(s.dir / "i");
    emcon_at_once(s.dir / "j");
    a_silent_radio(s.dir / "k");
    another_service(s.dir / "l");
    the_channel_rows(s.dir / "m");
    the_words_of_the_notes(s.dir / "n");
    no_receiver(s.dir / "o");
    each_fact_counts(s.dir / "p");
    many_walks(s.dir / "q");
    a_message_heard(s.dir / "r");
    return check::report("test_setup_walk");
}
