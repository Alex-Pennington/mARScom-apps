// First start and hand-entered channels.
//
// 1. A box out of the can has no call: appliance-core answers setup calls on
//    its API port, takes the call, makes the station keys and card, and the
//    station starts. Nothing touches the settings file; a station given in
//    the settings wins; the next start skips setup.
// 2. A region with no documents enters its frequency card by hand
//    (channel_put). The frequency never comes back in a reply or the log,
//    and it rides in a member's bundle sealed to that member's card.
//
// Calls and keys are made up. The frequencies are public time-signal ones.
#include "../src/api_server.h"
#include "../src/channels.h"
#include "../src/core.h"
#include "../src/first_start.h"
#include "../src/json.h"
#include "../src/keys.h"
#include "../src/loopback_modem.h"
#include "../src/net.h"
#include "../src/ops.h"
#include "../src/station.h"
#include "../src/web_server.h"
#include "check.h"
#include "services_fixture.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <thread>
#include <unistd.h>

using namespace pna;

// A frequency left in text shows as a number of its own (5000, 5000.0,
// 5000000). Digits inside a key, signature or sealed block don't count.
static bool leaks(const std::string& text, const std::string& needle) {
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
        // A number standing alone: not the start of a longer one (a date-time
        // group such as 250012Z holds 2500).
        const size_t end = at + needle.size();
        if (std::isdigit(static_cast<unsigned char>(needle.back())) && end < text.size() &&
            std::isdigit(static_cast<unsigned char>(text[end])))
            continue;
        if (at == 0) return true;
        unsigned char before = static_cast<unsigned char>(text[at - 1]);
        if (!std::isalnum(before) && before != '+' && before != '/') return true;
    }
    return false;
}

namespace fs = std::filesystem;

static const std::string kBuild = PNA_BUILD_DIR;

static bool wait_for(const std::function<bool()>& cond, int ms = 8000) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return cond();
}

static uint16_t free_port() {
    int s = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(s, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
    socklen_t len = sizeof sa;
    ::getsockname(s, reinterpret_cast<sockaddr*>(&sa), &len);
    uint16_t p = ntohs(sa.sin_port);
    ::close(s);
    return p;
}

static JsonValue parse(const std::string& reply) {
    JsonValue v;
    parse_json(reply, v);
    return v;
}
static bool ok(const JsonValue& v) {
    const JsonValue* o = v.get("ok");
    return o && o->type == JsonValue::Type::Bool && o->b;
}
static bool yes(const JsonValue& v, const char* k) {
    const JsonValue* o = v.get(k);
    return o && o->type == JsonValue::Type::Bool && o->b;
}
static std::string str(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::String ? x->s : "";
}
static double num(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::Number ? x->n : -1;
}

static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// The CLI, as a member would type it.
static std::string cli(uint16_t port, const std::string& args) {
    std::string cmd = kBuild + "/appliance-cli --port " + std::to_string(port) + " " + args + " 2>&1";
    std::string out;
    FILE* p = ::popen(cmd.c_str(), "r");
    if (!p) return out;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, n);
    ::pclose(p);
    return out;
}

