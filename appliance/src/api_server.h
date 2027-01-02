// Local API for front ends: one JSON object per line over TCP on 127.0.0.1.
// See docs/api.md.
#pragma once

#include "core.h"
#include "line_server.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pna {

class ApiServer {
public:
    ApiServer(Core& core, uint16_t port);
    ~ApiServer();
    bool start();  // false if the port could not be opened
    void stop();
    // Before any server's stop(): ends each call's wait on a program outside
    // the core (Ask), which that stop would otherwise wait for.
    static void stop_waiting();
    uint16_t port() const { return server_.port(); }

    // Handles one request line from a front end and returns the reply line
    // (no newline). Every reply carries "store_mode": "real" or "training",
    // the store the call was answered from. A request may send
    // "expect_store" ("real" or "training"): when training has been turned on
    // or off since that front end last looked, the call is refused, with the
    // store in force, and nothing is done (phoenix_nest_mars#3). The field is
    // taken off the request before the call runs, so no handler sees it.
    static std::string handle(Core& core, const std::string& line);
    // The same call without that check and field: for calls the core makes
    // to itself (forms, the guide, training's own set-up).
    static std::string handle_call(Core& core, const std::string& line);

    // For tests only; null in the program, which never sets it. Called with
    // "call" where a call answered by the practice station already holds that
    // station and has not used it yet, and with "wait" where turning training
    // off or reloading it finds such a call and waits for it.
    static void (*training_hook)(const char* where);

private:
    static std::string answer(Core& core, const std::string& line);  // handle_call, the batch apart
    Core& core_;
    LineServer server_;  // the transport (line_server.h)
};

}  // namespace pna
