#include "training.h"

#include "api_server.h"
#include "bbs.h"
#include "cipher_slot.h"
#include "service_cipher.h"
#include "compose.h"
#include "core.h"
#include "json.h"
#include "keys.h"
#include "loopback_modem.h"
#include "ops.h"
#include "received.h"
#include "station.h"

#include <cctype>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <thread>

namespace pna {

namespace fs = std::filesystem;

namespace {

std::string call_api(Core& c, std::initializer_list<std::pair<std::string, std::string>> kv) {
    JsonWriter w;
    w.begin_object();
    for (auto& [k, v] : kv) w.field(k, v);
    w.end_object();
    return ApiServer::handle_call(c, w.str());
}
bool reply_ok(const std::string& reply, JsonValue* out = nullptr) {
    JsonValue v;
    if (!parse_json(reply, v)) return false;
    const JsonValue* ok = v.get("ok");
    bool good = ok && ok->type == JsonValue::Type::Bool && ok->b;
    if (out) *out = v;
    return good;
}
bool wait_until(const std::function<bool()>& cond, int ms) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return cond();
}
bool fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}
// What a refused call said.
std::string why_of(const std::string& reply) {
    JsonValue v;
    const JsonValue* e = parse_json(reply, v) ? v.get("error") : nullptr;
    return e && e->type == JsonValue::Type::String && !e->s.empty() ? e->s : "no reason given";
}

// A sample addressed to this station: the routing indicator it was sent
// to (the first one on format line 2) becomes the station's call wherever
// it stands as a word, so it comes in as received, not overheard. A sample
// that doesn't read (a garbled one) stays as it was.
std::string addressed_to(const std::string& text, const std::string& call) {
    received::Message rm;
    std::string err;
    if (!received::parse(text, rm, &err) || rm.routing.empty()) return text;
    std::istringstream in(rm.routing[0]);
    std::string ri;
    in >> ri;
    while (!ri.empty() && (ri.back() == '/' || ri.back() == ',')) ri.pop_back();
    if (ri.size() < 3 || ri == call) return text;
    auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-'; };
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        size_t at = text.find(ri, i);
        if (at == std::string::npos) break;
        bool whole = (at == 0 || !word(text[at - 1])) && (at + ri.size() == text.size() || !word(text[at + ri.size()]));
        out.append(text, i, at - i);
        out += whole ? call : ri;
        i = at + ri.size();
    }
    out.append(text, i, std::string::npos);
    return out;
}

// The practice net control's own messages to the member, in its words.
const char* kWelcome =
    "WELCOME TO TRAINING. THIS IS TRAIN-NCS, A PRACTICE NET CONTROL INSIDE\n"
    "YOUR BOX.\n"
    "NOTHING YOU SEND IN TRAINING GOES ON THE AIR, AND NONE OF IT MIXES\n"
    "WITH YOUR REAL TRAFFIC.\n"
    "WRITE A REPLY TO THIS MESSAGE TO PRACTICE ONE. THE SCREEN CHECKS IT\n"
    "AND DOES NOT SEND IT.";
const char* kCheckin =
    "PRACTICE CHECK-IN. WRITE TRAIN-NCS A MESSAGE WITH YOUR STATION\n"
    "STATUS: POWER, ANTENNA, RADIO AND HOW LONG YOU CAN STAY ON THE AIR.\n"
    "THE SCREEN CHECKS IT AND DOES NOT SEND IT.";
const char* kNoSecretOff =
    "THERE IS NO ENCIPHERED MESSAGE IN THIS PRACTICE: ENCRYPTION IS OFF\n"
    "FOR THIS SERVICE.";
const char* kNoSecretForm =
    "THERE IS NO ENCIPHERED MESSAGE IN THIS PRACTICE: THIS SERVICE DOES NOT\n"
    "TAKE ONE.";
const char* kSecretPublished =
    "THIS MESSAGE CAME ENCIPHERED WITH THE PUBLISHED KEY. EVERYONE HAS\n"
    "THAT KEY, SO THE ENCIPHERMENT HIDES NOTHING.";
const char* kSecret =
    "THIS MESSAGE CAME ENCIPHERED IN YOUR PRACTICE KEY. YOU ARE READING IT\n"
    "BECAUSE THE PRACTICE TAPE SEALED TO YOUR CARD IS LOADED.";

// Names the messages that a fill puts in the practice store.
std::string samples_mark() {
    std::string all;
    for (auto& [name, text] : training_samples()) all += name + "\n" + text + "\n";
    for (const char* t : {kWelcome, kCheckin, kNoSecretOff, kNoSecretForm, kSecretPublished, kSecret}) all += t;
    uint64_t h = 1469598103934665603ULL;  // FNV-1a: a change mark, not a check of anything
    for (const unsigned char c : all) h = (h ^ c) * 1099511628211ULL;
    return std::to_string(h);
}

}  // namespace

