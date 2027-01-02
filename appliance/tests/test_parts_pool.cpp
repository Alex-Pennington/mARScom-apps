// A resend, to one station or to ALL, is of the service its part went in
// (docs/api.md, "The one route function"). Net control and two members on one
// channel, all real cores; only the air is simulated. Calls and data are made up.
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

#include <sqlite3.h>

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

// The request id of `station`'s waiting request for parts of `tag`, once it is in.
std::string request_of(Box& A, const std::string& station, const std::string& tag) {
    std::string id;
    CHECK(wait_for([&] {
        const JsonValue r = call(*A.core, {{"cmd", "parts_queue"}});
        const JsonValue* rows = r.get("rows");
        if (rows)
            for (const JsonValue& x : rows->arr)
                if (str(x, "station") == station && str(x, "tag") == tag && str(x, "state") == "WAIT")
                    id = str(x, "request");
        return !id.empty();
    }));
    return id;
}

// Part messages of `tag` that net control has queued or sent to `to`.
int parts_to(Box& A, const std::string& to, const std::string& tag) {
    int n = 0;
    for (const Message& m : A.core->list(1000)) {
        parts::Head h;
        n += m.direction == "out" && m.dst == to && parts::head(m.body, h) && h.tag == tag;
    }
    return n;
}

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

std::string first_failed(const JsonValue& r) {
    const JsonValue* f = r.get("failed");
    return f && !f->arr.empty() ? f->arr[0].s : std::string();
}

JsonValue resend(Box& A, const std::string& to, const std::string& tag, const std::string& service) {
    return call(*A.core, {{"cmd", "parts_resend"}, {"service", service}, {"to", to}, {"tag", tag}, {"parts", "1"}});
}

