// EMCON at a start and its release (docs/api.md, "emcon"): each start of the
// core is in EMCON whatever the store says, nothing goes out until the
// operator's y to a question that says what waits, and in practice `emcon`
// still tells of the real station, for gale-key reads it before each key.
//
// Everything goes through the API's lines, as a screen's calls do. Calls and
// data are made up.
#include "../src/api_server.h"
#include "../src/bbs.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/loopback_modem.h"
#include "../src/ops.h"
#include "check.h"
#include "services_fixture.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <signal.h>
#include <sqlite3.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <iostream>
#include <thread>

using namespace pna;
namespace fs = std::filesystem;
using Fields = std::initializer_list<std::pair<std::string, std::string>>;

static std::string line_of(Fields kv) {
    JsonWriter w;
    w.begin_object();
    for (auto& [k, v] : kv) w.field(k, v);
    w.end_object();
    return w.str();
}
static JsonValue parsed(const std::string& s) {
    JsonValue v;
    CHECK(parse_json(s, v));
    return v;
}
static JsonValue call(Core& c, Fields kv) { return parsed(ApiServer::handle(c, line_of(kv))); }
static bool yes(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::Bool && x->b;
}
// Present and false: a missing field is not a no.
static bool no(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::Bool && !x->b;
}
static std::string str(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x ? x->s : std::string();
}
static int num(const JsonValue& v, const char* k) {
    const JsonValue* q = v.get("confirm");
    const JsonValue* x = q ? q->get(k) : nullptr;
    return x ? static_cast<int>(x->n) : -1;
}
// A count in a status reply; -1 when the reply has none (an error reply, or
// no reply), so that a check fails and the test does not crash.
static int count_of(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x ? static_cast<int>(x->n) : -1;
}
static std::string modes(const JsonValue& v) {
    const JsonValue* q = v.get("confirm");
    const JsonValue* a = q ? q->get("automatic") : nullptr;
    if (!a) return "none given";
    std::string out;
    for (auto& m : a->arr) out += str(m, "mode") + "/" + str(m, "source") + " ";
    return out;
}
static bool wait_for(const std::function<bool()>& f, int ms = 5000) {
    for (int i = 0; i < ms / 20; ++i) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return f();
}
static void settle() { std::this_thread::sleep_for(std::chrono::milliseconds(700)); }

// A station and the far station that hears it, on a joined loopback.
struct Pair {
    fs::path dir;
    std::unique_ptr<Core> a, b;
    explicit Pair(const fs::path& d, bool acks = true) : dir(d) {
        fs::create_directories(d);
        LoopbackModem *ma = nullptr, *mb = nullptr;
        a = make("TEST-EA", acks, ma);
        b = make("TEST-EB", true, mb);
        LoopbackModem::connect(*ma, *mb);
        a->start();
        b->start();
        release_emcon(*b);
    }
    ~Pair() {
        call(*a, {{"cmd", "training"}, {"on", "N"}});
        for (Core* c : {a.get(), b.get()}) {
            bbs::stop(*c);
            c->stop();
        }
    }
    std::unique_ptr<Core> make(const std::string& name, bool acks, LoopbackModem*& modem) {
        CoreConfig cfg;
        cfg.station = name;
        cfg.db_path = (dir / (name + ".db")).string();
        cfg.tx_gap_s = 0;
        cfg.send_acks = acks;
        auto m = std::make_unique<LoopbackModem>(0);
        modem = m.get();
        auto c = std::make_unique<Core>(cfg, std::move(m));
        c->set_services(test_services());
        c->set_ops(std::make_shared<Ops>(name, cfg.db_path));
        return c;
    }
    std::string send(const std::string& body) {
        JsonValue r = call(*a, {{"cmd", "send"}, {"to", "TEST-EB"}, {"service", "mars"}, {"body", body}});
        CHECK(yes(r, "ok"));
        return str(r, "id");
    }
    int heard() { return b->status().counts.received; }
};

