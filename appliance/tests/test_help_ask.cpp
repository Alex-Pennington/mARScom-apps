// GUIDE's Ask (docs/api.md, help_ask; greybeard-ale #167): the question the
// core builds for the local help runner holds exactly the schema's fields; a
// snapshot field outside the list never appears; a runner that is not there
// answers not-reachable; the runner's answer comes back unchanged. The runner
// is a fake: a listener in this test.
//
// Calls and data are made up.
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/help_ask.h"
#include "../src/json.h"
#include "../src/loopback_modem.h"
#include "../src/settings.h"
#include "check.h"
#include "services_fixture.h"

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <netinet/in.h>
#include <set>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace pna;
namespace fs = std::filesystem;

namespace {

// A listener standing in for the runner: reads one POST, keeps its body,
// answers with `answer` (or says nothing at all, for the timeout).
struct FakeRunner {
    int fd = -1;
    int port = 0;
    std::string answer;
    int code = 200;
    bool silent = false;
    int silent_ms = 3000;  // how long a silent one holds the connection
    std::atomic<bool> closing{false};
    std::string path, body;
    std::atomic<int> asked{0};
    std::thread th;

    void start() {
        fd = ::socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
        ::listen(fd, 4);
        socklen_t len = sizeof a;
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
        port = ntohs(a.sin_port);
        th = std::thread([this] {
            for (;;) {
                int c = ::accept(fd, nullptr, nullptr);
                if (c < 0) return;
                std::string raw;
                char b[4096];
                size_t need = std::string::npos;
                for (;;) {
                    ssize_t n = ::recv(c, b, sizeof b, 0);
                    if (n <= 0) break;
                    raw.append(b, static_cast<size_t>(n));
                    size_t h = raw.find("\r\n\r\n");
                    if (h == std::string::npos) continue;
                    if (need == std::string::npos) {
                        size_t cl = raw.find("Content-Length: ");
                        need = h + 4 + (cl == std::string::npos ? 0 : std::stoul(raw.substr(cl + 16)));
                    }
                    if (raw.size() >= need) break;
                }
                size_t h = raw.find("\r\n\r\n");
                if (raw.compare(0, 5, "POST ") == 0 && h != std::string::npos) {
                    path = raw.substr(5, raw.find(' ', 5) - 5);
                    body = raw.substr(h + 4);
                }
                ++asked;
                if (silent) {
                    for (int t = 0; t < silent_ms && !closing; t += 50) std::this_thread::sleep_for(std::chrono::milliseconds(50));
                } else {
                    std::string r = "HTTP/1.0 " + std::to_string(code) + " X\r\nContent-Type: application/json\r\nContent-Length: " +
                                    std::to_string(answer.size()) + "\r\n\r\n" + answer;
                    ::send(c, r.data(), r.size(), MSG_NOSIGNAL);
                }
                ::close(c);
            }
        });
    }
    void stop() {
        closing = true;
        if (fd >= 0) {
            ::shutdown(fd, SHUT_RDWR);
            ::close(fd);
        }
        if (th.joinable()) th.join();
    }
};

std::set<std::string> keys_of(const JsonValue& v) {
    std::set<std::string> k;
    for (auto& kv : v.obj) k.insert(kv.first);
    return k;
}

JsonValue parsed(const std::string& t) {
    JsonValue v;
    CHECK(parse_json(t, v));
    return v;
}

std::string quoted(const std::string& s) { return json_escape(s); }

// The screen as gale-web sends it, with fields the schema does not list.
const std::string kScreen =
    R"({"id":"MSG-INBOX","lines":["In Box","2 new"],"elements":[{"testid":"inbox-list","text":"Messages","hidden":"X1"},)"
    R"({"testid":"btn-open","text":""}],"cursor":"SECRET-CURSOR","scroll":4})";

const std::string kAnswer =
    R"({"version":"1","question_id":"q-1","status":"answered","lines":["Press Enter to open it."],)"
    R"("highlights":[{"testid":"btn-open","step":1}],)"
    R"("draft_issue":{"template":"02-feature-request.yml","fields":{"summary":"a thing"}}})";

void question_shape() {
    help::Facts f;
    f.build = "abc1234";
    f.version = "v1";
    f.profile = "new";
    f.language = "en";
    f.emcon = "off";
    f.services = {"amateur", "mars"};
    f.radios = {"RADIO-A"};
    f.receivers = {"RADIO-A", "RADIO-B"};
    f.errors = {"modem not ready"};
    std::string q, why;
    CHECK(help::build_question("alpha-07", 1700000000, "How do I open it?", kScreen, f, &q, &why));
    JsonValue v = parsed(q);
    CHECK(v.is_object());
    // Exactly the schema's fields, at every level.
    CHECK(keys_of(v) == (std::set<std::string>{"version", "unit", "asked_at", "question", "screen", "station"}));
    CHECK(v.get("version")->s == "1" && v.get("unit")->s == "alpha-07");
    CHECK(v.get("asked_at")->s == "2023-11-14T22:13:20Z");
    CHECK(v.get("question")->s == "How do I open it?");
    const JsonValue* sc = v.get("screen");
    CHECK(sc && keys_of(*sc) == (std::set<std::string>{"id", "lines", "elements"}));
    CHECK(sc->get("lines")->arr.size() == 2 && sc->get("elements")->arr.size() == 2);
    for (auto& e : sc->get("elements")->arr) CHECK(keys_of(e) == (std::set<std::string>{"testid", "text"}));
    const JsonValue* st = v.get("station");
    CHECK(st && keys_of(*st) == (std::set<std::string>{"build", "version", "profile", "language", "services", "emcon",
                                                        "radios", "receivers", "errors"}));
    CHECK(st->get("services")->arr.size() == 2 && st->get("receivers")->arr.size() == 2);
    // A snapshot field outside the list never appears.
    CHECK(q.find("SECRET-CURSOR") == std::string::npos && q.find("cursor") == std::string::npos);
    CHECK(q.find("hidden") == std::string::npos && q.find("X1") == std::string::npos && q.find("scroll") == std::string::npos);
    // Empty lists stay lists.
    help::Facts none;
    CHECK(help::build_question("har", 0, "q", R"({"id":"A","lines":[],"elements":[]})", none, &q, &why));
    v = parsed(q);
    CHECK(v.get("station")->get("errors")->is_array() && v.get("screen")->get("lines")->is_array());
    // Refused: an empty question, a screen that has not the shape.
    CHECK(!help::build_question("har", 0, "", kScreen, none, &q, &why));
    CHECK(!help::build_question("har", 0, "q", "not json", none, &q, &why));
    CHECK(!help::build_question("har", 0, "q", R"({"id":"","lines":[],"elements":[]})", none, &q, &why));
    CHECK(!help::build_question("har", 0, "q", R"({"id":"A","lines":[1],"elements":[]})", none, &q, &why));
    CHECK(!help::build_question("har", 0, "q", R"({"id":"A","lines":[],"elements":[{"testid":"","text":""}]})", none, &q, &why));

    // What the core gathers itself is scrubbed: a frequency, a call-like word.
    CHECK(help::scrub("tuned 7.102 MHz for TEST-A1") == "tuned [x] for TEST-[x]");
    CHECK(help::scrub("modem not ready") == "modem not ready");
    // Radio and receiver models are configured data: kept whole, control
    // characters stripped, a frequency pattern still removed.
    CHECK(help::model_name("FT-897D") == "FT-897D");
    CHECK(help::model_name("RSPdx-R2") == "RSPdx-R2");
    CHECK(help::model_name("IC-746PRO") == "IC-746PRO");
    CHECK(help::model_name("FT-8\x01" "57") == "FT-8 57");
    CHECK(help::model_name("RSP2 7.102 MHz") == "RSP2 [x]");
    CHECK(help::model_name(std::string(200, 'a'), 80).size() == 80);
    help::Facts mf;
    mf.radios = {help::model_name("FT-897D")};
    mf.receivers = {help::model_name("FT-897D"), help::model_name("RSP2")};
    CHECK(help::build_question("har", 0, "q", kScreen, mf, &q, &why));
    v = parsed(q);
    CHECK(v.get("station")->get("radios")->arr[0].s == "FT-897D");
    CHECK(v.get("station")->get("receivers")->arr[0].s == "FT-897D");
    CHECK(v.get("station")->get("receivers")->arr[1].s == "RSP2");
    // An error line keeps the full scrub.
    mf.errors = {help::scrub("station controller: FT-897D 7.102 MHz fault")};
    CHECK(mf.errors[0] == "station controller: FT-[x] [x] fault");
}

void ask_through_core() {
    fs::path dir = fs::temp_directory_path() / ("pna_help_ask_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto modem = std::make_unique<LoopbackModem>(0);
    CoreConfig cfg{"TEST-HELP", (dir / "h.db").string(), 3, 1, true};
    Core core(cfg, std::move(modem));
    core.set_services(test_services());
    start_released(core);

    FakeRunner runner;
    runner.answer = kAnswer;
    runner.start();

    auto set = [&](std::map<std::string, std::string> cfgm) {
        settings::Start st;
        st.db_dir = dir.string();
        st.gale_dir = dir.string();
        st.config = std::move(cfgm);
        settings::init(st);
    };
    const std::string call = R"({"cmd":"help_ask","question":"How do I open it?","screen":")" + quoted(kScreen) + "\"}";

    // No help-unit line, or one the runner would refuse (a call sign, an old
    // station word): the runner is asked all the same, as alpha-1.
    runner.answer = kAnswer;
    set({{"help-runner", "127.0.0.1:" + std::to_string(runner.port)}});
    JsonValue r = parsed(ApiServer::handle(core, call));
    CHECK(r.get("ok")->b && runner.asked == 1 && parsed(runner.body).get("unit")->s == "alpha-1");
    for (const char* old : {"TEST-HELP", "har", "alpha-", "alpha-x"}) {
        set({{"help-unit", old}, {"help-runner", "127.0.0.1:" + std::to_string(runner.port)}});
        r = parsed(ApiServer::handle(core, call));
        CHECK(r.get("ok")->b && parsed(runner.body).get("unit")->s == "alpha-1");
    }
    runner.asked = 0;

    // The answer comes back as the runner gave it, member for member.
    set({{"help-unit", "alpha-07"}, {"help-runner", "127.0.0.1:" + std::to_string(runner.port)}});
    const std::string before_msgs = ApiServer::handle(core, R"({"cmd":"list","dir":"out"})");
    r = parsed(ApiServer::handle(core, call));
    CHECK(runner.asked == 1 && runner.path == "/ask");
    CHECK(r.get("ok") && r.get("ok")->b);
    JsonValue want = parsed(kAnswer);
    for (auto& kv : want.obj) {
        const JsonValue* got = r.get(kv.first);
        CHECK(got && json_text(*got) == json_text(kv.second));
    }
    // What the runner was asked: the schema's fields, unit and screen as sent.
    JsonValue q = parsed(runner.body);
    CHECK(keys_of(q) == (std::set<std::string>{"version", "unit", "asked_at", "question", "screen", "station"}));
    CHECK(q.get("unit")->s == "alpha-07" && q.get("question")->s == "How do I open it?");
    CHECK(runner.body.find("SECRET-CURSOR") == std::string::npos && runner.body.find("TEST-HELP") == std::string::npos);
    CHECK(q.get("station")->get("emcon")->s == "off");
    CHECK(q.get("station")->get("services")->arr.size() == 2);
    // Read only: nothing was queued or written.
    CHECK(ApiServer::handle(core, R"({"cmd":"list","dir":"out"})") == before_msgs);

    // The runner's own not-reachable and refused pass through.
    runner.answer = R"({"version":"1","question_id":"q-2","status":"refused","lines":["No."]})";
    r = parsed(ApiServer::handle(core, call));
    CHECK(r.get("status")->s == "refused" && r.get("lines")->arr[0].s == "No.");
    // A runner that rejects the question's shape (4xx): refused, no words of the core's own.
    runner.code = 400;
    runner.answer = R"({"error":"x"})";
    r = parsed(ApiServer::handle(core, call));
    CHECK(r.get("status")->s == "refused" && r.get("lines")->arr.empty());
    // Not an answer: not-reachable.
    runner.code = 200;
    runner.answer = "<html>";
    r = parsed(ApiServer::handle(core, call));
    CHECK(r.get("status")->s == "not-reachable");
    runner.stop();

    // A closed port: nothing is installed or nothing runs, and the core says so.
    r = parsed(ApiServer::handle(core, call));
    CHECK(!r.get("ok")->b && r.get("error")->s ==
                                 "Ask is not installed on this station, or it is not running. "
                                 "See https://github.com/Alex-Pennington/mARScom-ask");

    // A runner that never answers: not-reachable at the timeout.
    FakeRunner slow;
    slow.silent = true;
    slow.start();
    set({{"help-unit", "har"}, {"help-runner", "127.0.0.1:" + std::to_string(slow.port)}, {"help-timeout-s", "1"}});
    const auto t0 = std::chrono::steady_clock::now();
    r = parsed(ApiServer::handle(core, call));
    const auto took = std::chrono::steady_clock::now() - t0;
    CHECK(r.get("status")->s == "not-reachable");
    CHECK(took < std::chrono::milliseconds(2500));
    slow.stop();

    FakeRunner runner2;
    runner2.answer = kAnswer;
    runner2.start();
    // Threads (#167): thread and choice are forwarded; the answer's thread and choices come back unchanged.
    set({{"help-unit", "alpha-07"}, {"help-runner", "127.0.0.1:" + std::to_string(runner2.port)}});
    const std::string tcall = R"({"cmd":"help_ask","question":"The first one","thread":"t-AB_12","choice":2,"screen":")" +
                              quoted(kScreen) + "\"}";
    runner2.answer = R"({"version":"1","question_id":"q-9","status":"answered","thread":"t-AB_12","lines":["Which?"],"choices":[{"n":1,"label":"One"},{"n":2,"label":"Two"}]})";
    r = parsed(ApiServer::handle(core, tcall));
    CHECK(runner2.asked == 1);
    JsonValue tq = parsed(runner2.body);
    CHECK(keys_of(tq) == (std::set<std::string>{"version", "unit", "asked_at", "question", "thread", "choice", "screen", "station"}));
    CHECK(tq.get("thread")->s == "t-AB_12" && tq.get("choice")->n == 2 && tq.get("question")->s == "The first one");
    CHECK(r.get("thread") && r.get("thread")->s == "t-AB_12");
    CHECK(r.get("choices") && json_text(*r.get("choices")) == json_text(*parsed(runner2.answer).get("choices")));
    // A thread alone is forwarded without a choice.
    r = parsed(ApiServer::handle(core, R"({"cmd":"help_ask","question":"more","thread":"t1","screen":")" + quoted(kScreen) + "\"}"));
    tq = parsed(runner2.body);
    CHECK(runner2.asked == 2 && tq.get("thread")->s == "t1" && !tq.get("choice"));
    // An old-style call carries neither.
    r = parsed(ApiServer::handle(core, call));
    tq = parsed(runner2.body);
    CHECK(runner2.asked == 3 && !tq.get("thread") && !tq.get("choice"));
    // Bad thread, bad choice, choice without thread: refused, the runner is not asked.
    const std::string tail = R"(,"screen":")" + quoted(kScreen) + "\"}";
    for (const char* bad : {R"({"cmd":"help_ask","question":"q","thread":"a b")", R"({"cmd":"help_ask","question":"q","thread":"a/b")",
                            R"({"cmd":"help_ask","question":"q","thread":"x\u00e9")",
                            R"({"cmd":"help_ask","question":"q","thread":"t","choice":0)", R"({"cmd":"help_ask","question":"q","thread":"t","choice":10)",
                            R"({"cmd":"help_ask","question":"q","thread":"t","choice":"x")",
                            R"({"cmd":"help_ask","question":"q","choice":3)"}) {
        r = parsed(ApiServer::handle(core, std::string(bad) + tail));
        CHECK(r.get("ok") && !r.get("ok")->b);
    }
    r = parsed(ApiServer::handle(core, R"({"cmd":"help_ask","question":"q","thread":")" + std::string(65, 'a') + "\"" + tail));
    CHECK(!r.get("ok")->b);
    r = parsed(ApiServer::handle(core, R"({"cmd":"help_ask","question":"q","thread":")" + std::string(64, 'a') + "\"" + tail));
    CHECK(r.get("ok")->b && runner2.asked == 4);
    runner2.stop();

    // A bad snapshot is refused before anything is sent.
    set({{"help-unit", "har"}});
    r = parsed(ApiServer::handle(core, R"({"cmd":"help_ask","question":"q","screen":"nope"})"));
    CHECK(!r.get("ok")->b);
    r = parsed(ApiServer::handle(core, R"({"cmd":"help_ask","question":"q"})"));
    CHECK(!r.get("ok")->b);

    core.stop();
    fs::remove_all(dir);
}

