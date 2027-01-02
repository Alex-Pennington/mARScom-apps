// The ten steps of a real station (docs/api.md, "The ten steps"): setup_status
// with walk=Y. Each state is made from what the station, its controller and its
// log give now; what the person confirmed is a note in the station log and
// counts only while it agrees with the present. Asking keys nothing, and a
// station that starts again sends nothing again. First against a core in this
// program with a stand-in for the controller, then against appliance-core
// itself, killed and started again. Every call, name and channel is made up.
#include "../src/gale_key.h"
#include "../src/ops.h"
#include "../src/settings.h"
#include "../src/station_view.h"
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
    b.core->set_services_on({"amateur", "mars"});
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

// ---- appliance-core itself ----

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
    return check::report("test_setup_walk");
}