// The stored value of EMCON, as a program before this rule left it.
static void store_emcon_off(const fs::path& db) {
    sqlite3* d = nullptr;
    CHECK(sqlite3_open(db.c_str(), &d) == SQLITE_OK);
    CHECK(sqlite3_exec(d, "UPDATE meta SET value = '0' WHERE key LIKE '%emcon%'", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(d);
}

static void start_and_release(const fs::path& dir) {
    std::string id;
    {
        Pair p(dir);
        JsonValue s = call(*p.a, {{"cmd", "status"}});
        CHECK(yes(s, "emcon") && str(s, "emcon_cause") == "restart");
        id = p.send("ONE");
        settle();
        CHECK(p.heard() == 0 && count_of(call(*p.a, {{"cmd", "status"}}), "queued") == 1);
    }
    store_emcon_off(dir / "TEST-EA.db");
    Pair p(dir);
    settle();
    CHECK(yes(call(*p.a, {{"cmd", "emcon"}}), "emcon"));
    CHECK(p.heard() == 0);  // the message kept, and not sent
    int said = 0;
    for (auto& e : p.a->events(0, 1000)) said += e.text.find("EMCON is on because") != std::string::npos;
    CHECK(said == 2);  // one line for each start

    // No confirmation: the question only.
    JsonValue q = call(*p.a, {{"cmd", "emcon"}, {"on", "N"}});
    CHECK(yes(q, "ok") && yes(q, "emcon") && no(q, "released"));
    CHECK(num(q, "waiting") == 1 && num(q, "queued") == 1 && num(q, "written") == 0);
    CHECK(modes(q) == "acks/setting ");
    CHECK(str(q, "prepare_id").size() == 16);
    // A y with no question, a wrong id, an id with no answer, and a no.
    CHECK(yes(call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}}), "emcon"));
    CHECK(yes(call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}, {"prepare_id", "0000000000000000"}}), "emcon"));
    CHECK(no(call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"prepare_id", str(q, "prepare_id")}}), "ok"));
    CHECK(yes(call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "N"}, {"prepare_id", str(q, "prepare_id")}}), "emcon"));
    CHECK(p.a->emcon());

    // The count changed after the question: asked again, nothing released.
    p.send("TWO");
    JsonValue again = call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}, {"prepare_id", str(q, "prepare_id")}});
    CHECK(yes(again, "emcon") && no(again, "released") && yes(again, "changed") && num(again, "waiting") == 2);
    CHECK(str(again, "prepare_id") != str(q, "prepare_id"));
    // The modes changed after the question: the same.
    CHECK(yes(call(*p.a, {{"cmd", "bbs_set"}, {"machine_mode", "Y"}, {"routing", "Y"}}), "ok"));
    JsonValue m = call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}, {"prepare_id", str(again, "prepare_id")}});
    CHECK(yes(m, "changed") && modes(m) == "machine/setting auto_qsl/setting routing/setting acks/setting ");
    // One message in the place of another: the count is the same, the y is not.
    CHECK(yes(call(*p.a, {{"cmd", "cancel"}, {"id", id}}), "ok"));
    p.send("THREE");
    JsonValue swap = call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}, {"prepare_id", str(m, "prepare_id")}});
    CHECK(yes(swap, "changed") && num(swap, "waiting") == 2);
    settle();
    CHECK(p.heard() == 0);

    // The y: the messages go.
    JsonValue off = call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}, {"prepare_id", str(swap, "prepare_id")}});
    CHECK(yes(off, "ok") && no(off, "emcon") && str(off, "emcon_cause").empty());
    CHECK(wait_for([&] { return p.heard() == 2; }));

    // On is one step. An old y does not release a later EMCON.
    CHECK(yes(call(*p.a, {{"cmd", "emcon"}, {"on", "Y"}}), "emcon"));
    CHECK(str(call(*p.a, {{"cmd", "status"}}), "emcon_cause") == "operator");
    CHECK(yes(call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}, {"prepare_id", str(swap, "prepare_id")}}), "emcon"));
}

