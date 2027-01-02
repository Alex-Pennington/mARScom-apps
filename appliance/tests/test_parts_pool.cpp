// A resend to ALL is of one service (docs/api.md, "The one route function"): the
// one the part went in. Net control and two members on one channel, all real
// cores; only the air is simulated. Calls and data are made up.
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/keys.h"
#include "../src/loopback_modem.h"
#include "../src/ops.h"
#include "../src/parts.h"
#include "../src/station.h"
#include "check.h"
#include "services_fixture.h"

#include <chrono>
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

using Fields = std::vector<std::pair<std::string, std::string>>;

JsonValue call(Core& core, const Fields& f) {
    JsonWriter w;
    w.begin_object();
    for (const auto& [k, v] : f) w.field(k, v);
    w.end_object();
    JsonValue v;
    CHECK(parse_json(ApiServer::handle(core, w.str()), v));
    return v;
}

bool ok(const JsonValue& v) {
    const JsonValue* o = v.get("ok");
    if (o && o->b) return true;
    if (const JsonValue* e = v.get("error")) std::cout << "  " << e->s << "\n";
    return false;
}

std::string str(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::String ? x->s : std::string();
}

size_t count(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->is_array() ? x->arr.size() : 0;
}

bool wait_for(const std::function<bool()>& cond) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return cond();
}

struct Box {
    std::unique_ptr<Core> core;
    std::shared_ptr<station::Identity> id;
    std::string call;
};

Box box(const fs::path& dir, const std::string& name, std::unique_ptr<LoopbackModem> modem) {
    Box b;
    b.call = name;
    fs::create_directories(dir / name);
    const std::string base = (dir / name / name).string();
    CoreConfig cfg{name, base + ".db", 3, 1, true};
    cfg.rx_service = "mars";
    cfg.durable_commits = false;
    // The amateur service's own address is the station's call, so the keypair
    // signs in both services.
    std::ofstream(base + ".amateur") << name << "\n";
    cfg.own_address_files["amateur"] = base + ".amateur";
    b.core = std::make_unique<Core>(cfg, std::move(modem));
    b.core->set_services(test_services());
    auto keys = std::make_shared<keys::Keyring>(base + ".keys");
    std::string err;
    keys->load(&err);
    b.core->set_keyring(keys);
    b.core->set_ops(std::make_shared<Ops>(name, base + ".db"));
    b.id = std::make_shared<station::Identity>();
    CHECK(station::make_identity(name, 1790000000, *b.id, &err));
    CHECK(station::save_identity(base + ".id", *b.id, &err));
    b.core->set_identity(b.id, base + ".id");
    b.core->start();
    return b;
}

// A startup bundle on a stick, made by net control.
std::string make_bundle(Box& A, const fs::path& file, const std::string& entry) {
    CHECK(ok(call(*A.core, {{"cmd", "book_put"}, {"world", "mars"}, {"name", entry}, {"call", entry}})));
    CHECK(ok(call(*A.core, {{"cmd", "form_submit"}, {"service", "mars"}, {"form", "BUNDLE_MAKE"},
                            {"out", file.string()}})));
    return file.string();
}

void send_bundle(Box& A, const std::string& service, const std::string& to, const std::string& file) {
    const JsonValue r = call(*A.core, {{"cmd", "bundle_send"}, {"service", service}, {"directory_only", "Y"},
                                       {"to", to}, {"file", file}});
    CHECK(ok(r) && count(r, "sent") == 1);
}

// The tag of the block net control sent `to` that is not in `seen`.
std::string new_tag(Box& A, const std::string& to, const std::set<std::string>& seen) {
    for (const Message& m : A.core->list(1000)) {
        parts::Head h;
        if (m.direction == "out" && m.dst == to && parts::head(m.body, h) && !seen.count(h.tag)) return h.tag;
    }
    return "";
}

// The member asks for part 1 again, as parts_request does: a signed message.
void ask(Box& M, const std::string& tag) {
    CHECK(ok(call(*M.core, {{"cmd", "compose_send"}, {"service", "mars"}, {"template", "FREE_FORM"},
                            {"procedure", "ACP127_PLAINDRESS"}, {"prec", "R"}, {"routing", "NCS-A"},
                            {"to", "NCS-A"}, {"to_station", "NCS-A"},
                            {"text", parts::request_text("BUNDLE", tag, {1})}})));
}

