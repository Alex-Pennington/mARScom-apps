// The operator's ALE call through the station controller (docs/api.md, "ALE
// calls"; link control, 141B D.4.2.8.1): ale_call_prepare, ale_call_confirm,
// ale_call_cancel, ale_calls, ale_call_release. A call reaches the controller
// only from an operator's act: prepare, then confirm with Y, on the connection
// that prepared it, as one operator claim with `to`: an individual address,
// or a group call, AllCall or AnyCall (#63); never under EMCON; never in training; never by itself. Against a
// fake controller only. Every label, address and value here is made up.
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include "../src/api_ale.h"
#include "../src/api_key.h"
#include "../src/api_steps.h"
#include "../src/gale_key.h"
#include "../src/web_server.h"
#include "radio_calls_fixture.h"
#include "emcon_release.h"

#include <atomic>
#include <thread>

using namespace rc;

namespace {

const std::string kSince = "EMCON was switched on after this question; ask again";

// The controller's local socket, as GaleKey reaches it.
class FakeController : public pna::GaleKeyLink {
public:
    std::map<std::string, std::string> replies;  // by cmd
    bool answer = true;
    // Run as a request arrives, before it is answered; set while nothing else is asked.
    std::function<void(const std::string& cmd)> on_cmd;
    pna::GaleKeyReply call(const std::string& request) override { return reply(request, 5000); }
    pna::GaleKeyReply call_within(const std::string& request, int timeout_ms) override {
        return reply(request, timeout_ms);
    }
    std::string where() const override { return "fake"; }
    std::vector<std::string> got() {
        std::lock_guard<std::mutex> g(mu);
        return got_;
    }
    int count(const std::string& cmd) {
        int n = 0;
        for (auto& r : got())
            if (contains(r, "\"cmd\":\"" + cmd + "\"")) ++n;
        return n;
    }
    std::string last(const std::string& cmd) {
        std::string out;
        for (auto& r : got())
            if (contains(r, "\"cmd\":\"" + cmd + "\"")) out = r;
        return out;
    }
    int last_timeout() {
        std::lock_guard<std::mutex> g(mu);
        return timeouts_.empty() ? -1 : timeouts_.back();
    }
    // Requests that act: a claim or a release (status is a read).
    int acts() { return count("claim") + count("release"); }
    void clear() {
        std::lock_guard<std::mutex> g(mu);
        got_.clear();
        timeouts_.clear();
    }

private:
    std::mutex mu;
    std::vector<std::string> got_;
    std::vector<int> timeouts_;
    pna::GaleKeyReply reply(const std::string& request, int timeout_ms) {
        pna::JsonValue q;
        pna::parse_json(request, q);
        const std::string cmd = str(q, "cmd");
        if (on_cmd) on_cmd(cmd);
        {
            std::lock_guard<std::mutex> g(mu);
            got_.push_back(request);
            timeouts_.push_back(timeout_ms);
        }
        pna::GaleKeyReply r;
        r.reached = true;
        if (!answer) {
            r.reason = "the controller didn't answer within " + std::to_string(timeout_ms) + " ms";
            return r;
        }
        std::string body = replies.count(cmd) ? replies[cmd] : R"({"ok":false,"reason":"unknown request"})";
        r.answered = pna::parse_json(body, r.body);
        auto ok = r.body.get("ok");
        r.ok = ok && ok->type == pna::JsonValue::Type::Bool && ok->b;
        r.reason = str(r.body, "reason");
        return r;
    }
};

std::string err_of(const pna::JsonValue& v) { return str(v, "error"); }

// The keys of a row against the contract's type (api/core-api.json): the same set, no more and no fewer.
bool keys_are(const pna::JsonValue& row, const char* type) {
    std::ifstream f(std::string(PNA_SOURCE_DIR) + "/api/core-api.json");
    std::stringstream text;
    text << f.rdbuf();
    pna::JsonValue contract;
    if (!pna::parse_json(text.str(), contract)) return false;
    const pna::JsonValue* types = contract.get("types");
    const pna::JsonValue* ty = types ? types->get(type) : nullptr;
    const pna::JsonValue* fields = ty ? ty->get("fields") : nullptr;
    if (!fields || !fields->is_object() || !row.is_object()) return false;
    bool same = fields->obj.size() == row.obj.size();
    for (auto& [k, x] : row.obj)
        if (!fields->get(k)) {
            std::printf("a row writes %s, which %s does not list\n", k.c_str(), type);
            same = false;
        }
    return same;
}

// A number the row holds at k, or -1 (null, or none).
double code_of(const pna::JsonValue* row, const char* k) {
    const pna::JsonValue* x = row && row->is_object() ? row->get(k) : nullptr;
    return x && x->type == pna::JsonValue::Type::Number ? x->n : -1;
}

struct Clock {
    std::atomic<double> t{1000.0};
    void add(double s) { t = t.load() + s; }
};

// The controller's status with ALE link control on the FT-897D: its send
// channel, a link list and the ALE outcomes as given.
std::string status(const std::string& linked = "[]", const std::string& last = "[]", const std::string& radios = "[]",
                   const std::string& waiting = "[]", const std::string& radio = "\"ft897d\"") {
    return R"({"ok":true,"radios":)" + radios + R"(,"waiting":)" + waiting +
           R"(,"send_channel":{"amateur":"PRAC-SEND","other":null},"linked":)" + linked +
           R"(,"ale":{"radio":)" + radio + R"(,"running":true,"service":"amateur","why":"","last":)" + last + "}}";
}

std::string prepare(pna::Core& core, const std::string& to = "STAB1", const std::string& service = "amateur") {
    return api(core, R"({"cmd":"ale_call_prepare","service":")" + service + R"(","to":")" + to + R"("})");
}
std::string confirm(pna::Core& core, const std::string& id, const char* y = "Y") {
    return api(core, R"({"cmd":"ale_call_confirm","prepare_id":")" + id + R"(","confirm":")" + y + R"("})");
}

}  // namespace

