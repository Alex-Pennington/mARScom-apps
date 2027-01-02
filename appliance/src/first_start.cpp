// First start: see first_start.h and docs/quick-start.md.
#include "first_start.h"

#include "frame.h"
#include "json.h"
#include "net.h"

#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

#include <poll.h>
#include <sys/socket.h>

namespace pna {
namespace first_start {

namespace {

// As utf8_text (line_server.h), which this layer may not include: each byte
// that is not part of a UTF-8 sequence (RFC 3629) becomes U+FFFD.
std::string utf8_text(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        const size_t len = c < 0x80 ? 1 : c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3
                           : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
        const unsigned char lo = c == 0xe0 ? 0xa0 : c == 0xf0 ? 0x90 : 0x80;
        const unsigned char hi = c == 0xed ? 0x9f : c == 0xf4 ? 0x8f : 0xbf;
        bool good = len > 0 && len <= text.size() - i;
        for (size_t k = 1; good && k < len; ++k) {
            const unsigned char d = static_cast<unsigned char>(text[i + k]);
            good = d >= (k == 1 ? lo : 0x80) && d <= (k == 1 ? hi : 0xbf);
        }
        if (good) out.append(text, i, len);
        else out += "\xef\xbf\xbd";
        i += good ? len : 1;
    }
    return out;
}

std::string error_reply(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", utf8_text(why)).end_object();
    return w.str();
}

std::string str_of(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::String ? x->s : "";
}

// A setup client and what it still has to say or to take.
struct Client {
    int fd;
    std::string in, out;
    std::chrono::steady_clock::time_point last;  // connected, or a request or part of a reply moved
};
constexpr std::chrono::seconds kIdle{10};
constexpr size_t kLineLimit = 65536;

// Sends what the socket takes now, never waiting. False when the client is gone.
bool send_some(Client& c) {
    while (!c.out.empty()) {
        ssize_t n = ::send(c.fd, c.out.data(), c.out.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK;
        c.out.erase(0, static_cast<size_t>(n));
        c.last = std::chrono::steady_clock::now();
    }
    return true;
}

}  // namespace

std::string call_file(const std::string& db_dir) { return (db_dir.empty() ? std::string(".") : db_dir) + "/station-call"; }

bool saved_call(const std::string& db_dir, std::string& call) {
    call.clear();
    std::ifstream f(call_file(db_dir));
    if (!f) return false;
    std::getline(f, call);
    while (!call.empty() && (call.back() == '\r' || call.back() == ' ')) call.pop_back();
    if (!valid_station(call) || is_broadcast(call)) {
        call.clear();
        return false;
    }
    return true;
}

std::string handle(const Setup& setup, const std::string& db_dir, int64_t now, const std::string& line,
                   std::string* call_set) {
    JsonValue req;
    if (!parse_json(line, req) || !req.get("cmd")) return error_reply("send one JSON object with \"cmd\"");
    std::string cmd = str_of(req, "cmd");
    std::string have;
    bool set = saved_call(db_dir, have);
    if (setup.extra) {
        const auto run = [&](const std::string& r) { return handle(setup, db_dir, now, r, call_set); };
        if (auto out = setup.extra(line, cmd, set, run)) return utf8_text(*out);
    }
    if (cmd == "setup_status" || cmd == "status") {
        const JsonValue* walk = cmd == "setup_status" ? req.get("walk") : nullptr;
        if (walk && str_of(req, "walk") != "Y") return error_reply("walk is Y, or left out");
        JsonWriter w;
        w.begin_object().field("ok", true).field("setup_needed", !set);
        if (set) w.field("call", have);
        const std::string rule = setup.call.takes ? setup.call.words : "letters A-Z, digits and -, at most 16";
        w.field("next", set ? "The call is set. The station is starting."
                        : setup.keys
                            ? "This box has no station call yet. Fill in form SETUP (or setup_station call=YOUR-CALL) "
                              "(" + rule + "). The box then makes its station keys and card."
                            : "This box has no station call yet. Send setup_station with call=YOUR-CALL (" + rule + ").");
        if (setup.walk && walk) w.raw("walk", setup.walk(set));
        w.end_object();
        return w.str();
    }
    if (cmd != "setup_station")
        return error_reply(setup.keys ? "this box has no station call yet: fill in form SETUP (or setup_station) first"
                                      : "this box has no station call yet: send setup_station first");
    if (set) return error_reply("this box's call is already set to " + have);
    std::string call = str_of(req, "call");
    for (auto& c : call) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    while (!call.empty() && call.back() == ' ') call.pop_back();
    while (!call.empty() && call.front() == ' ') call.erase(call.begin());
    if (setup.call.takes && !setup.call.takes(call))
        return error_reply("\"" + call + "\" isn't a call this box can use: " + setup.call.words);
    if (!valid_station(call) || is_broadcast(call))
        return error_reply("\"" + call + "\" isn't a call this box can use: letters A-Z, digits and -, at most 16, not ALL");
    std::error_code ec;
    Keys keys;
    std::string err;
    if (setup.keys && !setup.keys(db_dir, call, now, &keys, &err)) return error_reply(err);
    // The call last, written whole, so a cut-off write leaves setup to run again.
    std::string cf = call_file(db_dir), tmp = cf + ".new";
    {
        std::ofstream f(tmp, std::ios::trunc);
        f << call << "\n";
        if (!f) return error_reply("can't write " + tmp);
    }
    std::filesystem::rename(tmp, cf, ec);
    if (ec) return error_reply("can't write " + cf + ": " + ec.message());
    if (call_set) *call_set = call;
    JsonWriter w;
    w.begin_object().field("ok", true).field("call", call);
    if (!setup.keys) {
        w.field("next", "Station " + call + " is starting.").end_object();
        return w.str();
    }
    w.field("keys_made", keys.made)
        .field("fingerprint", keys.fingerprint)
        .field("card", keys.card)
        .field("next", "Station " + call + " is starting. Read your fingerprint to your keymaster by voice, "
                       "and send your card (card_send).")
        .end_object();
    return w.str();
}

std::string serve(const Setup& setup, const std::string& db_dir, uint16_t port, const std::atomic<bool>* stop,
                  bool* opened) {
    int lfd = tcp_listen_local(port);
    if (opened) *opened = lfd >= 0;
    if (lfd < 0) return "";
    // One thread, one request at a time, and no client waits for another: a
    // client is read only when it has no request or reply waiting.
    std::string call;
    std::vector<Client> clients;
    while (call.empty() && !(stop && *stop)) {
        std::vector<pollfd> p{{lfd, POLLIN, 0}};
        bool waiting = false;  // a request is here already
        for (const Client& c : clients) {
            short events = POLLIN;
            if (!c.out.empty()) {
                events = POLLOUT;
            } else if (c.in.find('\n') != std::string::npos) {
                events = 0;
                waiting = true;
            }
            p.push_back({c.fd, events, 0});
        }
        if (::poll(p.data(), p.size(), waiting ? 0 : 200) < 0) continue;
        std::vector<Client> kept;
        for (size_t i = 0; i < clients.size(); ++i) {
            Client& c = clients[i];
            bool alive = true;
            if (call.empty() && !(stop && *stop)) {
                if (p[i + 1].events == POLLIN && p[i + 1].revents) alive = read_some(c.fd, c.in) > 0;
                size_t nl;
                while (alive && c.out.empty() && (nl = c.in.find('\n')) != std::string::npos) {
                    std::string line = c.in.substr(0, nl);
                    c.in.erase(0, nl + 1);
                    if (line.find_first_not_of(" \r\t") == std::string::npos) continue;
                    c.out = handle(setup, db_dir, static_cast<int64_t>(std::time(nullptr)), line, &call) + "\n";
                    c.last = std::chrono::steady_clock::now();
                }
                if (alive) alive = send_some(c);
                if (alive && c.in.size() > kLineLimit && c.in.find('\n') == std::string::npos) {
                    c.out += error_reply("request too long") + "\n";
                    send_some(c);
                    alive = false;
                }
                if (std::chrono::steady_clock::now() - c.last >= kIdle) alive = false;
            }
            // The reply that says the call is set goes out before the port closes.
            if (alive) kept.push_back(std::move(c));
            else close_fd(c.fd);
        }
        clients.swap(kept);
        if (call.empty() && (p[0].revents & POLLIN)) {
            int fd = ::accept(lfd, nullptr, nullptr);
            if (fd < 0) continue;
            if (clients.size() >= kSetupClients) {
                // A new client always gets in: the one idle longest makes room.
                size_t old = 0;
                for (size_t i = 1; i < clients.size(); ++i)
                    if (clients[i].last < clients[old].last) old = i;
                close_fd(clients[old].fd);
                clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(old));
            }
            clients.push_back({fd, "", "", std::chrono::steady_clock::now()});
        }
    }
    const auto until = std::chrono::steady_clock::now() + kIdle;
    for (Client& c : clients) {
        while (!call.empty() && !c.out.empty() && std::chrono::steady_clock::now() < until && !(stop && *stop)) {
            pollfd p{c.fd, POLLOUT, 0};
            ::poll(&p, 1, 200);
            if (!send_some(c)) break;
        }
        close_fd(c.fd);
    }
    close_fd(lfd);
    return call;
}

}  // namespace first_start
}  // namespace pna
