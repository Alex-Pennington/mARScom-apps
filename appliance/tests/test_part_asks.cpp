// A request for parts that comes before the station card of its sender is
// held as "unchecked" (docs/crypto.md, Parts). When the card is there and the
// signature checks, it goes into the resend queue and waits for the operator.
// Calls and data are made up.
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/loopback_modem.h"
#include "../src/parts.h"
#include "../src/station.h"
#include "check.h"
#include "services_fixture.h"

#include <chrono>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <thread>
#include <unistd.h>

using namespace pna;
namespace fs = std::filesystem;

namespace {

const char* const kTag = "ABCDEFGH";

std::string esc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else o += c;
    }
    return o;
}

JsonValue call(Core& c, std::initializer_list<std::pair<std::string, std::string>> kv) {
    std::string line = "{";
    for (auto& [k, v] : kv) line += std::string(line.size() > 1 ? "," : "") + "\"" + k + "\":\"" + esc(v) + "\"";
    JsonValue v;
    parse_json(ApiServer::handle(c, line + "}"), v);
    return v;
}

std::string str(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::String ? x->s : "";
}
bool flag(const JsonValue& v, const char* k, bool want) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::Bool && x->b == want;
}
double num(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::Number ? x->n : -1;
}
const std::vector<JsonValue>& arr(const JsonValue& v, const char* k) {
    static const std::vector<JsonValue> none;
    const JsonValue* x = v.get(k);
    return x && x->is_array() ? x->arr : none;
}
// The row of one request, or an empty value.
JsonValue row(const JsonValue& v, const char* list, const std::string& request) {
    for (auto& r : arr(v, list))
        if (str(r, "request") == request) return r;
    return JsonValue();
}

bool wait_for(const std::function<bool()>& cond) {
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return cond();
}

station::Identity identity(const std::string& call_) {
    station::Identity id;
    std::string err;
    CHECK(station::make_identity(call_, std::time(nullptr), id, &err));
    return id;
}

std::unique_ptr<Core> box(const fs::path& dir, const station::Identity& id, std::unique_ptr<ModemDriver> modem) {
    const std::string base = (dir / id.station).string();
    CoreConfig cfg{id.station, base + ".db", 3, 1, true};
    cfg.rx_service = "mars";
    cfg.durable_commits = false;
    auto core = std::make_unique<Core>(cfg, std::move(modem));
    core->set_services(test_services());
    core->set_identity(std::make_shared<station::Identity>(id), base + ".id");
    start_released(*core);
    return core;
}