static pid_t start_core(const fs::path& dir, uint16_t port, const std::vector<std::string>& extra, const fs::path& log) {
    // The fixture's service tables (made here, before the fork): valid means "has a table".
    const std::string tables = test_services_dir();
    pid_t pid = ::fork();
    if (pid == 0) {
        int lf = ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
        ::dup2(lf, 1);
        ::dup2(lf, 2);
        std::string exe = kBuild + "/appliance-core";
        std::vector<std::string> a = {exe, "--db-dir", dir.string(), "--api-port", std::to_string(port),
                                      "--link", "appa", "--appa-port", std::to_string(free_port()),
                                      "--services-dir", tables, "--services-unlocked"};
        a.insert(a.end(), extra.begin(), extra.end());
        std::vector<char*> av;
        for (auto& s : a) av.push_back(const_cast<char*>(s.c_str()));
        av.push_back(nullptr);
        ::execv(exe.c_str(), av.data());
        _exit(127);
    }
    return pid;
}
static void stop_core(pid_t pid) {
    if (pid <= 0) return;
    ::kill(pid, SIGTERM);
    int st = 0;
    for (int i = 0; i < 100 && ::waitpid(pid, &st, WNOHANG) == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ::kill(pid, SIGKILL);
    ::waitpid(pid, &st, 0);
}

// ---------------------------------------------------------------- setup calls

static void setup_calls(const fs::path& dir) {
    fs::path d = dir / "unit";
    int64_t now = static_cast<int64_t>(std::time(nullptr));
    std::string call;
    JsonValue r = parse(first_start::handle(d.string(), now, R"({"cmd":"setup_status"})", &call));
    CHECK(ok(r) && yes(r, "setup_needed") && str(r, "next").find("setup_station") != std::string::npos);
    // The ten steps: with walk Y alone, and never in the reply of status.
    r = parse(first_start::handle(d.string(), now, R"({"cmd":"setup_status","walk":"Y"})", &call));
    CHECK(r.get("ok") && r.get("ok")->b && r.get("walk") && r.get("walk")->is_object());
    for (const char* bad : {R"("maybe")", R"("N")", R"("")", "true"}) {
        r = parse(first_start::handle(d.string(), now, std::string(R"({"cmd":"setup_status","walk":)") + bad + "}", &call));
        CHECK(r.get("ok") && !r.get("ok")->b && !r.get("walk"));
    }
    r = parse(first_start::handle(d.string(), now, R"({"cmd":"status","walk":"Y"})", &call));
    CHECK(r.get("ok") && r.get("ok")->b && !r.get("walk"));
    r = parse(first_start::handle(d.string(), now, R"({"cmd":"send","service":"mars","to":"X","text":"HI"})", &call));
    CHECK(!ok(r) && str(r, "error").find("setup_station") != std::string::npos);
    for (auto* bad : {"", "ALL", "STA B", "A_B", "WAY-TOO-LONG-A-CALL"}) {
        r = parse(first_start::handle(d.string(), now, std::string(R"({"cmd":"setup_station","call":")") + bad + "\"}", &call));
        CHECK(!ok(r) && call.empty());
    }
    // What the message rules refuse as a call sign: under 3, over 12, no
    // letter, '-' first or last.
    for (auto* bad : {"A", "A1", "ABCDEFGHIJ123", "1234", "-AB1", "AB1-"}) {
        r = parse(first_start::handle(d.string(), now, std::string(R"({"cmd":"setup_station","call":")") + bad + "\"}", &call));
        CHECK(!ok(r) && call.empty() && str(r, "error").find("3 to 12") != std::string::npos);
        r = parse(first_start::handle(d.string(), now, std::string(R"({"cmd":"form_check","form":"SETUP","call":")") + bad + "\"}", &call));
        CHECK(ok(r) && !yes(r, "ready"));
    }
    for (auto* good : {"A1B", "ABCDEFGHIJ12", "STA-B"}) CHECK(first_start::core_setup().call.takes(good));
    r = parse(first_start::handle(d.string(), now, R"({"cmd":"setup_status"})", &call));
    CHECK(str(r, "next").find("3 to 12") != std::string::npos);
    // A byte that is not UTF-8 does not come back as it is (network#16).
    const std::string back = first_start::handle(d.string(), now, "{\"cmd\":\"setup_station\",\"call\":\"A\xff" "B\"}", &call);
    CHECK(web::valid_utf8(back) && back.find("\xef\xbf\xbd") != std::string::npos && call.empty());
    std::string saved;
    CHECK(!first_start::saved_call(d.string(), saved));
    // A station that was set up with a call that the rule now refuses keeps it.
    fs::path old = dir / "old";
    fs::create_directories(old);
    std::ofstream(first_start::call_file(old.string())) << "AB\n";
    CHECK(first_start::saved_call(old.string(), saved) && saved == "AB");
    saved.clear();
    r = parse(first_start::handle(d.string(), now, R"({"cmd":"setup_station","call":"sta-b"})", &call));
    CHECK(ok(r) && call == "STA-B" && str(r, "call") == "STA-B" && yes(r, "keys_made"));
    CHECK(str(r, "card").find("PNA STATION CARD 1") == 0 && str(r, "fingerprint").size() == 19);
    CHECK(first_start::saved_call(d.string(), saved) && saved == "STA-B");
    station::Identity id;
    bool exists = false;
    CHECK(station::load_identity((d / "STA-B.id").string(), id, &exists, nullptr) && exists && id.station == "STA-B");
    CHECK(station::fingerprint(station::card_of(id)) == str(r, "fingerprint"));
    // Set once: a second call is refused, and the keys stay.
    std::string again;
    r = parse(first_start::handle(d.string(), now, R"({"cmd":"setup_station","call":"STA-Z"})", &again));
    CHECK(!ok(r) && again.empty() && str(r, "error").find("already set to STA-B") != std::string::npos);
    r = parse(first_start::handle(d.string(), now, R"({"cmd":"setup_status"})", &again));
    CHECK(ok(r) && !yes(r, "setup_needed") && str(r, "call") == "STA-B");
}

// ---------------------------------------------------------------- the setup port

// A client of the setup port that never waits without an end.
struct Peer {
    int fd = -1;
    std::string buf;
    explicit Peer(uint16_t port) {
        wait_for([&] { return (fd = tcp_connect("127.0.0.1", port, 1000)) >= 0; });
    }
    ~Peer() { drop(); }
    Peer(const Peer&) = delete;
    void drop() { close_fd(fd); }
    // The next reply line, or "" when none comes in `ms`.
    std::string line(int ms) {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        size_t nl;
        while ((nl = buf.find('\n')) == std::string::npos) {
            if (std::chrono::steady_clock::now() >= end) return "";
            int r = wait_readable(fd, 50);
            if (r < 0 || (r == 1 && read_some(fd, buf) <= 0)) return "";
        }
        std::string out = buf.substr(0, nl);
        buf.erase(0, nl + 1);
        return out;
    }
    std::string ask(const std::string& req, int ms = 5000) {
        if (!send_all(fd, req + "\n")) return "";
        return line(ms);
    }
    // True when the port closes this connection within `ms`.
    bool closed(int ms) {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end)
            if (wait_readable(fd, 50) == 1 && read_some(fd, buf) <= 0) return true;
        return false;
    }
};