// Messages sent before an update carry no service on record.
void forget_services(const std::string& db_path) {
    sqlite3* db = nullptr;
    CHECK(sqlite3_open(db_path.c_str(), &db) == SQLITE_OK);
    sqlite3_busy_timeout(db, 5000);
    CHECK(sqlite3_exec(db, "UPDATE messages SET world = '' WHERE direction = 'out'", nullptr, nullptr, nullptr) ==
          SQLITE_OK);
    sqlite3_close(db);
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

        // One station by itself, in the service its part went in: it goes.
        r = resend(A, "STA-B", mixed_tag, "mars");
        CHECK(ok(r) && count(r, "resent") == 1);
        // The other got the same block in the other service, and gets it only there.
        const int c_mixed = parts_to(A, "STA-C", mixed_tag);
        CHECK(has(str(resend(A, "STA-C", mixed_tag, "mars"), "error"), "refused: crossing"));
        CHECK(parts_to(A, "STA-C", mixed_tag) == c_mixed);

        // To ALL in the service of the part: it goes.
        r = resend(A, "ALL", same_tag, "mars");
        CHECK(ok(r) && count(r, "resent") == 1);
        CHECK(to_all(A) == 2);

        // One station asks, by the queue: never in another service than the part's.
        const std::string one = make_bundle(A, dir / "one.pnb", "PRACTICE-003");
        send_bundle(A, "mars", "STA-B", one);
        const std::string one_tag = new_tag(A, "STA-B", {mixed_tag, same_tag});
        CHECK(!one_tag.empty());
        CHECK(wait_for([&] { return A.core->queue(100).empty(); }));
        ask(B, one_tag);
        const std::string one_ask = request_of(A, "STA-B", one_tag);
        const int b_one = parts_to(A, "STA-B", one_tag);
        r = call(*A.core, {{"cmd", "parts_queue_send"}, {"service", "amateur"}, {"request", one_ask}});
        CHECK(ok(r) && count(r, "sent") == 0 && count(r, "failed") == 1);
        CHECK(has(first_failed(r), "refused: crossing"));
        CHECK(has(first_failed(r), "PARTS_REPEAT") && has(first_failed(r), "pick the mars service"));

        // Nor held for a net slot.
        CHECK(ok(call(*A.core, {{"cmd", "sched_put"}, {"name", "TEST NET"}, {"days", "daily"}, {"time", "1200"},
                                {"minutes", "60"}})));
        r = call(*A.core, {{"cmd", "parts_queue_send"}, {"service", "amateur"}, {"request", one_ask},
                           {"when", "NET"}, {"net", "TEST NET"}});
        CHECK(ok(r) && count(r, "sent") == 0 && count(r, "failed") == 1);

        // Named directly: the same. With none named and no book entry, the
        // reason says which to pick.
        CHECK(has(str(resend(A, "STA-B", one_tag, "amateur"), "error"), "refused: crossing"));
        std::string why = str(resend(A, "STA-B", one_tag, ""), "error");
        CHECK(has(why, "PARTS_REPEAT") && has(why, "pick the mars service"));
        CHECK(parts_to(A, "STA-B", one_tag) == b_one);

        // That screen takes the service, and it holds to the same rule.
        r = call(*A.core, {{"cmd", "form_get"}, {"form", "PARTS_REPEAT"}});
        bool field = false;
        if (const JsonValue* fields = r.get("fields"))
            for (const JsonValue& x : fields->arr) field = field || str(x, "key") == "service";
        CHECK(field);
        call(*A.core, {{"cmd", "form_submit"}, {"form", "PARTS_REPEAT"}, {"id", one_ask}, {"service", "amateur"}});
        CHECK(parts_to(A, "STA-B", one_tag) == b_one);
        CHECK(ok(call(*A.core, {{"cmd", "form_submit"}, {"form", "PARTS_REPEAT"}, {"id", one_ask},
                                {"service", "mars"}})));
        CHECK(parts_to(A, "STA-B", one_tag) == b_one + 1);

        // By the queue in the part's service, one station goes.
        ask(B, one_tag);
        r = call(*A.core, {{"cmd", "parts_queue_send"}, {"service", "mars"},
                           {"request", request_of(A, "STA-B", one_tag)}});
        CHECK(ok(r) && count(r, "sent") == 1 && count(r, "failed") == 0);

        // The station book refuses one of those who asked: nothing to ALL.
        const std::string booked = make_bundle(A, dir / "booked.pnb", "PRACTICE-004");
        send_bundle(A, "mars", "STA-B", booked);
        send_bundle(A, "mars", "STA-C", booked);
        const std::string booked_tag = new_tag(A, "STA-B", {mixed_tag, same_tag, one_tag});
        CHECK(!booked_tag.empty());
        CHECK(wait_for([&] { return A.core->queue(100).empty(); }));
        ask(B, booked_tag);
        ask(C, booked_tag);
        const std::string c_ask = request_of(A, "STA-C", booked_tag);
        request_of(A, "STA-B", booked_tag);
        CHECK(ok(call(*A.core, {{"cmd", "book_put"}, {"world", "amateur"}, {"name", "STA-C"}, {"call", "STA-C"}})));
        const int all_before = to_all(A);
        r = call(*A.core, {{"cmd", "parts_queue_send"}, {"service", "mars"}, {"request", c_ask}});
        CHECK(ok(r) && count(r, "sent") == 0 && count(r, "failed") == 1);
        CHECK(has(first_failed(r), "refused: crossing"));
        CHECK(to_all(A) == all_before);

        // A station of the book, with none named: its own service, where its part went.
        r = resend(A, "STA-C", mixed_tag, "");
        CHECK(ok(r) && count(r, "resent") == 1);

        // A part with no service on record, and two services on: not sent.
        forget_services((dir / "NCS-A" / "NCS-A.db").string());
        CHECK(has(str(resend(A, "STA-B", one_tag, "mars"), "error"), "not recorded"));
        CHECK(has(str(resend(A, "ALL", same_tag, "mars"), "error"), "not recorded"));
        // With one service on it can only have been that one.
        A.core->set_services_on({"mars"});
        r = resend(A, "STA-B", one_tag, "mars");
        CHECK(ok(r) && count(r, "resent") == 1);
        r = resend(A, "ALL", same_tag, "mars");
        CHECK(ok(r) && count(r, "resent") == 1);
    }
    fs::remove_all(dir);
    return check::report("test_parts_pool");
}
