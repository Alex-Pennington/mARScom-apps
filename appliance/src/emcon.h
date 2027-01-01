// EMCON (radio silence): on at each start of the program, and off only by the
// operator's y to a question that says what a release lets go (docs/api.md,
// "emcon").
#pragma once

#include <string>
#include <vector>

namespace pna {

// One thing the station sends by itself, with no operator at the key.
struct EmconMode {
    std::string mode;     // machine, routing, auto_qsl, ale, ale_follow_on, acks or timed_sends
    std::string source;   // "grant" (a standing grant) or "setting"
    std::string service;  // the grant's service; "" for the station's own
};

// What a release of EMCON would let go: what the operator's y is about.
struct EmconAsk {
    bool on = true;          // false: EMCON is off already, so nothing is asked
    std::string cause;       // why it is on: "restart" or "operator"; "" when off
    std::string prepare_id;  // names this period of EMCON and these facts
    int queued = 0;          // messages in the queue
    int written = 0;         // messages in the outbox, not keyed yet
    int answers = 0;         // acks and orderwire answers that wait
    int timed = 0;           // held messages that go by themselves at their net slot
    std::vector<EmconMode> automatic;
    std::string detail;      // more that the y is bound to (which messages); never shown
    int waiting() const { return queued + written; }
};

// The state itself. It has no lock: its owner holds one. release() is the only
// way to turn it off.
class EmconHold {
public:
    EmconHold() { by_start(); }
    bool on() const { return on_; }
    std::string cause() const { return !on_ ? "" : restart_ ? "restart" : "operator"; }
    // The program started: on, whatever it was before.
    void by_start();
    // The operator turned it on: a new period, also when it was on already.
    // False when it was on already.
    bool turn_on();
    // Fills the state's own fields of `a`, and its prepare_id.
    void stamp(EmconAsk& a) const;
    // Off, if prepare_id names this period and exactly the facts in `now`.
    bool release(const std::string& prepare_id, EmconAsk now);

private:
    void new_period();
    bool on_ = true, restart_ = true;
    std::string period_;  // random, new at each order to go on: an old y never releases a later EMCON
};

}  // namespace pna
