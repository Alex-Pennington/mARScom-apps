#include "emcon.h"

#include "sha256.h"

#include <random>

namespace pna {

void EmconHold::new_period() {
    std::random_device rd;
    period_.clear();
    for (int i = 0; i < 4; ++i) period_ += std::to_string(rd()) + ".";
}

void EmconHold::by_start() {
    on_ = restart_ = true;
    new_period();
}

bool EmconHold::turn_on() {
    // A new period also when on already: a release that was asked before this
    // order and answered after it does not undo it. The cause stays.
    new_period();
    if (on_) return false;
    on_ = true;
    restart_ = false;
    return true;
}

void EmconHold::stamp(EmconAsk& a) const {
    a.on = on_;
    a.cause = cause();
    a.prepare_id.clear();
    if (!on_) return;
    std::string facts = period_;
    for (int n : {a.queued, a.written, a.answers, a.timed}) facts += "|" + std::to_string(n);
    for (auto& m : a.automatic) facts += "|" + m.mode + "," + m.source + "," + m.service;
    a.prepare_id = sha256_hex(facts + "|" + a.detail).substr(0, 16);
}

bool EmconHold::release(const std::string& prepare_id, EmconAsk now) {
    stamp(now);
    if (!on_ || prepare_id.empty() || prepare_id != now.prepare_id) return false;
    on_ = restart_ = false;
    return true;
}

}  // namespace pna