int to_all(Box& A) {
    int n = 0;
    for (const Message& m : A.core->list(1000)) n += m.direction == "out" && m.dst == "ALL";
    return n;
}

size_t waiting(Box& A) {
    const JsonValue r = call(*A.core, {{"cmd", "parts_queue"}});
    return count(r, "items");
}

}  // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / ("pna_parts_pool_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    {
        std::vector<std::unique_ptr<LoopbackModem>> radios;
        std::vector<LoopbackModem*> on_net;
        for (int i = 0; i < 3; ++i) {
            radios.push_back(std::make_unique<LoopbackModem>(0));
            on_net.push_back(radios.back().get());
        }
        LoopbackModem::share(on_net);
        Box A = box(dir, "NCS-A", std::move(radios[0]));
        Box B = box(dir, "STA-B", std::move(radios[1]));
        Box C = box(dir, "STA-C", std::move(radios[2]));

        // Net control holds both members' cards, checked.
        for (Box* m : {&B, &C}) {
            const station::Card card = station::card_of(*m->id);
            const std::string file = (dir / (m->call + ".TXT")).string();
            std::ofstream(file) << station::format_card(*m->id);
            CHECK(ok(call(*A.core, {{"cmd", "card_import"}, {"file", file}})));
            CHECK(ok(call(*A.core, {{"cmd", "card_check"}, {"station", m->call},
                                    {"fingerprint", station::fingerprint(card)}})));
        }

        // One block to STA-B in one service and to STA-C in the other.
        const std::string mixed = make_bundle(A, dir / "mixed.pnb", "PRACTICE-001");
        send_bundle(A, "mars", "STA-B", mixed);
        send_bundle(A, "amateur", "STA-C", mixed);
        const std::string mixed_tag = new_tag(A, "STA-B", {});
        CHECK(!mixed_tag.empty() && new_tag(A, "STA-C", {}) == mixed_tag);

        // Another to both in one service.
        const std::string same = make_bundle(A, dir / "same.pnb", "PRACTICE-002");
        send_bundle(A, "mars", "STA-B", same);
        send_bundle(A, "mars", "STA-C", same);
        const std::string same_tag = new_tag(A, "STA-B", {mixed_tag});
        CHECK(!same_tag.empty() && same_tag != mixed_tag);

        CHECK(wait_for([&] { return A.core->queue(100).empty(); }));
        for (Box* m : {&B, &C}) {
            ask(*m, mixed_tag);
            ask(*m, same_tag);
        }
        CHECK(wait_for([&] {
            const JsonValue r = call(*A.core, {{"cmd", "parts_queue"}});
            const JsonValue* s = r.get("stations");
            return count(r, "items") == 2 && s && s->n == 2 && count(r, "rows") == 4;
        }));
        CHECK(to_all(A) == 0);

        // In the other service nothing goes: one part is mixed, one is mars.
        JsonValue r = call(*A.core, {{"cmd", "parts_queue_send"}, {"service", "amateur"}});
        CHECK(ok(r) && count(r, "sent") == 0 && count(r, "failed") == 2);
        CHECK(to_all(A) == 0);
        CHECK(waiting(A) == 2);

        // In mars the one-service part goes to ALL; the mixed one stays.
        r = call(*A.core, {{"cmd", "parts_queue_send"}, {"service", "mars"}});
        CHECK(ok(r) && count(r, "sent") == 1 && count(r, "failed") == 1);
        if (const JsonValue* f = r.get("failed"); f && !f->arr.empty()) {
            CHECK(f->arr[0].s.find(mixed_tag) != std::string::npos);
            CHECK(f->arr[0].s.find("refused: crossing") != std::string::npos);
        }
        CHECK(to_all(A) == 1);
        CHECK(waiting(A) == 1);

        // Nor does a resend named to ALL cross.
        r = call(*A.core, {{"cmd", "parts_resend"}, {"service", "amateur"}, {"to", "ALL"}, {"tag", same_tag},
                           {"parts", "1"}});
        CHECK(str(r, "error").find("refused: crossing") != std::string::npos);
        CHECK(to_all(A) == 1);

        // One station by itself is as before.
        r = call(*A.core, {{"cmd", "parts_resend"}, {"service", "mars"}, {"to", "STA-B"}, {"tag", mixed_tag},
                           {"parts", "1"}});
        CHECK(ok(r) && count(r, "resent") == 1);
    }
    fs::remove_all(dir);
    return check::report("test_parts_pool");
}
