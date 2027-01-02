#include "api_server.h"
#include "api_bbs.h"
#include "api_key.h"
#include "api_roundtrip.h"
#include "api_ale.h"
#include "api_station.h"
#include "store_mode.h"
#include "api_steps.h"
#include "api_audio.h"
#include "api_inbox.h"
#include "bbs.h"
#include "api_forms.h"
#include "api_guide.h"
#include "forms.h"

#include "api_ops.h"
#include "cipher_slot.h"
#include "filemsg.h"
#include "s5066_client.h"

#include "acp126.h"
#include "acp127.h"
#include "acp201.h"
#include "codress.h"
#include "service_cipher.h"
#include "compose.h"
#include "crypto.h"
#include "digest.h"
#include "keys.h"
#include "msg_form.h"
#include "station.h"
#include "bundle.h"
#include "parts.h"
#include "ops.h"
#include "received.h"
#include "json.h"
#include "net.h"
#include "training.h"
#include "station_view.h"
#include "records.h"
#include "settings.h"

#include <sys/socket.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <optional>
#include <chrono>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace pna {

std::string Core::submit_acp127(const std::string& to, acp127::Message& msg, std::string& text,
                                 std::string* error, const SendOpts& options) {
    msg.channel_serial = 1;
    msg.station_serial = "1";
    // With no service named, the rules of the one the route picks.
    const std::string svc = options.service.empty() ? route_for("", to).service : options.service;
    const msgform::Rules& rules = msgform::rules_for(services() && !svc.empty() ? services()->find(svc) : nullptr);
    if (!rules.refusal().empty()) {
        if (error) *error = "refused: " + rules.refusal();
        return {};
    }
    text = acp127::build(msg, error, rules);
    if (text.empty()) return {};
    auto render = [&] {
        const auto serials = cfg_.instant_loopback ? reserve_serials_locked(msg.channel, msg.originator_ri)
                                                   : next_acp127_serials(msg.channel, msg.originator_ri);
        msg.channel_serial = serials.first;
        msg.station_serial = std::to_string(serials.second);
        text = acp127::build(msg, error, rules);
        return text;
    };
    if (cfg_.instant_loopback) return admit(to, msg.prec, text, error, options, render);
    if (render().empty()) return {};
    return submit(to, msg.prec, text, error, options);
}

namespace {

std::string error_reply(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", why).end_object();
    return w.str();
}

int voice_clip_limit(const Core& core, const std::string& service) {
    const auto* keyer = core.gale_key();
    const auto* sis = keyer ? keyer->sis() : nullptr;
    return sis ? std::min<int>(sis->bound_mtu(service, false), kMaxBody) : 0;
}

void write_message(JsonWriter& w, Core& core, const Message& m, bool waiting_for_link = false,
                   const MessageView* view = nullptr) {
    const auto voice_rate = m.direction == "out" ? melpe_clip_rate(m.body) : "";
    w.begin_object()
        .field("id", m.id)
        .field("direction", m.direction)
        .field("from", m.src)
        .field("to", m.dst)
        .field("prec", std::string(1, m.prec))
        .field("precedence", prec_name(m.prec))
        .field("state", m.state)
        .field("attempts", m.attempts)
        .field("sends", m.sends)
        // The message's service (docs/api.md, Services); `world` carries the
        // same value for one release.
        .field("service", m.world)
        .field("world", m.world)
        .field("created_at", static_cast<long long>(m.created_at))
        .field("updated_at", static_cast<long long>(m.updated_at))
        .field("body", !voice_rate.empty() ? "MELPe " + voice_rate + " speech" :
                       m.direction == "out" && codec2_700c_clip(m.body) ? "Codec2 700C speech" : m.body);
    if (!m.last_error.empty()) w.field("last_error", m.last_error);
    if (waiting_for_link) w.field("waiting_for_link", true);
    // A queued send the turnaround gap still holds: seconds left, which a
    // burst heard restarts (docs/api.md, queue).
    if (m.direction == "out" && m.state == "queued")
        if (int g = core.tx_gap_left_s(); g > 0) w.field("held_for_gap_s", g);
    // The QSL receipt back (Transport, docs/api.md "A receipt back"): apart
    // from `state`, whose `acked` stays the frame ACK.
    if (m.direction == "out") {
        auto r = view ? view->receipt : core.out_receipt(m.id);
        w.field("receipted", r.has_value())
            .field("delivery_state", std::string(r ? "next_hop_receipted" : "unconfirmed"));
        if (r)
            w.begin_object("receipt")
                .field("by", r->by)
                .field("at", static_cast<long long>(r->at))
                .field("receipt_id", r->receipt_id)
                .end_object();
        else
            w.field_null("receipt");
    } else {
        auto r = view ? view->receipt : core.receipt_for(m.id);
        w.field("receipt_for", r ? r->out_id : std::string());
    }
    w.end_object();
}

std::vector<std::string> split_lines(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream in(s);
    for (std::string l; std::getline(in, l);) {
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        size_t a = l.find_first_not_of(' ');
        if (a != std::string::npos) out.push_back(l.substr(a));
    }
    return out;
}

acp127::Address to_address(const std::string& s) {
    acp127::Address a;
    size_t slash = s.find('/');
    if (slash != std::string::npos) {
        a.ri = s.substr(0, slash);
        a.plain = s.substr(slash + 1);
    } else {
        a.plain = s;
    }
    return a;
}

std::string join_addresses(const std::vector<acp127::Address>& v) {
    std::string out;
    for (auto& a : v) {
        if (!out.empty()) out += "\n";
        out += a.ri.empty() ? a.plain : a.plain.empty() ? a.ri : a.ri + "/" + a.plain;
    }
    return out;
}

// The rules of a composed message: those of the service named, else of the one
// the route function picks for `to`.
const msgform::Rules& send_rules(Core& core, std::string service, const std::string& to) {
    if (service.empty() && !to.empty()) service = core.route_for("", to).service;
    return msgform::rules_for(core.services() && !service.empty() ? core.services()->find(service) : nullptr);
}

// send_acp127: builds an ACP 127 message from the request, takes the next
// channel and station serials, stamps the filing time and DTG from the clock
// (UTC, zone Z, four-digit year), and queues it for to_station.
std::string send_acp127(Core& core, std::map<std::string, std::string>& req) {
    acp127::Message m;
    std::string prec = req.count("prec") ? req["prec"] : "R";
    if (prec.size() != 1) return error_reply("precedence must be Z, O, P or R");
    m.prec = prec[0];
    m.automatic = !(req["manual"] == "true" || req["manual"] == "1");
    m.channel = req["channel"];
    std::istringstream rs(req["routing"]);
    for (std::string ri; rs >> ri;) m.routing.push_back(ri);
    m.originator_ri = req["originator_ri"];
    m.transmission_instructions = req["transmission"];
    m.from = to_address(req["from"]);
    for (auto& l : split_lines(req["to"])) m.to.push_back(to_address(l));
    for (auto& l : split_lines(req["info"])) m.info.push_back(to_address(l));
    for (auto& l : split_lines(req["xmt"])) m.xmt.push_back(to_address(l));
    m.line10 = req["line10"];
    m.text = req["text"];

    std::time_t t = std::time(nullptr);
    std::tm u{};
    gmtime_r(&t, &u);
    // Format line 3 is the service's (msg_form.h). The built-in rules write it
    // as MARS stations do, "DE RI #0038 3102053"; "fl3":"edition" gives the
    // ACP 127(G) form "DE RI 38 06/2053Z".
    const msgform::Rules& rules = send_rules(core, req["service"], req["to_station"]);
    if (!rules.refusal().empty()) return error_reply("refused: " + rules.refusal());
    m.mars_fl3 = rules.service_line3(req["fl3"]);
    m.filing_yday = u.tm_yday + 1;
    m.filing_day = m.dtg.day = u.tm_mday;
    m.filing_hour = m.dtg.hour = u.tm_hour;
    m.filing_minute = m.dtg.minute = u.tm_min;
    m.dtg.zone = 'Z';
    m.dtg.month = u.tm_mon + 1;
    m.dtg.year = u.tm_year + 1900;

    // Check every field before a serial number is used up.
    std::string err;
    std::string text;
    const SendOpts options = SendOpts::in(req["service"], req["radio_channel"], "ACP127_PLAINDRESS");
    m.channel_serial = 1;
    m.station_serial = "1";
    const std::vector<std::string> trial = acp127::build_sections(m, &err, rules);
    const size_t sections = trial.size();
    // And what the queue refuses is refused before one too.
    if (sections)
        if (const std::string why = core.send_refusal(req["to_station"], m.prec, trial[0], options); !why.empty())
            return error_reply(why);
    std::vector<std::string> ids;
    if (sections > 1) {
        // 208.f: each transmission section its own serials, the same
        // date-time group and filing time.
        for (size_t i = 0; i < sections; ++i) {
            const auto n = core.next_acp127_serials(m.channel, m.originator_ri);
            if (!i) {
                m.channel_serial = n.first;
                m.station_serial = std::to_string(n.second);
            } else {
                m.more_channel_serials.push_back(n.first);
                m.more_serials.push_back(std::to_string(n.second));
            }
        }
        const std::vector<std::string> parts = acp127::build_sections(m, &err, rules);
        if (parts.empty()) return error_reply(err);
        for (const std::string& part : parts) {
            const std::string id = core.submit(req["to_station"], m.prec, part, &err, options);
            if (id.empty())
                return error_reply(err);
            ids.push_back(id);
        }
        text = parts[0];
    } else {
        const std::string id = core.submit_acp127(req["to_station"], m, text, &err, options);
        if (id.empty()) return error_reply(err);
        ids.push_back(id);
    }
    JsonWriter w;
    w.begin_object().field("ok", true).field("id", ids[0]).field("edition", acp127::kEdition).field("message", text);
    if (ids.size() > 1) {
        w.begin_array("ids");
        for (auto& i : ids) w.field("", i);
        w.end_array();
    }
    w.end_object();
    return w.str();
}

// send_acp126: a message headed "CALL DE STATION NR nnn" (see acp126.h),
// with the next channel serial and NR. "procedure" is "simple" (the default)
// or "plaindress", which adds the DTG line from the clock and needs FM and TO.
std::string send_acp126(Core& core, std::map<std::string, std::string>& req) {
    acp126::Message m;
    std::string prec = req.count("prec") ? req["prec"] : "R";
    if (prec.size() != 1) return error_reply("precedence must be Z, O, P or R");
    m.prec = prec[0];
    m.channel = req["channel"];
    std::istringstream cs(req["calls"]);
    for (std::string c; cs >> c;) m.calls.push_back(c);
    m.station = req["station"];
    if (!req["from"].empty()) m.from = to_address(req["from"]);
    for (auto& l : split_lines(req["to"])) m.to.push_back(to_address(l));
    m.unclas_line = req["unclas"] != "false";
    if (req.count("procedure") && !acp126::procedure_from(req["procedure"], m.procedure))
        return error_reply("procedure must be simple or plaindress");
    m.text = req["text"];
    std::time_t t = std::time(nullptr);
    std::tm u{};
    gmtime_r(&t, &u);
    m.dtg = acp127::Dtg{u.tm_mday, u.tm_hour, u.tm_min, 'Z', u.tm_mon + 1, u.tm_year + 1900};

    const msgform::Rules& rules = send_rules(core, req["service"], req["to_station"]);
    if (!rules.refusal().empty()) return error_reply("refused: " + rules.refusal());
    std::string err;
    const std::vector<std::string> trial = acp126::build_sections(m, &err, rules);
    const size_t sections = trial.size();
    if (!sections) return error_reply(err);
    const std::string format =
        m.procedure == acp126::Message::Procedure::Plaindress ? "ACP126_PLAINDRESS" : "ACP126_SIMPLE";
    const SendOpts options = SendOpts::in(req["service"], req["radio_channel"], format);
    // What the queue refuses is refused before a serial number is used up.
    if (const std::string why = core.send_refusal(req["to_station"], m.prec, trial[0], options); !why.empty())
        return error_reply(why);
    // 410: each transmission section its own serials, one NR for each called
    // station (202.x(2)).
    const size_t per = rules.one_serial_for_all_calls() ? 1 : m.calls.size();
    for (size_t i = 0; !m.channel.empty() && i < sections; ++i) {
        const int n = static_cast<int>(core.next_counter("acp127.channel." + m.channel, 999));
        if (!i) m.channel_serial = n;
        else m.more_channel_serials.push_back(n);
    }
    for (size_t i = 0; i < sections * per; ++i) {
        const int n = static_cast<int>(core.next_counter("acp126.nr." + m.station, 999));
        if (!i) m.serial = n;
        else m.more_serials.push_back(n);
    }
    const std::vector<std::string> parts = acp126::build_sections(m, &err, rules);
    if (parts.empty()) return error_reply(err);
    std::vector<std::string> ids;
    for (const std::string& part : parts) {
        const std::string id = core.submit(req["to_station"], m.prec, part, &err, options);
        if (id.empty()) return error_reply(err);
        ids.push_back(id);
    }
    JsonWriter w;
    w.begin_object().field("ok", true).field("id", ids[0]).field("source", acp126::kSource)
        .field("procedure", acp126::procedure_name(m.procedure)).field("message", parts[0]);
    if (ids.size() > 1) {
        w.begin_array("ids");
        for (auto& i : ids) w.field("", i);
        w.end_array();
    }
    w.end_object();
    return w.str();
}

// send_chat: one chat line "<call> DE <station> // <text> // HHMMZ K"
// (acp201.h), timed from the UTC clock, sent at ROUTINE.
std::string send_chat(Core& core, std::map<std::string, std::string>& req) {
    acp201::Chat c;
    c.to = req["call"];
    c.from = req["station"];
    c.text = req["text"];
    std::time_t t = std::time(nullptr);
    std::tm u{};
    gmtime_r(&t, &u);
    c.hour = u.tm_hour;
    c.minute = u.tm_min;
    const msgform::Rules& rules = send_rules(core, req["service"], req["to_station"]);
    if (!rules.refusal().empty()) return error_reply("refused: " + rules.refusal());
    // A station reached as plain text is an MSC CP station: its chat window
    // takes CP's chat form, with an ID it answers "ack|ID".
    if (rules.cp_chat() && !req["to_station"].empty() && core.link_format(req["to_station"]) == "plain") {
        c.day = u.tm_mday;
        c.cp_id = acp201::cp_chat_id(c.from, static_cast<int64_t>(t) * 1000 +
                                                  static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                      std::chrono::system_clock::now().time_since_epoch()).count() % 1000));
    }
    std::string err, line = acp201::build(c, &err);
    if (line.empty()) return error_reply(err);
    std::string id = core.submit(req["to_station"], 'R', line, &err,
                                 SendOpts::in(req["service"], req.count("radio_channel") ? req["radio_channel"] : req["channel"],
                                              "ACP201_CHAT"));
    if (id.empty()) return error_reply(err);
    JsonWriter w;
    w.begin_object().field("ok", true).field("id", id).field("message", line).end_object();
    return w.str();
}

// ---- compose (see compose.h and docs/api.md) ----

// One keypair, one call (docs/api.md, Services, "One keypair, one call"): the
// station's keypair names one call, so it signs only in a service whose address
// is that call. "" when it may (or there is no keypair, or the service has no
// address, which submit refuses with its own reason); else "the S service's
// address A is not this station's keypair C". service "" is the route
// function's for `to`, as the send works it out.
std::string keypair_mismatch(Core& core, std::string service, const std::string& to = "") {
    const station::Identity* me = core.identity();
    if (!me) return "";
    if (service.empty() && !to.empty()) service = core.route_for("", to).service;
    if (service.empty()) return "";
    const std::string addr = core.service_address(service);
    if (addr.empty() || addr == me->station) return "";
    return "the " + service + " service's address " + addr + " is not this station's keypair " + me->station;
}
// The refusal for a document the keypair signs, seals or carries.
std::string keypair_refusal(const std::string& mismatch) {
    return "refused: " + mismatch + "; per-service keys are not built yet";
}

// The keys a codress message of ctx's service may go under: the service's
// published key alone, else the keyring's keys current now.
void fill_codress_keys(Core& core, compose::Context& ctx) {
    ctx.codress_keys.clear();
    if (const cipher::Published* p = cipher::published_for(ctx.service))
        ctx.codress_keys.push_back({p->indicator, p->net});
    else if (keys::Keyring* kr = core.keyring())
        for (auto& k : kr->for_sending()) ctx.codress_keys.push_back({k.indicator, k.net});
}

// Says in a reply that the key is published, where the service's is.
void published_fields(JsonWriter& w, const Service* service) {
    if (const cipher::Published* p = cipher::published_for(service); p && p->notice)
        w.field("key_published", true).field("key_notice", cipher::kPublishedNotice);
}

// service: the service whose table gives the form's identity defaults (its own
// address for $CALL, the FM line and MSGID signer's prefix, the channel letters;
// docs/api.md, compose_form and Services, "Each service's address on a send").
// "": no service, so the station's call, no prefix and a bare VZCZC. A named
// service with no address of its own: *refusal says why ("refused: the S
// service has no address of its own: ..."), and $CALL is empty.
compose::Context compose_ctx(Core& core, const std::string& service = "", std::string* refusal = nullptr) {
    compose::Context c;
    c.station = core.station();
    if (!service.empty()) {
        std::string why;
        c.station = core.service_address(service, &why);
        if (c.station.empty() && refusal) *refusal = "refused: " + why;
    }
    if (const Service* sv = core.services() && !service.empty() ? core.services()->find(service) : nullptr) {
        c.service = sv;
        c.originator_prefix = sv->originator_prefix;
        c.channel_designator = sv->channel_designator;
    }
    fill_codress_keys(core, c);
    if (Ops* ops = core.ops()) {
        c.lookup = [ops](const std::string& name) -> std::optional<compose::BookHit> {
            auto e = ops->book_find(name);
            if (!e) return std::nullopt;
            compose::BookHit h;
            h.name = e->name;
            h.kind = e->kind;
            h.ri = e->ri;
            h.service = e->world;
            Resolved why;
            h.calls = ops->send_targets(e->name, &why);
            h.unknown = why.unknown;
            h.unusable = why.unusable;
            return h;
        };
        c.blocked = [ops](const std::string& to) -> std::optional<std::pair<std::string, std::string>> {
            auto e = ops->message_blocked(to);
            if (!e) return std::nullopt;
            return std::make_pair(e->name, e->call);
        };
    }
    return c;
}

// The operator's draft: every key but cmd, template and procedure is a field.
compose::Draft draft_of(std::map<std::string, std::string>& req, const std::set<std::string>& also_skip = {}) {
    compose::Draft d;
    d.template_id = req["template"];
    d.procedure = req["procedure"];
    for (auto& kv : req)
        if (kv.first != "cmd" && kv.first != "template" && kv.first != "procedure" && kv.first != "service" &&
            kv.first != "world" && kv.first != "radio_channel" && kv.first != "payload_mode" && kv.first != "transport" && !also_skip.count(kv.first))
            d.values[kv.first] = kv.second;
    return d;
}

void write_issues(JsonWriter& w, const std::vector<compose::Issue>& issues) {
    w.begin_array("issues");
    for (auto& i : issues)
        w.begin_object()
            .field("field", i.field)
            .field("level", i.level)
            .field("text", i.text)
            .field("fix", i.fix)
            .field("example", i.example)
            .end_object();
    w.end_array();
}

std::string compose_templates(Core& core) {
    // Codress can be sent only with a key current now.
    std::string codress_no = compose::codress_why_not(compose_ctx(core));
    // Apply the same format rules here as on send.
    // Those of `procs` that the service's rules have and its table allows.
    auto allowed = [&](const Service& sv, const std::vector<std::string>& procs) {
        std::vector<std::string> out;
        for (auto& p : procs)
            if (compose::service_has_procedure(sv, p) && compose::format_refusal(p, sv).empty()) out.push_back(p);
        return out;
    };
    auto services_of = [&](const std::string& procedure) {
        std::vector<std::string> out;
        if (core.services())
            for (const Service* sv : core.services()->all())
                if (!allowed(*sv, {procedure}).empty()) out.push_back(sv->name);
        return out;
    };
    JsonWriter w;
    w.begin_object().field("ok", true).begin_array("procedures");
    for (auto& p : compose::procedures()) {
        bool available = p.available && !(p.id == "ACP127_CODRESS" && !codress_no.empty());
        std::string why_not = p.available ? codress_no : p.why_not;
        w.begin_object().field("id", p.id).field("title", p.title).field("summary", p.summary).field("available", available);
        if (!available) w.field("why_not", why_not);
        // A service with a published key needs no key tape: it is ready all the
        // same. The others keep the answer above.
        if (!available && p.available && p.id == "ACP127_CODRESS") {
            std::vector<std::string> ready;
            for (auto& name : services_of(p.id))
                if (cipher::published_for(core.services()->find(name))) ready.push_back(name);
            if (!ready.empty()) {
                w.begin_array("ready_services");
                for (auto& name : ready) w.field("", name);
                w.end_array();
            }
        }
        w.begin_array("services");
        for (auto& sv : services_of(p.id)) w.field("", sv);
        w.end_array().end_object();
    }
    w.end_array().begin_array("templates");
    for (auto& t : compose::templates()) {
        w.begin_object()
            .field("id", t.id)
            .field("title", t.title)
            .field("summary", t.summary)
            .field("procedure", t.procedure)
            .field("prec", std::string(1, t.prec))
            .begin_array("procedures");
        for (auto& p : t.procedures) w.field("", p);
        // A service's rules may send the template in other procedures than the
        // list above: service_procedures names each service's own.
        std::vector<std::pair<std::string, std::vector<std::string>>> own;
        if (core.services())
            for (const Service* sv : core.services()->all()) {
                auto procs = allowed(*sv, compose::service_template_procedures(*sv, t.id));
                if (!procs.empty()) own.emplace_back(sv->name, std::move(procs));
            }
        w.end_array().begin_array("services");
        for (auto& [sv, procs] : own) w.field("", sv);
        w.end_array().begin_array("service_procedures");
        for (auto& [sv, procs] : own) {
            // The service's own usual procedure: the list above names the station's.
            w.begin_object().field("service", sv)
                .field("procedure", compose::service_template_usual(*core.services()->find(sv), t.id))
                .begin_array("procedures");
            for (auto& p : procs) w.field("", p);
            w.end_array().end_object();
        }
        w.end_array().end_object();
    }
    w.end_array().end_object();
    return w.str();
}

std::string draft_service(Core& core, std::map<std::string, std::string>& req);

