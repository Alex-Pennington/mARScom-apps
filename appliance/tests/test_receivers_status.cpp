// receivers_status (docs/api.md): each radio that receives as the layer that
// drives it reports it: the scanner's radio from the scanner's status, every
// other from its row of the station controller's. Rows are the controller's
// radios, by name. The core decides nothing; no frequency comes out.
#include "../src/gale_key.h"
#include "../src/link_monitor.h"
#include "radio_calls_fixture.h"
#include "../src/web_server.h"

using namespace rc;

// The station controller's socket, as GaleKey reaches it: `status` only here.
class FakeController : public pna::GaleKeyLink {
public:
    std::string status = R"({"ok":true,"radios":[]})";
    bool answer = true;
    std::string down = "connect: no such file";  // the reason when it doesn't answer
    std::vector<std::string> got;
    pna::GaleKeyReply call(const std::string& request) override {
        got.push_back(request);
        pna::GaleKeyReply r;
        r.reached = true;
        if (!answer) {
            r.reason = down;
            return r;
        }
        r.answered = true;
        pna::parse_json(status, r.body);
        auto ok = r.body.get("ok");
        r.ok = ok && ok->type == pna::JsonValue::Type::Bool && ok->b;
        return r;
    }
    std::string path = "fake";
    std::string where() const override { return path; }
};

static const pna::JsonValue& radio(const pna::JsonValue& v, const std::string& name) {
    static pna::JsonValue none;
    for (auto& r : sub(v, "radios").arr)
        if (str(r, "radio") == name) return r;
    return none;
}
static bool is_null(const pna::JsonValue& v, const std::string& k) {
    auto x = v.get(k);
    return x && x->type == pna::JsonValue::Type::Null;
}

// A receivers row, by its radio.
static const pna::JsonValue& row(const pna::JsonValue& v, const std::string& radio_name) {
    static pna::JsonValue none;
    for (auto& r : sub(v, "receivers").arr)
        if (str(r, "radio") == radio_name) return r;
    return none;
}

// True when a number in the text starts with these digits. Digits inside a longer number do not count: a clock value
// such as 17987102xx holds 7102 for some seconds, and the test then failed by the time of day.
static bool starts_number(const std::string& s, const std::string& digits) {
    for (size_t at = s.find(digits); at != std::string::npos; at = s.find(digits, at + 1))
        if (at == 0 || ((s[at - 1] < '0' || s[at - 1] > '9') && s[at - 1] != '.')) return true;
    return false;
}
// No number that looks like a dial (kHz with a decimal, or Hz) in the reply.
static bool no_dial(const std::string& r) {
    return !starts_number(r, "14109") && !starts_number(r, "7102") && !contains(r, "khz") && !contains(r, "Hz");
}

static void test_no_dial_and_the_clock() {
    CHECK(no_dial(R"({"at":1798710250})") && no_dial(R"({"at":1798710250.7102})"));
    CHECK(!no_dial(R"({"dial":7102.5})") && !no_dial(R"({"dial":7102500})") && !no_dial(R"({"dial":"14109"})"));
}