Training::Training(std::string dir, std::string call, std::shared_ptr<const Services> services)
    : dir_(std::move(dir)), call_(std::move(call)), services_(std::move(services)) {}

Training::~Training() { stop(); }

// The practice net's traffic is ACP 127 plaindress and codress: it goes in a
// service that allows plaindress (docs/api.md, Services, "Format
// eligibility"): first one whose rules hear the samples, then one that allows
// codress too, without which the enciphered message is left out. Never a name
// in code, and never a changed table.
std::string Training::practice_service() const {
    std::string best;
    int best_rank = -1;
    if (services_)
        for (const Service* x : services_->all()) {
            if (!compose::format_refusal("ACP127_PLAINDRESS", *x).empty()) continue;
            const int rank = (compose::hears_samples(*x) ? 2 : 0) +
                             (compose::format_refusal("ACP127_CODRESS", *x).empty() ? 1 : 0);
            if (rank > best_rank) best = x->name, best_rank = rank;
        }
    return best;
}

bool Training::make(const std::string& call, std::unique_ptr<Core>& core, LoopbackModem*& modem, std::string* error) {
    CoreConfig cfg;
    cfg.rx_service = practice_service();  // the practice link carries the practice net's service
    cfg.station = call;
    cfg.db_path = (fs::path(dir_) / (call + ".db")).string();
    cfg.send_acks = true;
    cfg.tx_gap_s = 0;
    cfg.loose_quiet_s = 1;
    // In each service the practice station's address is its own call. The
    // station's identity files name the real station, and a keypair signs and
    // seals only in a service whose address is its call.
    const std::string address = (fs::path(dir_) / (call + ".address")).string();
    if (!(std::ofstream(address) << call << "\n")) return fail(error, "can't write the practice address");
    if (services_)
        for (const Service* x : services_->all()) cfg.own_address_files[x->name] = address;
    auto m = std::make_unique<LoopbackModem>(0);
    modem = m.get();
    core = std::make_unique<Core>(std::move(cfg), std::move(m));
    std::string base = (fs::path(dir_) / call).string();
    core->set_ops(std::make_shared<Ops>(call, base + ".db"));
    core->set_services(services_);
    auto kr = std::make_shared<keys::Keyring>(base + ".keys");
    std::string err;
    kr->load(&err);
    core->set_keyring(kr);
    core->set_cipher_dir(base + ".cipher");
    core->set_cipher(cipher::load_installed(base + ".cipher"));
    auto id = std::make_shared<station::Identity>();
    bool exists = false;
    std::string ip = base + ".id";
    if (!station::load_identity(ip, *id, &exists, &err)) return fail(error, "practice station keys: " + err);
    if (!exists || id->station != call) {
        if (!station::make_identity(call, static_cast<int64_t>(std::time(nullptr)), *id, &err) ||
            !station::save_identity(ip, *id, &err))
            return fail(error, "practice station keys: " + err);
    }
    core->set_identity(id, ip);
    return true;
}

bool Training::start(std::string* error) {
    if (me_) return true;
    std::error_code ec;
    fs::create_directories(dir_, ec);
    if (ec) return fail(error, "can't make the practice folder");
    if (call_.empty() || call_ == kNcs) call_ = "TRAINEE";
    if (!make(call_, me_, my_radio_, error) || !make(kNcs, ncs_, ncs_radio_, error)) {
        me_.reset();
        ncs_.reset();
        return false;
    }
    // Joined to each other only: no radio of the real station is on this channel.
    LoopbackModem::connect(*my_radio_, *ncs_radio_);
    me_->start();
    ncs_->start();
    // A practice station has no radio and starts with no traffic of the
    // operator's: it starts out of EMCON, so that a lesson can send and be
    // answered. The real station's EMCON is not touched.
    for (Core* c : {me_.get(), ncs_.get()})
        while (c->emcon()) c->release_emcon(c->emcon_ask().prepare_id, nullptr);
    since_ = static_cast<long long>(std::time(nullptr));
    fs::path marker = fs::path(dir_) / "filled";
    if (fs::exists(marker)) {
        std::ifstream in(marker);
        std::string mark;  // none in a store that an earlier program filled
        in >> played_ >> mark;
        old_ = mark != samples_mark();
        return true;
    }
    if (!fill(error)) {
        stop();
        return false;
    }
    std::ofstream(marker) << played_ << " " << samples_mark() << "\n";
    old_ = false;
    return true;
}