std::string compose_form(Core& core, std::map<std::string, std::string>& req) {
    std::string err, refusal;
    // With no service named, the one the route picks for to_station.
    compose::Context ctx = compose_ctx(core, draft_service(core, req), &refusal);
    if (!refusal.empty()) return error_reply(refusal);
    auto fields = compose::form(req["template"], req["procedure"], ctx, &err);
    if (fields.empty()) return error_reply(err);
    const compose::Template* t = compose::find_template(req["template"]);
    // With none picked, the usual one of the rules the fields are of.
    const std::string procedure = !req["procedure"].empty() ? req["procedure"]
                                  : ctx.service ? compose::service_template_usual(*ctx.service, t->id)
                                                : t->procedure;
    JsonWriter w;
    w.begin_object()
        .field("ok", true)
        .field("template", t->id)
        .field("title", t->title)
        .field("summary", t->summary)
        .field("procedure", procedure);
    if (procedure == "ACP127_CODRESS")
        published_fields(w, ctx.service);
    w.begin_array("fields");
    for (auto& f : fields) {
        w.begin_object()
            .field("key", f.key)
            .field("label", f.label)
            .field("kind", f.kind)
            .field("required", f.required)
            .field("default", f.def)
            .field("hint", f.hint)
            .field("example", f.example);
        if (!f.choices.empty()) {
            w.begin_array("choices");
            for (auto& c : f.choices) w.field("", c);
            w.end_array();
        }
        w.end_object();
    }
    w.end_array().end_object();
    return w.str();
}

// compose_check: the issues, and the message as it would go (serials shown
// as 1; they are taken only when it is sent).
std::vector<std::string> split_targets(const std::string& s);
// The service a draft's identity defaults come from: the request's, else the
// service the route function gives its first station, as compose_send works
// the message's service out. The first station is to_station, else the first of
// the line that the form calls with, as compose::check takes it: the rules of
// that service judge the draft, so it must be known before the check.
std::string draft_service(Core& core, std::map<std::string, std::string>& req) {
    if (!req["service"].empty()) return req["service"];
    for (const char* key : {"to_station", "routing", "calls", "call"}) {
        auto t = split_targets(req[key]);
        if (!t.empty()) return core.route_for("", t[0]).service;
    }
    return std::string();
}

// compose::check, in the rules of the service the message goes in. A draft that
// names no service and no to_station takes them from its first addressee's route.
compose::Result routed_check(Core& core, const compose::Draft& d, compose::Context& ctx) {
    compose::Result r = compose::check(d, ctx);
    if (ctx.service || r.to_targets.empty() || !core.services()) return r;
    const std::string service = core.route_for("", r.to_targets[0]).service;
    if (service.empty()) return r;
    ctx.service = core.services()->find(service);
    if (!ctx.service) return r;
    fill_codress_keys(core, ctx);
    return compose::check(d, ctx);
}

std::string compose_check(Core& core, std::map<std::string, std::string>& req) {
    std::string refusal;
    const std::string service = draft_service(core, req);
    if (const auto why = core.transport_refusal(req["transport"]); !why.empty()) return error_reply(why);
    if (const auto why = core.payload_mode_refusal(service, req["payload_mode"]); !why.empty()) return error_reply(why);
    compose::Context ctx = compose_ctx(core, service, &refusal);
    if (!refusal.empty()) return error_reply(refusal);
    compose::Result r = routed_check(core, draft_of(req, {"sign", "hold"}), ctx);
    JsonWriter w;
    w.begin_object().field("ok", true).field("ready", r.ready).field("procedure", r.procedure);
    write_issues(w, r.issues);
    if (r.ready) {
        w.field("preview", r.message).field("to_station", r.to_station).field("prec", std::string(1, r.prec));
        if (!r.codress_key.empty()) {
            const cipher::Published* p = cipher::published_for(ctx.service);
            w.field("codress_key", r.codress_key)
                .field("note", "This is the message before it is enciphered. It goes enciphered in key " +
                                   r.codress_key + ": everything after the date-time group becomes cipher groups." +
                                   (p && p->notice ? std::string(" ") + cipher::kPublishedNotice : std::string()));
            published_fields(w, ctx.service);
        }
        w.begin_array("to_targets");
        for (auto& t : r.to_targets) w.field("", t);
        w.end_array();
    }
    w.end_object();
    return w.str();
}

// compose_send: refused while any error stands; otherwise takes the serials
// and queues the message.
// Station calls in a list (space, comma or ; between them).
std::vector<std::string> split_targets(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s + " ") {
        if (c == ' ' || c == ',' || c == ';' || c == '\n' || c == '\r' || c == '\t') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    return out;
}

std::string compose_send(Core& core, std::map<std::string, std::string>& req) {
    // The route function, before the form is checked: a crossing is refused.
    const std::string service = req["service"], radio_channel = req["radio_channel"];
    const std::string payload_mode = req["payload_mode"];
    const std::string transport = req["transport"];
    if (const auto why = core.transport_refusal(transport); !why.empty()) return error_reply(why);
    for (auto& t : split_targets(req["to_station"]))
        if (Route rt = core.route_for(service, t, radio_channel); !rt.ok) return error_reply(rt.refusal);
    compose::Draft d = draft_of(req, {"sign", "hold"});
    std::string refusal;
    compose::Context ctx = compose_ctx(core, draft_service(core, req), &refusal);
    if (!refusal.empty()) return error_reply(refusal);
    ctx.now = std::time(nullptr);
    compose::Result r = routed_check(core, d, ctx);
    if (!r.ready) {
        JsonWriter w;
        w.begin_object().field("ok", false).field("error", "the message has errors to fix first").field("ready", false);
        write_issues(w, r.issues);
        w.end_object();
        return w.str();
    }
    if (r.to_targets.empty()) return error_reply("no station to send to");
    {
        // The whole send, before any copy is queued: each target routed, and
        // one send is one service (a collective of two services is refused).
        std::set<std::string> svcs;
        for (auto& t : r.to_targets) {
            Route rt = core.route_for(service, t, radio_channel);
            if (!rt.ok) return error_reply(rt.refusal);
            svcs.insert(rt.service);
        }
        if (svcs.size() > 1)
            return error_reply("refused: the stations it goes to are of two services (" + *svcs.begin() + ", " +
                               *std::next(svcs.begin()) + "): send each service its own message");
    }
    // Check the selected mode before taking serial numbers or queuing any copy.
    std::string msg_service = service;
    if (msg_service.empty() && !r.to_targets.empty()) msg_service = core.route_for("", r.to_targets[0]).service;
    if (const auto why = core.payload_mode_refusal(msg_service, payload_mode); !why.empty()) return error_reply(why);
    if (const Service* sv = core.services() ? core.services()->find(msg_service) : nullptr)
        if (std::string why = compose::format_refusal(r.procedure, *sv); !why.empty())
            return error_reply("refused: " + why);
    compose::Serials s;
    if (!r.channel_counter.empty()) s.channel_serial = static_cast<int>(core.next_counter(r.channel_counter, 999));
    if (!r.serial_counter.empty()) {
        int n = static_cast<int>(core.next_counter(r.serial_counter, r.serial_wrap));
        s.station_serial = n;
        s.nr = n;
    }
    for (int i = 1; i < r.channel_numbers; ++i)
        s.more_channel.push_back(static_cast<int>(core.next_counter(r.channel_counter, 999)));
    for (int i = 1; !r.serial_counter.empty() && i < r.serial_numbers; ++i)
        s.more_serial.push_back(static_cast<int>(core.next_counter(r.serial_counter, r.serial_wrap)));
    r = compose::check(d, ctx, s);
    if (!r.ready) return error_reply("the message changed while it was being sent; check it again");
    // Signed by this station (station.h) unless the operator says not to.
    // Codress is signed inside, before it is enciphered.
    // PLAIN is the operator's text alone: never signed.
    // Only in a service whose address is the keypair's call: anywhere else the
    // [SIG] would name another call than DE, FM and the frame source.
    const bool would_sign = core.identity() && req["sign"] != "N" && r.procedure != "ACP201_CHAT" &&
                            r.procedure != "PLAIN" && send_rules(core, msg_service, "").signs();
    const std::string mismatch = would_sign ? keypair_mismatch(core, msg_service) : std::string();
    const std::string unsigned_why = mismatch.empty() ? std::string() : mismatch + ": sent unsigned";
    const bool signed_msg = would_sign && mismatch.empty();
    // A long message's transmission sections go one after another, each signed.
    std::vector<std::string> parts = r.sections.empty() ? std::vector<std::string>{r.message} : r.sections;
    codress::Sections cipher_how;
    // Codress is signed as it is cut into cryptoparts, each as it deciphers.
    if (signed_msg) cipher_how.sign = [&core](const std::string& p) { return station::sign(p, *core.identity()); };
    const std::vector<std::string> unsigned_parts = parts;
    if (signed_msg)
        for (std::string& p : parts) p = station::sign(p, *core.identity());
    r.message = parts[0];
    // Further codress sections (208.f) take serials of their own, the same
    // for every copy.
    std::map<size_t, std::pair<int, int>> section_numbers;
    cipher_how.numbers = [&](size_t i) {
        auto at = section_numbers.find(i);
        if (at != section_numbers.end()) return at->second;
        std::pair<int, int> n{0, 0};
        if (!r.channel_counter.empty()) n.first = static_cast<int>(core.next_counter(r.channel_counter, 999));
        if (!r.serial_counter.empty())
            n.second = static_cast<int>(core.next_counter(r.serial_counter, r.serial_wrap));
        return section_numbers[i] = n;
    };
    // One copy for each station: a collective from the station book fans out.
    std::string err;
    std::vector<std::string> ids, refused;
    // Codress: each copy is enciphered on its own, with a fresh nonce. The key
    // and the slot are those of the service the message goes in.
    const Service* sends_in = core.services() ? core.services()->find(msg_service) : nullptr;
    std::string codress_key;
    if (!r.codress_key.empty() &&
        !cipher::send_key_for(sends_in, core.keyring(), r.codress_key, codress_key, &err))
        return error_reply(err);
    std::string sent_text = r.message;
    for (auto& t : r.to_targets)
    for (size_t k = 0; k < parts.size(); ++k) {
        const std::string& part = parts[k];
        std::string e, id;
        if (!codress_key.empty()) {
            // ---- CIPHER HAND-OFF (send) ------------------------------------
            // The finished message text leaves our flow here, at the same
            // point where MSC's CP hands a message to its cipher library. Do
            // not move this line. Everything CP leaves to its library stays
            // on the far side: the enciphered-traffic header, its checksum
            // and compression. None of that is built here. Our own cipher
            // fills the slot; docs/cp-link.md, "The cipher hand-off".
            // ------------------------------------------------------------------
            std::vector<std::string> out;
            if (!codress::encipher_sections(*cipher::slot_for(sends_in, core.cipher()), unsigned_parts[k],
                                            r.codress_key, codress_key, out, &e, sends_in, cipher_how)) {
                refused.push_back(t + ": " + e);
                err = e;
                continue;
            }
            for (const std::string& air : out) {
                SendOpts opts = SendOpts::in(service, radio_channel, r.procedure);
                opts.payload_mode = payload_mode;
                opts.transport = transport;
                if (&air == &out[0]) sent_text = air;
                id = core.submit_codress(t, r.prec, air, part, r.codress_key, &e, opts);
                if (id.empty()) break;
                ids.push_back(id);
                if (!unsigned_why.empty()) core.note_on(id, unsigned_why);
            }
            if (id.empty()) {
                refused.push_back(t + ": " + e);
                err = e;
            }
            continue;
        } else {
            SendOpts o = SendOpts::in(service, radio_channel, r.procedure);
            o.held = req["hold"] == "Y";
            o.payload_mode = payload_mode;
            o.transport = transport;
            if (r.procedure == "PLAIN") o.link = "plain";
            id = core.submit(t, r.prec, part, &e, o);
        }
        if (!id.empty()) {
            ids.push_back(id);
            if (!unsigned_why.empty()) core.note_on(id, unsigned_why);
        } else {
            refused.push_back(t + ": " + e);
            err = e;
        }
    }
    crypto::wipe(codress_key);
    if (ids.empty()) return error_reply(err);
    JsonWriter w;
    w.begin_object().field("ok", true).field("id", ids[0]).field("procedure", r.procedure).field("message", sent_text);
    if (!r.codress_key.empty()) {
        w.field("codress_key", r.codress_key).field("clear", r.message);
        published_fields(w, sends_in);
    }
    w.field("signed", signed_msg);
    if (!unsigned_why.empty()) w.field("unsigned_why", unsigned_why);
    w.begin_array("ids");
    for (auto& i : ids) w.field("", i);
    w.end_array().begin_array("to_targets");
    for (auto& t : r.to_targets) w.field("", t);
    w.end_array();
    if (!refused.empty()) {
        w.begin_array("refused");
        for (auto& x : refused) w.field("", x);
        w.end_array();
    }
    write_issues(w, r.issues);
    w.end_object();
    return w.str();
}

// compose_advise: the advisor's answer when one is set and answers, else the
// built-in guidance. "source" says which.
std::string compose_advise(Core& core, std::map<std::string, std::string>& req) {
    compose::AdviceRequest a;
    a.kind = req["kind"].empty() ? "explain" : req["kind"];
    if (a.kind != "explain" && a.kind != "suggest") return error_reply("kind must be explain or suggest");
    a.field = req["field"];
    a.question = req["question"];
    a.draft = draft_of(req, {"kind", "field", "question"});
    compose::Context ctx = compose_ctx(core, draft_service(core, req));
    a.issues = compose::check(a.draft, ctx).issues;
    std::string text, source = "builtin", note;
    if (auto adv = compose::advisor()) {
        std::string err;
        if (adv->advise(a, text, &err)) source = adv->name();
        else note = err;
    }
    if (source == "builtin") text = compose::builtin_advice(a, ctx);
    JsonWriter w;
    w.begin_object().field("ok", true).field("source", source).field("text", text);
    if (!note.empty()) w.field("advisor_error", note);
    w.end_object();
    return w.str();
}

int limit_of(std::map<std::string, std::string>& req, int def, int max, bool* bad) {
    int limit = def;
    try {
        if (req.count("limit")) limit = std::stoi(req["limit"]);
    } catch (...) {
        *bad = true;
    }
    if (limit < 1 || limit > max) limit = def;
    return limit;
}

// parse_traffic: reads a stored message in any form MARS stations send
// (received.h), or a chat line (acp201.h), and lists what it had to tolerate.
std::string parse_traffic(Core& core, std::map<std::string, std::string>& req) {
    auto msg = core.get(req["id"]);
    if (!msg) return error_reply("no message with that id");
    std::string err;
    if (acp201::looks_like_chat(msg->body)) {
        acp201::Chat c;
        acp201::parse(msg->body, c, &err);
        std::string by, warnings;
        for (auto& b : c.receipt_by) by += (by.empty() ? "" : " ") + b;
        for (auto& x : c.warnings) warnings += (warnings.empty() ? "" : "\n") + x;
        char hhmm[8];
        std::snprintf(hhmm, sizeof hhmm, "%02d%02d", c.hour, c.minute);
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("id", msg->id)
            .field("form", "acp201-chat")
            .field("procedure", "ACP201_CHAT")
            .field("to", c.to)
            .field("from", c.from)
            .field("kind", acp201::kind_name(c.kind))
            .field("text", c.text)
            .field("time", std::string(hhmm) + (c.zulu ? "Z" : ""))
            .field("number", c.number)
            .field("prec", c.prec ? std::string(1, c.prec) : "")
            .field("receipt_of", c.receipt_of)
            .field("receipt_serial", c.receipt_serial)
            .field("receipt_time", c.receipt_time)
            .field("receipt_by", by)
            .field("warnings", warnings)
            .end_object();
        return w.str();
    }
    // Codress: read the plain copy when this station has one (Core::read_codress).
    const Service* sv = core.services() && !msg->world.empty() ? core.services()->find(msg->world) : nullptr;
    const bool enciphered = codress::is_codress(msg->body, sv);
    std::string key_indicator = enciphered ? codress::indicator_of(msg->body, sv) : "";
    auto clear = enciphered ? core.clear(msg->id) : std::nullopt;
    const std::string& text_in = clear ? clear->first : msg->body;
    // The MSC digest (digest.h): of what went over the air, and for codress
    // also of the plaindress inside it.
    digest::Check air = digest::check(msg->body, sv);
    digest::Check inner = clear ? digest::check(clear->first, sv) : digest::Check::None;
    received::Message m;
    if (!received::parse(text_in, m, &err, sv)) return error_reply("not a message this reader can place: " + err);
    std::string routing, warnings;
    for (auto& r : m.routing) routing += (routing.empty() ? "" : " ") + r;
    std::string relay;
    for (auto& r : m.relay) relay += (relay.empty() ? "" : " ") + r;
    for (auto& x : m.warnings) warnings += (warnings.empty() ? "" : "\n") + x;
    std::string prec = m.prec ? std::string(1, m.prec) : "";
    JsonWriter w;
    w.begin_object()
        .field("ok", true)
        .field("id", msg->id)
        .field("form", received::form_name(m.form))
        .field("procedure", received::procedure(m, sv))
        .field("channel", m.channel)
        .field("channel_serial", m.channel_serial)
        .field("prec", prec)
        .field("precedence", m.prec ? acp127::prec_name(m.prec) : "")
        .field("routing", routing)
        .field("originator", m.originator)
        .field("relay", relay)
        .field("serial", m.serial)
        .field("time_filed", m.time_filed)
        .field("security", m.security)
        .field("zek", m.zek_line)
        .field("key_indicator", m.key_indicator)
        .field("group_count", m.group_count)
        .field("enciphered", m.enciphered)
        .field("from", join_addresses({m.from}))
        .field("to", join_addresses(m.to))
        .field("info", join_addresses(m.info))
        .field("class_line", m.class_line)
        .field("text", received::text_of(m))
        .field("warnings", warnings)
        .field("digest", digest::check_name(air));
    // A transmission section of a longer message (208.e).
    if (m.sections)
        w.field("section", m.section).field("sections", m.sections);
    // A station signature (station.h): on the plain copy for codress.
    station::SigCheck sc =
        station::check_signature(text_in, [&](const std::string& c) { return core.card_for(c); });
    w.field("signature", sc.state).field("signer", sc.signer);
    if (sc.state == "good") w.field("signer_checked", core.identity() && sc.signer == core.identity()->station
                                                         ? true
                                                         : core.card_verified(sc.signer));
    if (enciphered) {
        const cipher::Published* pub = cipher::published_for(sv);
        w.field("codress", true)
            .field("codress_key", key_indicator)
            .field("deciphered", static_cast<bool>(clear))
            .field("inner_digest", digest::check_name(inner));
        if (pub && key_indicator == pub->indicator) published_fields(w, sv);
        if (!clear) {
            std::string k;
            const bool held = cipher::receive_key_for(sv, core.keyring(), key_indicator, k);
            crypto::wipe(k);
            w.field("why_not_deciphered",
                    held ? "its groups did not check with key " + key_indicator +
                               " (damaged, changed or another key), or it came before the key was loaded: see the log"
                    : pub ? "the " + shown_service(sv->name) + " service reads only its published key " + pub->indicator
                          : "this station holds no key " + key_indicator);
        }
    }
    // A digest that doesn't match: the text may have been garbled on the way.
    // The message stands; offer a service message asking for a repeat.
    if (air == digest::Check::Fail || inner == digest::Check::Fail) {
        w.field("possibly_garbled", true);
        msgform::RepeatRequest again;
        if (msgform::rules_for(sv).repeat_request(m, msg->id, again))
            w.begin_object("repeat_request")
                .field("template", again.form)
                .field("to_station", msg->src)
                .field("refs", again.refs)
                .field("svc_text", again.text)
                .end_object();
    }
    w.end_object();
    return w.str();
}

std::string parse_acp127(Core& core, std::map<std::string, std::string>& req) {
    auto msg = core.get(req["id"]);
    if (!msg) return error_reply("no message with that id");
    acp127::Message m;
    std::string err;
    const Service* sv = core.services() && !msg->world.empty() ? core.services()->find(msg->world) : nullptr;
    if (!acp127::parse(msg->body, m, &err, msgform::rules_for(sv))) return error_reply("not an ACP 127 message: " + err);
    char dtg[32];
    std::snprintf(dtg, sizeof dtg, "%02d%02d%02d%c", m.dtg.day, m.dtg.hour, m.dtg.minute, m.dtg.zone);
    std::string routing;
    for (auto& ri : m.routing) routing += (routing.empty() ? "" : " ") + ri;
    JsonWriter w;
    w.begin_object()
        .field("ok", true)
        .field("id", msg->id)
        .field("edition", acp127::kEdition)
        .field("automatic", m.automatic)
        .field("channel", m.channel)
        .field("channel_serial", m.channel_serial)
        .field("prec", std::string(1, m.prec))
        .field("precedence", acp127::prec_name(m.prec))
        .field("routing", routing)
        .field("originator_ri", m.originator_ri)
        .field("station_serial", m.station_serial)
        .field("dtg", dtg)
        .field("month", m.dtg.month)
        .field("year", m.dtg.year)
        .field("from", join_addresses({m.from}))
        .field("to", join_addresses(m.to))
        .field("info", join_addresses(m.info))
        .field("xmt", join_addresses(m.xmt))
        .field("text", m.text)
        .end_object();
    return w.str();
}

// Sends a block of text (a card, a sealed tape) to one station as ACP 127
// plaindress, signed. Returns the message id, or "" with *error.
// service: the message's (the request's, or its source's); "" takes the book's.
std::string send_block(Core& core, const std::string& to, const std::string& text, std::string* error,
                       bool held = false, const std::string& service = "") {
    // Every block sent here is the station keypair's: its card, a tape sealed
    // by it, a bundle signed and sealed by it, or a part of one. Nothing goes in
    // a service whose address is not the keypair's call.
    if (std::string mm = keypair_mismatch(core, service, to); !mm.empty()) {
        if (error) *error = keypair_refusal(mm);
        return "";
    }
    std::map<std::string, std::string> req = {{"hold", held ? "Y" : "N"},{"service", service},{"template", "FREE_FORM"},
                                              {"procedure", "ACP127_PLAINDRESS"},
                                              {"prec", "R"},
                                              {"routing", to},
                                              // No "originator" and no "from": the DE and FM
                                              // lines take their defaults, the service's own
                                              // address (compose_ctx).
                                              {"to", to},
                                              {"to_station", to},
                                              {"text", text}};
    JsonValue v;
    std::string reply = compose_send(core, req);
    if (!parse_json(reply, v)) {
        if (error) *error = "could not queue it";
        return "";
    }
    const JsonValue* ok = v.get("ok");
    const JsonValue* id = v.get("id");
    if (!ok || !ok->b || !id) {
        const JsonValue* e = v.get("error");
        if (error) *error = e && e->type == JsonValue::Type::String ? e->s : "could not queue it";
        const JsonValue* is = v.get("issues");
        // The first error says why; a warning beside it doesn't.
        if (error && is && is->is_array())
            for (auto& i : is->arr) {
                const JsonValue* lv = i.get("level");
                const JsonValue* t = i.get("text");
                if (t && lv && lv->s == "error") {
                    *error += ": " + t->s;
                    break;
                }
            }
        return "";
    }
    return id->s;
}