static const std::string kStatus = R"({"cmd":"setup_status"})";

static void setup_port(const fs::path& dir) {
    fs::path d = dir / "port";
    const uint16_t port = free_port();
    std::atomic<bool> stop{false}, done{false};
    bool opened = false;
    std::string call;
    std::thread server([&] {
        call = first_start::serve(d.string(), port, &stop, &opened);
        done = true;
    });
    {
        // A asks every 2 seconds and stays; B is answered all the same.
        Peer a(port);
        CHECK(ok(parse(a.ask(kStatus))));
        std::atomic<bool> enough{false};
        std::thread busy([&] {
            while (!enough) {
                a.ask(kStatus);
                for (int i = 0; i < 40 && !enough; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        });
        Peer b(port);
        CHECK(ok(parse(b.ask(kStatus, 5000))));
        enough = true;
        busy.join();
    }
    {
        // A client that sends and never reads holds up nobody.
        Peer deaf(port);
        std::string many;
        for (int i = 0; i < 2000; ++i) many += kStatus + "\n";
        std::thread flood([fd = deaf.fd, many] {
            for (int i = 0; i < 100; ++i)
                if (::send(fd, many.data(), many.size(), MSG_NOSIGNAL | MSG_DONTWAIT) < 0)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
        });
        flood.join();
        Peer b(port);
        CHECK(ok(parse(b.ask(kStatus, 5000))));
    }
    {
        // A silent client is dropped.
        Peer quiet(port);
        CHECK(ok(parse(quiet.ask(kStatus))));
        CHECK(quiet.closed(14000));
    }
    {
        // Every place taken: one more gets in, and the one idle longest goes.
        std::vector<std::unique_ptr<Peer>> held;
        for (size_t i = 0; i < first_start::kSetupClients; ++i) {
            held.push_back(std::make_unique<Peer>(port));
            CHECK(ok(parse(held.back()->ask(kStatus))));
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        Peer more(port);
        CHECK(ok(parse(more.ask(kStatus, 5000))));
        CHECK(held.front()->closed(2000));
        CHECK(ok(parse(held.back()->ask(kStatus))));
    }
    {
        // The call is set once: one reply, then the port closes and returns it.
        Peer idle(port), a(port);
        const std::string set = R"({"cmd":"setup_station","call":"STA-B"})";
        JsonValue r = parse(a.ask(set + "\n" + set, 10000));
        CHECK(ok(r) && str(r, "call") == "STA-B" && !str(r, "card").empty());
        CHECK(a.line(3000).empty());
        CHECK(wait_for([&] { return done.load(); }, 5000));
    }
    stop = true;
    server.join();
    CHECK(opened && call == "STA-B");
}

// ---------------------------------------------------------------- the real service

static void first_start_service(const fs::path& dir) {
    fs::path d = dir / "can";
    fs::create_directories(d);
    fs::path log = dir / "core.log";
    uint16_t port = free_port();
    pid_t pid = start_core(d, port, {}, log);
    CHECK(wait_for([&] { return slurp(log).find("waiting for setup_station") != std::string::npos; }));

    // What the box needs, then its call, from the CLI.
    std::string out = cli(port, "setup");
    JsonValue r = parse(out);
    CHECK(ok(r) && yes(r, "setup_needed"));
    out = cli(port, "status");
    CHECK(parse(out).get("setup_needed") && yes(parse(out), "setup_needed"));
    // The same, as the setup form gale-term draws: only SETUP is open.
    r = parse(cli(port, "form"));
    const JsonValue* fl = r.get("forms");
    CHECK(ok(r) && fl && fl->is_array() && fl->arr.size() == 1 && str(fl->arr[0], "id") == "SETUP");
    r = parse(cli(port, "form check SETUP call=ALL"));
    CHECK(ok(r) && !yes(r, "ready"));
    out = cli(port, "setup sta-b");
    r = parse(out);
    CHECK(ok(r) && str(r, "call") == "STA-B" && !str(r, "fingerprint").empty());
    const std::string fp = str(r, "fingerprint");

    // The station starts on the same port with that call and those keys.
    CHECK(wait_for([&] { return str(parse(cli(port, "status")), "station") == "STA-B"; }));
    r = parse(cli(port, "station card"));
    CHECK(ok(r) && str(r, "fingerprint") == fp);
    // SETTINGS shows that call (#73), and gale-key's file is as it was: no call.
    const auto shows_call = [&] {
        const JsonValue s = parse(cli(port, "api settings_list"));
        const JsonValue* rows = s.get("settings");
        if (rows)
            for (const JsonValue& row : rows->arr)
                if (str(row, "key") == "station") return str(row, "value") == "STA-B" && str(row, "source") == "first start";
        return false;
    };
    CHECK(shows_call());

    // A frequency card by hand: no frequency in any reply or the log.
    std::string all;
    // Labels only: channels by their label entries; an old-style frequency, --mode
    // or --unit the CLI is given is never sent.
    all += cli(port, "channels add p1 5000.0 --mode USB --use PRIMARY --service mars");
    all += cli(port, "channels add P2 --use SECONDARY --service mars");
    all += cli(port, "channels add S1 --use SCAN --service mars --label SCAN-1");
    // And by the channel form.
    std::string shown = cli(port, "form fill CHANNEL name=t1 use=TIME service=mars");
    r = parse(cli(port, "form show CHANNEL name=T1"));
    CHECK(ok(r) && yes(r, "prefilled"));
    shown += cli(port, "form show CHANNEL name=T1");  // lists the units, so no MHZ check
    for (auto* never : {"3330", "5000"}) CHECK(!leaks(shown, never));
    r = parse(cli(port, "channels"));
    const JsonValue* chans = r.get("channels");
    CHECK(ok(r) && chans && chans->is_array() && chans->arr.size() == 4);
    all += cli(port, "channels");
for (auto* never : {"5000", "10000", "2500", "3330", "MHZ"}) CHECK(!leaks(all, never));
    stop_core(pid);
    std::string logged = slurp(log);
    CHECK(logged.find("channel P1 added by hand") != std::string::npos);
    for (auto* never : {"5000", "10000", "2500", "3330"}) CHECK(!leaks(logged, never));
    CHECK(logged.find("form CHANNEL submitted") != std::string::npos);

    // Setup wrote only its own files: the call, and the station's keys.
    CHECK(fs::exists(d / "station-call") && fs::exists(d / "STA-B.id"));
    for (auto& e : fs::directory_iterator(d)) CHECK(e.path().extension() != ".conf");

    // The next start skips setup and is the same station.
    fs::remove(log);
    pid = start_core(d, port, {}, log);
    CHECK(wait_for([&] { return str(parse(cli(port, "status")), "station") == "STA-B"; }));
    CHECK(slurp(log).find("waiting for setup_station") == std::string::npos);
    CHECK(str(parse(cli(port, "station card")), "fingerprint") == fp);
    CHECK(shows_call());
    stop_core(pid);

    // A station given in the settings (here, on the command line) wins.
    fs::remove(log);
    pid = start_core(d, port, {"--station", "STA-Q"}, log);
    CHECK(wait_for([&] { return str(parse(cli(port, "status")), "station") == "STA-Q"; }));
    stop_core(pid);

    // --check says what the first start will do, and isn't a problem.
    fs::path fresh = dir / "fresh";
    std::string chk = kBuild + "/appliance-core --check --db-dir " + fresh.string() + " --link appa 2>&1";
    FILE* p = ::popen(chk.c_str(), "r");
    std::string text;
    char buf[4096];
    size_t n;
    while (p && (n = std::fread(buf, 1, sizeof buf, p)) > 0) text.append(buf, n);
    int rc = p ? ::pclose(p) : -1;
    CHECK(text.find("first start asks for it") != std::string::npos && text.find("ready to run") != std::string::npos);
    CHECK(WIFEXITED(rc) && WEXITSTATUS(rc) == 0);
}

// ---------------------------------------------------------------- into a sealed bundle

static int64_t g_now = 0;

struct Box {
    std::unique_ptr<Core> core;
    std::shared_ptr<Ops> ops;
    std::string fp;
};

static Box open_box(const fs::path& dir, const std::string& call) {
    Box b;
    fs::create_directories(dir);
    std::string base = (dir / call).string();
    b.core = std::make_unique<Core>(on_mars_link(CoreConfig{call, base + ".db", 3, 1, true}), std::make_unique<LoopbackModem>(0));
    b.core->set_services(test_services());
    auto keys = std::make_shared<keys::Keyring>(base + ".keys");
    keys->set_clock([] { return g_now; });
    b.core->set_keyring(keys);
    b.ops = std::make_shared<Ops>(call, base + ".db");
    b.core->set_ops(b.ops);
    auto id = std::make_shared<station::Identity>();
    CHECK(station::make_identity(call, g_now, *id, nullptr));
    b.fp = station::fingerprint(station::card_of(*id));
    b.core->set_identity(id, base + ".id");
    start_released(*b.core);
    return b;
}

static std::string esc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if (c == '\n') {
            o += "\\n";
            continue;
        }
        o += c;
    }
    return o;
}
static JsonValue api(Core& c, std::initializer_list<std::pair<std::string, std::string>> kv, std::string* raw = nullptr) {
    std::string line = "{";
    bool first = true;
    for (auto& [k, v] : kv) {
        if (!first) line += ",";
        first = false;
        line += "\"" + k + "\":\"" + esc(v) + "\"";
    }
    line += "}";
    std::string reply = ApiServer::handle(c, line);
    if (raw) *raw = reply;
    return parse(reply);
}

static void hand_entered_into_bundle(const fs::path& dir) {
    g_now = static_cast<int64_t>(std::time(nullptr));
    Box A = open_box(dir / "hand", "NCS-A");
    Box B = open_box(dir / "hand", "STA-B");
    std::string raw;
    // Labels only: a channel by hand is its label entry. An older client's
    // frequency and mode are ignored, with a note, and never stored.
    JsonValue r = api(*A.core, {{"cmd", "channel_put"}, {"name", "p1"}, {"frequency", "5000.0"}, {"mode", "usb"}, {"use", "Primary"}, {"world", "mars"}}, &raw);
    CHECK(ok(r) && str(r, "name") == "P1" && str(r, "result") == "added" && !r.get("mode") && r.get("ignored"));
    CHECK(!leaks(raw, "5000"));
    auto p1 = A.ops->channels().get("P1");
    CHECK(p1 && p1->tuner_hz == 0 && p1->source == "ENTERED BY HAND" && p1->use == "PRIMARY");
    // The same again is "same", a frequency or not.
    r = api(*A.core, {{"cmd", "channel_put"}, {"name", "P1"}, {"frequency", "3330"}}, &raw);
    CHECK(ok(r) && str(r, "result") == "same" && !leaks(raw, "3330") && A.ops->channels().get("P1")->tuner_hz == 0);
    // What it refuses: a bad designator, a new channel with no service.
    CHECK(!ok(api(*A.core, {{"cmd", "channel_put"}, {"name", "P 2"}, {"service", "mars"}})));
    CHECK(!ok(api(*A.core, {{"cmd", "channel_put"}, {"name", "P2"}})));
    CHECK(!A.ops->channels().get("P2"));
    // A use that looks like a frequency isn't kept.
    r = api(*A.core, {{"cmd", "channel_put"}, {"name", "P2"}, {"use", "ALT 10000.0 KHZ"}, {"world", "mars"}}, &raw);
    CHECK(ok(r) && str(r, "use").empty() && !leaks(raw, "10000"));
    r = api(*A.core, {{"cmd", "channels_list"}}, &raw);
    CHECK(ok(r) && !leaks(raw, "5000") && !leaks(raw, "10000"));
    // A channel of another service never goes in this service's bundle.
    CHECK(ok(api(*A.core, {{"cmd", "channel_put"}, {"name", "A1"}, {"world", "amateur"}})));

    // B's bundle carries the channels' label entries, and no frequency.
    CHECK(ok(api(*A.core, {{"cmd", "card_import"}, {"text", station::format_card(*B.core->identity())}})));
    CHECK(ok(api(*A.core, {{"cmd", "card_check"}, {"station", "STA-B"}, {"fingerprint", B.fp}})));
    CHECK(ok(api(*B.core, {{"cmd", "card_import"}, {"text", station::format_card(*A.core->identity())}})));
    CHECK(ok(api(*B.core, {{"cmd", "card_check"}, {"station", "NCS-A"}, {"fingerprint", A.fp}})));
    r = api(*A.core, {{"cmd", "bundle_make"}, {"service", "mars"}, {"directory_only", "Y"}, {"for", "STA-B"}});
    CHECK(ok(r) && str(r, "frequencies") == "none_held" && num(r, "frequencies_sealed") == 0);
    std::string text = str(r, "text");
    CHECK(!leaks(text, "5000") && !leaks(text, "10000"));
    r = api(*B.core, {{"cmd", "bundle_load"}, {"service", "mars"}, {"text", text}});
    CHECK(ok(r) && str(r, "frequencies") != "opened" && r.get("need_frequency") && r.get("need_frequency")->arr.empty());
    CHECK(B.ops->channels().get("P1") && B.ops->channels().get("P1")->world == "mars");
    CHECK(B.ops->channels().get("P2") && B.ops->channels().get("P2")->tuner_hz == 0);
    CHECK(!B.ops->channels().get("A1"));
    A.core->stop();
    B.core->stop();
}

int main() {
    fs::path dir = fs::temp_directory_path() / ("pna_firststart_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    setup_calls(dir);
    setup_port(dir);
    first_start_service(dir);
    hand_entered_into_bundle(dir);
    fs::remove_all(dir);
    return check::report("test_firststart");
}