bool Training::fill(std::string* error) {
    // Cards, trusted as if met in person: the practice net control is this
    // station's keymaster in training only.
    station::Card card;
    std::string what, err;
    if (!me_->add_trusted_card(station::format_card(*ncs_->identity()), "training", true, true, card, what, &err) ||
        !ncs_->add_trusted_card(station::format_card(*me_->identity()), "training", false, true, card, what, &err))
        return fail(error, "practice cards: " + err);

    // A practice key tape, sealed to this station and sent over the practice
    // channel, so enciphered traffic opens.
    const std::string svc = practice_service();
    if (svc.empty())
        return fail(error, "no service on this station sends an ACP 127 plaindress message, so the practice net can't send");
    const std::string made = call_api(*ncs_, {{"cmd", "net_tape"}, {"net", "TRAINING NET"}, {"members", call_}, {"days", "31"}, {"send", "Y"}, {"service", svc}});
    if (!reply_ok(made)) return fail(error, "practice key tape not made: " + why_of(made));
    std::string opened;
    wait_until(
        [&] {
            for (auto& m : me_->list(50))
                if (m.direction == "in" && m.src == kNcs && reply_ok(call_api(*me_, {{"cmd", "key_open"}, {"id", m.id}}))) {
                    opened = m.id;
                    return true;
                }
            return false;
        },
        20000);
    if (opened.empty()) return fail(error, "the practice key tape didn't arrive");

    // The sample traffic, heard as bare text the way gale-rx hands it over.
    played_ = 0;
    const Service* sv = services_ ? services_->find(svc) : nullptr;
    static const std::vector<std::pair<std::string, std::string>> none;
    for (auto& [name, text] : sv && compose::hears_samples(*sv) ? training_samples() : none) {
        std::string t = addressed_to(text, call_);
        if (!t.empty() && t.back() != '\n') t += "\r\n";
        const size_t before = me_->list(5000).size();
        ncs_radio_->play(t);
        // One at a time, as heard on the air: the next comes once this one is in.
        wait_until([&] { return me_->list(5000).size() > before; }, 2500);
        ++played_;
    }

    // Three messages to this station: two in the clear, one enciphered, or a
    // third in the clear that says why there is none. "" when queued, else why not.
    auto send = [&](const char* prec, const std::string& text, const std::string& key) {
        std::map<std::string, std::string> r = {{"cmd", "compose_send"},
                                                {"service", svc},
                                                {"template", "FREE_FORM"},
                                                {"procedure", key.empty() ? "ACP127_PLAINDRESS" : "ACP127_CODRESS"},
                                                {"prec", prec},
                                                {"routing", call_},
                                                {"originator", kNcs},
                                                {"from", "TRAINING NET CONTROL " + std::string(kNcs)},
                                                {"to", call_},
                                                {"to_station", call_},
                                                {"text", text}};
        if (!key.empty()) r["key"] = key;
        JsonWriter w;
        w.begin_object();
        for (auto& [k, x] : r) w.field(k, x);
        w.end_object();
        const std::string reply = ApiServer::handle_call(*ncs_, w.str());
        return reply_ok(reply) ? std::string() : why_of(reply);
    };
    auto from_ncs = [&] {
        int got = 0;
        for (auto& m : me_->list(5000)) got += m.direction == "in" && m.src == kNcs;
        return got;
    };
    const int had = from_ncs();
    const bool encipher = sv && compose::format_refusal("ACP127_CODRESS", *sv).empty();
    const cipher::Published* pub = encipher ? cipher::published_for(sv) : nullptr;
    std::string key;
    if (encipher) {
        if (pub)
            key = pub->indicator;
        else if (keys::Keyring* kr = ncs_->keyring())
            for (auto& k : kr->for_sending())
                if (k.net == "TRAINING NET") key = k.indicator;
        if (key.empty()) return fail(error, "the practice net has no key to encipher with");
    }
    std::string why = send("P", kWelcome, "");
    if (why.empty()) why = send("R", kCheckin, "");
    if (why.empty())
        why = encipher ? send("R", pub ? kSecretPublished : kSecret, key) : send("R", sv && !sv->encryption ? kNoSecretOff : kNoSecretForm, "");
    if (!why.empty()) return fail(error, "a practice message was not sent: " + why);
    if (!wait_until([&] { return from_ncs() >= had + 3; }, 20000) && from_ncs() == had)
        return fail(error, "the practice messages didn't arrive");
    return true;
}

void Training::stop() {
    // A BBS engine made for a practice core goes with it (one per core, keyed
    // by the core's address, which a later core may reuse).
    if (me_) bbs::stop(*me_);
    if (ncs_) bbs::stop(*ncs_);
    if (me_) me_->stop();
    if (ncs_) ncs_->stop();
    me_.reset();
    ncs_.reset();
    my_radio_ = ncs_radio_ = nullptr;
}

bool Training::reload(std::string* error) {
    stop();
    std::error_code ec;
    fs::remove_all(dir_, ec);
    played_ = 0;
    return start(error);
}

}  // namespace pna