// tx_state (docs/api.md): on, off or unread, from the controller's cpu_activity.
static void test_tx_state() {
    Scratch s("pna_tx_state");
    auto core = make_core(s.dir);
    auto state = [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));  // past the shared answer
        return parsed(api(*core, R"({"cmd":"tx_state"})"));
    };
    pna::JsonValue v = state();
    CHECK(okv(v) && str(v, "state") == "unread" && contains(str(v, "why"), "controller-socket"));

    std::mutex mu;
    std::string tx = R"({"keyed":false,"unknown":false,"orders":0})";
    int asked = 0, slow_ms = 0;
    auto set = [&](const std::string& t) {
        std::lock_guard<std::mutex> g(mu);
        tx = t;
    };
    auto ctl = std::make_shared<FakeController>();
    ctl->path = (s.dir / "ctl.sock").string();
    core->set_gale_key(std::make_shared<pna::GaleKey>(ctl, (s.dir / "outbox").string()));
    {
        FakeSocket sock(ctl->path, [&](const std::string& line) -> std::string {
            std::string t;
            int wait;
            {
                std::lock_guard<std::mutex> g(mu);
                if (line == R"({"cmd":"cpu_activity"})") ++asked;
                t = tx;
                wait = slow_ms;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(wait));
            return R"({"ok":true,"instance":7,"counts":{},"active":[])" + (t.empty() ? std::string() : ",\"tx\":" + t) + "}";
        });
        v = state();
        CHECK(str(v, "state") == "off" && !has(v, "why") && nm(v, "orders") == 0 && str(v, "instance") == "7");
        set(R"({"keyed":true,"unknown":false,"orders":1})");
        v = state();
        CHECK(str(v, "state") == "on" && nm(v, "orders") == 1);
        // A key that began and ended between two questions: off, and the count tells of it.
        set(R"({"keyed":false,"unknown":false,"orders":3})");
        v = state();
        CHECK(str(v, "state") == "off" && nm(v, "orders") == 3);
        // An unknown result is never "off"; an open order is "on" whatever else.
        set(R"({"keyed":false,"unknown":true,"orders":3})");
        v = state();
        CHECK(str(v, "state") == "unread" && contains(str(v, "why"), "may be keyed"));
        set(R"({"keyed":true,"unknown":true,"orders":4})");
        CHECK(str(state(), "state") == "on");
        // A controller that reports no key orders (an older one).
        set("");
        v = state();
        CHECK(str(v, "state") == "unread" && !has(v, "orders"));
        // In training it is still the real transmitter's.
        set(R"({"keyed":true,"unknown":false,"orders":4})");
        CHECK(okv(parsed(api(*core, R"({"cmd":"training","on":"Y"})"))));
        v = state();
        CHECK(str(v, "state") == "on" && bl(v, "training"));
        CHECK(okv(parsed(api(*core, R"({"cmd":"training","on":"N"})"))));
        // Two screens that ask together: one question to the controller, one answer for both.
        set(R"({"keyed":true,"unknown":false,"orders":5})");
        state();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        {
            std::lock_guard<std::mutex> g(mu);
            asked = 0;
            slow_ms = 50;
        }
        std::string a, b;
        std::thread one([&] { a = api(*core, R"({"cmd":"tx_state"})"); });
        std::thread two([&] { b = api(*core, R"({"cmd":"tx_state"})"); });
        one.join();
        two.join();
        {
            std::lock_guard<std::mutex> g(mu);
            CHECK(asked == 1 && a == b);
            slow_ms = 600;  // past the core's limit
        }
        CHECK(str(state(), "state") == "unread");
    }
    // The controller is gone.
    v = state();
    CHECK(str(v, "state") == "unread" && contains(str(v, "why"), "does not answer"));
    // A socket the screen's poll of it must not hold up: run apart, as the other calls that wait.
    CHECK(pna::web::waits_on_controller(R"({"cmd":"tx_state","rid":1})"));
}

