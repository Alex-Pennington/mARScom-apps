// The ten operator steps as data (setup/steps.json) and what they give for a
// set of facts (src/guide.h, walk; docs/api.md, "The ten steps"). The model is
// checked, and wrong models are refused; each example of
// setup/steps-examples.json gives the states it names, and each list of states
// that breaks a rule is refused.
#include "../src/guide.h"
#include "../src/json.h"
#include "check.h"
#include "walk_check.h"

#include <functional>
#include <map>

using namespace pna;
using wc::at;
using wc::Problems;

namespace {

Problems check_model(const JsonValue& m) {
    Problems p;
    auto bad = [&](const std::string& why) { p.push_back(why); };
    if (at(m, "schema").s != "marscom-setup-steps") bad("schema");
    if (at(m, "version").type != JsonValue::Type::Number || at(m, "version").n < 1) bad("version");
    // The ids and their order are the contract with the screen.
    const std::vector<std::string> ids = {"start", "disk", "install", "identity", "radio",
                                          "channels", "practice", "ready", "message", "transmit"};
    const auto& steps = at(m, "steps").arr;
    if (steps.size() != ids.size()) bad("ten steps");
    std::set<std::string> used, known(ids.begin(), ids.end());
    for (size_t i = 0; i < steps.size() && i < ids.size(); ++i) {
        const JsonValue& s = steps[i];
        const std::string id = at(s, "id").s;
        if (id != ids[i] || at(s, "n").n != static_cast<double>(i + 1)) bad("order: " + id);
        if (!wc::has(at(m, "owners"), at(s, "owner").s)) bad("owner: " + id);
        for (const char* k : {"title", "start_when", "action", "complete_when", "recovery"})
            if (at(s, k).s.empty()) bad(std::string(k) + ": " + id);
        if (at(s, "invalid_when").arr.empty() || at(s, "facts").arr.empty()) bad("facts: " + id);
        const auto& after = at(s, "after").arr;
        if (i ? after.size() != 1 || after[0].s != ids[i - 1] : !after.empty()) bad("after: " + id);
        // Only the bench steps and the one message key a radio.
        if (at(s, "can_key").type != JsonValue::Type::Bool || at(s, "can_key").b != (id == "ready" || id == "transmit"))
            bad("can_key: " + id);
        if (at(s, "can_key").b && at(s, "key_note").s.empty()) bad("key_note: " + id);
        const std::string ro = at(s, "receive_only").s;
        if (ro != (id == "message" || id == "transmit" ? "none" : ro == "same" ? "same" : "different")) bad("receive_only: " + id);
        if (ro == "different" && at(s, "receive_only_note").s.empty()) bad("receive_only_note: " + id);
        if (at(s, "service_dependent").type != JsonValue::Type::Bool ||
            (at(s, "service_dependent").b && at(s, "service_note").s.empty()))
            bad("service: " + id);
        if (at(s, "unknown_stops").type != JsonValue::Type::Bool) bad("unknown_stops: " + id);
        for (auto& f : at(s, "facts").arr) {
            used.insert(at(f, "id").s);
            const JsonValue& known_fact = at(at(m, "facts"), at(f, "id").s);
            if (!known_fact.is_object() || at(f, "required").type != JsonValue::Type::Bool) bad("fact: " + at(f, "id").s);
            // What nothing can read must not stop a person.
            if (at(known_fact, "from").s == "none" && at(f, "required").b) bad("required and never known: " + at(f, "id").s);
        }
    }
    for (auto& [id, f] : at(m, "facts").obj)
        if (!used.count(id) || at(f, "source").s.empty()) bad("fact not used: " + id);
    const auto& stages = at(m, "installer_stages").arr;
    if (stages.size() != 11) bad("installer stages 0 to 10");
    for (size_t i = 0; i < stages.size(); ++i)
        if (at(stages[i], "stage").n != static_cast<double>(i) || !known.count(at(stages[i], "step").s)) bad("installer stage");
    // The seven START items, as the guide has them, each with its step.
    const auto start = guide::setup_steps(false);
    const auto& items = at(m, "start_items").arr;
    if (items.size() != start.size()) bad("START items");
    for (size_t i = 0; i < items.size() && i < start.size(); ++i)
        if (at(items[i], "item").s != start[i].id || !known.count(at(items[i], "step").s)) bad("START item " + start[i].id);
    const JsonValue& c = at(m, "ready_count");
    // Each rule of the count names the document that gives it.
    auto sourced = [&](const JsonValue& r, const std::string& what) {
        if (at(at(c, "sources"), at(r, "source").s).s.empty()) bad("ready_count source: " + what);
    };
    for (const char* k : {"starts", "ends", "passes_when", "goal"}) {
        if (at(at(c, k), "rule").s.empty()) bad(std::string("ready_count ") + k);
        sourced(at(c, k), k);
    }
    for (const char* k : {"counts", "does_not_count", "limits"}) {
        if (at(c, k).arr.empty()) bad(std::string("ready_count ") + k);
        for (auto& r : at(c, k).arr) {
            if (std::string(k) != "limits" && at(r, "rule").s.empty()) bad(std::string("ready_count rule: ") + k);
            sourced(r, k);
        }
    }
    sourced(at(c, "both_confirmations_stay"), "both_confirmations_stay");
    if (at(at(c, "both_confirmations_stay"), "rule").arr.size() != 2) bad("ready_count confirmations");
    const auto& limits = at(c, "limits").arr;  // ROADMAP.md, step 2, item 3
    if (limits.size() != 2 || at(limits[0], "most").n != 11 || at(limits[1], "most").n != 9) bad("ready_count limits");
    return p;
}

void none(const std::string& name, const Problems& p) {
    for (auto& x : p) std::printf("%s: %s\n", name.c_str(), x.c_str());
    CHECK(p.empty());
}

JsonValue text(const std::string& s) {
    JsonValue v;
    v.type = JsonValue::Type::String;
    v.s = s;
    return v;
}

}  // namespace

