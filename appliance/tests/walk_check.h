// What a list of the ten steps (setup_status with walk=Y) must hold, whatever
// gave it: the rules of setup/steps.json. Each broken rule is one line.
#pragma once

#include "../src/json.h"

#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef PNA_SOURCE_DIR
#error "PNA_SOURCE_DIR is set by CMakeLists.txt for every test"
#endif

namespace wc {

using pna::JsonValue;
using Problems = std::vector<std::string>;

inline const JsonValue& at(const JsonValue& v, const std::string& k) {
    static const JsonValue none;
    const JsonValue* x = v.get(k);
    return x ? *x : none;
}
inline JsonValue read(const std::string& name) {
    std::ifstream in(std::string(PNA_SOURCE_DIR) + "/setup/" + name);
    std::stringstream s;
    s << in.rdbuf();
    JsonValue v;
    pna::parse_json(s.str(), v);
    return v;
}
inline bool has(const JsonValue& list, const std::string& s) {
    for (auto& x : list.arr)
        if (x.s == s) return true;
    return false;
}

inline Problems check_walk(const JsonValue& model, const JsonValue& walk) {
    Problems p;
    auto bad = [&](const std::string& why) { p.push_back(why); };
    const auto& steps = at(model, "steps").arr;
    const auto& got = at(walk, "steps").arr;
    if (at(walk, "schema").s != at(model, "schema").s) bad("another schema");
    if (at(walk, "version").n != at(model, "version").n) bad("another version");
    if (!has(at(model, "paths"), at(walk, "path").s)) bad("not a path: " + at(walk, "path").s);
    if (got.size() != steps.size()) return bad("not the steps of the model"), p;
    const std::string open = at(walk, "open").s;
    const bool listens = at(walk, "path").s == "receive_only";
    bool found = false;
    for (size_t i = 0; i < steps.size(); ++i) {
        const JsonValue &m = steps[i], &g = got[i];
        const std::string id = at(m, "id").s, state = at(g, "state").s;
        if (at(g, "id").s != id || at(g, "n").n != at(m, "n").n) bad(id + ": out of order");
        if (!at(model, "states").get(state)) bad(id + ": not a state: " + state);
        const bool left_out = listens && at(m, "receive_only").s == "none";
        if (left_out && state != "not_applicable") bad(id + ": receive only has no such step");
        if (!left_out && state == "not_applicable") bad(id + ": not applicable on this path");
        if (listens && at(g, "can_key").b) bad(id + ": receive only can key no radio");
        if (state != "done" && at(g, "why").s.empty()) bad(id + ": no reason");
        if (state == "done")
            for (auto& f : at(g, "facts").arr)
                if (at(f, "required").b && at(f, "state").s != "yes" && at(f, "state").s != "not_applicable")
                    bad(id + ": done, and no fact of it is: " + at(f, "id").s);
        if (left_out) continue;
        if (id == open) {
            found = true;
            if (state != "next" && state != "check_again" && state != "unknown") bad(id + ": open, and " + state);
        } else if (found) {
            if (state != "blocked") bad(id + ": " + state + " after the open step");
        } else if (open.empty()) {
            if (state != "done" && !(state == "unknown" && !at(m, "unknown_stops").b)) bad(id + ": " + state + " and nothing is open");
        } else if (state != "done" && !(state == "unknown" && !at(m, "unknown_stops").b)) {
            bad(id + ": " + state + " before the open step");
        }
    }
    if (!open.empty() && !found) bad("the open step is not in the list: " + open);
    const std::string result = at(walk, "result").s;
    if (result != (!open.empty() ? "not_complete" : listens ? "ready_receive_only" : "complete")) bad("the result is " + result);
    return p;
}

}  // namespace wc
