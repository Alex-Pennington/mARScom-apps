// A machine command gets and marks only traffic of its own service
// (docs/api.md, "The one route function"): QRU, ZEE, ZDK and QSL, the same
// call asking in two services. The station is the real core; only the air is
// simulated.
#include "../src/bbs.h"
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/modem.h"
#include "../src/services.h"
#include "check.h"
#include "services_fixture.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <set>
#include <thread>
#include <unistd.h>

using namespace pna;
namespace fs = std::filesystem;

namespace {

// The air: what the station hears, each with its channel's service. Nothing
// leaves: the answers stay queued, and the test reads them there.
struct Air : ModemDriver {
    Callbacks cb;
    void start(Callbacks c) override { cb = std::move(c); }
    void stop() override {}
    bool ready() const override { return false; }
    bool busy() const override { return false; }
    bool send(const std::string&) override { return false; }
    std::string describe() const override { return "test air"; }
    void hear(const std::string& service, const std::string& bytes) {
        ModemDecode d;
        d.bytes = bytes;
        d.service = service;
        d.source = "test";
        d.live = true;
        cb.on_decode(d);
        cb.on_rx(bytes);
    }
};

bool wait_for(const std::function<bool()>& cond, int ms = 8000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return cond();
}

bool has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

std::string traffic(const std::string& to, const std::string& from, int serial, const std::string& text) {
    char sn[8];
    std::snprintf(sn, sizeof sn, "%04d", serial);
    return "VZCZC\r\nRR " + to + " DE " + from + " #" + sn + " 3291200\r\nBT\r\nUNCLAS\r\n" + text +
           "\r\nBT\r\nNNNN\r\n";
}

}  // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / ("pna_bbs_service_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir / "gale" / "amateur");
    std::ofstream(dir / "gale" / "amateur" / "own_address.txt") << "QQOWN1\n";
    {
        sv::Paths p;
        p.gale_dir = (dir / "gale").string();
        p.store_root = dir.string();
        sv::set_paths(p);
    }
    auto air_owner = std::make_unique<Air>();
    Air& air = *air_owner;
    Core a(CoreConfig{"AAM499", (dir / "a.db").string(), 3, 1, true}, std::move(air_owner));
    a.set_services(test_services());
    start_released(a);
    CHECK(has(ApiServer::handle(a, R"({"cmd":"bbs_set","machine_mode":"true","accept":"all","commands_ct_only":"false"})"),
              "\"ok\":true"));
    bbs::Engine& bbs = bbs::engine(a);

    const auto held = [&](const char* text) {
        for (auto& m : a.list(1000))
            if (m.direction == "in" && m.state != "unverified" && has(m.body, text)) return m.id;
        return std::string();
    };
    const auto pump_until = [&](const std::function<bool()>& cond) {
        return wait_for([&] {
            bbs.pump();
            return cond();
        });
    };

    // One held message in each service, each for the station that will ask.
    air.hear("mars", traffic("QQREQ1", "QQSND1", 11, "HELD ON THE A SIDE"));
    air.hear("amateur", traffic("QQREQ1", "QQSND2", 12, "HELD ON THE B SIDE"));
    CHECK(pump_until([&] { return !held("A SIDE").empty() && !held("B SIDE").empty(); }));
    const std::string a_id = held("A SIDE"), b_id = held("B SIDE");

    // Each command comes in on its service, to that service's address. The
    // reply is every answer it queued, and each is of the command's service.
    std::set<std::string> seen;
    int minute = 0;
    const auto ask = [&](const std::string& service, const std::string& words, bool answered = true) {
        const std::string own = service == "mars" ? "AAM499" : "QQOWN1";
        char time[8];
        std::snprintf(time, sizeof time, "12%02dZ", ++minute);
        air.hear(service, own + "-CM DE QQREQ1-CM // " + words + " // " + time + " K\r\n");
        std::string reply;
        const auto take = [&] {
            for (auto& m : a.list(1000)) {
                if (m.direction != "out" || !seen.insert(m.id).second) continue;
                CHECK(m.world == service);
                reply += m.body + "\n";
            }
            return !reply.empty();
        };
        if (answered) {
            CHECK(pump_until(take));
        } else {
            // A QSL that names a line of the list is not answered.
            pump_until([&] { return false; });
            take();
        }
        std::cout << service << " " << words << " -> " << reply.substr(0, 300) << "\n";
        return reply;
    };

    // ---- B asks with A's list: nothing of A -----------------------------
    std::string r = ask("mars", "QRU U,A");
    CHECK(has(r, "QTC 1") && has(r, "QQSND1") && !has(r, "QQSND2"));
    r = ask("amateur", "ZEE 1");
    CHECK(has(r, "ERROR ZEE") && !has(r, "A SIDE"));
    r = ask("amateur", "QSL 1");
    CHECK(has(r, "ERROR QSL") && bbs.qsl_of(a_id).empty());
    r = ask("mars", "ZEE 1");
    CHECK(has(r, "A SIDE") && !has(r, "B SIDE"));
    r = ask("mars", "ZDK");
    CHECK(has(r, "A SIDE"));
    r = ask("amateur", "ZDK");
    CHECK(has(r, "ERROR ZDK") && !has(r, "A SIDE"));

    // ---- A asks with B's list: nothing of B -----------------------------
    r = ask("amateur", "QRU U,A");
    CHECK(has(r, "QTC 1") && has(r, "QQSND2") && !has(r, "QQSND1"));
    r = ask("mars", "ZEE 1");
    CHECK(has(r, "ERROR ZEE") && !has(r, "B SIDE"));
    r = ask("mars", "QSL 1");
    CHECK(has(r, "ERROR QSL") && bbs.qsl_of(b_id).empty());
    r = ask("amateur", "ZEE 1");
    CHECK(has(r, "B SIDE") && !has(r, "A SIDE"));
    r = ask("amateur", "ZDK");
    CHECK(has(r, "B SIDE"));
    r = ask("mars", "ZDK");
    CHECK(has(r, "ERROR ZDK") && !has(r, "B SIDE"));

    // ---- QSL marks only its own service ---------------------------------
    ask("amateur", "QSL 1", false);
    CHECK(bbs.qsl_of(b_id) == std::vector<std::string>{"QQREQ1"} && bbs.qsl_of(a_id).empty());
    r = ask("mars", "QRU U,A");
    CHECK(has(r, "QTC 1") && has(r, "QQSND1"));
    ask("mars", "QSL 1", false);
    CHECK(bbs.qsl_of(a_id) == std::vector<std::string>{"QQREQ1"});
    r = ask("mars", "QRU U,A");
    CHECK(!has(r, "QTC"));

    a.stop();
    fs::remove_all(dir);
    return check::report("test_bbs_service");
}