// The operator's y to a release is on its way, and EMCON on arrives first, on
// a station that is in EMCON already: the last order is on, so the station
// stays in it.
static void on_again_voids_the_question(const fs::path& dir) {
    Pair p(dir, false);
    for (const char* cause : {"restart", "operator"}) {
        JsonValue q = call(*p.a, {{"cmd", "emcon"}, {"on", "N"}});
        JsonValue on = call(*p.a, {{"cmd", "emcon"}, {"on", "Y"}});
        CHECK(yes(on, "emcon") && str(on, "emcon_cause") == cause);
        JsonValue y = call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}, {"prepare_id", str(q, "prepare_id")}});
        CHECK(yes(y, "emcon") && no(y, "released") && yes(y, "changed"));
        CHECK(str(y, "prepare_id").size() == 16 && str(y, "prepare_id") != str(q, "prepare_id"));
        CHECK(p.a->emcon());
        // The y to the new question releases.
        JsonValue off = call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}, {"prepare_id", str(y, "prepare_id")}});
        CHECK(no(off, "emcon"));
        CHECK(yes(call(*p.a, {{"cmd", "emcon"}, {"on", "Y"}}), "emcon"));  // now by an order
    }
}

// Nothing waits and nothing is automatic: still asked.
static void nothing_waits(const fs::path& dir) {
    Pair p(dir, false);
    JsonValue q = call(*p.a, {{"cmd", "emcon"}, {"on", "N"}});
    CHECK(yes(q, "emcon") && no(q, "released") && num(q, "waiting") == 0 && modes(q).empty());
    CHECK(no(call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}, {"prepare_id", str(q, "prepare_id")}}), "emcon"));
}

// Practice: `emcon` is the real station's in the two calls gale-key makes, and
// the operator's F11 there changes the practice station only.
static void practice(const fs::path& dir) {
    Pair p(dir);
    CHECK(yes(call(*p.a, {{"cmd", "training"}, {"on", "Y"}}), "on"));
    for (const char* cmd : {"emcon", "status"}) {
        JsonValue v = call(*p.a, {{"cmd", cmd}});
        CHECK(yes(v, "training") && yes(v, "emcon") && no(v, "practice_emcon") && str(v, "emcon_cause") == "restart");
    }
    JsonValue on = call(*p.a, {{"cmd", "emcon"}, {"on", "Y"}});
    CHECK(yes(on, "practice_emcon"));
    JsonValue q = call(*p.a, {{"cmd", "emcon"}, {"on", "N"}});
    CHECK(yes(q, "practice_emcon") && no(q, "released"));
    JsonValue off = call(*p.a, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}, {"prepare_id", str(q, "prepare_id")}});
    CHECK(no(off, "practice_emcon") && yes(off, "emcon"));
    CHECK(p.a->emcon());  // the real station: never touched
    // And the other way: the real station released, practice in EMCON.
    release_emcon(*p.a);
    CHECK(yes(call(*p.a, {{"cmd", "emcon"}, {"on", "Y"}}), "practice_emcon") && !p.a->emcon());
    CHECK(no(call(*p.a, {{"cmd", "status"}}), "emcon"));
    CHECK(yes(call(*p.a, {{"cmd", "training"}, {"on", "N"}}), "ok"));
    CHECK(!call(*p.a, {{"cmd", "status"}}).get("practice_emcon"));
}

// ---- the real program, killed ----