// Station keys (station.h): this station's card and backup, other stations'
// cards, and key tapes sealed to them.
// Calls in a list written with spaces or commas, in capitals.
std::vector<std::string> call_list(const std::string& who) {
    std::vector<std::string> named;
    std::string cur;
    for (char c : who + " ") {
        if (c == ' ' || c == ',') {
            if (!cur.empty()) named.push_back(cur);
            cur.clear();
        } else {
            cur += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
    }
    return named;
}

// The check value of a tape's first key, from the cipher in the slot when
// the tape is for it.
std::string first_key_check(Core& core, const keys::Tape& t) {
    if (t.keys.empty()) return "";
    auto slot = core.cipher();
    std::string c;
    if (slot->usable() && keys::cipher_id(slot->info().name) == t.cipher &&
        slot->key_check(t.keys.front().indicator, t.keys.front().secret, c, nullptr))
        return c;
    return t.cipher.empty() ? keys::key_check(t.keys.front().indicator, t.keys.front().secret) : "----";
}

std::string read_whole(const std::string& path, bool* ok) {
    std::ifstream f(path, std::ios::binary);
    *ok = static_cast<bool>(f);
    std::ostringstream ss;
    if (f) ss << f.rdbuf();
    return ss.str();
}

// handout_import: a member handout (station.h), from a file or a stored
// message. The member decides whose authority they accept (docs/crypto.md,
// "Choosing your keymasters"), so loading a handout names nobody a
// keymaster. Each keymaster it lists is:
//   accepted   already a keymaster here, with the same card (a station
//              restored from its backup, or one the member accepted before):
//              not asked again;
//   refused    the member refused this card before: its tapes aren't taken;
//   undecided  its card is held unchecked, and the reply asks the member to
//              check the fingerprint by voice or in person and then
//              keymaster_accept or keymaster_refuse it.
// The handout's sealed tape opens, and the other cards in it are held as
// checked, only once its issuer is accepted. Until then the handout is kept,
// and keymaster_accept opens it. Signed plain traffic works either way.
//
// packet: a handout packet folder (docs/cipher-slot.md): handout.txt, and,
// for a net that uses another cipher, cipher/ with its module. The module is
// installed only when the issuer is accepted, its SHA-256 matches the CIPHER
// line the keymaster signed into the handout, and it passes the slot's checks.
std::string handout_key(const station::Handout& h) {
    return h.by + " " + keys::time_text(h.issued) + " " + h.for_station + " " + h.tape;
}

void handout_reply(JsonWriter& w, Core& core, const station::Identity& me, const station::Handout& h,
                   const std::string& text, const std::string& packet, bool replace) {
    std::string issuer_fp = h.keymasters.empty() ? "" : h.keymasters[0].second;
    const std::string issuer_choice = core.keymaster_choice(h.by, issuer_fp);
    const bool issuer_ok = issuer_choice == "accepted";
    std::string err;
    // The net's cipher, when it isn't our own, from an accepted issuer only.
    std::string cipher_next;
    bool cipher_installed = false;
    if (!h.cipher.empty() && issuer_ok) {
        auto cur = core.cipher();
        bool have = cur->usable() && cur->info().name == h.cipher && cur->info().set_hash == h.cipher_hash;
        namespace fs = std::filesystem;
        std::error_code ec;
        if (have) {
        } else if (packet.empty() || !fs::exists(fs::path(packet) / "cipher" / "module.so", ec)) {
            cipher_next = "this net uses the " + h.cipher +
                          " cipher: load the whole packet folder (handout import FOLDER), which carries its module";
        } else if (core.cipher_dir().empty()) {
            cipher_next = "this station has no place to keep a cipher module";
        } else {
            std::string e;
            auto slot = cipher::install((fs::path(packet) / "cipher").string(), core.cipher_dir(), h.cipher_hash, &e);
            if (!slot) {
                cipher_next = "the net's cipher module was not installed: " + e;
            } else if (slot->info().name != h.cipher) {
                cipher::remove_installed(core.cipher_dir(), nullptr);
                core.set_cipher(cipher::Slot::builtin());
                cipher_next = "the packet's cipher module calls itself " + slot->info().name + ", but the handout names " +
                              h.cipher + ": not installed";
            } else {
                core.set_cipher(slot);
                cipher_installed = true;
                core.note("cipher module " + h.cipher + " " + slot->info().version + " installed from " + h.by +
                          "'s handout packet");
            }
        }
    }
    std::string source = "handout from " + h.by + " issued " + keys::time_text(h.issued);
    std::vector<std::string> refused;
    int loaded = 0;
    for (auto& ct : h.cards) {
        station::Card c;
        if (!station::parse_card(ct, c, nullptr)) continue;
        std::string fp = station::fingerprint(c);
        bool km = false;
        for (auto& k : h.keymasters) km = km || k.first == c.station;
        // A keymaster's card is trusted only once the member accepted it; a
        // member's card, once the issuer who vouches for it is accepted.
        bool trusted = km ? core.keymaster_choice(c.station, fp) == "accepted" : issuer_ok;
        std::string what, e;
        bool good = trusted ? core.add_trusted_card(ct, source, km, replace, c, what, &e)
                            : core.add_card(ct, source + " (not yet accepted)", replace, c, what, &e);
        if (!good && c.station == me.station) good = true, what = "own";
        if (good) {
            if (what != "own") ++loaded;
        } else {
            refused.push_back(e);
        }
    }
    // Ask, or keep, the member's choice of each keymaster.
    std::vector<std::pair<std::string, std::string>> undecided;
    w.begin_array("keymasters");
    for (auto& k : h.keymasters) w.field("", k.first);
    w.end_array();
    w.begin_array("keymaster_choices");
    for (auto& k : h.keymasters) {
        std::string ch = core.keymaster_choice(k.first, k.second);
        w.begin_object().field("station", k.first).field("fingerprint", k.second).field("choice", ch);
        if (ch == "undecided") {
            undecided.push_back(k);
            w.field("question", k.first + " " + k.second + " wants to be your keymaster. Accept?");
        }
        w.end_object();
    }
    w.end_array();
    int64_t now = core.keyring() ? core.keyring()->now() : static_cast<int64_t>(std::time(nullptr));
    w.field("net", h.net)
        .field("by", h.by)
        .field("issued", keys::time_text(h.issued))
        .field("cards", loaded)
        .field("stale", h.valid_until > 0 && h.valid_until <= now)
        .field("cipher", h.cipher.empty() ? std::string(cipher::kBuiltinName) : h.cipher)
        .field("cipher_installed", cipher_installed)
        .field("waiting_on_member", !undecided.empty());
    bool opened = false;
    std::string why;
    keys::ImportResult r;
    if (issuer_choice == "undecided") {
        why = h.by + " " + issuer_fp + " wants to be your keymaster. Check that fingerprint with " + h.by +
              " by voice or in person, then accept it (keymaster_accept) or refuse it (keymaster_refuse). " +
              (h.sealed.empty() ? "" : "Its tape opens once you accept. ") + "Signed plain traffic works meanwhile.";
    } else if (issuer_choice == "refused") {
        why = "you refused " + h.by + " as a keymaster, so this handout's tape was not taken. Signed plain traffic "
              "still works.";
    } else if (!cipher_next.empty()) {
        why = cipher_next;
    } else if (h.sealed.empty()) {
        why = "this handout has no tape: send your card to a keymaster (card_send) and read the fingerprint by voice";
    } else if (!core.keyring()) {
        why = "this station has no keyring";
    } else {
        std::string tape;
        station::SealedHead sh;
        if (!station::open_tape(h.sealed, me, [&](const std::string& c) { return core.card_for(c); }, tape, sh, &err)) {
            why = err.find("doesn't open with this station's key") != std::string::npos
                      ? "the tape here was sealed to an older key of this station: send your card to a keymaster "
                        "(card_send) for a new tape"
                      : err;
        } else {
            opened = core.keyring()->import_tape(tape, keys::Route::Sealed, r, &err);
            crypto::wipe(tape);
            if (!opened) why = err;
            else
                core.note("key tape " + r.tape + " from a handout by " + h.by + " loaded: " + std::to_string(r.added) +
                          " key(s) added, " + std::to_string(r.expired) + " already ended");
        }
    }
    // Kept until the member decides about its issuer.
    std::string key = handout_key(h);
    if (issuer_choice == "undecided") {
        Store::PendingHandout p;
        p.key = key;
        p.issuer = h.by;
        p.text = text;
        p.packet = packet;
        p.added = now;
        core.put_pending_handout(p);
    } else {
        core.remove_pending_handout(key);
    }
    w.field("tape_opened", opened);
    if (opened)
        w.field("added", r.added).field("already", r.already).field("expired", r.expired)
            .field("compliance", keys::compliance_text(r.cnsa2)).field("cnsa2_compliant", r.cnsa2);
    if (opened && r.added == 0) why = "every key on this tape has ended: ask a keymaster for a new tape";
    if (!why.empty()) w.field("next", why);
    w.begin_array("refused");
    for (auto& e : refused) w.field("", e);
    w.end_array();
    core.note("handout from " + h.by + " for " + h.net + " loaded: " + std::to_string(loaded) + " card(s), issuer " +
              issuer_choice);
}

std::string handout_import(Core& core, const station::Identity& me, std::map<std::string, std::string>& req) {
    std::string text = req["text"], err;
    const std::string packet = req["packet"];
    if (!packet.empty()) {
        bool ok = false;
        text = read_whole(packet + "/handout.txt", &ok);
        if (!ok) return error_reply("no handout.txt in the packet folder " + packet);
    }
    if (!req["id"].empty()) {
        auto m = core.get(req["id"]);
        if (!m) return error_reply("no message with that id");
        text = m->body;
    }
    if (!req["file"].empty()) {
        bool ok = false;
        text = read_whole(req["file"], &ok);
        if (!ok) return error_reply("can't read " + req["file"]);
    }
    station::Handout h;
    if (!station::parse_handout(text, h, &err)) return error_reply("handout not loaded: " + err);
    if (h.for_station != me.station)
        return error_reply("this handout is for " + h.for_station + ", not this station");
    // A different card already held for the issuer: stop before anything is kept.
    if (auto held = core.card_for(h.by); held && h.by != me.station && !h.keymasters.empty() &&
        station::fingerprint(*held) != h.keymasters[0].second && req["replace"] != "Y")
        return error_reply("handout not loaded: this station already holds a different card for " + h.by + " (" +
                           station::fingerprint(*held) + "); the handout's is " + h.keymasters[0].second +
                           ". Check it with " + h.by + " by voice before replacing");
    JsonWriter w;
    w.begin_object().field("ok", true);
    handout_reply(w, core, me, h, text, packet, req["replace"] == "Y");
    w.end_object();
    return w.str();
}

// After the member accepts a keymaster: every handout kept for it opens.
void reapply_pending(JsonWriter& w, Core& core, const station::Identity& me, const std::string& issuer) {
    w.begin_array("handouts");
    for (auto& p : core.pending_handouts()) {
        if (p.issuer != issuer) continue;
        station::Handout h;
        std::string err;
        if (!station::parse_handout(p.text, h, &err) || h.for_station != me.station) {
            core.remove_pending_handout(p.key);
            continue;
        }
        w.begin_object();
        handout_reply(w, core, me, h, p.text, p.packet, false);
        w.end_object();
    }
    w.end_array();
}

// keymaster_accept / keymaster_refuse / keymaster_list: the member's choice.
std::string keymaster_cmd(Core& core, const station::Identity& me, const std::string& cmd,
                          std::map<std::string, std::string>& req) {
    std::string err, call = req["station"];
    for (auto& c : call) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (cmd == "keymaster_accept") {
        if (req["fingerprint"].empty())
            return error_reply("give the fingerprint you read back with " + call + " by voice or in person");
        std::string how = req["how"].empty() ? "by voice" : req["how"];
        if (!core.accept_keymaster(call, req["fingerprint"], how, &err)) return error_reply(err);
        JsonWriter w;
        w.begin_object().field("ok", true).field("station", call).field("keymaster", true);
        reapply_pending(w, core, me, call);
        w.end_object();
        return w.str();
    }
    if (cmd == "keymaster_refuse") {
        if (!core.refuse_keymaster(call, &err)) return error_reply(err);
        int dropped = 0;
        for (auto& p : core.pending_handouts())
            if (p.issuer == call) {
                core.remove_pending_handout(p.key);
                ++dropped;
            }
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("station", call)
            .field("keymaster", false)
            .field("handouts_dropped", dropped)
            .field("next", "Signed plain traffic from " + call + " still checks. Its key tapes won't be taken.")
            .end_object();
        return w.str();
    }
    // keymaster_list: who the member accepted, refused, and who still waits.
    JsonWriter w;
    w.begin_object().field("ok", true);
    w.begin_array("accepted");
    for (auto& c : core.cards())
        if (c.keymaster)
            w.begin_object().field("station", c.station).field("fingerprint", c.fingerprint).field("source", c.source).end_object();
    w.end_array();
    w.begin_array("refused");
    for (auto& c : core.cards())
        if (core.keymaster_choice(c.station, c.fingerprint) == "refused")
            w.begin_object().field("station", c.station).field("fingerprint", c.fingerprint).end_object();
    w.end_array();
    std::set<std::string> seen;
    w.begin_array("undecided");
    for (auto& p : core.pending_handouts()) {
        station::Handout h;
        if (!station::parse_handout(p.text, h, nullptr)) continue;
        for (auto& k : h.keymasters)
            if (core.keymaster_choice(k.first, k.second) == "undecided" && seen.insert(k.first).second)
                w.begin_object()
                    .field("station", k.first)
                    .field("fingerprint", k.second)
                    .field("from_handout_by", h.by)
                    .field("question", k.first + " " + k.second + " wants to be your keymaster. Accept?")
                    .end_object();
    }
    w.end_array().end_object();
    return w.str();
}

// Startup bundles (bundle.h): the operating data a net needs, signed by the
// box that built it. bundle_make builds one from this station's book,
// channel designators, schedules and link formats. bundle_load loads one
// from text, a file, or a message received over the air (its parts are
// gathered by tag). bundle_send sends one, in parts, to each station named.
// A bundle changes no card, key or keymaster here. From a signer whose card
// this station doesn't hold checked, it loads only with accept=Y, the
// member's own yes, and is marked as from that signer.
constexpr size_t kBundlePart = 6000;  // text bytes a part, well under a message's 8192

// Parts of one long block (parts.h) that came in to this station: a sealed
// key tape or a startup bundle sent in numbered parts. A set is the parts
// with one kind and tag, signed by one station. Each part is its own signed
// message: a part whose signature is bad, or that was signed by a station
// other than the set's, is not taken. A set still incomplete after the hold
// time is dropped: its old parts are no longer counted.
struct PartSet {
    parts::Head h;
    std::string from;                   // the signer
    std::map<int, std::string> got;     // part number -> its lines
    std::map<int, std::string> ids;     // part number -> message id
    std::vector<int> missing;
    int64_t first = 0, last = 0;        // when the first and last parts came
    bool complete = false, dropped = false;
    bool direct = false;                // a part came addressed to this station
    int dropped_parts = 0, refused = 0;  // parts too old; parts not taken
    std::string text() const {
        std::string t;
        for (auto& [n, b] : got) t += b;
        return t;
    }
};

// A part's signer, when its signature can be taken: good, or from a station
// whose card isn't held here (a bundle carries its signer's card and is
// checked whole once complete). Empty when it can't.
std::string part_signer(Core& core, const Message& m) {
    auto sc = station::check_signature(m.body, [&](const std::string& c) { return core.card_for(c); });
    if (sc.state == "good") return sc.signer;
    if (sc.state == "unknown" && !core.card_for(sc.signer)) return sc.signer;
    return "";
}

std::vector<PartSet> part_sets(Core& core) {
    std::map<std::string, PartSet> sets;  // kind|tag|signer
    const int64_t now = now_utc();
    const int64_t hold = core.parts_hold_s();
    for (auto& m : core.list(5000)) {
        if (m.direction != "in" || m.state == "overheard") continue;
        parts::Head h;
        if (!parts::head(m.body, h)) continue;
        std::string from = part_signer(core, m);
        std::string key = h.kind + "|" + h.tag + "|" + (from.empty() ? "?" + m.src : from);
        PartSet& ps = sets[key];
        if (ps.h.of == 0) {
            ps.h = h;
            ps.from = from.empty() ? m.src : from;
        }
        if (from.empty() || h.of != ps.h.of) {
            ++ps.refused;
            continue;
        }
        // A part sent again: the newest copy counts.
        if (ps.ids.count(h.n)) {
            auto had = core.get(ps.ids[h.n]);
            if (had && had->created_at > m.created_at) continue;
        }
        ps.got[h.n] = parts::body(m.body);
        ps.ids[h.n] = m.id;
        if (m.dst != "ALL") ps.direct = true;
    }
    std::vector<PartSet> out;
    for (auto& [k, ps] : sets) {
        if (ps.got.empty()) continue;  // only refused parts
        // Parts sent again to the whole net reach stations whose block it
        // isn't: a set counts here only when part of it came to this station.
        if (!ps.direct) continue;
        std::map<int, int64_t> when;
        for (auto& [n, id] : ps.ids)
            if (auto m = core.get(id)) when[n] = m->created_at;
        auto span = [&] {
            ps.first = ps.last = 0;
            for (auto& [n, t] : when) {
                ps.first = ps.first ? std::min(ps.first, t) : t;
                ps.last = std::max(ps.last, t);
            }
        };
        span();
        ps.complete = static_cast<int>(ps.got.size()) == ps.h.of;
        if (hold > 0) {
            // A set waits at most the hold time. Parts that waited longer
            // before the set was whole (or until now, while it isn't) are
            // dropped; parts sent again start it afresh.
            auto drop_before = [&](int64_t until) {
                for (auto it = ps.got.begin(); it != ps.got.end();) {
                    if (until - when[it->first] > hold) {
                        ++ps.dropped_parts;
                        ps.ids.erase(it->first);
                        when.erase(it->first);
                        it = ps.got.erase(it);
                    } else {
                        ++it;
                    }
                }
                ps.complete = static_cast<int>(ps.got.size()) == ps.h.of;
            };
            if (ps.complete) drop_before(ps.last);
            if (!ps.complete) drop_before(now);
            ps.dropped = ps.got.empty();
            span();
        }
        for (int n = 1; n <= ps.h.of; ++n)
            if (!ps.got.count(n)) ps.missing.push_back(n);
        out.push_back(ps);
    }
    return out;
}

// The set a stored part belongs to.
std::optional<PartSet> part_set_of(Core& core, const Message& m) {
    parts::Head h;
    if (!parts::head(m.body, h)) return std::nullopt;
    std::string from = part_signer(core, m);
    if (from.empty()) return std::nullopt;
    for (auto& ps : part_sets(core))
        if (ps.h.kind == h.kind && ps.h.tag == h.tag && ps.from == from) return ps;
    return std::nullopt;
}

void write_set(JsonWriter& w, Core& core, const PartSet& ps) {
    const int64_t hold = core.parts_hold_s();
    w.begin_object()
        .field("kind", ps.h.kind == "TAPE" ? std::string("tape") : std::string("bundle"))
        .field("tag", ps.h.tag)
        .field("from", ps.from)
        .field("parts", ps.h.of)
        .field("have", static_cast<int>(ps.got.size()))
        .field("state", ps.complete ? std::string("complete") : ps.dropped ? std::string("dropped") : std::string("waiting"));
    w.begin_array("missing");
    for (int n : ps.missing) w.field("", n);
    w.end_array();
    if (!ps.ids.empty()) w.field("id", ps.ids.begin()->second);
    if (!ps.complete && !ps.dropped && hold > 0)
        w.field("drops_in_s", static_cast<long long>(std::max<int64_t>(0, ps.first + hold - now_utc())));
    if (ps.dropped_parts) w.field("dropped_parts", ps.dropped_parts);
    if (ps.refused) w.field("refused_parts", ps.refused);
    w.end_object();
}

// What a reply says when a set isn't all here.
std::string incomplete_reply(Core& core, const PartSet& ps, const std::string& what) {
    JsonWriter w;
    w.begin_object().field("ok", false);
    std::string have = std::to_string(ps.got.size()) + " of " + std::to_string(ps.h.of);
    if (ps.dropped)
        w.field("error", what + " not opened: its parts waited past the hold time and were dropped. Ask " + ps.from +
                             " to send it again.");
    else
        w.field("error", what + " not opened yet: " + have + " parts are here. Ask " + ps.from +
                             " for the rest (form PARTS_ASK, or parts_request).");
    w.field("tag", ps.h.tag).field("from", ps.from).field("parts", ps.h.of).field("have", static_cast<int>(ps.got.size()));
    w.begin_array("missing_parts");
    for (int n : ps.missing) w.field("", n);
    w.end_array();
    if (!ps.ids.empty()) w.field("id", ps.ids.begin()->second);
    w.end_object();
    (void)core;
    return w.str();
}

// Sends a block to one station, in parts when it is long. The ids sent, or
// empty with *error.
std::vector<std::string> send_in_parts(Core& core, const std::string& to, const std::string& kind,
                                       const std::string& tag, const std::string& text, std::string* error,
                                       int* parts_n = nullptr, const std::string& service = "") {
    std::vector<std::string> ids;
    std::vector<std::string> pieces;
    if (text.size() <= kBundlePart && kind == "TAPE")
        pieces.push_back(text);
    else
        pieces = parts::split(kind, tag, text, kBundlePart);
    if (parts_n) *parts_n = static_cast<int>(pieces.size());
    if (pieces.size() > 99) {
        if (error) *error = "too long to send in parts (more than 99): put it on a stick";
        return {};
    }
    const Core::BatchMark none = core.batch_mark();
    for (auto& p : pieces) {
        std::string id = send_block(core, to, p, error, false, service);
        if (id.empty()) {
            core.batch_drop_since(none);  // all of the block for this station, or none
            return {};
        }
        ids.push_back(id);
    }
    return ids;
}

// ---- The resend queue (docs/crypto.md, Parts) ----
//
// Requests for missing parts are pooled: each part asked for once per
// request is a row (Store::PartAsk). Rows asking for the same part of the
// same block are one send: to the station, or to ALL when several stations
// asked for a block that went to each of them. Nothing goes out until the
// operator sends the queue (parts_queue_send), now or at the next net slot.

// The part's text as first sent to station (header to END line), or empty.
std::string part_text_sent(Core& core, const std::string& station, const std::string& tag, int n,
                           const std::vector<Message>& msgs) {
    for (auto& m : msgs) {
        parts::Head h;
        if (m.direction != "out" || m.dst != station || !parts::head(m.body, h) || h.tag != tag || h.n != n) continue;
        std::string t = parts::cut(m.body);
        if (!t.empty()) return t;
    }
    return "";
}

// Takes requests that came in into the queue, once each.
void sync_asks(Core& core, const std::vector<Message>& msgs) {
    std::set<std::string> known;
    for (auto& a : core.part_asks()) known.insert(a.request_id);
    for (auto it = msgs.rbegin(); it != msgs.rend(); ++it) {
        const Message& m = *it;
        if (m.direction != "in" || m.state == "overheard" || known.count(m.id)) continue;
        std::string kind, tag;
        std::vector<int> missing;
        if (!parts::read_request(m.body, kind, tag, missing)) continue;
        auto sc = station::check_signature(m.body, [&](const std::string& c) { return core.card_for(c); });
        std::string from = sc.state == "good" ? sc.signer : m.src;
        for (int n : missing) {
            Store::PartAsk a;
            a.request_id = m.id;
            a.part = n;
            a.station = from;
            a.kind = kind;
            a.tag = tag;
            a.asked = m.created_at;
            if (sc.state != "good")
                a.state = "unchecked";
            else if (part_text_sent(core, from, tag, n, msgs).empty())
                a.state = "not_ours";
            else
                a.state = "waiting";
            core.put_part_ask(a);
        }
        if (sc.state == "good")
            core.note(from + " asks for " + std::to_string(missing.size()) + " part(s) of " + tag +
                      ": in the resend queue (parts_queue)");
    }
}

struct ResendGroup {
    std::string kind, tag;
    int part = 0;
    std::set<std::string> stations;
    std::vector<std::pair<std::string, int>> rows;  // request id, part
    int64_t first_asked = 0;
    std::string to() const { return stations.size() == 1 ? *stations.begin() : std::string("ALL"); }
};

std::vector<ResendGroup> resend_groups(const std::vector<Store::PartAsk>& asks) {
    std::map<std::string, ResendGroup> g;
    for (auto& a : asks) {
        if (a.state != "waiting") continue;
        auto& r = g[a.kind + "|" + a.tag + "|" + std::to_string(1000 + a.part)];
        r.kind = a.kind;
        r.tag = a.tag;
        r.part = a.part;
        r.stations.insert(a.station);
        r.rows.push_back({a.request_id, a.part});
        r.first_asked = r.first_asked ? std::min(r.first_asked, a.asked) : a.asked;
    }
    std::vector<ResendGroup> out;
    for (auto& [k, r] : g) out.push_back(r);
    std::stable_sort(out.begin(), out.end(),
                     [](const ResendGroup& a, const ResendGroup& b) { return a.first_asked < b.first_asked; });
    return out;
}

// Resends that go out within the hour before t (each send counted once).
int resends_near(const std::vector<Store::PartAsk>& asks, int64_t t, int64_t* oldest,
                 std::set<std::string>* ids = nullptr) {
    std::map<std::string, int64_t> sends;
    for (auto& a : asks)
        if ((a.state == "sent" || a.state == "held") && !a.sent_id.empty() && a.at > t - 3600 && a.at <= t)
            sends[a.sent_id] = a.at;
    if (ids)
        for (auto& [id, at] : sends) ids->insert(id);
    if (oldest) {
        *oldest = 0;
        for (auto& [id, at] : sends) *oldest = *oldest ? std::min(*oldest, at) : at;
    }
    return static_cast<int>(sends.size());
}

std::string queue_summary(const std::vector<ResendGroup>& gs) {
    if (gs.empty()) return "Resend queue: empty";
    std::set<std::string> who;
    std::map<std::string, std::vector<int>> by_tag;
    std::map<std::string, std::string> kind_of;
    for (auto& g : gs) {
        who.insert(g.stations.begin(), g.stations.end());
        by_tag[g.tag].push_back(g.part);
        kind_of[g.tag] = g.kind == "TAPE" ? "tape" : "bundle";
    }
    std::string list;
    for (auto& [tag, ps] : by_tag) {
        std::string nums;
        for (size_t i = 0; i < ps.size(); ++i)
            nums += (i == 0 ? "" : i + 1 == ps.size() ? " and " : ", ") + std::to_string(ps[i]);
        list += (list.empty() ? "" : "; ") + kind_of[tag] + " " + tag + (ps.size() == 1 ? " part " : " parts ") + nums;
    }
    return "Resend queue: " + std::to_string(gs.size()) + (gs.size() == 1 ? " send" : " sends") + " for " +
           std::to_string(who.size()) + (who.size() == 1 ? " station" : " stations") + " (" + list + ")";
}

// The RESENDS screen's rows: one per request a station sent, with the parts
// it asked for and where they stand. state, first that applies: WAIT (can
// go now), HELD-EMCON, HELD-NET (sent into the outbox,
// held for a net slot), SENT, DROPPED. Requests that weren't signed, or ask
// for parts this station never sent, aren't rows (unchecked, not_ours).
void write_resend_rows(JsonWriter& w, Core& core, const std::vector<Store::PartAsk>& asks,
                       const std::vector<Message>& msgs,
                       int64_t now, int limit) {
    struct Row {
        std::string request, station, kind, tag;
        std::vector<int> parts;
        std::set<std::string> states;
        int64_t asked = 0, at = 0;
    };
    std::map<std::string, Row> by;
    std::vector<std::string> order;
    for (auto& a : asks) {
        if (a.state == "unchecked" || a.state == "not_ours") continue;
        auto [it, fresh] = by.try_emplace(a.request_id);
        if (fresh) order.push_back(a.request_id);
        Row& r = it->second;
        r.request = a.request_id;
        r.station = a.station;
        r.kind = a.kind;
        r.tag = a.tag;
        r.asked = a.asked;
        r.at = std::max(r.at, a.at);
        r.parts.push_back(a.part);
        r.states.insert(a.state);
    }
    auto label = [&](const Row& r) -> std::string {
        if (r.states.count("waiting")) return core.emcon() ? "HELD-EMCON" : "WAIT";
        if (r.states.count("held")) return "HELD-NET";
        if (r.states.count("sent")) return "SENT";
        return "DROPPED";
    };
    // Open rows first, oldest ask first; then finished ones, latest first.
    std::vector<const Row*> open, done;
    for (auto& id : order) {
        const Row& r = by[id];
        std::string l = label(r);
        (l == "SENT" || l == "DROPPED" ? done : open).push_back(&r);
    }
    std::stable_sort(done.begin(), done.end(), [](const Row* a, const Row* b) { return a->at > b->at; });
    open.insert(open.end(), done.begin(), done.end());
    w.begin_array("rows");
    int shown = 0;
    for (const Row* r : open) {
        if (limit > 0 && shown >= limit) break;
        ++shown;
        // The message it's about: the first part this station was sent of that block.
        std::string message;
        int first = 1 << 30;
        for (auto& m : msgs) {
            parts::Head h;
            if (m.direction == "out" && m.dst == r->station && parts::head(m.body, h) && h.tag == r->tag && h.n < first) {
                first = h.n;
                message = m.id;
            }
        }
        std::string nums;
        for (int n : r->parts) nums += (nums.empty() ? "" : " ") + std::to_string(n);
        const std::string kind = r->kind == "TAPE" ? "tape" : "bundle";
        w.begin_object().field("request", r->request).field("message", message).field("kind", kind)
            .field("tag", r->tag).field("title", kind + " " + r->tag).field("station", r->station)
            .field("parts", nums).field("asked", keys::time_text(r->asked))
            .field("age_s", static_cast<long long>(std::max<int64_t>(0, now - r->asked)))
            .field("state", label(*r)).end_object();
    }
    w.end_array();
}

std::optional<std::string> parts_cmd(Core& core, const station::Identity& me, const std::string& cmd,
                                     std::map<std::string, std::string>& req) {
    if (cmd == "parts_list") {
        JsonWriter w;
        w.begin_object().field("ok", true).field("hold_s", static_cast<long long>(core.parts_hold_s())).begin_array("sets");
        for (auto& ps : part_sets(core))
            if (req["all"] == "Y" || !ps.complete) write_set(w, core, ps);
        w.end_array().begin_array("requests");
        auto msgs = core.list(5000);
        sync_asks(core, msgs);
        std::map<std::string, std::vector<Store::PartAsk>> by_req;
        std::vector<std::string> order;
        for (auto& a : core.part_asks()) {
            if (!by_req.count(a.request_id)) order.push_back(a.request_id);
            by_req[a.request_id].push_back(a);
        }
        for (auto& id : order) {
            auto& rows = by_req[id];
            bool open = false;
            for (auto& a : rows) open = open || a.state == "waiting" || a.state == "held";
            if (!open && req["all"] != "Y") continue;
            w.begin_object().field("id", id).field("from", rows[0].station)
                .field("kind", rows[0].kind == "TAPE" ? std::string("tape") : std::string("bundle")).field("tag", rows[0].tag);
            w.begin_array("missing");
            for (auto& a : rows) w.field("", a.part);
            w.end_array().begin_array("states");
            for (auto& a : rows) w.field("", a.state);
            w.end_array().end_object();
        }
        w.end_array().end_object();
        return w.str();
    }
    // parts_queue_drop: the operator drops one station's request (RESENDS d):
    // its parts still waiting won't be sent. part= drops one.
    if (cmd == "parts_queue_drop") {
        const std::string rid = req["request"];
        if (rid.empty()) return error_reply("give the request to drop (parts_queue rows[].request)");
        int dropped = 0;
        std::string station;
        for (auto& a : core.part_asks()) {
            if (a.request_id != rid) continue;
            station = a.station;
            if (!req["part"].empty() && std::to_string(a.part) != req["part"]) continue;
            if (a.state != "waiting" && a.state != "unchecked" && a.state != "not_ours")
                continue;
            core.set_part_ask(a.request_id, a.part, "dropped", "", now_utc());
            ++dropped;
        }
        if (station.empty()) return error_reply("no request " + rid + " in the resend queue");
        if (dropped == 0) return error_reply("nothing left to drop in that request: its parts were sent or dropped");
        core.note("dropped " + std::to_string(dropped) + " part(s) " + station + " asked for (request " + rid +
                  "): they won't be resent");
        JsonWriter w;
        w.begin_object().field("ok", true).field("request", rid).field("station", station).field("dropped", dropped)
            .end_object();
        return w.str();
    }
    if (cmd == "parts_queue" || cmd == "parts_queue_send") {
        auto msgs = core.list(5000);
        sync_asks(core, msgs);
        auto asks = core.part_asks();
        // Pool selected parts with other requests for the same parts.
        const std::string only = cmd == "parts_queue_send" ? req["request"] : std::string();
        if (!only.empty()) {
            bool found = false, open = false;
            for (auto& a : asks)
                if (a.request_id == only) {
                    found = true;
                    open = open || a.state == "waiting";
                }
            if (!found) return error_reply("no request " + only + " in the resend queue");
            if (!open) return error_reply("nothing left to send in that request: its parts were sent or dropped");
        }
        auto groups = resend_groups(asks);
        if (!only.empty()) {
            std::vector<ResendGroup> keep;
            for (auto& g : groups)
                for (auto& [rid, n] : g.rows)
                    if (rid == only) {
                        keep.push_back(g);
                        break;
                    }
            groups = keep;
        }
        const int64_t now = now_utc();
        auto write_queue = [&](JsonWriter& w, const std::vector<ResendGroup>& gs) {
            w.field("summary", queue_summary(gs));
            std::set<std::string> who;
            for (auto& g : gs) who.insert(g.stations.begin(), g.stations.end());
            w.field("sends", static_cast<int>(gs.size())).field("stations", static_cast<int>(who.size()));
            w.begin_array("items");
            for (auto& g : gs) {
                w.begin_object().field("kind", g.kind == "TAPE" ? std::string("tape") : std::string("bundle"))
                    .field("tag", g.tag).field("part", g.part).field("to", g.to());
                w.begin_array("asked_by");
                for (auto& st : g.stations) w.field("", st);
                w.end_array().end_object();
            }
            w.end_array().begin_array("held");
            std::set<std::string> seen;
            for (auto& a : core.part_asks())
                if (a.state == "held" && seen.insert(a.sent_id).second)
                    w.begin_object().field("id", a.sent_id).field("tag", a.tag).field("part", a.part)
                        .field("goes_at", keys::time_text(a.at)).end_object();
            w.end_array();
            int unchecked = 0, not_ours = 0;
            for (auto& a : core.part_asks()) {
                unchecked += a.state == "unchecked";
                not_ours += a.state == "not_ours";
            }
            w.field("unchecked", unchecked).field("not_ours", not_ours);
        };
        if (cmd == "parts_queue") {
            JsonWriter w;
            w.begin_object().field("ok", true);
            write_queue(w, groups);
            w.field("sent_last_hour", resends_near(asks, now, nullptr));
            w.field("emcon", core.emcon());
            int lim = 100;
            if (!req["limit"].empty()) lim = std::atoi(req["limit"].c_str());
            write_resend_rows(w, core, asks, msgs, now, lim);
            w.end_object();
            return w.str();
        }
        // parts_queue_send: the operator's one press. when=NOW (default) or
        // NET: held for the next net slot (net= a schedule, else the soonest).
        std::string when = req["when"];
        for (auto& c : when) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (when.empty()) when = "NOW";
        if (when != "NOW" && when != "NET") return error_reply("when is NOW or NET");
        if (groups.empty()) return error_reply("the resend queue is empty");
        int64_t go_at = now;
        std::string slot;
        if (when == "NET") {
            Ops* ops = core.ops();
            std::optional<NetSitting> sit;
            if (ops && !req["net"].empty()) sit = ops->sched_sitting(req["net"]);
            else if (ops) {
                auto up = ops->sched_upcoming(1);
                if (!up.empty()) sit = up[0];
            }
            if (!sit) return error_reply(req["net"].empty() ? "no net is scheduled: send now, or add a net schedule"
                                                            : "no net schedule named " + req["net"]);
            go_at = std::max(now, sit->start);
            slot = sit->sched.name;
        } else if (core.emcon()) {
            return error_reply("EMCON is on, so nothing was sent. Send at the next net slot (when=NET), or when EMCON is lifted.");
        }
        const bool held = go_at > now;
        JsonWriter w;
        w.begin_object().field("ok", true).field("when", when);
        if (!only.empty()) w.field("request", only);
        if (!slot.empty()) w.field("net", slot);
        w.field("goes_at", keys::time_text(go_at)).begin_array("sent");
        std::vector<ResendGroup> left;
        std::vector<std::string> failed;
        int done = 0;
        std::set<std::string> who;
        for (auto& g : groups) {
            std::string text;
            for (auto& st : g.stations)
                if (text.empty()) text = part_text_sent(core, st, g.tag, g.part, msgs);
            std::string err, id = text.empty() ? std::string() : send_block(core, g.to(), text, &err, held, req["service"]);
            if (id.empty()) {
                failed.push_back(g.tag + " part " + std::to_string(g.part) + ": " + (text.empty() ? "not found" : err));
                left.push_back(g);
                continue;
            }
            ++done;
            for (auto& [rid, n] : g.rows) core.set_part_ask(rid, n, held ? "held" : "sent", id, go_at);
            who.insert(g.stations.begin(), g.stations.end());
            w.begin_object().field("id", id).field("tag", g.tag).field("part", g.part).field("to", g.to())
                .field("stations", static_cast<int>(g.stations.size())).end_object();
        }
        w.end_array();
        w.field("sends", done).field("stations", static_cast<int>(who.size())).field("held", held);
        w.begin_array("failed");
        for (auto& f : failed) w.field("", f);
        w.end_array();
        w.field("left", queue_summary(left));
        w.end_object();
        core.note(std::to_string(done) + " part(s) from the resend queue " +
                  (held ? "held for the net slot at " + keys::time_text(go_at) : std::string("sent")) + " for " +
                  std::to_string(who.size()) + " station(s)");
        return w.str();
    }
    if (cmd == "parts_request") {
        // The receiver asks the sender for the parts it lacks, by number.
        auto m = core.get(req["id"]);
        if (!m) return error_reply("give the id of a part that came in (parts_list lists them)");
        auto ps = part_set_of(core, *m);
        if (!ps) return error_reply("that message isn't a part this station can take");
        if (ps->complete) return error_reply("every part is here: open it (key_open or bundle_load)");
        std::vector<int> missing = ps->missing;
        std::string err;
        std::string id = send_block(core, ps->from, parts::request_text(ps->h.kind, ps->h.tag, missing), &err, false,
                                    m->world.empty() ? req["service"] : m->world);
        if (id.empty()) return error_reply("the request wasn't sent: " + err);
        core.note("asked " + ps->from + " for parts of " + ps->h.kind + " " + ps->h.tag);
        JsonWriter w;
        w.begin_object().field("ok", true).field("to", ps->from).field("tag", ps->h.tag).field("id", id);
        w.begin_array("asked");
        for (int n : missing) w.field("", n);
        w.end_array().end_object();
        return w.str();
    }
    // parts_resend: sends parts again, as a station asked (id of its request),
    // or as named (to, tag, parts). Only to a station they were sent to.
    std::string to = req["to"], tag = req["tag"];
    std::vector<int> want;
    if (!req["id"].empty()) {
        auto m = core.get(req["id"]);
        std::string kind;
        if (!m || m->direction != "in" || !parts::read_request(m->body, kind, tag, want))
            return error_reply("that message isn't a request for parts");
        auto sc = station::check_signature(m->body, [&](const std::string& c) { return core.card_for(c); });
        if (sc.state != "good") return error_reply("the request's signature can't be checked here, so nothing was sent");
        to = sc.signer;
    } else {
        for (auto& c : to) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        for (auto& c : tag) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        std::istringstream in(req["parts"]);
        std::string tok;
        while (std::getline(in, tok, ' '))
            for (auto& x : call_list(tok))
                if (!x.empty() && std::all_of(x.begin(), x.end(), ::isdigit)) want.push_back(std::stoi(x));
        if (to.empty() || tag.empty() || want.empty())
            return error_reply("give the request's id, or to, tag and the part numbers (parts=\"2 4\")");
    }
    std::map<int, std::string> sent_before;
    for (auto& m : core.list(5000)) {
        parts::Head h;
        if (m.direction != "out" || m.dst != to || !parts::head(m.body, h) || h.tag != tag) continue;
        if (!sent_before.count(h.n)) sent_before[h.n] = parts::cut(m.body);
    }
    if (sent_before.empty()) return error_reply("no parts with tag " + tag + " were sent to " + to + " from here");
    JsonWriter w;
    w.begin_object().field("ok", true).field("to", to).field("tag", tag).begin_array("resent");
    std::vector<int> not_found;
    std::vector<std::string> failed;
    std::sort(want.begin(), want.end());
    want.erase(std::unique(want.begin(), want.end()), want.end());
    for (int n : want) {
        auto it = sent_before.find(n);
        if (it == sent_before.end() || it->second.empty()) {
            not_found.push_back(n);
            continue;
        }
        std::string err, id = send_block(core, to, it->second, &err, false, req["service"]);
        if (id.empty()) {
            failed.push_back(std::to_string(n) + ": " + err);
            continue;
        }
        w.begin_object().field("part", n).field("id", id).end_object();
        // Asks from that station for this part are answered.
        for (auto& a : core.part_asks())
            if (a.station == to && a.tag == tag && a.part == n && a.state == "waiting")
                core.set_part_ask(a.request_id, a.part, "sent", id, now_utc());
    }
    w.end_array().begin_array("not_found");
    for (int n : not_found) w.field("", n);
    w.end_array().begin_array("failed");
    for (auto& f : failed) w.field("", f);
    w.end_array().end_object();
    core.note("parts of " + tag + " sent again to " + to);
    (void)me;
    return w.str();
}


std::string bundle_cmd(Core& core, const station::Identity& me, const std::string& cmd,
                       std::map<std::string, std::string>& req) {
    Ops* ops = core.ops();
    if (!ops) return error_reply("this station has no station book");
    std::string err;
    // A bundle is one service's: its book entries and channels only.
    const std::string bsvc = req["service"];
    if (bsvc.empty() && cmd != "bundle_list") return error_reply("service: name the service the bundle is of");
    const Service* policy = core.services() ? core.services()->find(bsvc) : nullptr;
    const bool protected_service = policy && policy->encryption;
    const bool member_plan = protected_service && req["directory_only"] != "Y";
    // A bundle from what this box holds. For a member (`member`), the
    // frequencies go sealed to its card, and only to a card checked here by
    // voice: sealing to an unchecked card could hand them to whoever made it.
    // *freqs says what happened: "sealed", "no_card", "card_not_checked",
    // "none_held" (the plan has none), or "not_sealed" (no member named).
    auto make = [&](std::vector<std::string>* changed, const std::string& member, std::string* freqs, int* sealed_n) {
        bundle::Bundle b = bundle::collect(*ops, core.link_formats(), req["label"], changed, bsvc);
        b.forms = forms::Library(forms_dir(core)).changed();
        b.made = ops->now();
        std::string state = "not_sealed";
        std::string text;
        if (member.empty()) {
            text = bundle::format(b, me);
        } else {
            b.for_station = member;
            if (member_plan) {
                auto card = core.card_for(member);
                if (!card || card->station != member || !core.card_verified(member) ||
                    !bundle::read_plan(b, core.db_path(), bsvc)) return std::string();
                text = bundle::format(b, me, &*card);
                state = "sealed";
                if (sealed_n) *sealed_n = b.freqs.size();
            } else {
                state = "none_held";
                text = bundle::format(b, me);
            }
        }
        for (auto& f : b.freqs) f.second = 0;
        if (freqs) *freqs = state;
        return text;
    };
    // The bundle's text: given, from a file, or (bundle_make/send) built here.
    auto given = [&](std::string& text) -> std::string {
        if (!req["file"].empty()) {
            bool ok = false;
            text = read_whole(req["file"], &ok);
            if (!ok) return "can't read " + req["file"];
        } else if (!req["text"].empty()) {
            text = req["text"];
        }
        return "";
    };
    if (cmd == "bundle_make") {
        std::vector<std::string> changed;
        std::string member = req["for"];
        for (auto& c : member) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        std::string freqs;
        int sealed_n = 0;
        std::string text = make(&changed, member, &freqs, &sealed_n);
        bundle::Bundle b;
        if (text.empty()) return error_reply("member copy requires a checked card and a valid private MARS plan");
        if (!bundle::parse(text, b, &err)) return error_reply("the bundle didn't check after it was made: " + err);
        if (!req["out"].empty()) {
            std::ofstream f(req["out"], std::ios::binary | std::ios::trunc);
            f << text;
            if (!f) return error_reply("can't write " + req["out"]);
        }
        core.note("startup bundle " + b.tag + " made: " + std::to_string(b.book.size()) + " book entries, " +
                  std::to_string(b.channels.size()) + " channels, " + std::to_string(b.schedules.size()) + " schedules");
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("tag", b.tag)
            .field("by", b.by)
            .field("fingerprint", b.signer_fp)
            .field("made", keys::time_text(b.made))
            .field("book", static_cast<int>(b.book.size()))
            .field("channels", static_cast<int>(b.channels.size()))
            .field("schedules", static_cast<int>(b.schedules.size()))
            .field("links", static_cast<int>(b.links.size()))
            .field("forms", static_cast<int>(b.forms.size()))
            .field("bytes", static_cast<int>(text.size()))
            .field("parts", static_cast<int>(bundle::split(text, kBundlePart).size()))
            .field("for", b.for_station)
            .field("frequencies", freqs)
            .field("frequencies_sealed", sealed_n)
            .field("text", text);
        if (!req["out"].empty()) w.field("written", req["out"]);
        if (freqs == "no_card" || freqs == "card_not_checked")
            w.field("next", "This copy carries no frequencies: " + member +
                                (freqs == "no_card" ? "'s card isn't held here." : "'s card isn't checked by voice yet.") +
                                " Get its card and check it, then make the bundle again.");
        w.begin_array("changed");
        for (auto& c : changed) w.field("", c);
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "bundle_send") {
        // A bundle given as text or file goes as it is. Otherwise each
        // station gets its own copy, with the frequencies sealed to its card.
        std::string given_text;
        std::string e = given(given_text);
        if (!e.empty()) return error_reply(e);
        bundle::Bundle b;
        if (!given_text.empty() && !bundle::parse(given_text, b, &err)) return error_reply("bundle not sent: " + err);
        auto to = call_list(req["to"]);
        if (to.empty()) return error_reply("name the stations to send it to (to=\"STA-B STA-C\")");
        JsonWriter w;
        w.begin_object().field("ok", true).field("by", me.station);
        if (!given_text.empty()) w.field("tag", b.tag);
        w.begin_array("sent");
        std::vector<std::string> failed;
        int total_parts = 0;
        for (auto& st : to) {
            std::string text = given_text, freqs = "as_given";
            if (text.empty()) text = make(nullptr, st, &freqs, nullptr);
            bundle::Bundle mine;
            if (!bundle::parse(text, mine, &err)) {
                failed.push_back(st + ": " + err);
                continue;
            }
            if ((!mine.for_station.empty() && mine.for_station != st) ||
                (member_plan && mine.sealed_freqs.empty()) ||
                (!mine.sealed_freqs.empty() && !protected_service)) {
                failed.push_back(st + ": wrong member or missing MARS seal");
                continue;
            }
            auto parts = bundle::split(text, kBundlePart);  // in PART n OF m form (parts.h)
            if (parts.size() > 99) {
                failed.push_back(st + ": too long to send in parts (more than 99): put it on a stick");
                continue;
            }
            // All of a station's parts, or none of them.
            const Core::BatchMark none = core.batch_mark();
            std::vector<std::string> ids;
            for (auto& p : parts) {
                std::string id = send_block(core, st, p, &err, false, req["service"]);
                if (id.empty()) {
                    failed.push_back(st + ": " + err);
                    core.batch_drop_since(none);
                    ids.clear();
                    break;
                }
                ids.push_back(id);
            }
            if (!ids.empty()) total_parts += static_cast<int>(parts.size());
            w.begin_object()
                .field("station", st)
                .field("tag", mine.tag)
                .field("parts", static_cast<int>(parts.size()))
                .field("frequencies", freqs);
            w.begin_array("ids");
            for (auto& id : ids) w.field("", id);
            w.end_array().end_object();
        }
        w.end_array();
        w.field("parts", total_parts);
        w.begin_array("failed");
        for (auto& f : failed) w.field("", f);
        w.end_array().end_object();
        core.note("startup bundle by " + me.station + " sent to " + req["to"] + " in " + std::to_string(total_parts) +
                  " part(s)");
        return w.str();
    }
    // bundle_load
    std::string text;
    std::string e = given(text);
    if (!e.empty()) return error_reply(e);
    if (!req["id"].empty()) {
        auto m = core.get(req["id"]);
        if (!m) return error_reply("no message with that id");
        text = m->body;
        parts::Head ph;
        if (parts::head(text, ph) && ph.kind == "BUNDLE") {
            // Every part with this tag, from the same signer; opened only when all are here.
            auto ps = part_set_of(core, *m);
            if (!ps) return error_reply("that part's signature can't be taken here: it is bad or from another station");
            if (!ps->complete) {
                JsonWriter w;
                w.begin_object().field("ok", true).field("loaded", false).field("tag", ps->h.tag).field("from", ps->from);
                w.field("parts", ps->h.of).field("have", static_cast<int>(ps->got.size())).field("dropped", ps->dropped);
                w.begin_array("missing_parts");
                for (int k : ps->missing) w.field("", k);
                w.end_array();
                w.field("next", ps->dropped ? "Its parts waited past the hold time and were dropped. Ask " + ps->from +
                                                  " to send the bundle again."
                                            : "Not every part has arrived. Ask " + ps->from +
                                                  " for the missing ones (form PARTS_ASK, or parts_request).");
                w.end_object();
                return w.str();
            }
            text = ps->text();
        }
    }
    if (text.empty()) return error_reply("give the bundle as text, file or the id of a message that carries it");
    bundle::Bundle b;
    if (!bundle::parse(text, b, &err)) return error_reply("bundle not loaded: " + err);
    // Who signed it, as this station knows them.
    std::string signer;
    if (b.by == me.station) {
        signer = station::fingerprint(station::card_of(me)) == b.signer_fp ? "own" : "different";
    } else if (auto held = core.card_for(b.by)) {
        signer = station::fingerprint(*held) != b.signer_fp ? "different"
                 : core.card_verified(b.by)                ? "checked"
                                                           : "unchecked";
    } else {
        signer = "unknown";
    }
    bool trusted = signer == "own" || signer == "checked";
    auto summary = [&](JsonWriter& w) {
        w.field("tag", b.tag)
            .field("by", b.by)
            .field("fingerprint", b.signer_fp)
            .field("signer", signer)
            .field("label", b.label)
            .field("made", keys::time_text(b.made))
            .field("book", static_cast<int>(b.book.size()))
            .field("channels", static_cast<int>(b.channels.size()))
            .field("schedules", static_cast<int>(b.schedules.size()))
            .field("links", static_cast<int>(b.links.size()))
            .field("forms", static_cast<int>(b.forms.size()));
    };
    if (!trusted && req["accept"] != "Y") {
        std::string what = std::to_string(b.book.size()) + " book entries, " + std::to_string(b.channels.size()) +
                           " channels, " + std::to_string(b.schedules.size()) + " net schedules";
        std::string q = b.by + " " + b.signer_fp + " signed this startup bundle (" + what + "). Load it?";
        if (signer == "different")
            q = "This bundle is signed by a card for " + b.by + " (" + b.signer_fp +
                ") that is NOT the one this station holds for " + b.by + ". Load it anyway?";
        JsonWriter w;
        w.begin_object().field("ok", true).field("loaded", false).field("needs_yes", true);
        summary(w);
        w.field("question", q)
            .field("next", "Check the fingerprint with " + b.by +
                               " by voice or in person. Load it with accept=Y if you choose to. Nothing has changed.")
            .end_object();
        return w.str();
    }
    std::string source = "bundle from " + b.by + " " + b.signer_fp + " made " + keys::time_text(b.made) +
                         (trusted ? "" : " (signer not checked: loaded on the member's yes)");
    if (req["service"].empty()) return error_reply("service: name the service the bundle is of");

    // The frequencies, when this copy was sealed to this station.
    std::string freq_state = "none";
    bundle::FreqApplied fa;
    if (!b.sealed_freqs.empty()) {
        if (b.for_station != me.station) {
            freq_state = "sealed_to_other";
        } else {
            if (!trusted || !protected_service) return error_reply("sealed plan requires checked MARS issuer");
            for (auto& ch : b.channels) {
                auto held = ops->channels().get(ch.name);
                if (held && held->world != bsvc) return error_reply("channel belongs to another service");
            }
            if (!bundle::install_plan(b, me, core.db_path(), bsvc, fa))
                return error_reply("cannot install private plan: check seal, permissions and existing plan");
            freq_state = "opened";
        }
    } else if (!b.for_station.empty()) {
        freq_state = b.for_station == me.station ? "none_for_you" : "none";
    }
    bundle::Applied a = bundle::apply(b, *ops, source, req["service"]);
    for (auto& p : fa.problems) a.problems.push_back("frequency: " + p);
    {
        std::vector<std::string> still;
        for (auto& c : a.need_frequency)
            if (!ops->channels().get(c)) still.push_back(c);
        a.need_frequency = still;
    }
    // Forms: only from a signer checked here, and never over a form this
    // member changed on the box.
    int forms_added = 0, forms_replaced = 0, forms_same = 0, forms_kept = 0, forms_held = 0;
    {
        forms::Library lib(forms_dir(core));
        for (auto& [fid, ftext] : b.forms) {
            if (!trusted) {
                ++forms_held;
                continue;
            }
            auto have = lib.get(fid);
            if (have && have->changed && have->origin == "edited here") {
                ++forms_kept;
                continue;
            }
            std::string res, got, ferr;
            if (!lib.put(ftext, "from bundle " + b.by, &res, &got, &ferr)) {
                a.problems.push_back("form " + fid + ": " + ferr);
                continue;
            }
            if (res == "added") ++forms_added;
            else if (res == "replaced") ++forms_replaced;
            else ++forms_same;
        }
    }
    int links = 0;
    for (auto& l : b.links) {
        if (l.first == me.station) continue;
        if (core.set_link_format(l.first, l.second, &err)) ++links;
        else a.problems.push_back("link " + l.first + ": " + err);
    }
    core.note("startup bundle " + b.tag + " from " + b.by + " loaded (" + signer + " signer): " +
              std::to_string(a.book_added + a.book_replaced) + " book entries, " +
              std::to_string(a.schedules_added + a.schedules_replaced) + " schedules" +
              (freq_state == "opened" ? ", " + std::to_string(fa.added + fa.changed) + " frequencies (sealed to this station)"
                                      : ""));
    JsonWriter w;
    w.begin_object().field("ok", true).field("loaded", true);
    summary(w);
    w.field("signer_checked", trusted)
        .field("book_added", a.book_added)
        .field("book_replaced", a.book_replaced)
        .field("book_same", a.book_same)
        .field("schedules_added", a.schedules_added)
        .field("schedules_replaced", a.schedules_replaced)
        .field("schedules_same", a.schedules_same)
        .field("channels_updated", a.channels_updated)
        .field("links_set", links)
        .field("for", b.for_station)
        .field("frequencies", freq_state)
        .field("frequencies_added", fa.added)
        .field("frequencies_changed", fa.changed)
        .field("frequencies_same", fa.same)
        .field("frequencies_kept", fa.kept)
        .field("forms_added", forms_added)
        .field("forms_replaced", forms_replaced)
        .field("forms_same", forms_same)
        .field("forms_kept", forms_kept)
        .field("forms_held", forms_held);
    w.begin_array("need_frequency");
    for (auto& c : a.need_frequency) w.field("", c);
    w.end_array();
    w.begin_array("problems");
    for (auto& p : a.problems) w.field("", p);
    w.end_array();
    if (fa.kept > 0)
        w.field("next", std::to_string(fa.kept) + " channel(s) here have a different frequency from the bundle and were "
                        "kept: " + b.by + "'s card isn't checked on this box. Check it by voice and load the bundle again "
                        "to take them.");
    else if (!a.need_frequency.empty())
        w.field("next", "This box has no frequency for " + std::to_string(a.need_frequency.size()) +
                            " channel(s) in the bundle. Load your frequency card (mars_import), or send your card to " +
                            b.by + " and check it by voice, for a bundle with them sealed to you.");
    w.end_object();
    return w.str();
}

// rally_status: what this box can do now, and the next step, for a station
// coming back on a BAD_DAY.
std::string rally_status(Core& core, const station::Identity& me) {
    JsonWriter w;
    w.begin_object()
        .field("ok", true)
        .field("station", me.station)
        .field("fingerprint", station::fingerprint(station::card_of(me)));
    int cards = 0, keymasters = 0;
    w.begin_array("keymasters");
    for (auto& c : core.cards()) {
        ++cards;
        if (!c.keymaster) continue;
        ++keymasters;
        w.begin_object().field("station", c.station).field("fingerprint", c.fingerprint).end_object();
    }
    w.end_array().field("cards", cards);
    std::string current;
    w.begin_array("keys_now");
    if (core.keyring())
        for (auto& k : core.keyring()->for_sending()) {
            if (current.empty()) current = k.indicator;
            w.begin_object().field("indicator", k.indicator).field("net", k.net).field("check", k.check)
                .field("compliance", k.compliance()).field("cnsa2_compliant", k.cnsa2).end_object();
        }
    w.end_array();
    std::vector<std::pair<std::string, std::string>> ask;
    std::set<std::string> seen;
    for (auto& p : core.pending_handouts()) {
        station::Handout h;
        if (!station::parse_handout(p.text, h, nullptr)) continue;
        for (auto& k : h.keymasters)
            if (core.keymaster_choice(k.first, k.second) == "undecided" && seen.insert(k.first).second)
                ask.push_back(k);
    }
    w.begin_array("undecided");
    for (auto& k : ask) w.begin_object().field("station", k.first).field("fingerprint", k.second).end_object();
    w.end_array();
    std::string next;
    if (!ask.empty() && (keymasters == 0 || current.empty()))
        next = ask[0].first + " " + ask[0].second + " wants to be your keymaster. Check that fingerprint by voice or "
               "in person, then keymaster_accept or keymaster_refuse. Signed plain traffic works meanwhile.";
    else if (keymasters == 0)
        next = "Load your handout (handout_import), stale is fine, or check a keymaster's card by voice and run "
               "card_check with keymaster=Y.";
    else if (current.empty())
        next = "No key for now. Send your card to a keymaster (card_send) and ask for a new tape. Signed plain "
               "traffic works meanwhile.";
    else
        next = "Ready: key " + current + " is current. Read its check to the keymaster by voice.";
    w.field("next", next).end_object();
    return w.str();
}

std::optional<std::string> station_cmd(Core& core, const std::string& cmd, std::map<std::string, std::string>& req) {
    static const std::set<std::string> kCmds = {"station_card", "station_backup", "station_restore", "card_import",
                                                "cards_list",   "card_check",     "card_send",       "net_tape",
                                                "tape_seal",    "card_keymaster", "handout_import",  "rally_status",
                                                "keymaster_accept", "keymaster_refuse", "keymaster_list",
                                                "bundle_make", "bundle_load", "bundle_send",
                                                "parts_list", "parts_request", "parts_resend", "parts_queue",
                                                "parts_queue_send", "parts_queue_drop"};
    if (!kCmds.count(cmd)) return std::nullopt;
    const station::Identity* me = core.identity();
    if (!me && cmd != "station_restore" && cmd != "cards_list") return error_reply("this station has no keys of its own");
    // The calls that send the keypair's documents: refused at once in a named
    // service whose address is not the keypair's call (send_block refuses each
    // send whose service comes from its station).
    static const std::set<std::string> kSends = {"card_send",     "net_tape",      "tape_seal",       "bundle_send",
                                                 "parts_request", "parts_resend", "parts_queue_send"};
    if (kSends.count(cmd) && !req["service"].empty())
        if (std::string mm = keypair_mismatch(core, req["service"]); !mm.empty()) return error_reply(keypair_refusal(mm));
    std::string err;
    auto card_for = [&](const std::string& c) { return core.card_for(c); };

    if (cmd == "station_card") {
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("station", me->station)
            .field("fingerprint", station::fingerprint(station::card_of(*me)))
            .field("card", station::format_card(*me));
        if (!req["out"].empty()) {
            // On a stick, for a keymaster met in person.
            std::ofstream f(req["out"], std::ios::binary | std::ios::trunc);
            f << station::format_card(*me);
            if (!f) return error_reply("can't write " + req["out"]);
            w.field("written", req["out"]);
        }
        w.end_object();
        return w.str();
    }
    if (cmd == "station_backup") {
        std::string out;
        std::vector<station::HeldCard> held;
        for (auto& c : core.cards()) held.push_back(station::HeldCard{c.card, c.verified, c.keymaster, c.source});
        int64_t now = core.keyring() ? core.keyring()->now() : static_cast<int64_t>(std::time(nullptr));
        bool ok = station::backup(*me, held, now, req["passphrase"], out, &err);
        crypto::wipe(req["passphrase"]);
        if (!ok) return error_reply(err);
        core.note("an encrypted backup of the station keys and " + std::to_string(held.size()) + " held card(s) was made");
        JsonWriter w;
        w.begin_object().field("ok", true).field("backup", out).field("cards", static_cast<int>(held.size()));
        if (!req["out"].empty()) {
            std::ofstream f(req["out"], std::ios::binary | std::ios::trunc);
            f << out;
            if (!f) return error_reply("the backup was made but can't be written to " + req["out"]);
            w.field("written", req["out"]);
        }
        w.end_object();
        return w.str();
    }
    if (cmd == "station_restore") {
        station::Identity id;
        std::vector<station::HeldCard> held;
        int64_t saved = 0;
        std::string btext = req["text"];
        if (!req["file"].empty()) {
            bool read = false;
            btext = read_whole(req["file"], &read);
            if (!read) {
                crypto::wipe(req["passphrase"]);
                return error_reply("can't read " + req["file"]);
            }
        }
        bool ok = station::restore(btext, req["passphrase"], id, &held, &saved, &err);
        crypto::wipe(req["passphrase"]);
        if (!ok) return error_reply(err);
        if (id.station != core.station()) {
            id.wipe();
            return error_reply("that backup is for " + id.station + ", not this station");
        }
        ok = core.replace_identity(id, &err);
        std::string fp = station::fingerprint(station::card_of(id));
        id.wipe();
        if (!ok) return error_reply(err);
        // The cards it held, trusted as they were when the backup was made.
        int restored = 0;
        std::vector<std::string> refused;
        for (auto& h : held) {
            station::Card c;
            std::string what, e;
            bool good = h.checked ? core.add_trusted_card(h.card, "backup (" + h.source + ")", h.keymaster, false, c, what, &e)
                                  : core.add_card(h.card, "backup (" + h.source + ")", false, c, what, &e);
            if (good) {
                ++restored;
            } else {
                refused.push_back(e);
            }
        }
        int64_t now = core.keyring() ? core.keyring()->now() : static_cast<int64_t>(std::time(nullptr));
        JsonWriter w;
        w.begin_object().field("ok", true).field("fingerprint", fp).field("cards", restored);
        if (saved > 0)
            w.field("saved", keys::time_text(saved)).field("age_days", static_cast<int>((now - saved) / 86400));
        w.begin_array("refused");
        for (auto& r : refused) w.field("", r);
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "card_import") {
        std::string text = req["text"], source = req["source"].empty() ? "pasted" : req["source"];
        if (!req["id"].empty()) {
            auto m = core.get(req["id"]);
            if (!m) return error_reply("no message with that id");
            text = m->body;
            source = "message " + m->id + " from " + m->src;
        }
        if (!req["file"].empty()) {
            bool read = false;
            text = read_whole(req["file"], &read);
            if (!read) return error_reply("can't read " + req["file"]);
            if (req["source"].empty()) source = "file " + req["file"];
        }
        station::Card c;
        std::string what;
        if (!core.add_card(text, source, req["replace"] == "Y", c, what, &err)) return error_reply(err);
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("station", c.station)
            .field("fingerprint", station::fingerprint(c))
            .field("result", what)
            .field("checked", core.card_verified(c.station))
            .field("next", core.card_verified(c.station)
                               ? std::string()
                               : "Read the fingerprint back with " + c.station + " by voice, then card_check it.")
            .end_object();
        return w.str();
    }
    if (cmd == "cards_list") {
        JsonWriter w;
        w.begin_object().field("ok", true);
        if (me) w.field("station", me->station).field("fingerprint", station::fingerprint(station::card_of(*me)));
        w.begin_array("cards");
        for (auto& c : core.cards())
            w.begin_object()
                .field("station", c.station)
                .field("fingerprint", c.fingerprint)
                .field("checked", c.verified)
                .field("keymaster", c.keymaster)
                .field("source", c.source)
                .field("added", static_cast<long long>(c.added))
                .end_object();
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "card_check") {
        // keymaster=Y is the member accepting that station as a keymaster.
        bool ok = req["keymaster"] == "Y" ? core.accept_keymaster(req["station"], req["fingerprint"], "by voice", &err)
                                          : core.verify_card(req["station"], req["fingerprint"], &err);
        if (!ok) return error_reply(err);
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("station", req["station"])
            .field("checked", true)
            .field("keymaster", core.card_keymaster(req["station"]));
        if (req["keymaster"] == "Y") reapply_pending(w, core, *me, req["station"]);
        w.end_object();
        return w.str();
    }
    if (cmd == "card_keymaster") {
        bool on = req["keymaster"] != "N";
        auto row = core.card_for(req["station"]);
        if (on && row && core.card_verified(req["station"])) {
            if (!core.accept_keymaster(req["station"], station::fingerprint(*row), "earlier", &err))
                return error_reply(err);
        } else if (!core.set_card_keymaster(req["station"], on, &err)) {
            return error_reply(err);
        }
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("station", req["station"])
            .field("keymaster", core.card_keymaster(req["station"]));
        if (on) reapply_pending(w, core, *me, req["station"]);
        w.end_object();
        return w.str();
    }
    if (cmd == "handout_import") return handout_import(core, *me, req);
    if (cmd == "bundle_make" || cmd == "bundle_load" || cmd == "bundle_send") return bundle_cmd(core, *me, cmd, req);
    if (cmd == "parts_list" || cmd == "parts_request" || cmd == "parts_resend" || cmd == "parts_queue" ||
        cmd == "parts_queue_send" || cmd == "parts_queue_drop")
        return *parts_cmd(core, *me, cmd, req);
    if (cmd == "keymaster_accept" || cmd == "keymaster_refuse" || cmd == "keymaster_list")
        return keymaster_cmd(core, *me, cmd, req);
    if (cmd == "rally_status") return rally_status(core, *me);
    if (cmd == "card_send") {
        std::string id = send_block(core, req["to"], station::format_card(*me), &err, false, req["service"]);
        if (id.empty()) return error_reply(err);
        JsonWriter w;
        w.begin_object().field("ok", true).field("id", id).end_object();
        return w.str();
    }
    // net_tape: the keymaster makes a net's tape, loads it here, and seals
    // one copy to each member whose card it holds; send=Y queues each copy
    // to its station over the air.
    // tape_seal: seals a tape the operator has (from pna-keymaster) to one station.
    std::string tape_text, net, tape_id, first_key, first_check;
    int64_t valid_from = 0, valid_until = 0;
    std::vector<std::string> members, alternates;
    // A net_tape that is refused leaves no tape, here or on a stick: a second
    // try would otherwise make another beside it.
    struct Unmade {
        Core& core;
        keys::Keyring* ring = nullptr;  // set while the new tape can still be refused
        std::string tape;
        std::vector<std::string> files;
        ~Unmade() {
            if (!ring) return;
            core.batch_drop();
            for (auto& f : files) std::remove(f.c_str());
            std::string e;
            const bool gone = ring->zeroize(tape, &e) > 0;
            try {
                core.note("key tape " + tape +
                          (gone ? " removed again: the call that made it was refused"
                                : " could NOT be removed after a refused call: zeroize it (" + e + ")"));
            } catch (...) {
            }
        }
    } unmade{core};
    if (cmd == "net_tape") {
        keys::Keyring* kr = core.keyring();
        if (!kr) return error_reply("this station has no keyring");
        net = req["net"];
        for (auto& c : net) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        int64_t now = kr->now();
        int64_t start = now - now % 86400;  // today, 0000Z
        if (!req["start"].empty()) {
            std::string st = req["start"];
            if (st.size() == 8) st += "0000";
            if (st.back() != 'Z') st += "Z";
            if (!keys::parse_time(st, start)) return error_reply("start must be YYYYMMDD or YYYYMMDDHHMM, UTC");
        }
        int days = 31, period = 24;
        try {
            if (!req["days"].empty()) days = std::stoi(req["days"]);
            if (!req["period_hours"].empty()) period = std::stoi(req["period_hours"]);
        } catch (...) {
            return error_reply("days and period_hours must be numbers");
        }
        keys::Tape t;
        auto slot = core.cipher();
        if (!slot->usable()) return error_reply(slot->why_unusable());
        if (!keys::make_tape(net, start, days, period, now, t, &err, slot->info().name, slot->info().key_bytes))
            return error_reply(err);
        tape_text = keys::format_tape(t);
        first_key = t.keys.front().indicator;
        first_check = first_key_check(core, t);
        valid_from = t.keys.front().from;
        valid_until = t.keys.back().until;
        for (auto& k : t.keys) crypto::wipe(k.secret);
        tape_id = t.tape;
        keys::ImportResult ir;
        if (!kr->import_tape(tape_text, keys::Route::MadeHere, ir, &err)) {
            crypto::wipe(tape_text);
            return error_reply("the new tape did not load here: " + err);
        }
        unmade.ring = kr;
        unmade.tape = tape_id;
        core.note("key tape " + tape_id + " for " + net + " made here: " + std::to_string(ir.added) + " key(s) loaded");
        std::vector<std::string> named = call_list(req["members"]);
        // Alternate keymasters get the tape too, and a handout with every
        // member's card so they can issue tapes if this station is lost.
        for (auto& a : call_list(req["keymasters"]))
            if (a != me->station) {
                alternates.push_back(a);
                if (std::find(named.begin(), named.end(), a) == named.end()) named.push_back(a);
            }
        // A name in the station book (a collective) stands for its stations.
        for (auto& n : named) {
            std::vector<std::string> t2 = core.ops() ? core.ops()->send_targets(n) : std::vector<std::string>{};
            if (t2.empty()) t2.push_back(n);
            for (auto& x : t2)
                if (x != me->station && std::find(members.begin(), members.end(), x) == members.end())
                    members.push_back(x);
        }
    } else {  // tape_seal
        tape_text = req["text"];
        keys::Tape t;
        if (!keys::parse_tape(tape_text, t, &err)) return error_reply("not a key tape: " + err);
        if (!t.keys.empty()) {
            first_key = t.keys.front().indicator;
            first_check = first_key_check(core, t);
            valid_from = t.keys.front().from;
            valid_until = t.keys.back().until;
        }
        for (auto& k : t.keys) crypto::wipe(k.secret);
        net = t.net;
        tape_id = t.tape;
        members.push_back(req["to"]);
    }
    JsonWriter w;
    w.begin_object().field("ok", true).field("net", net).field("tape", tape_id).begin_array("sealed");
    std::vector<std::string> no_card;
    std::map<std::string, std::string> sealed_for;
    for (auto& m : members) {
        auto c = card_for(m);
        if (!c) {
            no_card.push_back(m);
            continue;
        }
        std::string sealed;
        if (!station::seal_tape(tape_text, net, tape_id, *me, *c, sealed, &err)) {
            no_card.push_back(m + " (" + err + ")");
            continue;
        }
        sealed_for[m] = sealed;
        w.begin_object().field("station", m).field("checked", core.card_verified(m)).field("text", sealed);
        if (req["send"] == "Y") {
            // A long tape (a month or more) goes in numbered parts.
            std::string e;
            int n_parts = 0;
            auto ids = send_in_parts(core, m, "TAPE", parts::tag_of(sealed), sealed, &e, &n_parts, req["service"]);
            w.field("id", ids.empty() ? std::string() : ids.front()).field("parts", n_parts);
            w.begin_array("ids");
            for (auto& x : ids) w.field("", x);
            w.end_array();
            if (ids.empty()) w.field("error", e);
        }
        w.end_object();
    }
    if (cmd == "tape_seal" && !sealed_for.empty() && core.keyring()) {
        // Sealed with X25519 from here: any of its keys held here compliant are not now (keys.h).
        keys::Tape st;
        std::string e;
        if (keys::parse_tape(tape_text, st, &e) && core.keyring()->mark_exposed(st, &e) > 0)
            core.note("key tape " + tape_id + " sealed here: its keys held here are now not CNSA 2.0 compliant");
        for (auto& k : st.keys) crypto::wipe(k.secret);
    }
    crypto::wipe(tape_text);
    w.end_array().begin_array("no_card");
    for (auto& n : no_card) w.field("", n);
    w.end_array();
    const std::string handout_dir = req["out"];
    if (req["handouts"] == "Y" || !handout_dir.empty()) {
        // One handout per member: no secret in it, only cards, fingerprints,
        // the tape sealed to that member and the steps.
        station::Handout base;
        base.net = net;
        base.by = me->station;
        base.issued = core.keyring() ? core.keyring()->now() : static_cast<int64_t>(std::time(nullptr));
        base.tape = tape_id;
        base.valid_from = valid_from;
        base.valid_until = valid_until;
        base.first_key = first_key;
        base.first_check = first_check;
        {
            auto slot = core.cipher();
            if (slot->usable() && !slot->is_builtin()) {
                base.cipher = slot->info().name;
                base.cipher_hash = slot->info().set_hash;
            }
        }
        station::Card mine = station::card_of(*me);
        base.keymasters.push_back({me->station, station::fingerprint(mine)});
        base.cards.push_back(station::format_card(*me));
        std::vector<std::string> member_cards;
        for (auto& a : alternates) {
            auto row = core.cards();
            for (auto& r : row)
                if (r.station == a) {
                    base.keymasters.push_back({a, r.fingerprint});
                    base.cards.push_back(r.card);
                    if (r.verified) core.set_card_keymaster(a, true, nullptr);
                }
        }
        for (auto& m : members)
            for (auto& r : core.cards())
                if (r.station == m) {
                    base.members.push_back({m, r.fingerprint});
                    member_cards.push_back(r.card);
                }
        w.begin_array("handouts");
        for (auto& m : members) {
            station::Handout h = base;
            h.for_station = m;
            auto it = sealed_for.find(m);
            if (it != sealed_for.end()) h.sealed = it->second;
            bool alt = std::find(alternates.begin(), alternates.end(), m) != alternates.end();
            if (alt)
                for (auto& c : member_cards)
                    if (std::find(h.cards.begin(), h.cards.end(), c) == h.cards.end()) h.cards.push_back(c);
            std::string text = station::format_handout(h, *me);
            w.begin_object()
                .field("station", m)
                .field("has_tape", !h.sealed.empty())
                .field("alternate", alt)
                .field("text", text);
            if (!handout_dir.empty()) {
                // On a stick: one file per member, HANDOUT-STA-B.TXT.
                std::string path = handout_dir + "/HANDOUT-" + m + ".TXT";
                std::ofstream f(path, std::ios::binary | std::ios::trunc);
                f << text;
                if (f) unmade.files.push_back(path);
                w.field("file", f ? path : std::string());
                if (!f) w.field("problem", "can't write " + path);
            }
            w.end_object();
        }
        w.end_array();
    }
    w.end_object();
    if (cmd == "net_tape" && !members.empty())
        core.note("key tape " + tape_id + " sealed to " + std::to_string(members.size() - no_card.size()) + " station(s)");
    core.batch_commit();  // the last thing that can refuse the call
    unmade.ring = nullptr;
    return w.str();
}


// ---- Training (src/training.h, docs/guide.md) ----
//
// One practice station per real station while training is on. The real
// station keeps receiving underneath; the API answers from the practice one.

std::mutex g_training_mu;
std::map<const Core*, std::shared_ptr<Training>> g_training;

// One turn on, off or reload at a time, whichever connection asks.
std::mutex g_training_toggle_mu;

std::shared_ptr<Training> training_for(const Core& core) {
    std::lock_guard<std::mutex> g(g_training_mu);
    auto it = g_training.find(&core);
    return it == g_training.end() ? nullptr : it->second;
}

// Takes a practice station out of use. A call another connection is still
// running on it holds its own reference, so the station is stopped only once
// that call has finished: tearing it down under a running call crashed the
// core (phoenix_nest_mars#3). Called with g_training_toggle_mu held and the
// station already out of g_training, so no new call can reach it. False, with
// the station put back as it was, if a call is still on it after `wait_ms`.
bool retire_training(const Core& core, std::shared_ptr<Training>& t, int wait_ms, std::string* err) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    while (t.use_count() > 1) {
        if (std::chrono::steady_clock::now() >= end) {
            std::lock_guard<std::mutex> g(g_training_mu);
            g_training[&core] = t;
            *err = "a call on another connection is still running in training: try again";
            return false;
        }
        if (ApiServer::training_hook) ApiServer::training_hook("wait");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    t.reset();  // the last reference: ~Training stops the practice stations
    return true;
}

std::string training_dir(const Core& core) {
    std::string db = core.db_path();
    if (db.size() > 3 && db.compare(db.size() - 3, 3, ".db") == 0) db.resize(db.size() - 3);
    return db + ".training";
}

// The request as the practice station takes it: without the fields that only a
// station controller can act on, which the screens send with a message. The
// practice has no radio, so they choose nothing there, and its core, like any
// station without a controller, would refuse them.
std::string practice_line(std::map<std::string, std::string> req, const std::string& line) {
    if (!(req.erase("payload_mode") + req.erase("transport"))) return line;
    JsonWriter w;
    w.begin_object();
    for (auto& kv : req) w.field(kv.first, kv.second);
    w.end_object();
    return w.str();
}

// Marks a reply as from the practice station.
std::string mark_training(const std::string& reply) {
    if (reply.size() < 2 || reply[0] != '{') return reply;
    return reply == "{}" ? std::string("{\"training\":true}") : "{\"training\":true," + reply.substr(1);
}

// What training doesn't do: write files out of the box, read files in (its
// material is built in), or change the real station's backup or cipher.
std::string training_refuses(const std::string& cmd, std::map<std::string, std::string>& req) {
    static const std::set<std::string> never = {"station_backup", "station_restore", "cipher_install", "cipher_remove",
                                                "settings_set", "settings_reset",
                                                // gale-key keys the real station's radio, never practice traffic
                                                "key_prepare", "standing_prepare", "key_confirm", "key_cancel",
                                                "standing_off", "key_status"};
    if (never.count(cmd)) return cmd + " isn't done in training: turn training off first";
    if (!req["out"].empty()) return "training doesn't write files: turn training off first";
    if (!req["file"].empty()) return "training doesn't read files in: its traffic is built in";
    return "";
}

void write_training(JsonWriter& w, Core& core, const std::shared_ptr<Training>& t) {
    w.field("on", t != nullptr)
        .field("since", static_cast<long long>(t ? t->since() : 0))
        .field("samples", t ? t->samples_played() : 0)
        .field("samples_old", t && t->samples_old())
        .field("practice_station", std::string(Training::kNcs));
    // The real station's traffic, so the operator knows what waits outside.
    CoreStatus s = core.status();
    w.begin_object("real")
        .field("received", s.counts.received)
        .field("queued", s.counts.queued)
        .field("written", s.counts.written)
        .field("unacked", s.counts.unacked)
        .field("unacked_not_receipted", s.counts.unacked_not_receipted)
        .field("emcon", s.emcon)
        .end_object();
}

// ---- The ten steps (docs/api.md, "The ten steps"; guide.h, walk) ----
//
// The facts of the real station as they are now, each from the call that
// already gives it. Nothing is stored here and nothing is sent, keyed or
// granted: the controller is asked for what it reports, no more.

using guide::walk::Fact;

// The most walks at once, of the 8 requests that the line port takes at once.
constexpr int kWalksAtOnce = 3;

// What the person confirmed last: the newest note "SETUP <what>: <text>" of the
// station log. Notes are in the order of their log ids; the time of a note is
// compared with nothing but the clock.
struct Confirmed {
    bool there = false;
    int64_t id = 0, at = 0, seen = -1;
    std::string text;
};
std::string walk_note(const std::string& what, const std::string& text) { return "SETUP " + what + ": " + text; }
Confirmed confirmed(Ops* ops, const std::string& what) {
    const std::string head = walk_note(what, "");
    const auto e = ops ? ops->log_last(head) : std::nullopt;
    return e ? Confirmed{true, e->id, e->at, e->seen, e->text.substr(head.size())} : Confirmed{};
}

// A name as an address: its first word, upper case, without the chat's -CM.
std::string walk_address(const std::string& name) {
    std::string a;
    for (char c : name.substr(0, name.find(' '))) a += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (a.size() > 3 && a.compare(a.size() - 3, 3, "-CM") == 0) a.resize(a.size() - 3);
    return a;
}
bool walk_own(Core& core, const BookEntry& e) {
    for (const std::string& n : {e.call, e.ale, e.call.empty() ? e.name : std::string()})
        if (!n.empty() && core.is_own_address(walk_address(n))) return true;
    return false;
}

// Whether a message is one that the operator wrote to another station: no
// receipt, nothing that the station sends for itself, and not to itself.
bool walk_counts(Core& core, const SentMessage& s) {
    Message m;
    m.body = s.body;
    acp201::Chat chat;
    if (!operator_message(m) || (acp201::parse(s.body, chat, nullptr) &&
                                 (chat.kind == acp201::Kind::Receipt || chat.kind == acp201::Kind::Qsl)))
        return false;
    const std::string to = walk_address(s.dst);
    if (core.is_own_address(to)) return false;
    const auto e = core.ops()->book_find(to);
    return !e || !walk_own(core, *e);
}

// A call's own reply, read back. Null when it is not ok; *why then says why.
JsonValue walk_read(const std::optional<std::string>& reply, std::string* why) {
    JsonValue v;
    if (!reply || !parse_json(*reply, v)) return JsonValue();
    const JsonValue* ok = v.get("ok");
    if (ok && ok->b) return v;
    if (const JsonValue* e = v.get("error"); why && e) *why = e->s;
    return JsonValue();
}
std::string walk_str(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::String ? x->s : std::string();
}
bool walk_yes(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::Bool && x->b;
}

// A name the controller or a card gives, as one part of a list: plain text.
std::string walk_part(const std::string& s) {
    std::string out;
    for (unsigned char c : s) out += c < 0x20 || c > 0x7e || c == ';' ? ' ' : static_cast<char>(c);
    return out.substr(0, 60);
}

// A list of parts as one line, and the parts of `a` that `b` does not have.
std::string walk_join(const std::vector<std::string>& parts) {
    std::string s;
    for (auto& p : parts) s += (s.empty() ? "" : "; ") + p;
    return s;
}
std::string walk_missing(const std::string& a, const std::string& b) {
    std::string out;
    for (size_t i = 0; i < a.size();) {
        size_t j = a.find("; ", i);
        if (j == std::string::npos) j = a.size();
        const std::string part = a.substr(i, j - i);
        if (("; " + b + "; ").find("; " + part + "; ") == std::string::npos) out += (out.empty() ? "" : "; ") + part;
        i = j + 2;
    }
    return out;
}

guide::walk::Facts walk_facts(Core& core, bool training) {
    guide::walk::Facts w;
    w.training = training;
    w.emcon = core.emcon();
    auto& f = w.facts;
    const Fact yes{"yes", ""}, na{"not_applicable", ""};
    auto fact = [&](const char* state, const std::string& why) { return Fact{state, why}; };
    std::map<std::string, std::string> req;
    Ops* ops = core.ops();
    const std::vector<std::string> on = core.services_on();
    auto is_on = [&](const std::string& s) { return std::find(on.begin(), on.end(), s) != on.end(); };
    f["own_node"] = fact("unknown", "This screen cannot read the node address of this station.");
    f["peer_node"] = fact("unknown", "This screen cannot read the node address of the other station.");
    f["data_transmitter"] = fact("unknown", "This screen cannot see if the data transmitter runs.");

    // Steps 1 to 3: only an installed station has a station controller set up.
    GaleKey* gk = core.gale_key();
    f["installed"] = gk ? fact("yes", "The installed station answers.")
                        : fact("unknown", "The setup checks this step. This station cannot check it.");

    // Step 5: what the controller reports now.
    const char* silent = "The radio control does not answer.";
    ControllerStatus cs;
    if (gk) {
        gk->refresh_radio();
        cs = gk->controller_status();
    }
    const bool answers = gk && cs.answered && cs.last_ok;
    f["controller"] = answers ? yes : fact("no", gk ? silent : "No radio control is set up on this station.");
    std::vector<std::string> parts;
    if (answers) {
        w.path = "receive_only";
        for (auto& r : cs.radios) {
            if (r.transmit) w.path = "transmit";
            parts.push_back("radio " + walk_part(r.radio) + (r.transmit ? " transmit" : " receive"));
        }
        // A row with a driver and its control port says why the port is not
        // open, or nothing when it is. No other row tells if the radio answers.
        bool usable = false, told = false;
        std::string silent_radios;
        for (auto& r : cs.radios) {
            const bool port = r.driver_key && !r.no_cat;
            if (port && !r.why.empty()) {
                silent_radios += (silent_radios.empty() ? "" : " ") + ("The radio " + walk_part(r.radio)) +
                                 " does not answer. The radio control says: " + walk_part(r.why) + ".";
            } else if (r.transmit || w.path == "receive_only") {
                usable = true;
                told = told || port;
            }
        }
        if (usable && !told)
            silent_radios = "The radio control has this radio in its list. It cannot tell if the radio answers." +
                            (silent_radios.empty() ? "" : " " + silent_radios);
        f["radio_found"] = fact(usable ? "yes" : "no", silent_radios);
    } else if (gk) {
        // The controller is silent: what its radio table says of the path.
        if (const sv::RadioTable t = sv::radio_table(); t.read) {
            w.path = "receive_only";
            for (auto& r : t.radios)
                if (r.transmit) w.path = "transmit";
        }
        f["radio_found"] = fact("unknown", silent);
    }
    const bool sends = w.path != "receive_only";
    const bool nothing = answers && cs.radios.empty();  // no radio and no receiver: the person can confirm that
    if (nothing) parts.push_back("no radio and no receiver");
    JsonValue steps, audio;
    std::string steps_why = silent, audio_why = silent;
    if (answers) {
        req.clear();
        if (sends) {
            const JsonValue r = walk_read(handle_steps(core, "steps", req), &steps_why);
            if (const JsonValue* s = r.get("steps")) steps = *s;
        }
        audio = walk_read(handle_audio(core, "audio_status", req), &audio_why);
    }
    const JsonValue* cards = audio.get("radios");
    f["sound_card"] = fact("unknown", audio_why);
    if (cards) {
        bool any = false;
        std::string bad;
        for (auto& r : cards->arr) {
            if (!walk_yes(r, "ok") && bad.empty()) bad = walk_str(r, "radio");
            if (const std::string card = walk_str(r, "card"); !card.empty()) {
                any = true;
                parts.push_back("sound card " + walk_part(card) + " for " + walk_part(walk_str(r, "radio")));
            }
        }
        f["sound_card"] = !bad.empty() ? fact("no", "The sound card of the radio " + walk_part(bad) + " is not ready.")
                          : any        ? yes
                          : sends      ? fact("no", "No sound card was found.")
                                       : na;
    }
    if (nothing) f["sound_card"] = na;
    // A step of the keying service: its row, yes, no or changed (made before, and not good now).
    auto step_fact = [&](const char* name) -> Fact {
        const JsonValue* r = steps.get(name);
        if (!r || !r->is_object()) return fact("unknown", steps_why);
        if (const JsonValue* a = r->get("applies"); a && a->type == JsonValue::Type::Bool && !a->b) return na;
        if (walk_yes(*r, "ok")) return yes;
        std::string why = walk_str(*r, "why");
        if (why.empty()) why = "This transmit step is not made.";
        const bool made = !walk_str(*r, "written").empty() || !walk_str(*r, "at").empty();
        return fact(made ? "changed" : "no", why);
    };
    const std::string line = settings::value("ptt-line");
    f["ptt_line"] = step_fact("ptt_line").state == "not_applicable" ? na
                    : line.empty() ? fact("no", "No PTT line is selected. Select RTS or DTR in SETTINGS.")
                                   : yes;
    if (sends && !line.empty()) parts.push_back("PTT line " + line);
    std::sort(parts.begin(), parts.end());

    // What the person confirmed, against the same thing now.
    const std::string devices = walk_join(parts);
    const Confirmed dev = confirmed(ops, "devices");
    const bool can_see = nothing || (answers && cards && !cs.radios.empty());
    bool devices_ok = false;
    if (!can_see) {
        f["devices_confirmed"] = fact("unknown", cards || !answers ? silent : audio_why);
    } else {
        w.confirm.emplace_back("devices_confirmed", walk_note("devices", devices));
        devices_ok = dev.there && dev.text == devices;
        const std::string gone = walk_missing(dev.text, devices), fresh = walk_missing(devices, dev.text);
        f["devices_confirmed"] = devices_ok   ? yes
                                 : !dev.there ? fact("no", "Examine the devices and confirm them.")
                                              : fact("changed", "The devices changed." + (gone.empty() ? "" : " Gone: " + gone + ".") +
                                                                    (fresh.empty() ? "" : " New: " + fresh + "."));
    }
    if (nothing) {
        const std::string none = "No radio and no receiver is set up.";
        f["radio_found"] = devices_ok ? fact("not_applicable", none)
                                      : fact("no", none + " Connect one, or confirm that this station has none.");
    }

    // Step 4: the call, and one service that this station can use: its address
    // and its keys. What another service needs is a remark. A station that only
    // receives needs no address.
    f["call_set"] = core.station().empty() ? fact("no", "This station has no call yet.") : yes;
    f["service_on"] = on.empty() ? fact("no", "No service is on. Turn a service on in SETTINGS.") : yes;
    std::set<std::string> no_address;
    req.clear();
    if (const JsonValue ids = walk_read(sv::handle(core, "identity_get", req), nullptr); const JsonValue* rows = ids.get("identities"))
        for (auto& r : rows->arr) {
            const JsonValue* a = r.get("addresses");
            if (!a || a->arr.empty() || walk_yes(r, "listen_only")) no_address.insert(walk_str(r, "service"));
        }
    std::string keys_why;  // what the services with keys of their own still need
    bool keys_read = false;
    auto service_keys = [&](const std::string& s) {
        const Service* sv = core.services() ? core.services()->find(s) : nullptr;
        if (!sv || !sv->encryption || cipher::published_for(sv)) return na;
        if (!keys_read) {
            bool keymaster = false, keys = false;
            req = {{"cmd", "guide_start"}};
            if (const JsonValue start = walk_read(handle_guide(core, "guide_start", req), nullptr); const JsonValue* x = start.get("steps"))
                for (auto& r : x->arr) {
                    if (walk_str(r, "id") == "KEYMASTER") keymaster = walk_yes(r, "done");
                    if (walk_str(r, "id") == "KEYS") keys = walk_yes(r, "done");
                }
            keys_why = !keymaster ? "This service needs a keymaster. Open KEYMASTER."
                       : !keys    ? "This service needs a key tape. Open KEY OPEN."
                                  : "";
            keys_read = true;
        }
        return keys_why.empty() ? yes : fact("no", keys_why);
    };
    auto service_address = [&](const std::string& s) {
        return no_address.count(s) ? fact("no", "This station has no address in the service " + shown_service(s) + ".") : yes;
    };
    // The service to show: the first that is ready, else the first with an address.
    std::string service;
    int best = -1;
    for (auto& s : on) {
        const bool address = w.path == "receive_only" || !no_address.count(s);
        const int good = address ? service_keys(s).state == "no" ? 1 : 2 : 0;
        if (good <= best) continue;
        best = good;
        service = s;
    }
    f["own_address"] = on.empty() ? fact("no", "Turn a service on first.") : service_address(service);
    f["service_keys"] = on.empty() ? na : service_keys(service);
    std::string others;
    for (auto& s : on) {
        if (s == service) continue;
        const Fact a = w.path == "receive_only" ? yes : service_address(s), k = service_keys(s);
        if (a.state == "no") others += (others.empty() ? "" : " ") + a.why;
        else if (k.state == "no") others += (others.empty() ? "" : " ") + shown_service(s) + ": " + k.why;
    }
    f["other_services"] = on.size() < 2 ? na : others.empty() ? yes : fact("no", others);

    // Step 6: the screen's channels against the controller's, and the clock.
    req.clear();
    std::string why = silent;
    const JsonValue channels = walk_read(handle_channels(core, answers ? gk : nullptr, "channels_list", req), &why);
    std::vector<std::string> names;
    std::string left_out;
    bool agree = true;
    if (const JsonValue* c = channels.get("channels"))
        for (auto& r : c->arr) {
            if (!is_on(walk_str(r, "service"))) continue;
            const bool held = walk_yes(r, "held");
            // A row that no reload can load is left out, as the reload leaves it out.
            if (const JsonValue* x = r.get("loadable"); !held && x && !x->b) {
                left_out += (left_out.empty() ? "" : ", ") + walk_part(walk_str(r, "name"));
                continue;
            }
            agree = agree && held && walk_yes(r, "in_record");
            if (!held) continue;
            std::string s;
            for (const char* k : {"service", "name", "label", "use", "mode"}) s += walk_str(r, k) + "|";
            for (const char* k : {"ant_rx", "ant_tx"})
                if (const JsonValue* x = r.get(k)) s += json_text(*x) + "|";
            names.push_back(s);
        }
    const JsonValue* record = channels.get("record");
    const bool has_record = record && walk_str(*record, "state") == "table of record";
    f["channels_present"] = names.empty() ? fact("no", "This station has no channel in its service.") : yes;
    f["channels_agree"] = !has_record ? fact("unknown", "The radio control did not give its channels.")
                          : agree     ? yes
                                      : fact("no", "The screen and the radio control do not have the same channels.");
    if (has_record && !left_out.empty()) {
        std::string& say = f["channels_agree"].why;
        say += (say.empty() ? "" : " ") + ("The screen cannot load these channels of the radio control: " + left_out + ".");
    }
    std::sort(names.begin(), names.end());
    // Without the controller the list has no modes or ports: no comparison.
    if (!has_record) {
        f["channels_confirmed"] = fact("unknown", "The radio control did not give its channels.");
    } else {
        const std::string list = "channels confirmed (" + std::to_string(names.size()) + " channels, check value " +
                                 sv::digest_hex(walk_join(names)).substr(0, 16) + ")";
        const Confirmed c = confirmed(ops, "channels");
        if (!names.empty() && agree) w.confirm.emplace_back("channels_confirmed", walk_note("channels", list));
        f["channels_confirmed"] = c.there && c.text == list ? yes
                                  : c.there ? fact("changed", "The channel list changed. Examine it again.")
                                            : fact("no", "Examine the channels and confirm them.");
    }
    const Confirmed clock = confirmed(ops, "clock");
    const std::string right = "the time is correct";
    w.confirm.emplace_back("clock_confirmed", walk_note("clock", right));
    f["clock_confirmed"] = !clock.there || clock.text != right ? fact("no", "Examine the time and confirm it.")
                           : core.log_now() < clock.at ? fact("changed", "The clock went back. Examine the time again.")
                                                       : yes;

    // Step 7: the practice, and what was heard with the devices of now.
    std::error_code ec;
    const bool store = std::filesystem::exists(training_dir(core), ec);
    if (store) w.confirm.emplace_back("practice_done", walk_note("practice", "complete"));
    f["practice_done"] = confirmed(ops, "practice").text != "complete"
                             ? fact("no", training ? "Do the exercise. Then leave TRAINING." : "Do the exercise in TRAINING.")
                         : !store ? fact("changed", "The practice messages are not here now. Do the exercise again.")
                                  : yes;
    // An old result does not count: only what came after the devices were
    // confirmed. Of the messages, the first one that the other station
    // confirmed; else the newest.
    const bool heard = devices_ok && ops->heard_after(dev.seen);
    const std::optional<SentMessage> shown =
        devices_ok ? ops->sent_after(dev.seen, [&core](const SentMessage& m) { return walk_counts(core, m); }) : std::nullopt;
    const bool arrived = shown && shown->confirmed;
    const Confirmed rx = confirmed(ops, "receive");
    const std::string level = "receive level correct";
    if (!devices_ok) {
        f["receive_check"] = fact("no", "Confirm the devices first.");
    } else if (nothing) {
        f["receive_check"] = fact("no", "This station has no receiver. Connect one and examine the devices again.");
    } else {
        w.confirm.emplace_back("receive_check", walk_note("receive", level));
        f["receive_check"] = heard || (rx.text == level && rx.id > dev.id) ? yes
                             : rx.text == level ? fact("changed", "The devices changed after the receive check. Do it again.")
                                        : fact("no", "No message was heard yet. Examine the receive level.");
    }

    // Step 8: the keying service's own steps. A bench key that led to the PTT
    // step is proved by it: the service asks for no second one.
    const char* quiet = "The keying service does not answer.";
    f["keying_service"] = !answers ? fact("unknown", silent)
                          : !core.gale_key_fitted(nullptr)    ? na
                          : cs.keyer == "answering"           ? yes
                          : cs.keyer == "not answering"       ? fact("no", quiet)
                                                              : fact("unknown", "The radio control does not say if the keying service runs.");
    f["dummy_load"] = step_fact("dummy_load");
    f["ptt_confirmed"] = step_fact("ptt_line");
    f["bench_key"] = f["ptt_confirmed"].state == "yes" ? yes : step_fact("bench");
    f["first_on_air"] = step_fact("first_on_air");

    // Steps 9 and 10: the other station, and the one message.
    bool peer = false;
    if (ops)
        for (auto& e : ops->book_list())
            peer = peer || (e.kind == "station" && !e.ale.empty() && is_on(e.world) && !walk_own(core, e));
    f["peer"] = peer ? yes : fact("no", "The book has no other station with an ALE address.");
    f["test_message"] = fact("no", "Examine the test message on the screen.");
    f["delivered"] = fact("no", "No message was sent yet.");
    if (shown) {
        // Not confirmed in time, failed or cancelled: that message is over.
        const bool late = shown->state == "unacked", cancelled = shown->state == "cancelled";
        const bool over = !arrived && (late || cancelled || shown->state == "failed" || shown->state == "expired");
        w.message_id = shown->id;
        w.message_state = shown->state;
        w.message_stage = arrived                  ? "confirmed"
                          : cancelled              ? "cancelled"
                          : late                   ? "timeout"
                          : over                   ? "failed"
                          : shown->state == "sent" ? "sent"
                                                   : "queued";
        const char* last = cancelled ? "The last message was cancelled."
                           : late    ? "The other station did not confirm the last message in time."
                                     : "The last message was not sent.";
        f["test_message"] = over ? fact("no", std::string(last) + " Make a new message.") : yes;
        f["delivered"] = arrived                      ? yes
                         : over                       ? fact("no", last)
                         : w.message_stage == "sent"  ? fact("no", "The message was sent. The other station did not confirm it yet.")
                                                      : fact("no", "The message waits. It is not sent yet.");
    }
    return w;
}

}  // namespace