int main() {
    pna::KeyConnection main_conn;  // the kiosk's connection
    Scratch s("pna_ale_call");
    auto core = make_core(s.dir, "STA-A");
    start_released(*core);

    // ---- No station controller set up: refused with why, for every call.
    {
        for (const char* q : {R"({"cmd":"ale_calls"})", R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1"})"}) {
            pna::JsonValue v = parsed(api(*core, q));
            CHECK(!okv(v) && contains(err_of(v), "controller-socket"));
        }
    }

    auto ctl = std::make_shared<FakeController>();
    auto gk = std::make_shared<pna::GaleKey>(ctl, (s.dir / "outbox").string());
    Clock clock;
    gk->set_clock([&clock] { return clock.t.load(); });
    core->set_gale_key(gk);
    ctl->replies["status"] = status();
    ctl->replies["claim"] = R"({"ok":true,"claim":"C-1a2b","granted":true,"radio":"ft897d","linked":[]})";
    ctl->replies["release"] = R"({"ok":true,"released":true})";

    // ---- Nothing is sent by itself: status, key_status and time send no claim.
    {
        api(*core, R"({"cmd":"status"})");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(ctl->acts() == 0);
    }

    // ---- The address: not an individual address, and not a collective call either
    // (the collective calls, #63, are tested below); nothing asked of the controller.
    ctl->clear();
    {
        for (const char* to : {"", "STAB?", "ST@B1", "stab1", "STA-B", "ABCDEFGHIJKLMNOP"}) {
            pna::JsonValue v = parsed(prepare(*core, to));
            CHECK(!okv(v) && contains(err_of(v), "individual ALE address"));
            CHECK(contains(err_of(v), "AllCall"));
        }
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"ale_call_prepare","to":"STAB1"})"));
        CHECK(!okv(v) && contains(err_of(v), "service"));
        CHECK(pna::ale_individual("ABCDEFGHIJKLMNO") && pna::ale_individual("K1") && !pna::ale_individual("K1@"));
        CHECK(ctl->got().empty());
    }

    // ---- EMCON: refused at the prepare, nothing asked.
    {
        CHECK(okv(parsed(api(*core, R"({"cmd":"emcon","on":"Y"})"))));
        pna::JsonValue v = parsed(prepare(*core));
        CHECK(!okv(v) && contains(err_of(v), "EMCON"));
        release_emcon(*core);
        // EMCON on revokes every grant at the controller, known to the core or not;
        // that revoke is the only request: no ALE call was asked.
        CHECK(ctl->got().size() == 1 && ctl->count("revoke") == 1 && contains(ctl->last("revoke"), "\"mode\":\"all\""));
    }

    // ---- No ALE link control, or no send channel: refused with the controller's why.
    {
        ctl->replies["status"] = R"({"ok":true,"send_channel":{"amateur":"PRAC-SEND"},"linked":[],)"
                                 R"("ale":{"radio":null,"running":false,"service":null,"why":"no ale-link is set in gale-rx.conf","last":[]}})";
        pna::JsonValue v = parsed(prepare(*core));
        CHECK(!okv(v) && contains(err_of(v), "no ALE link control") && contains(err_of(v), "no ale-link is set"));
        ctl->replies["status"] = R"({"ok":true,"send_channel":{"amateur":null},"linked":[],)"
                                 R"("ale":{"radio":"ft897d","running":true,"service":"amateur","why":"","last":[]}})";
        v = parsed(prepare(*core));
        CHECK(!okv(v) && contains(err_of(v), "no send channel for amateur"));
        ctl->replies["status"] = status();
        // A service the core has no table for never reaches the controller.
        v = parsed(prepare(*core, "STAB1", "other"));
        CHECK(!okv(v) && contains(err_of(v), "no table for service"));
        ctl->answer = false;
        v = parsed(prepare(*core));
        CHECK(!okv(v) && contains(err_of(v), "isn't answering"));
        ctl->answer = true;
        CHECK(ctl->acts() == 0 && ctl->count("status") == 3 && ctl->last_timeout() == pna::kAleReadMs);
    }

    // ---- The prepare: the core's own y, held on this connection, no claim yet.
    ctl->clear();
    std::string pid;
    {
        auto invalid = parsed(api(*core, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1","follow_on":"other"})"));
        CHECK(!okv(invalid) && contains(err_of(invalid), "follow_on"));
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1","follow_on":"data"})"));
        CHECK(okv(v));
        pid = str(v, "prepare_id");
        CHECK(pid.rfind("AC-", 0) == 0 && nm(v, "expires_s") == 120);
        const pna::JsonValue& c = sub(v, "confirm");
        CHECK(str(c, "kind") == "ale_call" && str(c, "to") == "STAB1" && str(c, "service") == "amateur" &&
              str(c, "channel") == "PRAC-SEND" && str(c, "control") == "local");
        CHECK(str(c, "follow_on") == "data");
        CHECK(ctl->acts() == 0);
    }

    // The controller selects a label before the y. The poll and its selected
    // label remain bound even when a fresh controller choice would differ.
    {
        auto poll_ctl = std::make_shared<FakeController>();
        poll_ctl->replies = ctl->replies;
        Clock poll_clock;
        fs::create_directories(s.dir / "poll");
        auto poll_core = make_core(s.dir / "poll", "STA-P");
        poll_core->set_ops(std::make_shared<pna::Ops>("STA-P", (s.dir / "poll" / "book.db").string()));
        auto poll_gk = std::make_shared<pna::GaleKey>(poll_ctl, (s.dir / "poll-outbox").string());
        poll_gk->set_clock([&poll_clock] { return poll_clock.t.load(); });
        poll_core->set_gale_key(poll_gk);
        start_released(*poll_core);
        auto capabilities = status();
        capabilities.insert(capabilities.size() - 2, R"(,"lqa_poll":true,"lqa_select":true)");
        poll_ctl->replies["status"] = capabilities;
        CHECK(okv(parsed(api(*poll_core, R"({"cmd":"channel_put","name":"RANKED","service":"amateur"})"))));
        poll_ctl->replies["ale_lqa_channel"] = R"({"ok":true,"channel":"RANKED","ranked":true})";
        auto v = parsed(api(*poll_core, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1","lqa_select":true,"lqa_poll":true})"));
        auto summary = sub(v, "confirm");
        CHECK(okv(v) && str(summary, "channel") == "RANKED" && bl(summary, "lqa_poll") && bl(summary, "lqa_ranked"));
        const auto request = parsed(poll_ctl->last("ale_lqa_channel"));
        CHECK(str(request, "to") == "STAB1" && str(request, "service") == "amateur");
        CHECK(poll_ctl->acts() == 0);
        if (okv(v) && str(summary, "channel") == "RANKED") {
            poll_ctl->replies["ale_lqa_channel"] = R"({"ok":true,"channel":"MOVED","ranked":true})";
            poll_clock.add(1);
            CHECK(okv(parsed(confirm(*poll_core, str(v, "prepare_id")))));
            const auto claim = parsed(poll_ctl->last("claim"));
            CHECK(str(claim, "channel") == "RANKED" && bl(claim, "lqa_poll"));
        }
        // The kiosk sends each flag Y or N (gale-web core/api.ts encode): the same prepare; anything else refused.
        {
            poll_ctl->replies["ale_lqa_channel"] = R"({"ok":true,"channel":"RANKED","ranked":true})";
            auto y = parsed(api(*poll_core, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1","lqa_select":"Y","lqa_poll":"Y"})"));
            const auto ys = sub(y, "confirm");
            CHECK(okv(y) && str(ys, "channel") == "RANKED" && bl(ys, "lqa_poll") && bl(ys, "lqa_select"));
            if (okv(y)) CHECK(okv(parsed(api(*poll_core, R"({"cmd":"ale_call_cancel","prepare_id":")" + str(y, "prepare_id") + R"("})"))));
            auto n = parsed(api(*poll_core, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1","lqa_poll":"N"})"));
            CHECK(okv(n) && !bl(sub(n, "confirm"), "lqa_poll"));
            if (okv(n)) CHECK(okv(parsed(api(*poll_core, R"({"cmd":"ale_call_cancel","prepare_id":")" + str(n, "prepare_id") + R"("})"))));
            CHECK(!okv(parsed(api(*poll_core, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1","lqa_poll":"maybe"})"))));
        }
    }

    // ---- Its y: only ale_call_confirm, only with Y, not sooner than 0.5 s,
    // only on its connection; the step and key confirms never take it.
    {
        pna::JsonValue v = parsed(confirm(*core, pid, "N"));
        CHECK(!okv(v) && contains(err_of(v), "confirm=Y"));
        v = parsed(confirm(*core, pid));
        CHECK(!okv(v) && contains(err_of(v), "too soon"));
        clock.add(1);
        v = parsed(api(*core, R"({"cmd":"key_confirm","prepare_id":")" + pid + R"(","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "ale_call_confirm"));
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "ale_call_confirm"));
        // key_cancel never drops it.
        v = parsed(api(*core, R"({"cmd":"key_cancel","prepare_id":")" + pid + R"("})"));
        CHECK(okv(v) && !bl(v, "dropped"));
        std::string other;
        std::thread t([&] {
            pna::KeyConnection c2;
            other = confirm(*core, pid);
        });
        t.join();
        CHECK(!okv(parsed(other)) && contains(err_of(parsed(other)), "another connection"));
        std::thread t2([&] {
            pna::KeyConnection c2;
            other = api(*core, R"({"cmd":"ale_call_cancel","prepare_id":")" + pid + R"("})");
        });
        t2.join();
        CHECK(!okv(parsed(other)) && contains(err_of(parsed(other)), "another connection"));
        // EMCON between the question and the y: refused, still held.
        CHECK(okv(parsed(api(*core, R"({"cmd":"emcon","on":"Y"})"))));
        v = parsed(confirm(*core, pid));
        CHECK(!okv(v) && err_of(v) == kSince);
        release_emcon(*core);
        v = parsed(confirm(*core, pid));
        CHECK(!okv(v) && err_of(v) == kSince);
        CHECK(ctl->acts() == 0);
        // Asked again.
        pid = str(parsed(api(*core, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1","follow_on":"data"})")),
                  "prepare_id");
        clock.add(1);
    }

    // ---- The y places the call: one operator claim with to, on the channel
    // the y showed, owner core; never a standing mode.
    {
        auto changed = parsed(api(*core, R"({"cmd":"ale_call_confirm","prepare_id":")" + pid +
                                        R"(","confirm":"Y","follow_on":"voice"})"));
        CHECK(!okv(changed) && contains(err_of(changed), "follow_on"));
        CHECK(ctl->count("claim") == 0);
        pna::JsonValue v = parsed(confirm(*core, pid));
        CHECK(okv(v) && str(v, "kind") == "ale_call" && str(v, "claim") == "C-1a2b" && bl(v, "granted"));
        CHECK(str(v, "to") == "STAB1" && str(v, "channel") == "PRAC-SEND");
        CHECK(ctl->count("claim") == 1 && ctl->last_timeout() == pna::kAleClaimMs);
        pna::JsonValue q = parsed(ctl->last("claim"));
        CHECK(str(q, "owner") == "core" && str(q, "kind") == "operator" && str(q, "service") == "amateur" &&
              str(q, "to") == "STAB1" && str(q, "channel") == "PRAC-SEND");
        CHECK(!has(q, "standing") && !has(q, "hold_s") && str(q, "follow_on") == "data");
        // Spent: a second y places nothing.
        v = parsed(confirm(*core, pid));
        CHECK(!okv(v) && contains(err_of(v), "no such y dialog"));
        CHECK(ctl->count("claim") == 1);
    }

    // ---- ale_calls: the call's state from the controller's status.
    {
        // Calling: a radio holds the claim.
        ctl->replies["status"] = status("[]", "[]", R"([{"radio":"ft897d","claim":{"claim":"C-1a2b","to":"STAB1"}}])");
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        CHECK(okv(v) && str(sub(v, "ale"), "radio") == "ft897d" && bl(sub(v, "ale"), "running"));
        const pna::JsonValue* calls = v.get("calls");
        CHECK(calls && calls->is_array() && calls->arr.size() == 1);
        CHECK(str(calls->arr[0], "state") == "calling" && str(calls->arr[0], "to") == "STAB1" &&
              str(calls->arr[0], "claim") == "C-1a2b");
        auto with_choices = status();
        with_choices.insert(with_choices.size() - 2,
            R"(,"follow_on":[{"service":"amateur","channel":"PRAC-SEND","role":"data","dial_hz":100},)"
            R"({"service":"amateur","channel":"PRAC-SEND","role":"other"}])");
        ctl->replies["status"] = with_choices;
        const auto advertised = sub(parsed(api(*core, R"({"cmd":"ale_calls"})")), "ale");
        const auto* options = advertised.get("follow_on");
        CHECK(options && options->is_array() && options->arr.size() == 1);
        if (options && options->arr.size() == 1) {
            CHECK(str(options->arr[0], "channel") == "PRAC-SEND");
            CHECK(str(options->arr[0], "role") == "data");
            CHECK(!has(options->arr[0], "dial_hz"));
        }
        // Linked: status.linked holds its claim; and the link is listed.
        ctl->replies["status"] = status(
            R"([{"radio":"ft897d","service":"amateur","channel":"PRAC-SEND","to":"STAB1","role":"caller","claim":"C-1a2b",)"
            R"("since":"2099-12-31T15:00:00Z","lqa":{"rx":"20","tx":null}}])",
            R"([{"claim":"C-1a2b","to":"STAB1","service":"amateur","channel":"PRAC-SEND","result":"linked","why":""}])");
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        CHECK(str(v.get("calls")->arr[0], "state") == "linked" &&
              str(v.get("calls")->arr[0], "since") == "2099-12-31T15:00:00Z");
        CHECK(v.get("linked")->arr.size() == 1 && str(v.get("linked")->arr[0], "role") == "caller");
        // No reply start from the controller: null, and no terms.
        {
            const pna::JsonValue& c0 = v.get("calls")->arr[0];
            CHECK(c0.get("reply_ms") && c0.get("reply_ms")->type == pna::JsonValue::Type::Null);
            CHECK(c0.get("twr_ms") && c0.get("twr_ms")->type == pna::JsonValue::Type::Null);
            CHECK(c0.get("reply_early_ms") && c0.get("reply_early_ms")->type == pna::JsonValue::Type::Null);
            CHECK(c0.get("reply_unmeasured") && c0.get("reply_unmeasured")->is_array() &&
                  c0.get("reply_unmeasured")->arr.empty());
            CHECK(c0.get("reply_tx_start_ms") && c0.get("reply_tx_start_ms")->type == pna::JsonValue::Type::Null);
            CHECK(c0.get("reply_rx_path_ms") && c0.get("reply_rx_path_ms")->type == pna::JsonValue::Type::Null);
        }
        // The reply's start, Twr and the terms not in it, from the outcome that carries them: still there
        // when a newer outcome (released) does not; a term that is not a plain name is left out.
        ctl->replies["status"] = status("[]",
            R"([{"claim":"C-1a2b","to":"STAB1","service":"amateur","result":"released","why":"released"},)"
            R"({"claim":"C-1a2b","to":"STAB1","service":"amateur","result":"linked","why":"","reply_ms":1043.46,)"
            R"("twr_ms":1306.6666666666667,"reply_early_ms":4,"reply_unmeasured":["rx_path","tx_tail","7.1 MHz"],)"
            R"("reply_tx_start_ms":45.24,"reply_rx_path_ms":"12"}])");
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        {
            const pna::JsonValue& c0 = v.get("calls")->arr[0];
            CHECK(str(c0, "state") == "ended");
            CHECK(c0.get("reply_ms") && c0.get("reply_ms")->type == pna::JsonValue::Type::Number &&
                  std::fabs(c0.get("reply_ms")->n - 1043.5) < 1e-9);
            CHECK(c0.get("twr_ms") && std::fabs(c0.get("twr_ms")->n - 1306.7) < 1e-9);
            CHECK(c0.get("reply_early_ms") && std::fabs(c0.get("reply_early_ms")->n - 4.0) < 1e-9);
            const pna::JsonValue* t = c0.get("reply_unmeasured");
            CHECK(t && t->is_array() && t->arr.size() == 2 && t->arr[0].s == "rx_path" && t->arr[1].s == "tx_tail");
            // The measured late terms: a number to 0.1 ms; anything else is null.
            CHECK(c0.get("reply_tx_start_ms") && std::fabs(c0.get("reply_tx_start_ms")->n - 45.2) < 1e-9);
            CHECK(c0.get("reply_rx_path_ms") && c0.get("reply_rx_path_ms")->type == pna::JsonValue::Type::Null);
            // The row's keys are the contract's AleCallState, no more and no fewer (api/core-api.json).
            std::ifstream f(std::string(PNA_SOURCE_DIR) + "/api/core-api.json");
            std::stringstream text;
            text << f.rdbuf();
            pna::JsonValue contract;
            CHECK(pna::parse_json(text.str(), contract));
            const pna::JsonValue* types = contract.get("types");
            const pna::JsonValue* ty = types ? types->get("AleCallState") : nullptr;
            const pna::JsonValue* fields = ty ? ty->get("fields") : nullptr;
            CHECK(fields && fields->is_object());
            if (fields) {
                for (auto& [k, x] : c0.obj)
                    if (!fields->get(k)) std::printf("ale_calls writes %s, which AleCallState does not list\n", k.c_str());
                for (auto& [k, x] : fields->obj)
                    if (!c0.get(k)) std::printf("AleCallState lists %s, which ale_calls does not write\n", k.c_str());
                CHECK(fields->obj.size() == c0.obj.size());
                for (auto& [k, x] : c0.obj) CHECK(fields->get(k) != nullptr);
            }
        }
        // Failed, with the controller's why: the newest outcome wins.
        ctl->replies["status"] = status("[]",
            R"([{"claim":"C-1a2b","to":"STAB1","service":"amateur","result":"failed","why":"no response"},)"
            R"({"claim":"C-1a2b","to":"STAB1","service":"amateur","result":"linked","why":""}])");
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        CHECK(str(v.get("calls")->arr[0], "state") == "failed" && str(v.get("calls")->arr[0], "why") == "no response");
        CHECK(str(v.get("calls")->arr[0], "at").empty());  // an outcome with no at: none
        CHECK(v.get("calls")->arr[0].get("lqa") && v.get("calls")->arr[0].get("lqa")->type == pna::JsonValue::Type::Null);
        // An individual LQA poll (greybeard-ale #147): state polled, with its measurement both ways from the polled
        // outcome, as the contract's AleLqa; a code of 31 (no measurement) or one past 30 reads null.
        ctl->replies["status"] = status("[]",
            R"([{"claim":"C-1a2b","to":"STAB1","service":"amateur","channel":"PRAC-SEND","role":"caller","result":"polled",)"
            R"("why":"","at":"2099-12-31T15:03:00Z","lqa":{"rx":"3/21","tx":"31/40"}}])");
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        {
            const pna::JsonValue& c0 = v.get("calls")->arr[0];
            CHECK(str(c0, "state") == "polled" && str(c0, "channel") == "PRAC-SEND");
            const pna::JsonValue* q = c0.get("lqa");
            CHECK(q && q->is_object() && keys_are(*q, "AleLqa"));
            CHECK(code_of(q, "rx_ber") == 3 && code_of(q, "rx_sinad") == 21);
            CHECK(q && q->get("tx_ber") && q->get("tx_ber")->type == pna::JsonValue::Type::Null);
            CHECK(q && q->get("tx_sinad") && q->get("tx_sinad")->type == pna::JsonValue::Type::Null);
            CHECK(keys_are(c0, "AleCallState"));
        }
        // A polled outcome with no measurement: polled, lqa null. A linked outcome that carries lqa: none shown.
        ctl->replies["status"] = status("[]",
            R"([{"claim":"C-1a2b","to":"STAB1","service":"amateur","result":"polled","why":""}])");
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        CHECK(str(v.get("calls")->arr[0], "state") == "polled");
        CHECK(v.get("calls")->arr[0].get("lqa") && v.get("calls")->arr[0].get("lqa")->type == pna::JsonValue::Type::Null);
        // The controller's LQA store (status.ale.lqa), passed through read only as ale.lqa: each entry with a
        // service, a station and a channel, its measurement both ways (AleLqa) or failed; an entry missing any of
        // the three is left out, and so is anything the contract does not list (its age).
        {
            std::string st = status();
            st.insert(st.size() - 2,
                      R"(,"lqa":[{"service":"amateur","to":"STAB1","channel":"PRAC-SEND","age_s":3.2,)"
                      R"("rx":{"ber":2,"sinad":18},"tx":{"ber":4,"sinad":15}},)"
                      R"({"service":"amateur","to":"STAB1","channel":"PRAC-OTHER","age_s":1.0,"failed":true},)"
                      R"({"service":"amateur","to":"","channel":"PRAC-SEND","rx":{"ber":1,"sinad":1},"tx":{"ber":1,"sinad":1}}])");
            ctl->replies["status"] = st;
            v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
            const pna::JsonValue* store = sub(v, "ale").get("lqa");
            CHECK(store && store->is_array() && store->arr.size() == 2);
            if (store && store->is_array() && store->arr.size() == 2) {
                const pna::JsonValue& e0 = store->arr[0];
                CHECK(keys_are(e0, "AleLqaStored") && keys_are(store->arr[1], "AleLqaStored"));
                CHECK(str(e0, "to") == "STAB1" && str(e0, "channel") == "PRAC-SEND" && !bl(e0, "failed"));
                const pna::JsonValue* q = e0.get("lqa");
                CHECK(code_of(q, "rx_ber") == 2 && code_of(q, "rx_sinad") == 18 && code_of(q, "tx_ber") == 4 &&
                      code_of(q, "tx_sinad") == 15);
                CHECK(str(store->arr[1], "channel") == "PRAC-OTHER" && bl(store->arr[1], "failed"));
                CHECK(store->arr[1].get("lqa") && store->arr[1].get("lqa")->type == pna::JsonValue::Type::Null);
            }
            // No store from the controller: an empty list.
            ctl->replies["status"] = status();
            v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
            store = sub(v, "ale").get("lqa");
            CHECK(store && store->is_array() && store->arr.empty());
        }
        // Ended (released), with when the link ended (MAIN shows the drop and its time; MIL-STD-188-141B
        // A.5.5.3.5); and with no outcome at all, no time.
        ctl->replies["status"] = status("[]",
            R"([{"claim":"C-1a2b","to":"STAB1","service":"amateur","result":"released","why":"released",)"
            R"("at":"2099-12-31T15:02:00Z"}])");
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        CHECK(str(v.get("calls")->arr[0], "state") == "ended" && str(v.get("calls")->arr[0], "at") == "2099-12-31T15:02:00Z");
        ctl->replies["status"] = status();
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        CHECK(str(v.get("calls")->arr[0], "state") == "ended" && contains(str(v.get("calls")->arr[0], "why"), "no outcome"));
        CHECK(str(v.get("calls")->arr[0], "at").empty());
        // Waiting in line.
        ctl->replies["status"] = status("[]", "[]", "[]",
                                        R"([{"claim":"C-1a2b","radio":"ft897d","service":"amateur","why":"the radio is busy"}])");
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        CHECK(str(v.get("calls")->arr[0], "state") == "waiting" && str(v.get("calls")->arr[0], "why") == "the radio is busy");
        // Calls to this station, answered or not: role called, never a call of ours.
        ctl->replies["status"] = status("[]",
            R"([{"claim":null,"to":"STAC1","service":"amateur","channel":null,"role":"called","result":"refused",)"
            R"("why":"no standing grant for ale in service amateur","at":"2099-12-31T15:01:00Z"},)"
            R"({"claim":"C-9","to":"STAC1","service":"amateur","channel":"PRAC-SEND","role":"called","result":"linked","why":"",)"
            R"("answer_tx_ms":802.04,"answer_order_ms":3.1,"answer_gate_ms":63,"answer_send_ms":7,"answer_ptt_ms":175,)"
            R"("answer_play_ms":null,"answer_sum_ms":1050.1,"answer_rx_ms":104.9,"unit_times":{"order":"x"}},)"
            R"({"claim":"C-1a2b","to":"STAB1","service":"amateur","role":"caller","result":"failed","why":"no response"}])");
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        const pna::JsonValue* ans = v.get("answers");
        // Neither answer is a poll: no measurement on either.
        if (ans && ans->arr.size() == 2)
            for (auto& a : ans->arr) CHECK(a.get("lqa") && a.get("lqa")->type == pna::JsonValue::Type::Null);
        CHECK(ans && ans->arr.size() == 2 && str(ans->arr[0], "result") == "refused" && str(ans->arr[0], "from") == "STAC1");
        CHECK(contains(str(ans->arr[0], "why"), "no standing grant for ale"));
        // The channel it was answered on (MAIN shows the link's channel); none for a call not answered.
        CHECK(str(ans->arr[0], "channel").empty() && str(ans->arr[1], "channel") == "PRAC-SEND");
        // The answer phase by phase, as the controller timed it (greybeard-ale docs/ale-link.md, "The answer's
        // timing"): numbers to 0.1 ms, null where it gave none; a refused call has none.
        if (ans && ans->arr.size() == 2) {
            const pna::JsonValue& a1 = ans->arr[1];
            auto ms = [&](const pna::JsonValue& a, const char* k) {
                const pna::JsonValue* x = a.get(k);
                return x && x->type == pna::JsonValue::Type::Number ? x->n : -1.0;
            };
            CHECK(std::fabs(ms(a1, "answer_tx_ms") - 802.0) < 1e-9 && std::fabs(ms(a1, "answer_order_ms") - 3.1) < 1e-9);
            CHECK(ms(a1, "answer_gate_ms") == 63 && ms(a1, "answer_send_ms") == 7 && ms(a1, "answer_ptt_ms") == 175);
            CHECK(std::fabs(ms(a1, "answer_sum_ms") - 1050.1) < 1e-9 && std::fabs(ms(a1, "answer_rx_ms") - 104.9) < 1e-9);
            CHECK(a1.get("answer_play_ms") && a1.get("answer_play_ms")->type == pna::JsonValue::Type::Null);
            CHECK(!a1.get("unit_times"));
            CHECK(ans->arr[0].get("answer_sum_ms") && ans->arr[0].get("answer_sum_ms")->type == pna::JsonValue::Type::Null);
            // Each row's keys are the contract's AleAnswer, no more and no fewer (api/core-api.json).
            std::ifstream f(std::string(PNA_SOURCE_DIR) + "/api/core-api.json");
            std::stringstream text;
            text << f.rdbuf();
            pna::JsonValue contract;
            CHECK(pna::parse_json(text.str(), contract));
            const pna::JsonValue* types = contract.get("types");
            const pna::JsonValue* ty = types ? types->get("AleAnswer") : nullptr;
            const pna::JsonValue* fields = ty ? ty->get("fields") : nullptr;
            CHECK(fields && fields->is_object());
            if (fields)
                for (auto& a : ans->arr) {
                    for (auto& [k, x] : a.obj)
                        if (!fields->get(k)) std::printf("ale_calls' answers write %s, which AleAnswer does not list\n", k.c_str());
                    for (auto& [k, x] : fields->obj)
                        if (!a.get(k)) std::printf("AleAnswer lists %s, which ale_calls' answers do not write\n", k.c_str());
                    CHECK(fields->obj.size() == a.obj.size());
                }
        }
        // An LQA poll this station answered: result polled, with the measurement both ways as it reported it.
        ctl->replies["status"] = status("[]",
            R"([{"claim":"C-10","to":"STAC1","service":"amateur","channel":"PRAC-SEND","role":"called","result":"polled",)"
            R"("why":"","at":"2099-12-31T15:04:00Z","lqa":{"rx":"5/12","tx":"6/10"}}])");
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        ans = v.get("answers");
        CHECK(ans && ans->arr.size() == 1);
        if (ans && ans->arr.size() == 1) {
            CHECK(str(ans->arr[0], "result") == "polled" && keys_are(ans->arr[0], "AleAnswer"));
            const pna::JsonValue* q = ans->arr[0].get("lqa");
            CHECK(code_of(q, "rx_ber") == 5 && code_of(q, "rx_sinad") == 12 && code_of(q, "tx_ber") == 6 &&
                  code_of(q, "tx_sinad") == 10);
        }
        CHECK(ctl->acts() == 1);  // reads send nothing that acts
    }

    // ---- Release: only a call placed here; the controller's answer passed on.
    {
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"ale_call_release","claim":"C-other"})"));
        CHECK(!okv(v) && contains(err_of(v), "not an ALE call placed here"));
        CHECK(ctl->count("release") == 0);
        v = parsed(api(*core, R"({"cmd":"ale_call_release","claim":"C-1a2b"})"));
        CHECK(okv(v) && bl(v, "released") && str(v, "to") == "STAB1");
        CHECK(ctl->count("release") == 1 && contains(ctl->last("release"), "\"claim\":\"C-1a2b\""));
    }

    // ---- A claim the controller refuses: its reason, nothing kept.
    {
        ctl->replies["status"] = status();
        ctl->replies["claim"] = R"({"ok":false,"reason":"no ALE link to STAB1: the radio is not free"})";
        std::string id = str(parsed(prepare(*core)), "prepare_id");
        clock.add(1);
        pna::JsonValue v = parsed(confirm(*core, id));
        CHECK(!okv(v) && contains(err_of(v), "the station controller: no ALE link to STAB1"));
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        CHECK(v.get("calls")->arr.size() == 1);  // only the first call
    }

    // ---- Cancel, and expiry: nothing sent.
    ctl->clear();
    {
        std::string id = str(parsed(prepare(*core)), "prepare_id");
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"ale_call_cancel","prepare_id":")" + id + R"("})"));
        CHECK(okv(v) && bl(v, "dropped"));
        clock.add(1);
        CHECK(!okv(parsed(confirm(*core, id))));
        id = str(parsed(prepare(*core)), "prepare_id");
        clock.add(121);
        v = parsed(confirm(*core, id));
        CHECK(!okv(v) && (contains(err_of(v), "expired") || contains(err_of(v), "no such y dialog")));
        CHECK(ctl->acts() == 0);
    }

    // ---- The operator's pick of channel (BOOK picks the channel; Alex, 2026-12-01; the calling station chooses
    // the channel it calls on, MIL-STD-188-141B A.5.5.2.3): a channel of the service in the channel plan goes in
    // the y and in the claim; any other is refused at the prepare, nothing asked; no pick is the send channel.
    // A core with a station book: its channel plan is where a pick is looked up.
    ctl->clear();
    {
        fs::create_directories(s.dir / "booked");
        auto booked = make_core(s.dir / "booked", "STA-C");
        booked->set_ops(std::make_shared<pna::Ops>("STA-C", (s.dir / "booked" / "STA-C.db").string()));
        booked->set_gale_key(gk);
        start_released(*booked);
        const std::string claim_was = ctl->replies["claim"], status_was = ctl->replies["status"];
        ctl->replies["claim"] = R"({"ok":true,"claim":"C-2b3c","granted":true,"radio":"ft897d","linked":[]})";
        ctl->replies["status"] = status();
        CHECK(okv(parsed(api(*booked, R"({"cmd":"channel_put","name":"PRAC-TWO","service":"amateur"})"))));
        auto prepare_on = [&](const std::string& ch) {
            return parsed(api(*booked, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1","channel":")" + ch + R"("})"));
        };
        pna::JsonValue v = prepare_on("PRAC-TWO");
        CHECK(okv(v) && str(sub(v, "confirm"), "channel") == "PRAC-TWO");
        clock.add(1);
        v = parsed(confirm(*booked, str(v, "prepare_id")));
        CHECK(okv(v) && str(v, "channel") == "PRAC-TWO");
        CHECK(contains(ctl->last("claim"), R"("channel":"PRAC-TWO")"));
        for (const char* bad : {"NOT-A-CHANNEL", "PRAC-NONE"}) {
            ctl->clear();
            v = prepare_on(bad);
            CHECK(!okv(v) && contains(err_of(v), "is not a channel of amateur in the channel plan"));
            CHECK(ctl->acts() == 0);
        }
        v = parsed(prepare(*booked));  // no pick: the controller's send channel, as before
        CHECK(okv(v) && str(sub(v, "confirm"), "channel") == "PRAC-SEND");
        api(*booked, R"({"cmd":"ale_call_cancel","prepare_id":")" + str(v, "prepare_id") + R"("})");
        booked->stop();
        ctl->replies["claim"] = claim_was;
        ctl->replies["status"] = status_was;
    }
    // A core with no station book takes no pick: refused, nothing asked.
    ctl->clear();
    {
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1","channel":"PRAC-TWO"})"));
        CHECK(!okv(v) && contains(err_of(v), "is not a channel of amateur in the channel plan"));
        CHECK(ctl->acts() == 0);
    }

    // ---- Collective calls (#63; MIL-STD-188-141B Appendix A, docs/api.md "ALE calls"): `to` is one string, a
    // group call's individual addresses joined by commas in call order.
    ctl->clear();
    {
        using pna::AleCall;
        auto call_of = [](const char* to) { return pna::ale_address(to).call; };
        // Every accepted form.
        CHECK(call_of("STAB1") == AleCall::individual && call_of("ABCDEFGHIJKLMNO") == AleCall::individual);
        CHECK(call_of("BOB,EDGAR,SAMUEL") == AleCall::group);   // A.5.2.4.6, figure A-35's group
        CHECK(call_of("K1,ABCDEFGHIJKLMNO") == AleCall::group);
        CHECK(call_of("ABCDEFGHIJKLMNO,PQRSTUVWXYZ0123,456789") == AleCall::group);  // 12 words (A.5.5.4.3)
        CHECK(call_of("AAA1,AAA2,AAA3,B,C,D,E") == AleCall::group);  // 5 unique first words: AAA, B@@ ... E@@
        CHECK(call_of("@?@") == AleCall::allcall);                // global AllCall (A.5.2.4.7)
        CHECK(call_of("@A@") == AleCall::allcall && call_of("@7@") == AleCall::allcall);  // selective
        CHECK(call_of("@A@,@B@") == AleCall::allcall);            // more than one selective (A.5.5.4.4)
        CHECK(call_of("@@?") == AleCall::anycall);                // global AnyCall (A.5.2.4.8)
        CHECK(call_of("@@A") == AleCall::anycall && call_of("@@0") == AleCall::anycall);  // selective
        CHECK(call_of("@AB") == AleCall::anycall && call_of("@9Z") == AleCall::anycall);  // double selective
        CHECK(call_of("@@A,@BC") == AleCall::anycall);            // more than one selective (A.5.5.4.5)
        CHECK(std::string(pna::ale_call_name(AleCall::group)) == "group" &&
              std::string(pna::ale_call_name(AleCall::allcall)) == "allcall" &&
              std::string(pna::ale_call_name(AleCall::anycall)) == "anycall" &&
              std::string(pna::ale_call_name(AleCall::individual)) == "individual" &&
              std::string(pna::ale_call_name(AleCall::invalid)).empty());
        // Every malformed form, each with its why.
        struct Bad {
            const char* to;
            const char* why;
        };
        for (const Bad& b : {Bad{"@@@", "null address"}, {"?@?", "in-link"}, {"@A?", "wildcard"}, {"@?B", "wildcard"},
                             {"@??", "wildcard"}, {"???", "wildcard"}, {"AB?", "wildcard"}, {"@a@", "A-Z and 0-9"},
                             {"@AB@", "A-Z and 0-9"}, {"@", "A-Z and 0-9"}, {"@@", "A-Z and 0-9"},
                             {"BOB,,SAM", "address 2 of the list: none"}, {"BOB,", "address 2 of the list: none"},
                             {",BOB", "address 1 of the list: none"}, {"BOB, SAM", "address 2 of the list"},
                             {"BOB,bob", "address 2 of the list"}, {"BOB,EDG?", "wildcard"},
                             {"BOB,BOB", "appears once in a group call"}, {"BOB,EDGAR,BOB", "A.5.2.4.6"},
                             {"@A@,@A@", "selects no more stations"}, {"@?@,@A@", "global AllCall"},
                             {"@A@,@?@", "global AllCall"}, {"@@?,@@A", "global AnyCall"},
                             {"BOB,@A@", "does not mix"}, {"@A@,BOB", "does not mix"}, {"@A@,@@B", "does not mix"},
                             {"@@B,@CD,@E@", "does not mix"}, {"BOB,@@@", "null address"},
                             {"ABCDEFGHIJKLMNO,PQRSTUVWXYZ0123,456789,X", "13 ALE words"},
                             {"A,B,C,D,E,F", "6 different first words"},
                             {"BOB,ABCDEFGHIJKLMNOP", "at most 15 characters"}}) {
            const pna::AleAddress a = pna::ale_address(b.to);
            CHECK(a.call == AleCall::invalid);
            if (!contains(a.why, b.why)) std::printf("ale_address(%s): %s\n", b.to, a.why.c_str());
            CHECK(contains(a.why, b.why));
            // The prepare refuses it with the rule and the why, and asks the controller nothing.
            pna::JsonValue v = parsed(prepare(*core, b.to));
            CHECK(!okv(v) && contains(err_of(v), "individual ALE address") && contains(err_of(v), "AnyCall") &&
                  contains(err_of(v), b.why));
        }
        CHECK(ctl->got().empty());

        // A group call through the core: the y's summary and the claim carry `to` as given and `call`; ale_calls
        // reports it under that `to`, a row of the contract's AleCallState as for any call.
        const std::string claim_was = ctl->replies["claim"], status_was = ctl->replies["status"];
        ctl->replies["claim"] = R"({"ok":true,"claim":"C-3c4d","granted":true,"radio":"ft897d","linked":[]})";
        ctl->replies["status"] = status();
        pna::JsonValue v = parsed(prepare(*core, "BOB,EDGAR,SAMUEL"));
        CHECK(okv(v));
        const pna::JsonValue c = sub(v, "confirm");
        CHECK(str(c, "kind") == "ale_call" && str(c, "to") == "BOB,EDGAR,SAMUEL" && str(c, "call") == "group" &&
              str(c, "channel") == "PRAC-SEND" && str(c, "control") == "local");
        CHECK(ctl->acts() == 0);
        clock.add(1);
        v = parsed(confirm(*core, str(v, "prepare_id")));
        CHECK(okv(v) && str(v, "claim") == "C-3c4d" && str(v, "to") == "BOB,EDGAR,SAMUEL" && str(v, "call") == "group");
        CHECK(ctl->count("claim") == 1);
        pna::JsonValue q = parsed(ctl->last("claim"));
        CHECK(str(q, "kind") == "operator" && str(q, "owner") == "core" && str(q, "to") == "BOB,EDGAR,SAMUEL" &&
              str(q, "call") == "group" && str(q, "channel") == "PRAC-SEND" && !has(q, "follow_on") &&
              !has(q, "lqa_poll"));
        ctl->replies["status"] =
            status("[]", "[]", R"([{"radio":"ft897d","claim":{"claim":"C-3c4d","to":"BOB,EDGAR,SAMUEL"}}])");
        v = parsed(api(*core, R"({"cmd":"ale_calls"})"));
        const pna::JsonValue* calls = v.get("calls");
        CHECK(calls && calls->is_array() && !calls->arr.empty());
        if (calls && calls->is_array() && !calls->arr.empty()) {
            CHECK(str(calls->arr[0], "claim") == "C-3c4d" && str(calls->arr[0], "to") == "BOB,EDGAR,SAMUEL" &&
                  str(calls->arr[0], "state") == "calling");
            CHECK(keys_are(calls->arr[0], "AleCallState"));
        }
        // An individual call's y and claim name no `call`, as before #63.
        ctl->clear();
        ctl->replies["status"] = status();
        v = parsed(prepare(*core));
        CHECK(okv(v) && !has(sub(v, "confirm"), "call"));
        clock.add(1);
        v = parsed(confirm(*core, str(v, "prepare_id")));
        CHECK(okv(v) && !has(v, "call") && !has(parsed(ctl->last("claim")), "call"));
        ctl->replies["claim"] = claim_was;
        ctl->replies["status"] = status_was;
    }

    // ---- The round (mARScom-link#29; MIL-STD-188-141B A.5.5.2.3, A.5.5.3.1): a call with no answer goes on to the
    // next channel of the list that one y permits.
    {
        auto rc = std::make_shared<FakeController>();
        Clock rclock;
        fs::create_directories(s.dir / "round");
        auto rcore = make_core(s.dir / "round", "STA-R");
        rcore->set_ops(std::make_shared<pna::Ops>("STA-R", (s.dir / "round" / "book.db").string()));
        auto rgk = std::make_shared<pna::GaleKey>(rc, (s.dir / "round-outbox").string());
        rgk->set_clock([&rclock] { return rclock.t.load(); });
        rcore->set_gale_key(rgk);
        start_released(*rcore);
        const std::string plain = status();
        auto with = [&](const std::string& more, std::string st = status()) {
            st.insert(st.size() - 2, more);
            return st;
        };
        const std::string able = with(R"(,"next_channel":true)");
        rc->replies["claim"] = R"({"ok":true,"claim":"C-77aa","granted":true,"radio":"ft897d","linked":[]})";
        rc->replies["release"] = R"({"ok":true,"released":true})";
        for (const char* l : {"ONE-A", "TWO", "THREE"})
            CHECK(okv(parsed(api(*rcore, std::string(R"({"cmd":"channel_put","name":")") + l + R"(","service":"amateur"})"))));
        CHECK(okv(parsed(api(*rcore, R"({"cmd":"channel_put","name":"ELSEWHERE","service":"mars"})"))));  // another service's
        const std::string rows =
            R"({"channel":"TWO","why":"measured","age_s":61.24,"rx":{"ber":2,"sinad":18},"tx":{"ber":4,"sinad":15}},)"
            R"({"channel":"ONE-A","why":"not_measured","age_s":null,"rx":null,"tx":null},)"
            R"({"channel":"THREE","why":"recent_failure","age_s":12,"rx":null,"tx":null})";
        auto list = [](const std::string& channels, const std::string& limits = R"("calls_per_channel":1,"max_s":180)") {
            return R"({"ok":true,"channel":"TWO","ranked":true,"channels":[)" + channels + "]," + limits + "}";
        };
        auto ask = [&](const std::string& more = R"(,"next_channel":"Y")") {
            return parsed(api(*rcore, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1")" + more + "}"));
        };
        auto yes = [&](const pna::JsonValue& v, const std::string& more) {
            rclock.add(1);
            return parsed(api(*rcore, R"({"cmd":"ale_call_confirm","confirm":"Y","prepare_id":")" + str(v, "prepare_id") +
                                          "\"" + more + "}"));
        };
        const std::string shown = R"(,"channels":"TWO,ONE-A,THREE")";

        // A controller that does not know the round: refused before it is asked for a list.
        rc->replies["status"] = plain;
        rc->replies["ale_lqa_channel"] = list(rows);
        pna::JsonValue v = ask();
        CHECK(!okv(v) && contains(err_of(v), "next_channel is unavailable") && rc->count("ale_lqa_channel") == 0);
        CHECK(!bl(sub(parsed(api(*rcore, R"({"cmd":"ale_calls"})")), "ale"), "next_channel"));
        rc->replies["status"] = able;
        CHECK(bl(sub(parsed(api(*rcore, R"({"cmd":"ale_calls"})")), "ale"), "next_channel"));

        // What it does not go with; nothing is asked of the controller.
        rc->clear();
        for (const char* more : {R"(,"next_channel":"Y","channel":"TWO")", R"(,"next_channel":"Y","lqa_select":"Y")",
                                 R"(,"next_channel":"Y","lqa_poll":"Y")", R"(,"next_channel":"Y","follow_on":"data")",
                                 R"(,"next_channel":"maybe")"})
            CHECK(!okv(ask(more)));
        v = parsed(api(*rcore, R"({"cmd":"ale_call_prepare","service":"amateur","to":"BOB,EDGAR","next_channel":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "collective"));
        CHECK(rc->got().empty());

        // The question names the channels in the controller's order, each with its reason, and the limits.
        v = ask(R"(,"next_channel":"Y","amd":"HELLO")");
        CHECK(okv(v));
        {
            const pna::JsonValue c = sub(v, "confirm");
            CHECK(bl(c, "next_channel") && str(c, "channel") == "TWO" && nm(c, "max_s") == 180 &&
                  nm(c, "calls_per_channel") == 1 && str(c, "amd") == "HELLO");
            const pna::JsonValue* l = c.get("channels");
            CHECK(l && l->is_array() && l->arr.size() == 3);
            if (l && l->arr.size() == 3) {
                CHECK(str(l->arr[0], "channel") == "TWO" && str(l->arr[1], "channel") == "ONE-A" &&
                      str(l->arr[2], "channel") == "THREE");
                for (auto& e : l->arr) CHECK(keys_are(e, "AleRoundChoice"));
                CHECK(code_of(l->arr[0].get("lqa"), "tx_sinad") == 15 && std::fabs(nm(l->arr[0], "age_s") - 61.2) < 1e-9);
                CHECK(l->arr[1].get("lqa")->type == pna::JsonValue::Type::Null);
                CHECK(str(l->arr[2], "why") == "recent_failure");
            }
            const auto q = parsed(rc->last("ale_lqa_channel"));
            CHECK(bl(q, "list") && nm(q, "amd_chars") == 5 && str(q, "to") == "STAB1");
        }
        CHECK(rc->acts() == 0);

        // The y returns the list that was shown. Another order, a channel less, a channel more, no list: nothing is
        // sent, and the question is spent.
        for (const char* wrong : {"", R"(,"channels":"ONE-A,TWO,THREE")", R"(,"channels":"TWO,ONE-A")",
                                  R"(,"channels":"TWO,ONE-A,THREE,FOUR")", R"(,"channels":"")"}) {
            v = ask();
            auto r = yes(v, wrong);
            CHECK(!okv(r) && contains(err_of(r), "not the list of this question"));
            CHECK(!okv(yes(v, shown)));
            CHECK(rc->acts() == 0);
        }

        // The controller's list at the y is not asked again: the claim carries the list that was shown, and no other.
        v = ask(R"(,"next_channel":"Y","amd":"HELLO")");
        rc->replies["ale_lqa_channel"] = list(R"({"channel":"THREE","why":"measured"},{"channel":"TWO","why":"measured"})");
        auto r = yes(v, shown);
        CHECK(okv(r) && str(r, "claim") == "C-77aa" && str(r, "channel") == "TWO" && bl(r, "next_channel"));
        CHECK(rc->count("claim") == 1);
        CHECK(rc->last("claim") ==
              R"({"cmd":"claim","owner":"core","service":"amateur","kind":"operator","to":"STAB1","channel":"TWO",)"
              R"("confirmed":true,"amd":"HELLO","channels":["TWO","ONE-A","THREE"],"round_max_s":180})");
        CHECK(!okv(yes(v, shown)) && rc->count("claim") == 1);
        rc->replies["ale_lqa_channel"] = list(rows);

        // EMCON between the question and the y, and EMCON switched on and off again: no claim.
        rc->clear();
        v = ask();
        CHECK(okv(parsed(api(*rcore, R"({"cmd":"emcon","on":"Y"})"))));
        CHECK(!okv(yes(v, shown)) && !okv(ask()));
        release_emcon(*rcore);
        CHECK(!okv(yes(v, shown)) && rc->acts() == 0);
        // EMCON while the controller takes the claim: the one claim is given back, and with it every channel.
        v = ask();
        rc->on_cmd = [&](const std::string& cmd) {
            if (cmd != "claim") return;
            std::thread t([&] { api(*rcore, R"({"cmd":"emcon","on":"Y"})"); });
            t.detach();
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        };
        r = yes(v, shown);
        rc->on_cmd = nullptr;
        CHECK(!okv(r) && rc->count("claim") == 1 && rc->count("release") == 1 && contains(rc->last("release"), "C-77aa"));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        release_emcon(*rcore);

        // A list this core does not accept: refused, never shortened, and no question.
        rc->clear();
        struct BadList {
            std::string reply;
            const char* why;
        };
        const std::string one = R"({"channel":"ONE-A","why":"measured"})";
        for (const BadList& b :
             {BadList{R"({"ok":true,"channel":"TWO","ranked":true})", "gave no list"},
              {list(one + R"(,{"channel":"ELSEWHERE","why":"measured"})"), "not a channel of this service"},
              {list(one + R"(,{"channel":"NOWHERE","why":"measured"})"), "not a channel of this service"},
              {list(one + R"(,{"channel":"ONE-A,TWO","why":"measured"})"), "not a channel of this service"},
              {list(one + R"(,{"why":"measured"})"), "not a channel of this service"},
              {list(one + "," + one), "twice"},
              {list(one + R"(,{"channel":"TWO","why":"because"})"), "no reason"},
              {list(rows, R"("calls_per_channel":1,"max_s":301)"), "time limit"},
              {list(rows, R"("calls_per_channel":1,"max_s":0)"), "time limit"},
              {list(rows, R"("calls_per_channel":1,"max_s":9.5)"), "time limit"},
              {list(rows, R"("calls_per_channel":1)"), "time limit"},
              {list(rows, R"("calls_per_channel":2,"max_s":180)"), "one call on each channel"}}) {
            rc->replies["ale_lqa_channel"] = b.reply;
            v = ask();
            if (!contains(err_of(v), b.why)) std::printf("a bad list: %s\n", err_of(v).c_str());
            CHECK(!okv(v) && contains(err_of(v), b.why) && !has(v, "prepare_id"));
        }
        CHECK(rc->acts() == 0);

        // One channel, or none: the call of always, on that channel, with no round.
        for (const std::string& few : {list(R"({"channel":"THREE","why":"measured"})"),
                                       std::string(R"({"ok":true,"channel":"THREE","ranked":false,"channels":[]})")}) {
            rc->clear();
            rc->replies["ale_lqa_channel"] = few;
            v = ask();
            const auto c = sub(v, "confirm");
            CHECK(okv(v) && has(c, "next_channel") && !bl(c, "next_channel") && str(c, "channel") == "THREE" &&
                  !has(c, "channels") && !has(c, "max_s"));
            r = yes(v, "");
            CHECK(okv(r) && !has(r, "next_channel"));
            CHECK(rc->last("claim") ==
                  R"({"cmd":"claim","owner":"core","service":"amateur","kind":"operator","to":"STAB1","channel":"THREE",)"
                  R"("confirmed":true})");
        }

        // A screen that does not know the round: its question and its claim are byte for byte as before, whether the
        // controller can do a round or not; and a list that comes with its y is refused.
        for (const std::string& st : {plain, able})
            for (const char* more : {"", R"(,"next_channel":"N")"}) {
                rc->clear();
                rc->replies["status"] = st;
                const std::string text = api(*rcore, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1")" +
                                                         std::string(more) + "}");
                v = parsed(text);
                CHECK(text == R"({"ok":true,"prepare_id":")" + str(v, "prepare_id") +
                                  R"(","expires_s":120,"confirm":{"kind":"ale_call","to":"STAB1","service":"amateur",)"
                                  R"("channel":"PRAC-SEND","lqa_poll":false,"lqa_select":false,"lqa_ranked":false,)"
                                  R"("control":"local"},"store_mode":"real"})");
                CHECK(okv(yes(v, "")) && rc->count("ale_lqa_channel") == 0);
                CHECK(rc->last("claim") ==
                      R"({"cmd":"claim","owner":"core","service":"amateur","kind":"operator","to":"STAB1",)"
                      R"("channel":"PRAC-SEND","confirmed":true})");
            }
        rc->clear();
        v = ask("");
        CHECK(!okv(yes(v, shown)) && rc->acts() == 0);

        // The round, from the controller: each channel with one result, while it runs and after its end.
        auto round = [&](const std::string& head, const std::string& channels, const std::string& radios = "[]",
                         const std::string& last = "[]") {
            return with(R"(,"next_channel":true,"rounds":[{"claim":"C-other","state":"running","channels":[]},)"
                        R"({"claim":"C-77aa","to":"STAB1","service":"amateur",)" + head +
                            R"(,"of":3,"calls_per_channel":1,"max_s":180,"started":"2099-12-31T15:00:00Z","channels":[)" +
                            channels + "]}]",
                        status("[]", last, radios));
        };
        auto first = [&] { return parsed(api(*rcore, R"({"cmd":"ale_calls"})")).get("calls")->arr.at(0); };
        rc->replies["status"] =
            round(R"("state":"running","end":null,"why":"","current":"ONE-A","at":"")",
                  R"({"channel":"TWO","result":"no_answer","why":"no response"},{"channel":"ONE-A","result":"calling"},)"
                  R"({"channel":"THREE","result":"waits"})",
                  R"([{"radio":"ft897d","claim":{"claim":"C-77aa","to":"STAB1"}}])");
        pna::JsonValue c0 = first();
        CHECK(keys_are(c0, "AleCallState") && str(c0, "state") == "calling" && str(c0, "channel") == "ONE-A");
        pna::JsonValue rd = sub(c0, "round");
        CHECK(keys_are(rd, "AleRound") && str(rd, "state") == "running" && str(rd, "current") == "ONE-A" &&
              rd.get("end")->type == pna::JsonValue::Type::Null && nm(rd, "of") == 3 && nm(rd, "max_s") == 180);
        CHECK(rd.get("channels") && rd.get("channels")->arr.size() == 3);
        for (auto& e : rd.get("channels")->arr) CHECK(keys_are(e, "AleRoundChannel"));
        CHECK(str(rd.get("channels")->arr[0], "result") == "no_answer" && str(rd.get("channels")->arr[2], "result") == "waits");

        // The same from another connection: a screen that lost its own reads the round again, and can end it.
        {
            std::string other, ended;
            std::thread t([&] {
                pna::KeyConnection c2;
                other = api(*rcore, R"({"cmd":"ale_calls"})");
                ended = api(*rcore, R"({"cmd":"ale_call_release","claim":"C-77aa"})");
            });
            t.join();
            CHECK(str(sub(parsed(other).get("calls")->arr.at(0), "round"), "current") == "ONE-A");
            CHECK(okv(parsed(ended)) && rc->count("release") == 1 && contains(rc->last("release"), "C-77aa"));
        }
        rc->replies["status"] =
            round(R"("state":"ended","end":"emcon","why":"EMCON is on","current":"ONE-A","at":"2099-12-31T15:01:00Z")",
                  R"({"channel":"TWO","result":"busy"},{"channel":"ONE-A","result":"melted"},{"channel":"THREE","result":"not_tried"})",
                  "[]", R"([{"claim":"C-77aa","to":"STAB1","service":"amateur","result":"failed","why":"EMCON is on"}])");
        c0 = first();
        rd = sub(c0, "round");
        CHECK(str(c0, "state") == "failed" && str(rd, "end") == "emcon" && str(rd, "at") == "2099-12-31T15:01:00Z");
        // A result this core does not know is not known: it never reads as not sent. An end it does not know is a failure.
        CHECK(str(rd.get("channels")->arr[1], "result") == "not_known");
        rc->replies["status"] = round(R"("state":"ended","end":"tired","current":"TWO")", "");
        rd = sub(first(), "round");
        CHECK(str(rd, "end") == "failed" && rd.get("channels")->arr.empty());
        // The controller no longer has it: null, and the call says that no outcome was given.
        rc->replies["status"] = able;
        c0 = first();
        CHECK(c0.get("round") && c0.get("round")->type == pna::JsonValue::Type::Null &&
              contains(str(c0, "why"), "no outcome") && keys_are(c0, "AleCallState"));
        rcore->stop();
    }

    // ---- The web port runs the calls that wait on the controller off its reader.
    {
        CHECK(pna::web::waits_on_controller(R"({"cmd":"ale_call_prepare","rid":1})"));
        CHECK(pna::web::waits_on_controller(R"({"cmd":"ale_call_confirm","rid":2})"));
        CHECK(pna::web::waits_on_controller(R"({"cmd":"ale_call_release","rid":3})"));
        CHECK(!pna::web::waits_on_controller(R"({"cmd":"ale_calls","rid":4})"));
    }

    // ---- Training: every ALE call refused, nothing sent.
    ctl->clear();
    {
        CHECK(okv(parsed(api(*core, R"({"cmd":"training","on":"Y"})"))));
        for (const char* q : {R"({"cmd":"ale_calls"})", R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1"})",
                              R"({"cmd":"ale_call_confirm","prepare_id":"AC-0","confirm":"Y"})",
                              R"({"cmd":"ale_call_cancel","prepare_id":"AC-0"})",
                              R"({"cmd":"ale_call_release","claim":"C-1a2b"})"}) {
            pna::JsonValue v = parsed(api(*core, q));
            CHECK(!okv(v) && err_of(v) == pna::kAleTraining && bl(v, "training"));
        }
        CHECK(okv(parsed(api(*core, R"({"cmd":"training","on":"N"})"))));
        CHECK(ctl->got().empty());
    }

    // ---- Nothing by itself, at the end too.
    ctl->clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(ctl->acts() == 0);

    core->stop();
    // ---- EMCON at the same moment as a question or its y (mARScom-network #26).
    {
        fs::create_directories(s.dir / "race");
        auto rctl = std::make_shared<FakeController>();
        rctl->replies = ctl->replies;
        rctl->replies["status"] = status();
        rctl->replies["claim"] = R"({"ok":true,"claim":"C-9","granted":true})";
        rctl->replies["release"] = R"({"ok":true,"released":true})";
        Clock rclock;
        auto rcore = make_core(s.dir / "race", "STA-R");
        auto rgk = std::make_shared<pna::GaleKey>(rctl, (s.dir / "race-outbox").string());
        rgk->set_clock([&rclock] { return rclock.t.load(); });
        rcore->set_gale_key(rgk);
        start_released(*rcore);
        // While the controller is read for the prepare: no question comes of it.
        rctl->on_cmd = [&](const std::string& cmd) {
            if (cmd != "status") return;
            rcore->emcon_on();
            release_emcon(*rcore);
        };
        pna::JsonValue v = parsed(prepare(*rcore));
        CHECK(!okv(v) && err_of(v) == kSince && rgk->held() == 0);
        rctl->on_cmd = nullptr;
        // While the claim is at the controller: not released until it answers, and the claim is given back.
        const std::string id = str(parsed(prepare(*rcore)), "prepare_id");
        CHECK(!id.empty());
        rclock.add(1);
        rctl->on_cmd = [&](const std::string& cmd) {
            if (cmd != "claim") return;
            rcore->emcon_on();
            CHECK(!rcore->release_emcon(rcore->emcon_ask().prepare_id, nullptr) && rcore->emcon());
        };
        v = parsed(confirm(*rcore, id));
        CHECK(!okv(v) && err_of(v) == kSince);
        CHECK(rctl->count("release") == 1 && contains(rctl->last("release"), "C-9"));
        rctl->on_cmd = nullptr;
        release_emcon(*rcore);
        rcore->stop();
    }

    return check::report("test_ale_call");
}