// A port nothing listens on: bound once, then let go.
int free_port() {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    socklen_t len = sizeof a;
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
    ::close(fd);
    return ntohs(a.sin_port);
}

// The first of two ports nothing listens on, p and p + 1, for the two stations
// of a loopback pair: both bound at one time, then let go.
int free_pair() {
    for (;;) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof a;
        const int first = ::socket(AF_INET, SOCK_STREAM, 0);
        ::bind(first, reinterpret_cast<sockaddr*>(&a), sizeof a);
        ::getsockname(first, reinterpret_cast<sockaddr*>(&a), &len);
        const int port = ntohs(a.sin_port);
        a.sin_port = htons(static_cast<uint16_t>(port + 1));
        const int second = ::socket(AF_INET, SOCK_STREAM, 0);
        const bool both = port > 0 && port < 65535 && ::bind(second, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
        ::close(first);
        ::close(second);
        if (both) return port;
    }
}

// The real program: a question is open on a runner that never answers, and a
// stop (SIGTERM, as systemd sends it) ends the program all the same.
void stop_with_a_question_open() {
    fs::path dir = fs::temp_directory_path() / ("pna_help_ask_stop_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    FakeRunner runner;
    runner.silent = true;
    runner.silent_ms = 60000;  // never, for this test
    runner.start();
    const std::string bin = std::string(PNA_BUILD_DIR) + "/appliance-core";
    const std::string services = std::string(PNA_SOURCE_DIR) + "/tests/fixtures/services";
    const std::string addr = "127.0.0.1:" + std::to_string(runner.port);
    const std::string db = dir.string(), log = (dir / "core.log").string();
    auto pause = [] { std::this_thread::sleep_for(std::chrono::milliseconds(50)); };
    // Another program can take a port between free_pair() and the start, so a
    // start counts only when the program's own log names its second API port;
    // one that ends before that is tried again on another pair.
    int api = 0;
    pid_t pid = -1;
    bool up = false;
    for (int attempt = 0; attempt < 5 && !up; ++attempt) {
        api = free_pair();
        const std::string port = std::to_string(api), ready = "API on 127.0.0.1:" + std::to_string(api + 1);
        const int out = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        CHECK(out >= 0);
        pid = ::fork();
        if (pid == 0) {
            ::dup2(out, STDOUT_FILENO);
            ::execl(bin.c_str(), bin.c_str(), "--loopback-pair", "TEST-A,TEST-B", "--db-dir", db.c_str(), "--api-port",
                    port.c_str(), "--services-dir", services.c_str(), "--help-unit", "alpha-1", "--help-runner",
                    addr.c_str(), static_cast<char*>(nullptr));
            ::_exit(127);
        }
        ::close(out);
        CHECK(pid > 0);
        bool gone = false;
        for (int i = 0; i < 200 && !up && !gone; ++i) {
            std::ifstream in(log);
            const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            up = text.find(ready) != std::string::npos;
            if (!up && !(gone = ::waitpid(pid, nullptr, WNOHANG) == pid)) pause();
        }
        if (!up && !gone) ::kill(pid, SIGKILL), ::waitpid(pid, nullptr, 0);
    }
    CHECK(up);
    if (!up) {
        runner.stop();
        fs::remove_all(dir);
        return;
    }

    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<uint16_t>(api));
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    CHECK(::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    const std::string ask = R"({"cmd":"help_ask","question":"q","screen":")" + quoted(kScreen) + "\"}\n";
    CHECK(::send(fd, ask.data(), ask.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(ask.size()));
    for (int i = 0; i < 200 && runner.asked == 0; ++i) pause();
    CHECK(runner.asked == 1);

    const auto t0 = std::chrono::steady_clock::now();
    ::kill(pid, SIGTERM);
    int status = 0;
    bool ended = false;
    while (!ended && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(15))
        if (!(ended = ::waitpid(pid, &status, WNOHANG) == pid)) pause();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("stop with a question open: %s after %lld ms\n", ended ? "ended" : "STILL RUNNING",
                static_cast<long long>(ms));
    CHECK(ended && ms < 5000);  // about 1 s; without an end to the wait, still running at 15 s
    CHECK(ended && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    if (!ended) ::kill(pid, SIGKILL), ::waitpid(pid, &status, 0);
    ::close(fd);
    runner.stop();
    fs::remove_all(dir);
}

}  // namespace

int main() {
    question_shape();
    ask_through_core();
    stop_with_a_question_open();
    return check::report("test_help_ask");
}