ApiServer::ApiServer(Core& core, uint16_t port)
    : core_(core), server_([&core](const std::string& line) { return handle(core, line); }, port) {}

ApiServer::~ApiServer() { stop(); }

bool ApiServer::start() { return server_.start(); }

void (*ApiServer::training_hook)(const char* where) = nullptr;

void ApiServer::stop() { server_.stop(); }

std::string ApiServer::handle(Core& core, const std::string& line) {
    std::map<std::string, std::string> req;
    if (!parse_flat_object(line, req)) return with_store_mode(error_reply("request must be one flat JSON object"), "real");
    const std::string cmd = req["cmd"];
    // Turning training on or off is what changes the store, so it isn't held
    // to the store a front end expects.
    const bool toggle = cmd == "training" || cmd == "training_status";
    const char* mode = training_for(core) ? "training" : "real";
    auto it = req.find("expect_store");
    if (!toggle && it != req.end() && !it->second.empty()) {
        if (it->second != "real" && it->second != "training")
            return with_store_mode(error_reply("expect_store is real or training"), mode);
        if (it->second != mode) return store_mismatch_reply(it->second, mode);
    }
    // The stamp is for this check only: no call sees it. Handlers that take
    // every field they're sent (bbs_set's settings, a compose draft's fields)
    // would otherwise refuse it or warn about it (phoenix_nest_mars#3). Every
    // value reaches handle_call as a string either way (parse_flat_object),
    // so writing the rest back out changes nothing else.
    std::string call_line = line;
    if (it != req.end()) {
        req.erase(it);
        JsonWriter w;
        w.begin_object();
        for (auto& kv : req) w.field(kv.first, kv.second);
        w.end_object();
        call_line = w.str();
    }
    std::string reply;
    try {
        reply = handle_call(core, call_line);
    } catch (const std::exception& e) {
        // A store that stayed locked past its wait, or the like: this call
        // fails and says so; the connection and the core go on.
        reply = error_reply(std::string("not done: ") + e.what());
    }
    // Where it was answered: a call the practice station answered is marked
    // so (mark_training), even if training changed while it ran. The
    // toggle's own reply names the store now in force.
    if (toggle) mode = training_for(core) ? "training" : "real";
    else mode = reply.rfind("{\"training\":true", 0) == 0 ? "training" : "real";
    return with_store_mode(reply, mode);
}