int main() {
    JsonValue model;
    CHECK(parse_json(guide::walk::model_text(), model));
    CHECK(json_text(model) == json_text(wc::read("steps.json")));  // the one built in is the file
    none("steps.json", check_model(model));

    // A wrong model is refused.
    const std::map<std::string, std::function<void(JsonValue&)>> wrong = {
        {"two steps change places", [](JsonValue& m) { std::swap(m.obj["steps"].arr[4], m.obj["steps"].arr[5]); }},
        {"a step is missing", [](JsonValue& m) { m.obj["steps"].arr.pop_back(); }},
        {"an id changed", [](JsonValue& m) { m.obj["steps"].arr[6].obj["id"] = text("training"); }},
        {"no recovery", [](JsonValue& m) { m.obj["steps"].arr[2].obj.erase("recovery"); }},
        {"another owner", [](JsonValue& m) { m.obj["steps"].arr[2].obj["owner"] = text("nobody"); }},
        {"the practice can key", [](JsonValue& m) { m.obj["steps"].arr[6].obj["can_key"].b = true; }},
        {"a fact that is not defined", [](JsonValue& m) { m.obj["facts"].obj.erase("peer"); }},
        {"a fact that nothing reads is required",
         [](JsonValue& m) { m.obj["facts"].obj["peer"].obj["from"] = text("none"); }},
        {"an installer stage is missing", [](JsonValue& m) { m.obj["installer_stages"].arr.pop_back(); }},
        {"a START item is missing", [](JsonValue& m) { m.obj["start_items"].arr.pop_back(); }},
        {"another limit of keys", [](JsonValue& m) { m.obj["ready_count"].obj["limits"].arr[0].obj["most"].n = 12; }},
        {"a rule of the count with no source",
         [](JsonValue& m) { m.obj["ready_count"].obj["counts"].arr[0].obj.erase("source"); }},
        {"no version", [](JsonValue& m) { m.obj.erase("version"); }},
    };
    for (auto& [name, change] : wrong) {
        JsonValue m = model;
        change(m);
        if (check_model(m).empty()) std::printf("not refused: %s\n", name.c_str());
        CHECK(!check_model(m).empty());
    }

    const JsonValue examples = wc::read("steps-examples.json");
    CHECK(at(examples, "version").n == at(model, "version").n);
    CHECK(at(examples, "evaluate").arr.size() >= 11 && at(examples, "refuse").arr.size() >= 8);
    for (auto& e : at(examples, "evaluate").arr) {
        const std::string name = at(e, "name").s;
        guide::walk::Facts f;
        f.path = at(e, "path").s;
        for (auto& [id, x] : at(model, "facts").obj) {
            const JsonValue& given = at(at(e, "facts"), id);
            f.facts[id] = {given.s.empty() ? at(e, "others").s : given.s, "the reason of " + id};
        }
        JsonValue w;
        CHECK(parse_json(guide::walk::reply(f), w));
        none(name, wc::check_walk(model, w));
        CHECK(at(w, "open").s == at(e, "open").s && at(w, "result").s == at(e, "result").s);
        for (size_t i = 0; i < 10; ++i) {
            const bool same = at(at(w, "steps").arr[i], "state").s == at(e, "states").arr[i].s;
            if (!same) std::printf("%s: step %zu is %s\n", name.c_str(), i + 1, at(at(w, "steps").arr[i], "state").s.c_str());
            CHECK(same);
        }
    }

    // A fact that is left out is unknown, with a reason, and never a yes.
    {
        JsonValue w;
        CHECK(parse_json(guide::walk::reply({}), w));
        none("no facts", wc::check_walk(model, w));
        for (auto& s : at(w, "steps").arr) {
            CHECK(at(s, "state").s != "done");
            for (auto& f : at(s, "facts").arr) CHECK(at(f, "state").s == "unknown" && !at(f, "why").s.empty());
        }
    }

    for (auto& e : at(examples, "refuse").arr) {
        guide::walk::Facts f;
        f.path = at(e, "path").s;
        for (auto& [id, x] : at(model, "facts").obj) f.facts[id] = {"yes", ""};
        JsonValue w;
        CHECK(parse_json(guide::walk::reply(f), w));
        none("before the change", wc::check_walk(model, w));
        // The good list, with the states of the example in place of its own.
        w.obj["open"] = at(e, "open");
        w.obj["result"] = text(at(e, "open").s.empty() ? f.path == "receive_only" ? "ready_receive_only" : "complete" : "not_complete");
        for (size_t i = 0; i < 10; ++i) {
            JsonValue& s = w.obj["steps"].arr[i];
            s.obj["state"] = at(e, "states").arr[i];
            s.obj["why"] = text("a reason");
            for (auto& x : s.obj["facts"].arr)
                if (at(x, "id").s == at(e, "stale_fact").s) x.obj["state"] = text("changed");
        }
        bool named = false;
        for (auto& p : wc::check_walk(model, w)) named = named || p.find(at(e, "rule").s) != std::string::npos;
        if (!named) std::printf("not refused by its rule: %s\n", at(e, "name").s.c_str());
        CHECK(named);
    }
    return check::report("test_walk_model");
}
