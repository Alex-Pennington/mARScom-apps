// The station's steps (docs/api.md, "Steps"; Network management): steps,
// step_prepare, step_confirm and step_cancel, from the kiosk's step screen to
// the station controller's local socket. The core passes each step on and
// holds only its prepare's token (gale_key.h, Held kind "step"); it never
// takes a step by itself.
#pragma once

#include <map>
#include <optional>
#include <string>

namespace pna {
class AleHost;
class GaleKey;

// The reply for a step call, or nullopt when `cmd` isn't one.
std::optional<std::string> handle_steps(AleHost& core, const std::string& cmd, std::map<std::string, std::string>& req);

// Why gale-key would refuse a message's key for a step that is not made: the
// PTT line step, then the first on-air record, in the controller's words with
// the place that corrects it. Every message key needs both (greybeard-ale
// tools/gale_key.py plan, kind air). "" when both are made, do not apply (a
// radio head) or cannot be read: gale-key still checks at the key. With the
// station-controller link gale-key checks nothing before the y, so the core
// asks here (api_key.cpp, key_prepare and key_confirm). A step's own key
// (step_prepare) never asks here.
std::string key_step_missing(AleHost& core, GaleKey& gk);

// A step call: steps, step_prepare, step_confirm or step_cancel.
bool is_step_call(const std::string& cmd);

// Training's refusal of every step call: nothing is sent to the controller.
constexpr const char* kStepsTraining = "training: the station's steps are not taken in practice";

// How long the core waits on the controller (greybeard-ale tools/gale_rx.py:
// STEP_ASK_S 30 s for a prepare or an act that keys nothing, after the claim
// and a tune bounded at 9 s, ORDER_TIMEOUT_S 150 s for a key.
constexpr int kStepsReadMs = 5000;       // `steps`, read only
constexpr int kStepPrepareMs = 45000;    // `step_prepare`: claim, tune, gale-key's prepare
constexpr int kStepActMs = 45000;        // `step` for dummy_load, dummy_load_clear, ptt_line, ptt_line_clear, ale_answer: gale-key and the approver
constexpr int kStepKeyMs = 160000;       // `step` for bench, first_on_air: answered when the key ends
constexpr int kStepCancelMs = 5000;      // `step_cancel`
}  // namespace pna