void run(const fs::path& dir) {
    const station::Identity a_id = identity("NCS-A"), b_id = identity("STA-B"), c_id = identity("STA-C"),
                            d_id = identity("STA-D"), e_id = identity("STA-E"),
                            other = identity("STA-B");  // not the keys on STA-B's card
    auto ma = std::make_unique<LoopbackModem>(0);
    auto mb = std::make_unique<LoopbackModem>(0);
    LoopbackModem::connect(*ma, *mb);
    auto A = box(dir, a_id, std::move(ma));
    auto B = box(dir, b_id, std::move(mb));
    std::string err;

    // A sent the parts of a tape to STA-B, STA-C and STA-D.
    const auto ps = parts::split("TAPE", kTag, std::string(900, 'X') + "\n" + std::string(900, 'Y') + "\n", 1000);
    CHECK(ps.size() >= 2);
    for (const char* to : {"STA-B", "STA-C", "STA-D"})
        for (auto& p : ps) CHECK(!A->submit(to, 'R', p, &err, SendOpts::in("mars")).empty());

    // Requests reach A, all from the station STA-B on the link.
    auto ask = [&](const station::Identity& signer, const std::vector<int>& nums) {
        const std::string text = station::sign(parts::request_text("TAPE", kTag, nums) + "NNNN\n", signer);
        CHECK(!B->submit("NCS-A", 'R', text, &err, SendOpts::in("mars")).empty());
        // A's id of it: the one request not seen before.
        static std::set<std::string> seen;
        std::string id;
        CHECK(wait_for([&] {
            for (auto& m : A->list(100))
                if (m.direction == "in" && !seen.count(m.id)) id = m.id;
            return !id.empty();
        }));
        seen.insert(id);
        return id;
    };
    const std::string good = ask(b_id, {1});
    const std::string bad = ask(other, {2});
    const std::string relayed = ask(c_id, {1});   // signed by STA-C, sent by STA-B
    const std::string never = ask(b_id, {77});    // a part never sent
    const std::string dropped = ask(b_id, {2});

    auto sent_count = [&] {
        size_t n = 0;
        for (auto& m : A->list(100)) n += m.direction == "out";
        return n;
    };
    const size_t sent_before = sent_count();

    // No card yet: nothing in the queue, each request listed with its reason.
    JsonValue q = call(*A, {{"cmd", "parts_queue"}});
    CHECK(num(q, "sends") == 0 && num(q, "unchecked") == 5);
    CHECK(arr(q, "unchecked_rows").size() == 5);
    JsonValue r = row(q, "unchecked_rows", good);
    CHECK(str(r, "station") == "STA-B" && str(r, "kind") == "tape" && str(r, "tag") == kTag && str(r, "parts") == "1");
    CHECK(str(r, "why") == "no_card" && str(r, "reason") == "no station card for STA-B is held here");
    r = row(q, "unchecked_rows", relayed);
    CHECK(str(r, "station") == "STA-B" && str(r, "signer") == "STA-C" && str(r, "why") == "no_card");
    CHECK(str(call(*A, {{"cmd", "parts_queue_drop"}, {"request", dropped}}), "station") == "STA-B");

    // The cards come.
    CHECK(str(call(*A, {{"cmd", "card_import"}, {"text", station::format_card(b_id)}}), "station") == "STA-B");
    CHECK(str(call(*A, {{"cmd", "card_import"}, {"text", station::format_card(c_id)}}), "station") == "STA-C");

    q = call(*A, {{"cmd", "parts_queue"}});
    // The good ones wait for the operator, under the name of the signer.
    CHECK(str(row(q, "rows", good), "state") == "WAIT" && str(row(q, "rows", good), "station") == "STA-B");
    CHECK(str(row(q, "rows", relayed), "state") == "WAIT" && str(row(q, "rows", relayed), "station") == "STA-C");
    CHECK(num(q, "stations") == 2 && num(q, "not_ours") == 1);
    // A bad signature never waits, and a dropped request stays dropped.
    CHECK(num(q, "unchecked") == 1 && arr(q, "unchecked_rows").size() == 1);
    CHECK(str(row(q, "unchecked_rows", bad), "why") == "bad_signature");
    CHECK(str(row(q, "rows", bad), "state").empty());
    CHECK(str(row(q, "rows", dropped), "state") == "DROPPED");
    // Dropped while unchecked, and the card proves the name since: no mark.
    CHECK(flag(row(q, "rows", dropped), "name_unproven", false));
    CHECK(flag(row(q, "rows", good), "name_unproven", false));
    CHECK(str(row(q, "rows", never), "state").empty());

    // Nothing is sent by itself.
    std::this_thread::sleep_for(std::chrono::seconds(2));
    call(*A, {{"cmd", "parts_queue"}});
    CHECK(sent_count() == sent_before);

    // One part of a relayed unchecked request is dropped, then the card comes:
    // the request shows the proven signer, and the dropped part stays dropped.
    const std::string edge = ask(d_id, {1, 2});
    q = call(*A, {{"cmd", "parts_queue"}});
    CHECK(str(row(q, "unchecked_rows", edge), "station") == "STA-B");
    CHECK(num(call(*A, {{"cmd", "parts_queue_drop"}, {"request", edge}, {"part", "2"}}), "dropped") == 1);
    CHECK(str(call(*A, {{"cmd", "card_import"}, {"text", station::format_card(d_id)}}), "station") == "STA-D");
    q = call(*A, {{"cmd", "parts_queue"}});
    CHECK(str(row(q, "rows", edge), "state") == "WAIT" && str(row(q, "rows", edge), "station") == "STA-D");
    bool found = false;
    const JsonValue list = call(*A, {{"cmd", "parts_list"}});
    for (auto& r : arr(list, "requests"))
        if (str(r, "id") == edge) {
            found = true;
            const auto& states = arr(r, "states");
            CHECK(str(r, "from") == "STA-D" && states.size() == 2);
            CHECK(states.size() == 2 && states[0].s == "waiting" && states[1].s == "dropped");
        }
    CHECK(found);

    // Newest first under the limit, with the number not listed: an old request
    // never hides a new one. The times of the requests are whole seconds.
    std::vector<std::string> later;
    for (int n : {1, 2, 3}) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        later.push_back(ask(e_id, {n}));
    }
    q = call(*A, {{"cmd", "parts_queue"}, {"limit", "2"}});
    const auto& top = arr(q, "unchecked_rows");
    CHECK(top.size() == 2 && num(q, "unchecked_more") == 2);
    CHECK(top.size() == 2 && str(top[0], "request") == later[2] && str(top[1], "request") == later[1]);
    q = call(*A, {{"cmd", "parts_queue"}});
    CHECK(arr(q, "unchecked_rows").size() == 4 && num(q, "unchecked_more") == 0);

    // The operator drops one of them: it is gone from the list, and nothing is sent.
    CHECK(num(call(*A, {{"cmd", "parts_queue_drop"}, {"request", later[2]}}), "dropped") == 1);
    q = call(*A, {{"cmd", "parts_queue"}});
    CHECK(row(q, "unchecked_rows", later[2]).type == JsonValue::Type::Null);
    // Its row says that the name on it was never proven.
    CHECK(str(row(q, "rows", later[2]), "state") == "DROPPED");
    CHECK(flag(row(q, "rows", later[2]), "name_unproven", true));
    CHECK(sent_count() == sent_before);
}

}  // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / ("pna-asks-" + std::to_string(::getpid()));
    fs::create_directories(dir);
    run(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);
    return check::report("test_part_asks");
}