// The calls that can queue more than one message: what one queues is stored
// when the call is done, all of it or none (Core::Batch).
std::string ApiServer::handle_call(Core& core, const std::string& line) {
    static const std::set<std::string> kQueueMany = {
        "bundle_send", "compose_send",     "net_callup",    "net_tape",    "parts_queue_send", "parts_resend",
        "retransmit",  "send",             "send_acp126",   "send_acp127", "send_file",        "tape_seal"};
    std::map<std::string, std::string> req;
    if (!parse_flat_object(line, req) || !kQueueMany.count(req["cmd"])) return answer(core, line);
    Core::Batch batch(core);
    std::string reply = answer(core, line);
    // An answer that says the call failed leaves nothing behind.
    JsonValue said;
    if (parse_json(reply, said))
        if (const JsonValue* ok = said.get("ok"); ok && !ok->b) core.batch_drop();
    core.batch_commit();
    return reply;
}

std::string ApiServer::answer(Core& core, const std::string& line) {
    std::map<std::string, std::string> req;
    if (!parse_flat_object(line, req)) return error_reply("request must be one flat JSON object");
    const std::string cmd = req["cmd"];

    // Services (docs/api.md): `world` is read as `service` for one release;
    // both, differing, is refused. A service with a table is accepted, any
    // other refused, on every call.
    if (req.count("world") || req.count("service")) {
        auto low = [](std::string v) {
            for (auto& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return v;
        };
        std::string svc, why;
        if (!request_service(low(req["service"]), low(req["world"]), svc, &why)) return error_reply(why);
        if (!svc.empty() && !(core.services() && core.services()->valid(svc)))
            return error_reply("refused: " + no_table(svc));
        req["service"] = svc;
        if (req.count("world")) req["world"] = svc;
    }

    // Ask 26: a call that changes a kind of record the host locked is
    // refused here, before any handler (form_submit's action included).
    {
        std::string kind, why = records::refusal(cmd, &kind);
        if (!why.empty()) {
            core.note("refused " + cmd + ": " + kind + " is locked in appliance.conf");
            JsonWriter w;
            w.begin_object().field("ok", false).field("error", why).field("refused", "locked").field("record", kind)
                .end_object();
            return w.str();
        }
    }

    // First start's question, asked of the running station (docs/api.md,
    // "First start"): the call is set, so no setup. The real box, training
    // or not. walk=Y adds the ten steps as they are now.
    if (cmd == "setup_status" && req.count("walk")) {
        if (req["walk"] != "Y") return error_reply("walk is Y, or left out");
        // Each walk can wait on the controller: never on every thread of a port.
        static std::atomic<int> walks{0};
        struct Turn {
            const int n = ++walks;
            ~Turn() { --walks; }
        } turn;
        if (turn.n > kWalksAtOnce)
            return error_reply("The ten steps are being read for other screens. Ask again in a few seconds.");
        std::string reply = *handle_station(core, cmd, req);
        reply.pop_back();  // the closing brace
        return reply + ",\"walk\":" + guide::walk::reply(walk_facts(core, training_for(core) != nullptr)) + "}";
    }
    if (cmd == "setup_status" || cmd == "setup_station") return *handle_station(core, cmd, req);

    // Training: turned on and off here, on the real station.
    if (cmd == "training" || cmd == "training_status") {
        auto t = training_for(core);
        if (cmd == "training") {
            std::string on = req["on"], reload = req["reload"];
            for (auto* x : {&on, &reload})
                for (auto& c : *x) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            if (!on.empty() && on != "Y" && on != "N") return error_reply("on is Y or N");
            std::string err;
            if (on == "N" || on == "Y" || reload == "Y") {
                std::lock_guard<std::mutex> toggle(g_training_toggle_mu);
                t = training_for(core);  // as it is now that this connection has the toggle
                // Off, or a reload: the practice station in use is retired first.
                if (t && (on == "N" || reload == "Y")) {
                    {
                        std::lock_guard<std::mutex> g(g_training_mu);
                        g_training.erase(&core);
                    }
                    if (!retire_training(core, t, 30000, &err)) return error_reply(err);
                }
                if (on != "N" && !t) {
                    t = std::make_shared<Training>(training_dir(core), core.station(), core.services_ptr());
                    bool good = reload == "Y" ? t->reload(&err) : t->start(&err);
                    if (!good) return error_reply(std::string("training didn't ") + (reload == "Y" ? "reload: " : "start: ") + err);
                    std::lock_guard<std::mutex> g(g_training_mu);
                    g_training[&core] = t;
                }
            }
        }
        JsonWriter w;
        w.begin_object().field("ok", true);
        write_training(w, core, t);
        w.end_object();
        return w.str();
    }
    if (auto t = training_for(core)) {
        if (training_hook) training_hook("call");
        // The guide speaks of training while it is on.
        if (cmd.rfind("guide_", 0) == 0 || cmd == "help_ask")
            if (auto r = handle_guide(core, cmd, req, true)) return mark_training(*r);
        // The station's steps key the real station's radio: refused, nothing sent.
        if (is_step_call(cmd)) return mark_training(error_reply(kStepsTraining));
        // The audio levels are the real station's card: a set is refused, nothing sent.
        if (cmd == "audio_set") return mark_training(error_reply(kAudioTraining));
        // An ALE call keys the real station's radio: refused, nothing sent.
        if (is_ale_call(cmd)) return mark_training(error_reply(kAleTraining));
        // The round-trip test is the real station's: its status is read as
        // outside training, and its start is refused, nothing written.
        if (auto r = handle_roundtrip(core, cmd, req, true)) return mark_training(*r);
        std::string why = training_refuses(cmd, req);
        if (!why.empty()) return mark_training(error_reply(why));
        // Ask 39: the amateur addresses are the whole box's, never the
        // practice station's: checked, never written.
        if (cmd == "identity_set") return mark_training(sv::identity_check(core, req));
        // The scanner is the real station's, and training has none of its
        // own: its status is read from the real station (read only; the
        // scanner's orders stay refused by the practice station).
        // The TX indicator tells of the real transmitter in training too (read only).
        if (cmd == "scanner_status" || cmd == "tx_state")
            if (auto r = sv::handle(core, cmd, req)) return mark_training(*r);
        // The channel table of record is the real station's (docs/api.md,
        // Training): read from its controller beside the practice plan, read
        // only; the reload is refused and nothing is sent to the controller.
        if (cmd == "channels_reload") return mark_training(error_reply(kChannelsReloadTraining));
        if (auto r = handle_channels(t->core(), core.gale_key(), cmd, req)) return mark_training(*r);
        // The practice station's own status and EMCON, but `emcon` tells of
        // the real station: gale-key reads it before each key.
        if (cmd == "status" || cmd == "emcon")
            if (auto r = handle_station(t->core(), cmd, req, &core)) return mark_training(*r);
        return mark_training(handle_call(t->core(), practice_line(req, line)));
    }

    if (auto r = handle_forms(core, cmd, req)) return *r;
    if (auto r = handle_guide(core, cmd, req)) return *r;
    if (auto r = settings::handle(cmd, req, static_cast<int64_t>(std::time(nullptr)))) return *r;
    if (auto r = handle_bbs(core, cmd, req)) return *r;
    if (auto r = handle_key(core, cmd, req)) return *r;
    if (auto r = handle_steps(core, cmd, req)) return *r;
    if (auto r = handle_audio(core, cmd, req)) return *r;
    if (auto r = handle_ale(core, cmd, req)) return *r;
    if (auto r = handle_roundtrip(core, cmd, req, false)) return *r;
    if (auto r = handle_inbox(core, cmd, req)) return *r;
    // The tuner (tuner.h): forwarded to greybeard-ale's ldg-tuner daemon. A
    // channel goes by its designator; its frequency is looked up here and
    // goes only to that local socket.
    {
        Ops* ops = core.ops();
        auto lookup = [ops](const std::string& name) -> std::optional<Channel> {
            return ops ? ops->channels().get(name) : std::nullopt;
        };
        if (auto r = handle_tuner(core.tuner(), cmd, req, lookup, core.emcon())) return *r;
    }
    // The radio side for gale-web (station_view.h): scanner status and orders,
    // the word feed, station health, captures and heard stations.
    if (auto r = sv::handle(core, cmd, req)) return *r;

    if (auto r = handle_station(core, cmd, req)) return *r;

    if (cmd == "send") {
        std::string prec = req.count("prec") ? req["prec"] : "R";
        if (prec.size() != 1) return error_reply("precedence must be Z, O, P or R");
        // A name in the station book goes to the stations it stands for: a
        // collective sends one copy to each.
        Resolved why_to;
        std::vector<std::string> to = core.ops() ? core.ops()->send_targets(req["to"], &why_to) : std::vector<std::string>{};
        if (to.empty()) to.push_back(req["to"]);
        // A member the book doesn't have goes as written: refused before any
        // copy is queued when no message can go to it.
        if (!why_to.unusable.empty()) {
            const auto& bad = why_to.unusable.front();
            return error_reply("refused: " + compose::member_problem(bad.second, bad.first) + " " +
                               compose::member_repair(bad.second, bad.first));
        }
        // payload_mode and transport, checked as compose_send checks them: the transport first.
        const std::string payload_mode = req["payload_mode"], transport = req["transport"];
        if (const auto why = core.transport_refusal(transport); !why.empty()) return error_reply(why);
        // The route function: one crossing refuses the whole send, before any copy is queued.
        const std::string channel = req.count("radio_channel") ? req["radio_channel"] : req["channel"];
        std::set<std::string> svcs;
        for (auto& t : to) {
            Route rt = core.route_for(req["service"], t, channel);
            if (!rt.ok) return error_reply(to.size() > 1 ? "refused for " + req["to"] + ": " + rt.refusal : rt.refusal);
            svcs.insert(rt.service);
        }
        if (svcs.size() > 1)
            return error_reply("refused for " + req["to"] + ": its stations are of two services (" + *svcs.begin() +
                               ", " + *std::next(svcs.begin()) + "): send each service its own message");
        // Then the mode, against the message's one service, before any copy is queued.
        if (const auto why = core.payload_mode_refusal(*svcs.begin(), payload_mode); !why.empty()) return error_reply(why);
        // A raw send is checked by the format its text reads as.
        const std::string format = received::format_of(
            req["body"],
            core.services() && !req["service"].empty() ? core.services()->find(req["service"]) : nullptr);
        std::string err;
        std::vector<std::string> ids;
        for (auto& t : to) {
            SendOpts o = SendOpts::in(req["service"], channel, format);
            o.payload_mode = payload_mode;
            o.transport = transport;
            std::string id = core.submit(t, prec[0], req["body"], &err, o);
            if (id.empty()) return error_reply(err);
            ids.push_back(id);
        }
        JsonWriter w;
        w.begin_object().field("ok", true).field("id", ids[0]).begin_array("ids");
        for (auto& i : ids) w.field("", i);
        w.end_array().end_object();
        return w.str();
    }

    if (cmd == "list") {
        int limit = 50;
        try {
            if (req.count("limit")) limit = std::stoi(req["limit"]);
        } catch (...) {
            return error_reply("limit must be a number");
        }
        if (limit < 1 || limit > 1000) limit = 50;
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("messages");
        for (const Message& m : core.list(limit)) write_message(w, core, m);
        w.end_array().end_object();
        return w.str();
    }

    if (cmd == "send_voice") {
        const auto& service = req["service"];
        const auto& profile = req["profile"];
        const auto* services = core.services();
        const auto* table = services ? services->find(service) : nullptr;
        if (!table || std::find(table->voice_modes.begin(), table->voice_modes.end(), profile) == table->voice_modes.end())
            return error_reply("voice profile is not offered by the message's service");
        bool valid_base64 = false;
        const auto clip = filemsg::base64_decode_or_empty(req["clip_b64"], &valid_base64);
        const int limit = voice_clip_limit(core, service);
        if (valid_base64 && limit > 0 && clip.size() > static_cast<std::size_t>(limit))
            return error_reply("voice clip exceeds this service's limit of " + std::to_string(limit) + " bytes");
        const bool codec2 = profile == "codec2-700c";
        const auto rate = codec2 ? std::string{} : melpe_clip_rate(clip);
        if (!valid_base64 || (codec2 ? !codec2_700c_clip(clip) : rate.empty() || profile != "melpe-" + rate))
            return error_reply("a complete clip matching the selected voice profile is required");
        SendOpts opts = SendOpts::in(service);
        opts.payload_mode = codec2 ? "1200S" : rate + "V";
        opts.transport = "non-arq";
        opts.link = "plain";
        std::string err;
        const auto id = core.submit(req["to"], 'R', clip, &err, opts);
        if (id.empty()) return error_reply(err);
        JsonWriter response;
        return response.begin_object().field("ok", true).field("id", id).end_object().str();
    }

    if (cmd == "get") {
        auto view = core.message_view(req["id"]);
        if (!view) return error_reply("no message with that id");
        JsonWriter w;
        w.begin_object().field("ok", true);
        w.begin_array("messages");
        write_message(w, core, view->message, false, &*view);
        w.end_array();
        // MSG-VIEW: in-box state, events, props, decoded text (api_inbox.h).
        const std::string rd = req["read"];
        write_inbox_extras(w, core, *view, rd == "Y" || rd == "y" || rd == "true" || rd == "1");
        w.end_object();
        return w.str();
    }

    if (cmd == "send_acp127") return send_acp127(core, req);
    // A file as base32 text inside an ACP 127 message (filemsg.h).
    if (cmd == "send_file") {
        bool ok = false;
        std::string data = filemsg::base64_decode_or_empty(req["file_b64"], &ok);
        if (!ok) return error_reply("file_b64 isn't base64");
        if (data.empty()) return error_reply("the file is empty");
        std::string err;
        std::string block = filemsg::encode(req["file_name"], data, &err);
        if (block.empty()) return error_reply(err);
        std::string lead = req["text"];
        req["text"] = lead.empty() ? block : lead + "\n" + block;
        return send_acp127(core, req);
    }
    if (cmd == "get_file") {
        auto m = core.get(req["id"]);
        if (!m) return error_reply("no message " + req["id"]);
        bool present = false;
        filemsg::File f;
        std::string err;
        // Under a published key the file is in the clear copy (Core::read_codress).
        auto readable = [&core](const Message& x) {
            const Service* sv = core.services() && !x.world.empty() ? core.services()->find(x.world) : nullptr;
            if (cipher::published_for(sv) && codress::is_codress(x.body, sv))
                if (auto c = core.clear(x.id)) return c->first;
            return x.body;
        };
        // A short file sent with no text has the marking before FILE SIZE on one
        // line (#47): such a message is read with the marking taken off.
        auto unmarked = [&] {
            received::Message alone;
            std::string why;
            return received::parse(readable(*m), alone, nullptr) && !alone.sections &&
                   filemsg::find(received::text_of(alone), &present, f, &why);
        };
        if (!filemsg::find(readable(*m), &present, f, &err) && !unmarked()) {
            // A file long enough to go in transmission sections (208.e): read
            // from all of them.
            received::Message one, whole;
            if (!received::parse(readable(*m), one, nullptr) || !one.sections) return error_reply(err);
            // Two long messages can share a heading and date-time group, so of
            // each section take the one whose serial is nearest its place.
            auto serial = [](const received::Message& x) { return std::atoi(x.serial.c_str()); };
            std::map<int, received::Message> nearest{{one.section, one}};
            for (auto& other : core.list(10000)) {
                received::Message o;
                if (!received::parse(readable(other), o, nullptr) || !received::same_message(one, o) ||
                    o.section == one.section)
                    continue;
                const int place = serial(one) + o.section - one.section;
                auto at = nearest.find(o.section);
                if (at == nearest.end()) nearest.emplace(o.section, o);
                else if (std::abs(serial(o) - place) < std::abs(serial(at->second) - place)) at->second = o;
            }
            std::vector<received::Message> parts;
            for (auto& kv : nearest) parts.push_back(kv.second);
            std::string why;
            if (!received::join(parts, whole, &why)) return error_reply(why);
            if (!filemsg::find(received::text_of(whole), &present, f, &err)) return error_reply(err);
        }
        JsonWriter w;
        w.begin_object().field("ok", true).field("name", f.name).field("size", static_cast<long long>(f.data.size()))
            .field("file_b64", filemsg::base64(f.data)).end_object();
        return w.str();
    }
    if (cmd == "orderwire") {
        std::string err;
        if (!core.orderwire(req["to"], req["text"], &err, req["service"])) return error_reply(err);
        JsonWriter w;
        w.begin_object().field("ok", true).end_object();
        return w.str();
    }
    if (cmd == "overdue") {
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("ids");
        for (auto& id : core.overdue()) w.field("", id);
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "parse_acp127") return parse_acp127(core, req);
    if (cmd == "send_acp126") return send_acp126(core, req);
    if (cmd == "parse_traffic") return parse_traffic(core, req);
    if (cmd == "send_chat") return send_chat(core, req);
    if (cmd == "compose_templates") return compose_templates(core);
    if (cmd == "services_list") {
        // docs/api.md, "Services": the tables' columns that carry no frequency,
        // and what the station makes of them now. The kiosk shows them and never edits them.
        const sv::Paths paths = sv::paths();
        const std::string local = paths.gale_dir;
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("services");
        auto strs = [&](const char* k, const std::vector<std::string>& v) {
            w.begin_array(k);
            for (auto& x : v) w.field("", x);
            w.end_array();
        };
        const Services* all = core.services();
        if (all)
            for (const Service* x : all->all()) {
                const bool on = core.service_on(x->name), lo = all->listen_only(*x, local);
                w.begin_object()
                    .field("service", x->name)
                    .field("display_name", x->display_name)
                    .field("worked", on)
                    .field("can_turn_on", x->worked)
                    .field("transmit", x->transmit)
                    .field("keys", on && x->transmit && !lo)
                    .field("listen_only", lo)
                    .field("listen_only_without_call", x->listen_only_without_call);
                const std::string idf = sv::service_own(paths, *x);
                w.field("identity", !idf.empty());
                if (idf.empty()) {
                    w.field("identity_found", false).begin_array("addresses").end_array().field_null("own_error");
                } else {
                    std::ifstream f(idf);
                    std::error_code ec;
                    const bool there = std::filesystem::exists(idf, ec);
                    // Whether it opened, taken before it is read: a stream read to
                    // its end is in its fail state, which is not an error.
                    const bool opened = static_cast<bool>(f);
                    w.field("identity_found", opened).begin_array("addresses");
                    std::string line;
                    while (f && std::getline(f, line)) {
                        size_t i = line.find_first_not_of(" \t\r");
                        if (i == std::string::npos || line[i] == '#') continue;
                        std::string call = line.substr(i);
                        call = call.substr(0, call.find_first_of(" \t\r"));
                        bool ok = !call.empty() && call.size() <= 15;
                        for (char c : call)
                            if (!std::isupper(static_cast<unsigned char>(c)) && !std::isdigit(static_cast<unsigned char>(c)) &&
                                c != '@')
                                ok = false;
                        if (ok) w.field("", call);
                    }
                    w.end_array();
                    if (there && !opened) w.field("own_error", "can't read the identity file");
                    else w.field_null("own_error");
                }
                w.field("station_id", x->station_id);
                if (x->station_id) {
                    char b[64];
                    w.begin_object("id");
                    std::snprintf(b, sizeof b, "%g", x->id_interval_s);
                    w.raw("interval_s", b);
                    std::snprintf(b, sizeof b, "%g", x->id_margin_s);
                    w.raw("margin_s", b);
                    w.field("form", x->id_form);
                    std::snprintf(b, sizeof b, "%g", x->id_wpm);
                    w.raw("wpm", b).end_object();
                } else {
                    w.field_null("id");
                }
                {
                    // Offer eligible formats in procedure order.
                    std::vector<std::string> fs;
                    for (auto& p : compose::procedures())
                        if (compose::service_has_procedure(*x, p.id) && compose::format_refusal(p.id, *x).empty())
                            fs.push_back(p.id);
                    strs("formats", fs);
                }
                w.field("encryption", x->encryption).field("acks", x->acks);
                published_fields(w, x);
                strs("automatic_modes", x->automatic_modes);
                strs("waveforms", x->waveforms);
                strs("payload_modes", x->payload_modes);
                strs("voice_modes", x->voice_modes);
                if (const int limit = voice_clip_limit(core, x->name); limit > 0)
                    w.field("voice_clip_max_bytes", limit);
                else
                    w.field_null("voice_clip_max_bytes");
                if (x->trim.empty()) w.field_null("trim");
                else w.field("trim", x->trim);
                if (x->park_channel.empty()) w.field_null("park_channel");
                else w.field("park_channel", x->park_channel);
                w.field("reference_old_s", x->reference_old_s).field("names_private", x->names_private).end_object();
            }
        w.end_array();
        strs("worked", core.services_on());
        w.end_object();
        return w.str();
    }
    if (cmd == "compose_form") return compose_form(core, req);
    if (cmd == "compose_check") return compose_check(core, req);
    if (cmd == "compose_send") return compose_send(core, req);
    if (cmd == "compose_advise") return compose_advise(core, req);

    // The operator's hand on the queue, EMCON and link formats (docs/api.md).
    if (cmd == "cancel" || cmd == "hold" || cmd == "release" || cmd == "requeue") {
        const std::string id = req["id"];
        if (id.empty()) return error_reply("give the message id");
        std::string err;
        bool done = cmd == "cancel"    ? core.cancel(id, &err)
                    : cmd == "hold"    ? core.hold(id, &err)
                    : cmd == "release" ? core.release(id, &err)
                                       : core.requeue(id, &err);
        if (!done) return error_reply(err);
        auto m = core.get(id);
        JsonWriter w;
        w.begin_object().field("ok", true).field("id", id).field("state", m ? m->state : "").end_object();
        return w.str();
    }
    if (cmd == "link_format") {
        std::string err;
        if (!req["station"].empty() && !req["format"].empty() &&
            !core.set_link_format(req["station"], req["format"], &err))
            return error_reply(err);
        JsonWriter w;
        w.begin_object().field("ok", true);
        if (!req["station"].empty()) w.field("station", req["station"]).field("format", core.link_format(req["station"]));
        w.begin_array("links");
        for (auto& [st, f] : core.link_formats()) w.begin_object().field("station", st).field("format", f).end_object();
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "queue") {
        bool bad = false;
        int limit = limit_of(req, 100, 1000, &bad);
        if (bad) return error_reply("limit must be a number");
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("messages");
        auto q = core.queue(limit);
        for (const Message& m : q) write_message(w, core, m, m.state == "queued" && core.waits_for_link(m.dst));
        // Then the bursts written to the outbox, waiting for their key.
        if (static_cast<int>(q.size()) < limit)
            for (const Message& m : core.written_out(limit - static_cast<int>(q.size()))) write_message(w, core, m);
        w.end_array().end_object();
        return w.str();
    }

    if (cmd == "log") {
        bool bad = false;
        int limit = limit_of(req, 100, 1000, &bad);
        long long after = 0;
        try {
            if (req.count("after")) after = std::stoll(req["after"]);
        } catch (...) {
            bad = true;
        }
        if (bad) return error_reply("after and limit must be numbers");
        auto ev = core.events(after, limit);
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("events");
        for (auto& e : ev)
            w.begin_object()
                .field("seq", static_cast<long long>(e.seq))
                .field("ts", static_cast<long long>(e.ts))
                .field("id", e.msg_id)
                .field("text", e.text)
                .end_object();
        w.end_array().field("last", static_cast<long long>(ev.empty() ? after : ev.back().seq)).end_object();
        return w.str();
    }

    // Codress keys (keys.h). Key bytes never leave the core.
    if (cmd == "cipher_status" || cmd == "cipher_install" || cmd == "cipher_remove") {
        // The cipher slot (docs/cipher-slot.md).
        std::string err;
        if (cmd == "cipher_install") {
            // A folder holding module.so (and lib/), or a packet folder with cipher/ in it.
            namespace fs = std::filesystem;
            std::string from = req["path"];
            std::error_code ec;
            if (from.empty()) return error_reply("give the folder that holds module.so");
            if (!fs::exists(fs::path(from) / "module.so", ec) && fs::exists(fs::path(from) / "cipher" / "module.so", ec))
                from = (fs::path(from) / "cipher").string();
            if (core.cipher_dir().empty()) return error_reply("this station has no place to keep a cipher module");
            auto slot = cipher::install(from, core.cipher_dir(), "", &err);
            if (!slot) return error_reply("not installed: " + err);
            core.set_cipher(slot);
            core.note("cipher module " + slot->info().name + " " + slot->info().version + " installed by the operator");
        } else if (cmd == "cipher_remove") {
            if (core.cipher_dir().empty() || !cipher::remove_installed(core.cipher_dir(), &err))
                return error_reply(err.empty() ? "no installed cipher module" : err);
            core.set_cipher(cipher::Slot::builtin());
            core.note("cipher module removed: the built-in pna-aes is in the slot");
        }
        auto slot = core.cipher();
        const auto& in = slot->info();
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("usable", slot->usable())
            .field("name", in.name)
            .field("version", in.version)
            .field("builtin", slot->is_builtin())
            .field("output", in.text ? "text" : "bytes")
            .field("key_bytes", static_cast<long long>(in.key_bytes))
            .field("source", in.source)
            .field("set_hash", in.set_hash);
        if (!slot->usable()) w.field("why", slot->why_unusable());
        w.end_object();
        return w.str();
    }
    if (cmd == "key_import" || cmd == "keys_list" || cmd == "key_zeroize" || cmd == "key_open") {
        keys::Keyring* kr = core.keyring();
        if (!kr) return error_reply("this station has no keyring");
        std::string err;
        if (cmd == "key_import") {
            keys::ImportResult r;
            bool ok = kr->import_tape(req["text"], keys::Route::Plain, r, &err);
            crypto::wipe(req["text"]);
            if (!ok) return error_reply("key tape not loaded: " + err);
            core.note("key tape " + r.tape + " for " + r.net + " loaded: " + std::to_string(r.added) + " key(s) added, " +
                      std::to_string(r.already) + " already held, " + std::to_string(r.expired) + " already ended");
            JsonWriter w;
            w.begin_object()
                .field("ok", true)
                .field("net", r.net)
                .field("tape", r.tape)
                .field("added", r.added)
                .field("already", r.already)
                .field("expired", r.expired)
                .field("compliance", keys::compliance_text(r.cnsa2))
                .field("cnsa2_compliant", r.cnsa2)
                .end_object();
            return w.str();
        }
        if (cmd == "key_open") {
            // A sealed key tape (station.h), from a stored message or pasted text.
            if (!core.identity()) return error_reply("this station has no keys of its own to open a sealed tape with");
            std::string text = req["text"];
            if (!req["id"].empty()) {
                auto m = core.get(req["id"]);
                if (!m) return error_reply("no message with that id");
                text = m->body;
                parts::Head ph;
                if (parts::head(text, ph) && ph.kind == "TAPE") {
                    // A long tape in parts: open it only when every part is here.
                    auto ps = part_set_of(core, *m);
                    if (!ps) return error_reply("sealed key tape not opened: that part's signature is bad or can't be checked here");
                    if (!ps->complete) return incomplete_reply(core, *ps, "sealed key tape");
                    text = ps->text();
                }
            }
            std::string tape;
            station::SealedHead h;
            if (station::sealed_head(text, h) && core.card_for(h.from) && !core.card_keymaster(h.from))
                return error_reply("sealed key tape not opened: " + h.from +
                                   " isn't named as a keymaster on this station. Load a handout that lists it, or "
                                   "check its fingerprint by voice and run card_check with keymaster=Y");
            if (!station::open_tape(text, *core.identity(), [&](const std::string& c) { return core.card_for(c); }, tape,
                                    h, &err))
                return error_reply("sealed key tape not opened: " + err);
            keys::ImportResult r;
            bool ok = kr->import_tape(tape, keys::Route::Sealed, r, &err);
            crypto::wipe(tape);
            if (!ok) return error_reply("the sealed tape opened but did not load: " + err);
            bool checked = core.card_verified(h.from);
            core.note("sealed key tape " + r.tape + " for " + r.net + " from " + h.from + " opened and loaded: " +
                      std::to_string(r.added) + " key(s) added");
            JsonWriter w;
            w.begin_object()
                .field("ok", true)
                .field("net", r.net)
                .field("tape", r.tape)
                .field("from", h.from)
                .field("from_checked", checked)
                .field("added", r.added)
                .field("already", r.already)
                .field("expired", r.expired)
                .field("compliance", keys::compliance_text(r.cnsa2))
                .field("cnsa2_compliant", r.cnsa2)
                .end_object();
            return w.str();
        }
        if (cmd == "key_zeroize") {
            if (core.services())
                for (const Service* sv : core.services()->all())
                    if (const cipher::Published* p = cipher::published_for(sv); p && req["which"] == p->indicator)
                        return error_reply(p->indicator + " is the published key of the " + shown_service(sv->name) +
                                           " service: it is part of the program and can't be zeroized");
            int n = kr->zeroize(req["which"], &err);
            if (n <= 0) return error_reply(err);
            core.note(std::to_string(n) + " key(s) of " + req["which"] + " zeroized by the operator");
            JsonWriter w;
            w.begin_object().field("ok", true).field("zeroized", n).end_object();
            return w.str();
        }
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("keys");
        for (auto& k : kr->list())
            w.begin_object()
                .field("indicator", k.indicator)
                .field("net", k.net)
                .field("tape", k.tape)
                .field("from", keys::time_text(k.from))
                .field("until", keys::time_text(k.until))
                .field("state", k.state)
                .field("check", k.check)
                .field("cipher", k.cipher)
                .field("usable", k.usable)
                .field("compliance", k.compliance())
                .field("cnsa2_compliant", k.cnsa2)
                .end_object();
        w.end_array();
        // The published keys (service_cipher.h), apart from the keyring's, of the
        // services the station works: no tape, zeroize or cipher module changes
        // one, and a station that does not work the service shows none.
        std::vector<std::pair<const Service*, const cipher::Published*>> published;
        if (core.services())
            for (const Service* sv : core.services()->all())
                if (const cipher::Published* p = cipher::published_for(sv); p && p->notice && core.service_on(sv->name))
                    published.push_back({sv, p});
        if (!published.empty()) {
            w.begin_array("published");
            for (auto& [sv, p] : published) {
                std::string check;
                p->slot->key_check(p->indicator, p->key, check, nullptr);
                w.begin_object()
                    .field("indicator", p->indicator)
                    .field("service", sv->name)
                    .field("net", p->net)
                    .field("check", check)
                    .field("cipher", p->slot->info().name);
                published_fields(w, sv);
                w.end_object();
            }
            w.end_array();
        }
        w.end_object();
        return w.str();
    }

    if (auto r = station_cmd(core, cmd, req)) return *r;

    if (auto r = handle_ops(core, cmd, req)) return *r;

    return error_reply(
        "unknown cmd; use status, services_list, key_prepare, standing_prepare, key_confirm, key_cancel, standing_off, key_status, steps, step_prepare, step_confirm, step_cancel, roundtrip_status, roundtrip_prepare, roundtrip_start, scanner_status, scanner_hold, scanner_release, scanner_record, scanner_plan, scanner_trim, audio_status, audio_set, receivers_status, tx_state, rx_log, word_feed, identity_get, identity_set, settings_list, settings_set, settings_reset, keying_settings, station_health, captures_list, capture_audio, heard_stations, setup_status, tuner_status, tuner_channel, send, list, get, queue, log, emcon, cancel, hold, release, requeue, link_format, orderwire, rx_raw, overdue, send_file, get_file, send_acp127, send_acp126, send_chat, parse_acp127, "
        "parse_traffic, compose_templates, compose_form, compose_check, compose_send, compose_advise, key_import, keys_list, key_zeroize, key_open, cipher_status, cipher_install, cipher_remove, station_card, station_backup, station_restore, card_import, cards_list, card_check, card_send, net_tape, tape_seal, or the book's calls (docs/api.md): book_*, net_*, sched_*, duty_*, log_add, station_log, report_monthly");
}

// What `status` asks of the message side (AleHost; the reply is api_station.cpp's).
StatusHead Core::status_head() {
    const CoreStatus s = status();
    StatusHead h;
    h.station = s.station;
    h.modem = s.modem;
    h.sending = s.sending;
    h.modem_ready = s.modem_ready;
    h.modem_busy = s.modem_busy;
    h.emcon = s.emcon;
    h.link_gate = s.link_gate;
    h.queued = s.counts.queued;
    h.sent = s.counts.sent;
    h.delivered = s.counts.delivered;
    h.acked = s.counts.acked;
    h.failed = s.counts.failed;
    h.received = s.counts.received;
    h.unacked = s.counts.unacked;
    h.held = s.counts.held;
    h.cancelled = s.counts.cancelled;
    h.overheard = s.counts.overheard;
    h.garbled = s.counts.garbled;
    h.unverified = s.counts.unverified;
    h.written = s.counts.written;
    h.receipted = s.counts.receipted;
    h.unacked_not_receipted = s.counts.unacked_not_receipted;
    h.acks_waiting = s.acks_waiting;
    h.held_for_link = s.held_for_link;
    h.frames_dropped = static_cast<long long>(s.frames_dropped);
    h.link = s.link;
    {
        std::lock_guard<std::mutex> g(mu_);
        h.checks = store_.check_revision();
    }
    return h;
}

// Report rolling send counts for the status strip.
void Core::usage_sources(std::vector<UsageSource>& srcs, std::set<std::string>& sent_ids) {
    const int64_t t = now_utc();
    const int pu = resends_near(part_asks(), t, nullptr, &sent_ids);
    srcs.push_back({"parts_resend", true, pu});
    bbs::Engine& be = bbs::engine(*this);
    const bbs::Settings bs = be.settings();
    srcs.push_back({"bbs_auto", bs.machine_mode, be.auto_sent_last_hour()});
    if (bs.machine_mode)
        for (auto& id : be.auto_ids_last_hour()) sent_ids.insert(id);
}

std::vector<KeyedBurst> Core::keyed_bursts_last_hour() {
    std::vector<KeyedBurst> out;
    for (auto& k : keyed_last_hour()) out.push_back({k.burst, k.msg_id, k.service, k.at});
    return out;
}

std::string Core::advisor_name() {
    auto adv = compose::advisor();
    return adv ? adv->name() : std::string();
}

DutyView Core::duty_view() {
    DutyView v;
    if (Ops* o = ops()) {
        auto d = o->duty_current();
        v.on_duty = d ? d->op : std::string();
        v.net = o->current_net();
        auto next = o->sched_upcoming(1);
        if (!next.empty()) {
            auto& n = next[0];
            v.has_next = true;
            v.next_name = n.sched.name;
            v.next_state = n.state;
            v.next_start = static_cast<long long>(n.start);
            v.next_end = static_cast<long long>(n.end);
            v.next_net = n.net;
        }
    }
    return v;
}

}  // namespace pna
