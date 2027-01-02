// A stop with training on ends the service with exit 0 (docs/guide.md,
// Training). The program under test is the real appliance-core, as a loopback
// pair, stopped with SIGTERM as systemd stops it.
//
// The fault this holds off: the practice station ended after main had returned,
// and stopped itself through things that were gone by then (the BBS's table of
// engines). A read of freed memory does not always crash, so most rounds have
// glibc overwrite what is freed. The other rounds run the program as it is.
//
// Calls are made up. Nothing here opens a radio or a station's file.
#include "../src/json.h"
#include "../src/net.h"
#include "check.h"
#include "services_fixture.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace pna;
namespace fs = std::filesystem;

namespace {

// The limit for a start and for a stop. Long, because a busy machine is slow:
// a program that does not make it is reported as late, never as a crash.
constexpr int kLimitS = 120;

// The first of two ports nothing listens on, p and p + 1; 0 if none is found.
int free_pair() {
    for (int tries = 0; tries < 100; ++tries) {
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
    return 0;
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void pause_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

struct Service {
    pid_t pid = -1;
    uint16_t port = 0;
    fs::path log;
};

// Starts the pair and waits for both API ports. A port that another program
// took between free_pair() and the start is tried again on another pair.
// Says why when it returns false.
bool start(const fs::path& dir, bool overwrite_freed, const std::string& round, Service& s) {
    const std::string bin = std::string(PNA_BUILD_DIR) + "/appliance-core";
    const std::string services = test_services_dir();
    const std::string db = (dir / "db").string(), gale = (dir / "gale").string(), home = (dir / "home").string();
    for (const std::string& d : {db, gale, home}) fs::create_directories(d);
    s.log = dir / "core.log";
    for (int attempt = 0; attempt < 5; ++attempt) {
        const int api = free_pair();
        if (!api) {
            std::cout << round << ": did not start: found no free port pair\n";
            return false;
        }
        s.port = static_cast<uint16_t>(api);
        const std::string port = std::to_string(api), ready = "API on 127.0.0.1:" + std::to_string(api + 1);
        const int out = ::open(s.log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        s.pid = ::fork();
        if (s.pid == 0) {
            ::dup2(out, STDOUT_FILENO);
            ::dup2(out, STDERR_FILENO);
            ::setenv("HOME", home.c_str(), 1);
            if (overwrite_freed) ::setenv("GLIBC_TUNABLES", "glibc.malloc.perturb=165:glibc.malloc.tcache_count=0", 1);
            ::execl(bin.c_str(), bin.c_str(), "--loopback-pair", "TEST-A,TEST-B", "--db-dir", db.c_str(), "--gale-dir",
                    gale.c_str(), "--services-dir", services.c_str(), "--services-unlocked", "--controller-socket",
                    "none", "--loopback-bps", "0", "--api-port", port.c_str(), static_cast<char*>(nullptr));
            ::_exit(127);
        }
        ::close(out);
        if (s.pid < 0) {
            std::cout << round << ": did not start: fork failed\n";
            return false;
        }
        bool gone = false;
        for (int i = 0; i < kLimitS * 20 && !gone; ++i) {
            if (slurp(s.log).find(ready) != std::string::npos) return true;
            if (!(gone = ::waitpid(s.pid, nullptr, WNOHANG) == s.pid)) pause_ms(50);
        }
        if (!gone) {
            ::kill(s.pid, SIGKILL);
            ::waitpid(s.pid, nullptr, 0);
            std::cout << round << ": did not start in time (" << kLimitS << " s), killed\n" << slurp(s.log);
            return false;
        }
    }
    std::cout << round << ": did not start: ended before it was ready, 5 times\n" << slurp(s.log);
    return false;
}

// One reply line from fd, "" after 60 s or at the end of the connection.
std::string reply_line(int fd, std::string& buf) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (buf.find('\n') == std::string::npos && std::chrono::steady_clock::now() < end) {
        const int r = wait_readable(fd, 200);
        if (r < 0 || (r == 1 && read_some(fd, buf) <= 0)) break;
    }
    const size_t nl = buf.find('\n');
    if (nl == std::string::npos) return "";
    const std::string line = buf.substr(0, nl);
    buf.erase(0, nl + 1);
    return line;
}

// One request on a connection of its own.
std::string ask(uint16_t port, const std::string& request) {
    int fd = tcp_connect("127.0.0.1", port, 5000);
    std::string buf, reply;
    if (fd >= 0 && send_all(fd, request + "\n")) reply = reply_line(fd, buf);
    close_fd(fd);
    return reply;
}

bool is_true(const std::string& reply, const char* field) {
    JsonValue v;
    if (!parse_json(reply, v)) return false;
    const JsonValue* x = v.get(field);
    return x && x->type == JsonValue::Type::Bool && x->b;
}

// SIGTERM, then the exit status must be 0.
void stop_wants_exit_0(const Service& s, const std::string& round) {
    ::kill(s.pid, SIGTERM);
    int st = 0;
    bool ended = false;
    for (int i = 0; i < kLimitS * 20 && !ended; ++i)
        if (!(ended = ::waitpid(s.pid, &st, WNOHANG) == s.pid)) pause_ms(50);
    if (!ended) ::kill(s.pid, SIGKILL), ::waitpid(s.pid, &st, 0);
    const bool good = ended && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    std::cout << round << ": ";
    if (!ended) std::cout << "did not end in time (" << kLimitS << " s), killed: this is not the crash\n";
    else if (WIFSIGNALED(st)) std::cout << "died on signal " << WTERMSIG(st) << "\n";
    else std::cout << "exit " << WEXITSTATUS(st) << "\n";
    if (!good) std::cout << slurp(s.log);
    CHECK(good);
}

// Requests one by one, each on a new connection, then the stop.
void requests_then_stop(const fs::path& dir, bool overwrite_freed, const std::string& round) {
    Service s;
    const bool up = start(dir, overwrite_freed, round, s);
    CHECK(up);
    if (!up) return;
    const char* requests[] = {R"({"cmd":"training","on":"Y"})", R"({"cmd":"list","dir":"in"})",
                              R"({"cmd":"list","dir":"out"})",  R"({"cmd":"net_list"})",
                              R"({"cmd":"station_log"})",       R"({"cmd":"duty_status"})",
                              R"({"cmd":"status"})"};
    for (const char* r : requests) {
        const std::string reply = ask(s.port, r);
        if (!is_true(reply, "ok")) std::cout << round << ": " << r << " -> " << reply << "\n";
        CHECK(is_true(reply, "ok"));
        CHECK(reply.find("\"store_mode\":\"training\"") != std::string::npos);
    }
    stop_wants_exit_0(s, round);
}

// The stop comes while an open connection has calls on the practice station:
// many are sent at once and the stop follows the first reply. A second
// connection is open and idle.
void stop_during_calls(const fs::path& dir, bool overwrite_freed, const std::string& round) {
    Service s;
    const bool up = start(dir, overwrite_freed, round, s);
    CHECK(up);
    if (!up) return;
    CHECK(is_true(ask(s.port, R"({"cmd":"training","on":"Y"})"), "ok"));
    int idle = tcp_connect("127.0.0.1", s.port, 5000);
    int busy = tcp_connect("127.0.0.1", s.port, 5000);
    CHECK(idle >= 0 && busy >= 0);
    std::string calls;
    for (int i = 0; i < 500; ++i) calls += "{\"cmd\":\"status\"}\n";
    CHECK(send_all(busy, calls));
    std::string buf;
    CHECK(is_true(reply_line(busy, buf), "training"));
    stop_wants_exit_0(s, round);
    close_fd(idle);
    close_fd(busy);
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / ("pna_training_stop_" + std::to_string(::getpid()));
    fs::remove_all(root);
    std::cout << "test folder " << root.string() << "\n";
    // Three rounds with freed memory overwritten, where the fault cannot pass by
    // luck; two as the program runs on a station, where it was first seen.
    for (int i = 0; i < 5; ++i) {
        const std::string n = std::to_string(i + 1) + (i < 3 ? " (freed memory overwritten)" : " (plain)");
        requests_then_stop(root / ("one" + std::to_string(i)), i < 3, "requests " + n);
        stop_during_calls(root / ("open" + std::to_string(i)), i < 3, "open connection " + n);
    }
    fs::remove_all(root);
    return check::report("test_training_stop");
}
