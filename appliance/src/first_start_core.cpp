// First start on the messaging core: the station keys, the SETUP form and the
// guide, which first_start.cpp (pna_ale) leaves to its host. See first_start.h.
#include "first_start.h"

#include "forms.h"
#include "guide.h"
#include "json.h"
#include "settings.h"
#include "station.h"
#include "station_view.h"

#include <filesystem>

namespace pna {
namespace first_start {

namespace {
std::string not_flat() {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", "request must be one flat JSON object").end_object();
    return w.str();
}
}  // namespace

bool station_keys(const std::string& db_dir, const std::string& call, int64_t now, station::Identity& id, bool* made,
                  std::string* err) {
    std::error_code ec;
    std::filesystem::create_directories(db_dir.empty() ? "." : db_dir, ec);
    // The station keys, where the station looks for them (DB_DIR/CALL.id).
    std::string ip = (db_dir.empty() ? std::string(".") : db_dir) + "/" + call + ".id";
    bool exists = false;
    std::string e;
    *made = false;
    if (!station::load_identity(ip, id, &exists, &e)) {
        *err = "station keys there can't be read: " + e;
        return false;
    }
    if (!exists || id.station != call) {
        if (exists) {
            *err = "the station keys at " + ip + " are for " + id.station + ", not " + call;
            return false;
        }
        if (!station::make_identity(call, now, id, &e) || !station::save_identity(ip, id, &e)) {
            *err = "station keys not made: " + e;
            return false;
        }
        *made = true;
    }
    return true;
}

const Setup& core_setup() {
    static const Setup s = [] {
        Setup x;
        x.call = message_call_rule();
        x.keys = [](const std::string& db_dir, const std::string& call, int64_t now, Keys* out, std::string* err) {
            station::Identity id;
            if (!station_keys(db_dir, call, now, id, &out->made, err)) return false;
            const station::Card card = station::card_of(id);
            out->fingerprint = station::fingerprint(card);
            out->card = station::format_card(id);
            return true;
        };
        x.extra = [](const std::string& line, const std::string& cmd, bool set,
                     const std::function<std::string(const std::string&)>& run) -> std::optional<std::string> {
            std::map<std::string, std::string> flat;
            if (cmd.rfind("form_", 0) == 0) {
                // Only the setup form, as it came with the box, until the call is set.
                if (!parse_flat_object(line, flat)) return not_flat();
                forms::Library lib("");
                forms::Context ctx;
                ctx.only = {"SETUP"};
                ctx.builtin_only = true;
                ctx.run = run;
                ctx.own_call = [](const std::string& call) {
                    const CallRule& rule = message_call_rule();
                    return rule.takes(call) ? std::string() : "a station call: " + rule.words;
                };
                return forms::handle(lib, ctx, cmd, flat);
            }
            if (cmd.rfind("guide_", 0) == 0) {
                // The guide as it came with the box: its pages and the setup form's
                // page. Pages can't be changed until the station starts.
                if (!parse_flat_object(line, flat)) return not_flat();
                guide::Library pages("");
                forms::Library lib("");
                guide::Context ctx;
                ctx.pages = &pages;
                ctx.forms = &lib;
                ctx.profile = settings::value("screen-profile");
                ctx.sha256 = sv::digest_hex;
                ctx.steps = [set] { return guide::setup_steps(set); };
                return guide::handle(ctx, cmd, flat);
            }
            return std::nullopt;
        };
        // The ten steps before there is a station: only the call is known.
        x.walk = [](bool set) {
            guide::walk::Facts f;
            const char* later = "The station gives this when it has its call.";
            f.facts["installed"] = {"unknown", "The setup checks this step. " + std::string(later)};
            f.facts["call_set"] = set ? guide::walk::Fact{"yes", ""}
                                      : guide::walk::Fact{"no", "This station has no call yet."};
            for (const char* id : {"service_on", "own_address", "service_keys"}) f.facts[id] = {"unknown", later};
            f.emcon = true;  // a station starts in EMCON
            return guide::walk::reply(f);
        };
        return x;
    }();
    return s;
}

std::string handle(const std::string& db_dir, int64_t now, const std::string& line, std::string* call_set) {
    return handle(core_setup(), db_dir, now, line, call_set);
}

std::string serve(const std::string& db_dir, uint16_t port, const std::atomic<bool>* stop, bool* opened) {
    return serve(core_setup(), db_dir, port, stop, opened);
}

}  // namespace first_start
}  // namespace pna
