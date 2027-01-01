// What the ALE side's API calls (api_ale, api_key, api_steps, api_audio) need
// of the station they run in, and nothing more. The messaging core (core.h)
// implements it; a terminal that has no message core (pna_ale alone) supplies
// its own. Every method has the answer for a host with no messages, so a host
// overrides only what it has.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "emcon.h"
#include "gale_key.h"
#include "link_monitor.h"
#include "services.h"

namespace pna {

class ChannelPlan;
class LinkMonitor;
class TunerKeying;

// What `status` says of the message side. A host with no message core says
// zeros and its own station, call and EMCON.
struct StatusHead {
    std::string station, modem, sending;
    bool modem_ready = false, modem_busy = false, emcon = false, link_gate = false;
    int queued = 0, sent = 0, delivered = 0, acked = 0, failed = 0, received = 0, unacked = 0, held = 0, cancelled = 0,
        overheard = 0, garbled = 0, unverified = 0, written = 0, receipted = 0, unacked_not_receipted = 0;
    int acks_waiting = 0, held_for_link = 0;
    long long frames_dropped = 0;
    long long checks = 0;  // grows with every change of a live burst's content check
    LinkState link;  // socket empty: no link source
};

// Rolling count of sends for one source in status.usage.
struct UsageSource {
    std::string name;
    bool active = true;
    int used = 0;
};

// A burst the controller reported keyed in the last hour.
struct KeyedBurst {
    std::string burst, msg_id, service;
    int64_t at = 0;
};

// The station log's rows (station_log).
struct StationLogEntry {
    long long id = 0, at = 0;
    std::string kind, text, net;
    bool exercise = false;
};

// The duty and net fields of `status`.
struct DutyView {
    std::string on_duty, net;
    bool has_next = false;
    std::string next_name, next_state, next_net;
    long long next_start = 0, next_end = 0;
};

class AleHost {
public:
    virtual ~AleHost() = default;

    // The service tables (services.h), or null for none.
    virtual const Services* services() const { return nullptr; }
    // The services worked now: each a table marked worked, unless the host says fewer.
    virtual bool service_on(const std::string& name) const;
    virtual std::vector<std::string> services_on() const;
    // greybeard-ale's link state (link_monitor.h), or null for none.
    virtual LinkMonitor* link_monitor() const { return nullptr; }
    // The antenna tuner's daemon (tuner.h), or null for none.
    virtual TunerKeying* tuner() const { return nullptr; }

    // The station controller's caller (gale_key.h), or null for none.
    virtual GaleKey* gale_key() const = 0;
    // This station's call.
    virtual const std::string& station() const = 0;
    // Transmit hold: nothing goes on the air while it is on. It is on at each
    // start. release_emcon is the only way to turn it off (emcon.h).
    virtual bool emcon();
    virtual std::string emcon_cause();  // "restart", "operator", or "" when off
    virtual void emcon_on();
    // What a release would let go now, with the prepare_id its y needs.
    virtual EmconAsk emcon_ask();
    // Releases EMCON if prepare_id still names the facts as they are. False
    // changes nothing; *now is the question to ask again.
    virtual bool release_emcon(const std::string& prepare_id, EmconAsk* now);
    // One line for the operator's log.
    // What the operator is told while the message store does not take a write.
    // Never waits.
    virtual std::vector<std::string> store_problems() const { return {}; }
    virtual void note(const std::string& text) = 0;
    // The same, on one message of ours.
    virtual void note_on(const std::string& msg_id, const std::string& text) { note(msg_id + ": " + text); }
    // The station's channel labels (channels.h), or null for none.
    virtual ChannelPlan* channel_plan() { return nullptr; }
    // The radio's channel as the controller reports it.
    virtual RadioReport radio_channel() { return gale_key() ? gale_key()->radio() : RadioReport(); }
    // Whether the radio table keys a radio by gale-key; why says so when not
    // (station_view.h).
    virtual bool gale_key_fitted(std::string* why);

    // The messaging side of a y dialog. A host with no message store has no
    // message to key: key_item refuses, and the rest are no-ops.
    // The burst an operator's y would key, by message id or burst file name.
    virtual bool key_item(const std::string& msg_id, const std::string& burst, KeyItem& it, std::string* error) {
        (void)msg_id;
        (void)burst;
        (void)it;
        if (error) *error = "this station holds no messages: nothing to key";
        return false;
    }
    // The same checks again, then the burst is marked asked, just before the key goes.
    // take: run when the claim can be made; false (with its error) claims nothing.
    // kKeyStoreBusy: the store has another writer now, nothing was done.
    static constexpr const char* kKeyStoreBusy = "the message store is busy";
    virtual bool claim_key(const KeyItem& it, std::string* error,
                           const std::function<bool(std::string*)>& take = {}) {
        (void)it;
        return !take || take(error);
    }
    // The controller never got the key: the burst may be asked again.
    virtual void unclaim_key(const KeyItem& it) { (void)it; }
    // Runs the undo of every y dialog dropped so far.
    virtual void y_unanswered() {}
    // The refusal of the route function for this service, destination and
    // channel, or "" when it is allowed (no routing: allowed).
    virtual std::string route_refusal(const std::string& service, const std::string& to, const std::string& channel) {
        (void)service;
        (void)to;
        (void)channel;
        return "";
    }
    // ACK and orderwire bursts written and not yet answered.
    virtual size_t answer_bursts() { return 0; }

    // The rest of `status`, rx_raw, voice_audio and station_log: what a host
    // with no message core has none of.
    virtual StatusHead status_head();
    // Usage sources other than the controller's keys, and the ids they counted.
    virtual void usage_sources(std::vector<UsageSource>& sources, std::set<std::string>& sent_ids) {
        (void)sources;
        (void)sent_ids;
    }
    virtual std::vector<KeyedBurst> keyed_bursts_last_hour() { return {}; }
    virtual std::string advisor_name() { return ""; }
    virtual DutyView duty_view() { return DutyView(); }
    virtual std::string raw_rx_tail(size_t max) {
        (void)max;
        return "";
    }
    // The controller's report of how a received message was heard (the JSON
    // the voice_audio call reads), by message id; none without messages.
    virtual std::optional<std::string> reception_block(const std::string& msg_id) {
        (void)msg_id;
        return std::nullopt;
    }
    virtual int64_t log_now();
    virtual std::vector<StationLogEntry> station_log(int64_t from, int64_t to, int limit) {
        (void)from;
        (void)to;
        (void)limit;
        return {};
    }
    // Whether channels_reload, with no controller, reads the plan file again
    // and succeeds (a box with no message core never has a controller); the
    // message core refuses, as it always has.
    virtual bool reload_plan_without_controller() const { return true; }
    // Whether identity_get, with no service tables, answers with the station
    // file's call and its own-address file (a box with no message core).
    virtual bool identity_from_station_file() const { return true; }
    // This station's own copies of guide pages (guide.h).
    virtual std::string guide_dir() const;

private:
    EmconAsk ale_emcon_facts();  // caller holds ale_emcon_mu_
    std::mutex ale_emcon_mu_;
    EmconHold ale_emcon_;
};

}  // namespace pna