static std::string ask(uint16_t port, const std::string& line) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    std::string out;
    if (::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa) == 0) {
        const std::string l = line + "\n";
        if (::send(fd, l.data(), l.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(l.size())) {
            char buf[4096];
            ssize_t n;
            while (out.find('\n') == std::string::npos && (n = ::recv(fd, buf, sizeof buf, 0)) > 0) out.append(buf, n);
        }
    }
    ::close(fd);
    return out;
}
static JsonValue ask(uint16_t port, Fields kv) {
    JsonValue v;
    parse_json(ask(port, line_of(kv)), v);
    return v;
}
// Two free ports in a row: the pair's A and B (as test_rx_service_link).
static uint16_t free_port_pair() {
    for (int tries = 0; tries < 50; ++tries) {
        int s = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(s, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
        socklen_t len = sizeof sa;
        ::getsockname(s, reinterpret_cast<sockaddr*>(&sa), &len);
        uint16_t p = ntohs(sa.sin_port);
        ::close(s);
        if (p >= 65535) continue;
        int t = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in sb = sa;
        sb.sin_port = htons(static_cast<uint16_t>(p + 1));
        bool free = ::bind(t, reinterpret_cast<sockaddr*>(&sb), sizeof sb) == 0;
        ::close(t);
        if (free) return p;
    }
    return 0;
}
static pid_t launch(const std::string& exe, const fs::path& dir, uint16_t port, const std::string& tables) {
    pid_t pid = ::fork();
    if (pid) return pid;
    int lf = ::open((dir / "log").c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    ::dup2(lf, 1);
    ::dup2(lf, 2);
    std::vector<std::string> a = {exe, "--loopback-pair", "TEST-KA,TEST-KB", "--loopback-bps", "0", "--db-dir",
                                  (dir / "db").string(), "--api-port", std::to_string(port), "--services-dir", tables,
                                  "--services-unlocked", "--services", "mars", "--rx-service", "mars"};
    std::vector<char*> av;
    for (auto& s : a) av.push_back(s.data());
    av.push_back(nullptr);
    ::execv(exe.c_str(), av.data());
    _exit(127);
}
static void killed(const std::string& exe, const fs::path& dir) {
    fs::create_directories(dir);
    const std::string tables = test_services_dir();
    const uint16_t port = free_port_pair();
    CHECK(port != 0);
    if (!port) return;
    auto up = [&] { return yes(ask(port, {{"cmd", "status"}}), "ok") && yes(ask(port + 1, {{"cmd", "status"}}), "ok"); };
    auto stop = [](pid_t pid) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, nullptr, 0);
    };
    auto release = [&](uint16_t at) {
        JsonValue q = ask(at, {{"cmd", "emcon"}, {"on", "N"}});
        return no(ask(at, {{"cmd", "emcon"}, {"on", "N"}, {"confirm", "Y"}, {"prepare_id", str(q, "prepare_id")}}), "emcon");
    };
    pid_t pid = launch(exe, dir, port, tables);
    CHECK(wait_for(up, 15000));
    CHECK(yes(ask(port, {{"cmd", "status"}}), "emcon"));  // a new installation
    CHECK(release(port));
    CHECK(yes(ask(port, {{"cmd", "emcon"}, {"on", "Y"}}), "emcon"));
    CHECK(yes(ask(port, {{"cmd", "send"}, {"to", "TEST-KB"}, {"service", "mars"}, {"body", "KEPT"}}), "ok"));
    stop(pid);
    store_emcon_off(dir / "db" / "TEST-KA.db");
    pid = launch(exe, dir, port, tables);
    CHECK(wait_for(up, 15000));
    settle();
    JsonValue s = ask(port, {{"cmd", "status"}});
    CHECK(yes(s, "emcon") && str(s, "emcon_cause") == "restart" && count_of(s, "queued") == 1);
    CHECK(count_of(ask(port + 1, {{"cmd", "status"}}), "received") == 0);
    CHECK(release(port));
    CHECK(wait_for([&] { return count_of(ask(port + 1, {{"cmd", "status"}}), "received") == 1; }));
    stop(pid);
}

int main(int, char** argv) {
    const fs::path dir = fs::temp_directory_path() / ("pna_emcon_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    start_and_release(dir / "start");
    nothing_waits(dir / "idle");
    on_again_voids_the_question(dir / "again");
    practice(dir / "practice");
    killed((fs::absolute(argv[0]).parent_path() / "appliance-core").string(), dir / "killed");
    fs::remove_all(dir);
    return check::report("test_emcon");
}
