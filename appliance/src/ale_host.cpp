// See ale_host.h.
#include "ale_host.h"

#include "settings.h"
#include "station_view.h"

#include <ctime>

namespace pna {

bool AleHost::service_on(const std::string& name) const {
    const Services* s = services();
    const Service* sv = s ? s->find(name) : nullptr;
    return sv && sv->worked;
}

std::vector<std::string> AleHost::services_on() const {
    std::vector<std::string> out;
    if (const Services* s = services())
        for (const Service* x : s->all())
            if (service_on(x->name)) out.push_back(x->name);
    return out;
}

bool AleHost::gale_key_fitted(std::string* why) {
    const sv::Fitted f = sv::gale_key_fitted(*this);
    if (why) *why = f.why;
    return f.fitted;
}

StatusHead AleHost::status_head() {
    StatusHead s;
    s.station = station();
    s.emcon = emcon();
    if (LinkMonitor* lm = link_monitor()) s.link = lm->state();
    return s;
}

bool AleHost::emcon() {
    std::lock_guard<std::mutex> g(ale_emcon_mu_);
    return ale_emcon_.on();
}

std::string AleHost::emcon_cause() {
    std::lock_guard<std::mutex> g(ale_emcon_mu_);
    return ale_emcon_.cause();
}

void AleHost::emcon_on() {
    std::lock_guard<std::mutex> g(ale_emcon_mu_);
    // Every y asked before this order is void (gale_key.h).
    if (GaleKey* gk = gale_key()) gk->drop_for_emcon();
    ale_emcon_.turn_on();
}

// No message store here: only standing grants can send by themselves.
EmconAsk AleHost::ale_emcon_facts() {
    EmconAsk a;
    if (GaleKey* gk = gale_key())
        for (auto& [mode, service] : gk->standing_services()) a.automatic.push_back({mode, "grant", service});
    ale_emcon_.stamp(a);
    return a;
}

EmconAsk AleHost::emcon_ask() {
    std::lock_guard<std::mutex> g(ale_emcon_mu_);
    return ale_emcon_facts();
}

bool AleHost::release_emcon(const std::string& prepare_id, EmconAsk* now) {
    std::lock_guard<std::mutex> g(ale_emcon_mu_);
    EmconAsk a = ale_emcon_facts();
    // A request confirmed before the EMCON is still going out: not yet.
    GaleKey* gk = gale_key();
    if (!(gk && gk->sending()) && ale_emcon_.release(prepare_id, a)) return true;
    if (now) *now = std::move(a);
    return false;
}

int64_t AleHost::log_now() { return static_cast<int64_t>(std::time(nullptr)); }

std::string AleHost::guide_dir() const {
    const std::string db = settings::value("db-dir");
    return (db.empty() ? std::string(".") : db) + "/" + station() + ".guide";
}

}  // namespace pna