int main() {
    test_no_dial_and_the_clock();
    test_tx_state();
    Scratch s("pna_receivers_status");
    auto core = make_core(s.dir);

    // Neither source set: no radio is known, so no row; the call still answers and says why.
    std::string r = api(*core, R"({"cmd":"receivers_status"})");
    pna::JsonValue v = parsed(r);
    CHECK(okv(v) && sub(v, "receivers").is_array() && sub(v, "receivers").arr.empty());
    CHECK(contains(str(v, "receivers_why"), "controller-socket"));
    CHECK(sub(v, "radios").is_array() && sub(v, "radios").arr.empty());
    CHECK(contains(str(v, "radios_why"), "controller-socket") && is_null(v, "status_age_s") && !bl(v, "status_ok"));

    // The scanner: scanning, then held. Its status holds dials; none comes out.
    std::string scan_status =
        R"({"ok":true,"state":"scan","plan":"day","windows":3,"window":2,"channels_khz":[14109.0,7102.5],"hold":null})";
    FakeSocket sc((s.dir / "scan.sock").string(), [&](const std::string& line) -> std::string {
        return line == "status" ? scan_status : R"({"ok":false,"error":"unknown command"})";
    });
    auto lm = std::make_shared<pna::LinkMonitor>((s.dir / "scan.sock").string(), 60000);
    lm->poll_once();
    core->set_link_monitor(lm);

    // The controller: the FT-897D on the scheduled net, the RSP2 not yet its.
    auto ctl = std::make_shared<FakeController>();
    ctl->status =
        R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"NETB","service":"mars","since":"2099-12-31T01:00:00Z","source":"schedule","radioKeyed":false,"claim":null},{"radio":"rsp2","transmit":false,"radioChannel":null,"service":null,"radioKeyed":false,"claim":null,"driver":"ale-scan","why":"driven by ale-scan"}],"waiting":[]})";
    auto gk = std::make_shared<pna::GaleKey>(ctl, (s.dir / "outbox").string());
    core->set_gale_key(gk);
    gk->refresh_radio();

    r = api(*core, R"({"cmd":"receivers_status"})");
    v = parsed(r);
    CHECK(okv(v) && no_dial(r));
    const pna::JsonValue& a = row(v, "rsp2");
    CHECK(bl(a, "available") && str(a, "state") == "scanning" && str(a, "label") == "day:2");
    CHECK(contains(str(a, "why"), "plan day") && contains(str(a, "why"), "window 2"));
    CHECK(str(a, "receiver") == "rsp2");  // no recordings read: the radio's name
    const pna::JsonValue& b = row(v, "ft897d");
    CHECK(bl(b, "available") && str(b, "receiver") == "ft897d" && str(b, "state") == "net");
    CHECK(str(b, "label") == "NETB" && str(b, "service") == "mars" && str(b, "since") == "2099-12-31T01:00:00Z");
    CHECK(!str(b, "why").empty());

    // One row per radio-table row, in the controller's order. This status
    // carries no radioMode: mode is null and says why.
    CHECK(sub(v, "radios").arr.size() == 2 && bl(v, "status_ok") && nm(v, "status_age_s") >= 0 && nm(v, "status_at") > 0);
    CHECK(str(sub(v, "radios").arr[0], "radio") == "ft897d" && str(sub(v, "radios").arr[1], "radio") == "rsp2");
    {
        const pna::JsonValue& t = radio(v, "ft897d");
        CHECK(str(t, "role") == "transmit" && bl(t, "transmit") && is_null(t, "driver"));
        CHECK(str(t, "channel") == "NETB" && str(t, "service") == "mars" && str(t, "state") == "net");
        CHECK(str(t, "since") == "2099-12-31T01:00:00Z" && is_null(t, "claim") && !bl(t, "keyed"));
        CHECK(is_null(t, "mode") && str(t, "mode_why") == "the station controller's status does not report a mode");
        CHECK(nm(t, "age_s") >= 0);
        const pna::JsonValue& q = radio(v, "rsp2");
        CHECK(str(q, "role") == "receive" && str(q, "driver") == "ale-scan" && is_null(q, "channel"));
        CHECK(is_null(q, "service") && is_null(q, "state") && is_null(q, "mode") && str(q, "why") == "driven by ale-scan");
    }

    // Two radios, both with a mode read back and one under a claim; a third
    // radio row with no mode. Each row stands alone.
    ctl->status =
        R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"P2","service":"amateur","since":"2099-12-31T03:00:00Z","source":"claim","radioMode":"DIG","radioKeyed":true,"claim":{"claim":"C-1a2b","owner":"core","service":"amateur","kind":"operator","priority":60,"since":"2099-12-31T03:00:00Z","keyed":true}},{"radio":"draws","transmit":true,"radioChannel":"NETB","service":"mars","since":"2099-12-31T02:30:00Z","source":"schedule","radioMode":"DIG","radioKeyed":false,"claim":null,"driver":"draws","why":""},{"radio":"rsp2","transmit":false,"radioChannel":null,"service":null,"radioKeyed":false,"claim":null,"driver":"ale-scan","why":"driven by ale-scan"}]})";
    gk->refresh_radio();
    r = api(*core, R"({"cmd":"receivers_status"})");
    v = parsed(r);
    CHECK(no_dial(r) && sub(v, "radios").arr.size() == 3);
    {
        const pna::JsonValue& t = radio(v, "ft897d");
        CHECK(str(t, "mode") == "DIG" && !has(t, "mode_why") && str(t, "state") == "claimed" && bl(t, "keyed"));
        const pna::JsonValue& c = sub(t, "claim");
        CHECK(str(c, "claim") == "C-1a2b" && str(c, "owner") == "core" && str(c, "service") == "amateur");
        CHECK(str(c, "kind") == "operator" && nm(c, "priority") == 60 && bl(c, "keyed"));
        const pna::JsonValue& d = radio(v, "draws");
        CHECK(str(d, "mode") == "DIG" && str(d, "role") == "transmit" && str(d, "channel") == "NETB");
        CHECK(str(d, "service") == "mars" && str(d, "state") == "net" && is_null(d, "claim"));
        CHECK(is_null(radio(v, "rsp2"), "mode") && has(radio(v, "rsp2"), "mode_why"));
    }
    // radioMode null (station-controller.md): mode_why says which case the row shows.
    // The CAT radio after CAT-DESYNC (radioChannel and radioMode both null);
    // a second CAT radio stopped after CAT-DESYNC; a third not tuned yet; the
    // RSP2 with no CAT.
    ctl->status =
        R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":null,"service":null,"since":null,"source":null,"radioMode":null,"radioKeyed":false,"claim":null,"schedule":{"service":"mars","deferred":false,"why":""}},{"radio":"icom","transmit":true,"radioChannel":null,"service":null,"since":null,"source":null,"radioMode":null,"radioKeyed":false,"claim":null,"driver":"cat","why":"CAT stopped after CAT-DESYNC: restart to resume"},{"radio":"kenwood","transmit":false,"radioChannel":null,"service":null,"since":null,"source":null,"radioMode":null,"radioKeyed":false,"claim":null,"driver":"cat","why":""},{"radio":"rsp2","transmit":false,"radioChannel":null,"service":null,"radioMode":null,"radioKeyed":false,"claim":null,"driver":"ale-scan","services":["mars"],"why":"driven by ale-scan"}]})";
    gk->refresh_radio();
    r = api(*core, R"({"cmd":"receivers_status"})");
    v = parsed(r);
    CHECK(sub(v, "radios").arr.size() == 4);
    {
        const pna::JsonValue& t = radio(v, "ft897d");
        CHECK(is_null(t, "mode") && is_null(t, "channel") && is_null(t, "state"));
        CHECK(contains(str(t, "mode_why"), "not tuned this radio yet, or its CAT stopped (CAT-DESYNC)"));
        CHECK(is_null(radio(v, "icom"), "mode") && contains(str(radio(v, "icom"), "mode_why"), "CAT stopped after CAT-DESYNC"));
        CHECK(contains(str(radio(v, "kenwood"), "mode_why"), "has not tuned this radio yet") &&
              !contains(str(radio(v, "kenwood"), "mode_why"), "DESYNC"));
        CHECK(contains(str(radio(v, "rsp2"), "mode_why"), "no CAT on this radio"));
    }
    // The transmitting radio reports no channel: its receivers row says so; the
    // radios rows still stand.
    CHECK(str(row(v, "ft897d"), "label").empty());

    // Two radios with a mode again, for the older form below.
    ctl->status =
        R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"P2","service":"amateur","since":"2099-12-31T03:00:00Z","source":"claim","radioMode":"DIG"},{"radio":"rsp2","transmit":false,"radioChannel":null,"radioMode":null,"driver":"ale-scan","services":[]}]})";
    gk->refresh_radio();
    v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
    CHECK(str(radio(v, "ft897d"), "mode") == "DIG");
    // Both radios have their receivers rows.
    CHECK(str(row(v, "ft897d"), "label") == "P2" && str(row(v, "ft897d"), "state") == "claimed");
    CHECK(bl(row(v, "rsp2"), "available"));
    // A mode or label that names a dial is never passed on.
    ctl->status =
        R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"7102 kHz","radioMode":"14109000","source":"park"}]})";
    gk->refresh_radio();
    r = api(*core, R"({"cmd":"receivers_status"})");
    CHECK(no_dial(r) && str(radio(parsed(r), "ft897d"), "state") == "parked");

    // Held on a window, and the controller parked.
    scan_status = R"({"ok":true,"state":"held","plan":"day","window":3,"hold":{"window":3,"left_s":42.4,"record_khz":14109.0}})";
    lm->poll_once();
    ctl->status =
        R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"PARK1","service":"mars","since":"2099-12-31T02:00:00Z","source":"park"},{"radio":"rsp2","transmit":false,"driver":"ale-scan"}]})";
    gk->refresh_radio();
    r = api(*core, R"({"cmd":"receivers_status"})");
    v = parsed(r);
    CHECK(no_dial(r));
    CHECK(str(row(v, "rsp2"), "state") == "held" && contains(str(row(v, "rsp2"), "why"), "window 3, 42 s left"));
    CHECK(str(row(v, "ft897d"), "state") == "parked" && str(row(v, "ft897d"), "label") == "PARK1");

    // A claim, and a source word the core doesn't know: passed on as it is.
    ctl->status = R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"P2","service":"amateur","source":"claim"}]})";
    gk->refresh_radio();
    CHECK(str(row(parsed(api(*core, R"({"cmd":"receivers_status"})")), "ft897d"), "state") == "claimed");
    ctl->status = R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"P2","service":"amateur","source":"follow"}]})";
    gk->refresh_radio();
    v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
    CHECK(str(row(v, "ft897d"), "state") == "follow" && str(row(v, "ft897d"), "service") == "amateur");
    // A label that names a dial is never passed on.
    ctl->status = R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"14109 kHz","source":"claim"},{"radio":"rsp2","transmit":false,"driver":"ale-scan"}]})";
    gk->refresh_radio();
    CHECK(no_dial(api(*core, R"({"cmd":"receivers_status"})")));

    // The controller stops answering; the scanner stops answering.
    ctl->answer = false;
    gk->refresh_radio();
    v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
    CHECK(has(row(v, "ft897d"), "available") && !bl(row(v, "ft897d"), "available"));
    CHECK(contains(str(row(v, "ft897d"), "why"), "hasn't reported"));
    // The rows stay the last answered status's, and say so.
    CHECK(sub(v, "radios").arr.size() == 2 && !bl(v, "status_ok") && contains(str(v, "radios_why"), "gave nothing"));
    for (auto& l : ctl->got) CHECK(l == R"({"cmd":"status"})");  // status only: nothing asked of the radio
    // The controller's reason: an ISO 8601 time with milliseconds is shown as
    // given; a frequency beside it still hides the text.
    ctl->down = "no status since 2026-11-29T16:52:07.123Z";
    gk->refresh_radio();
    v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
    CHECK(contains(str(v, "radios_why"), "no status since 2026-11-29T16:52:07.123Z"));
    ctl->down = "no status since 2026-11-29T16:52:07.123Z on 7.0715 MHz";
    gk->refresh_radio();
    r = api(*core, R"({"cmd":"receivers_status"})");
    CHECK(!contains(r, "7.0715") && contains(str(parsed(r), "radios_why"), "named a frequency"));

    {
        // Gone: the socket closes and the last status goes stale.
        auto lm2 = std::make_shared<pna::LinkMonitor>((s.dir / "gone.sock").string(), 60000);
        lm2->poll_once();
        core->set_link_monitor(lm2);
        v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
        CHECK(!bl(row(v, "rsp2"), "available") && contains(str(row(v, "rsp2"), "why"), "answer"));
    }
    // The scanner got status requests only.
    for (auto& l : sc.lines()) CHECK(l == "status");

    core->set_gale_key(nullptr);
    core.reset();
    return check::report("test_receivers_status");
}
