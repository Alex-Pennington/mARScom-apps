// The question the core holds for retransmit and roundtrip_start, as a screen
// asks it: the prepare when the question shows, the order on the operator's y.
#pragma once

#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/json.h"

#include <chrono>
#include <map>
#include <string>
#include <thread>

namespace order {

using Fields = std::map<std::string, std::string>;

inline std::string line(const Fields& f) {
    pna::JsonWriter w;
    w.begin_object();
    for (const auto& [k, v] : f) w.field(k, v);
    w.end_object();
    return w.str();
}

inline pna::JsonValue reply(pna::Core& core, const Fields& f) {
    pna::JsonValue v;
    pna::parse_json(pna::ApiServer::handle(core, line(f)), v);
    return v;
}

// Longer than a y is taken after its question (0.5 s).
inline void read_it() { std::this_thread::sleep_for(std::chrono::milliseconds(550)); }

// `f` with the prepare_id of its question, read; `f` as it was when the core
// holds none, so the order's own refusal shows.
inline Fields asked(pna::Core& core, Fields f) {
    Fields q = f;
    q["cmd"] = f["cmd"] == "roundtrip_start" ? "roundtrip_prepare" : "retransmit_prepare";
    q.erase("confirm");
    const pna::JsonValue v = reply(core, q);
    if (const pna::JsonValue* id = v.get("prepare_id")) {
        f["prepare_id"] = id->s;
        read_it();
    }
    return f;
}

}  // namespace order
