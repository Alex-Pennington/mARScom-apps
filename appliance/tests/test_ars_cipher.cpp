// The amateur service's cipher, ars-null, and its published key
// (docs/ars-published-key.md, service_cipher.h): what it takes and refuses,
// which service uses it, and two simulated stations that send each other an
// ARS message and file beside a MARS message and file under their own key.
// Every call, routing indicator and key is invented, except the published one.
#include "../modules/ars/cipher.h"
#include "../modules/pna_aes.h"
#include "../src/api_server.h"
#include "../src/cipher_check.h"
#include "../src/codress.h"
#include "../src/core.h"
#include "../src/crypto.h"
#include "../src/filemsg.h"
#include "../src/json.h"
#include "../src/msg_form.h"
#include "../src/ops.h"
#include "../src/service_cipher.h"
#include "services_fixture.h"
#include "check.h"
#include "order_question.h"

#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <mutex>
#include <thread>
#include <unistd.h>

using namespace pna;
namespace fs = std::filesystem;

namespace {

const std::string kZero(32, '\0');
const char* const kDtg = "R 281200Z DEC 2026";

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

std::string slurp_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

std::string hex(const std::string& s) {
    static const char* d = "0123456789abcdef";
    std::string out;
    for (unsigned char c : s) {
        out += d[c >> 4];
        out += d[c & 15];
    }
    return out;
}

// ---- the services ----------------------------------------------------------

// The ARS test table with no identity file, and encryption as asked.
std::string ars_table(bool encryption, const std::string& name = "ars") {
    std::string t = slurp_file(std::string(PNA_SOURCE_DIR) + "/tests/fixtures/test-services/ars.json");
    auto swap = [&](const std::string& was, const std::string& now) {
        const size_t p = t.find(was);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.replace(p, was.size(), now);
    };
    swap(R"("identity_file": "ars/own_address.txt")", R"("identity_file": null)");
    swap(R"("listen_only_without_call": true)", R"("listen_only_without_call": false)");
    if (encryption) swap(R"("encryption": false)", R"("encryption": true)");
    if (name != "ars") swap(R"("service": "ars")", "\"service\": \"" + name + "\"");
    return t;
}

// A MARS table, and one like it that names no module.
std::string mars_table(const std::string& name, bool null_module) {
    std::string t = slurp_file(test_services_source_dir() + "/mars.json");
    auto swap = [&](const std::string& was, const std::string& now) {
        const size_t p = t.find(was);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.replace(p, was.size(), now);
    };
    if (name != "mars") swap(R"("service": "mars")", "\"service\": \"" + name + "\"");
    if (null_module) swap(R"("module": "mars")", R"("module": null)");
    return t;
}

std::shared_ptr<const Services> tables(bool ars_encryption) {
    std::vector<std::string> refused;
    auto s = Services::from_texts({{"ars", ars_table(ars_encryption)},
                                   {"mars", mars_table("mars", false)},
                                   {"acp", mars_table("acp", true)}},
                                  &refused);
    CHECK(refused.empty());
    return s;
}

// ---- the air ---------------------------------------------------------------

// A modem whose sends wait until the test carries them across, as traffic of
// the service the test names (a decode's own service, docs/api.md).
class BandModem : public ModemDriver {
public:
    void start(Callbacks cb) override { cb_ = std::move(cb); }
    void stop() override {}
    bool ready() const override { return true; }
    bool busy() const override { return false; }
    bool send(const std::string& bytes) override {
        std::lock_guard<std::mutex> g(mu_);
        sent_.push_back(bytes);
        return true;
    }
    std::string describe() const override { return "test band"; }
    bool take(std::string& out) {
        {
            std::lock_guard<std::mutex> g(mu_);
            if (sent_.empty()) return false;
            out = sent_.front();
            sent_.pop_front();
        }
        cb_.on_tx_done(true, "");
        return true;
    }
    void hear(const std::string& bytes, const std::string& service) {
        ModemDecode d;
        d.bytes = bytes;
        d.service = service;
        cb_.on_decode(d);
        cb_.on_rx(bytes);  // as a modem does: the decode's row, then the traffic in it
    }

private:
    Callbacks cb_;
    std::mutex mu_;
    std::deque<std::string> sent_;
};

struct Station {
    BandModem* modem = nullptr;
    std::unique_ptr<Core> core;
    std::shared_ptr<keys::Keyring> ring;

    Station(const fs::path& dir, const std::string& call, const std::string& other, bool ars_encryption) {
        auto m = std::make_unique<BandModem>();
        modem = m.get();
        core = std::make_unique<Core>(CoreConfig{call, (dir / (call + ".db")).string(), 3, 30, true}, std::move(m));
        core->set_services(tables(ars_encryption));
        core->set_ops(std::make_shared<Ops>(core->station(), core->db_path()));
        ring = std::make_shared<keys::Keyring>((dir / (call + ".keys")).string());
        std::string err;
        CHECK(ring->load(&err));
        core->set_keyring(ring);
        CHECK(core->set_link_format(other, "plain", &err));
        start_released(*core);
    }
    ~Station() { core->stop(); }

    JsonValue call(const std::map<std::string, std::string>& kv) {
        JsonWriter w;
        w.begin_object();
        for (auto& [k, v] : kv) w.field(k, v);
        w.end_object();
        const std::string reply = ApiServer::handle_call(*core, w.str());
        JsonValue v;
        CHECK(parse_json(reply, v));
        return v;
    }
};

bool ok(const JsonValue& v) {
    const JsonValue* o = v.get("ok");
    return o && o->type == JsonValue::Type::Bool && o->b;
}
bool yes(const JsonValue& v, const char* k) {
    const JsonValue* o = v.get(k);
    return o && o->type == JsonValue::Type::Bool && o->b;
}
std::string str(const JsonValue& v, const char* k) {
    const JsonValue* o = v.get(k);
    return o && o->type == JsonValue::Type::String ? o->s : std::string();
}

// Carries what `from` sends to `to` until nothing more comes, and returns it.
std::string carry(Station& from, Station& to, const std::string& service) {
    std::string all, b;
    int quiet = 0;
    while (quiet < 25) {
        bool any = false;
        if (from.modem->take(b)) {
            all += b;
            to.modem->hear(b, service);
            any = true;
        }
        if (to.modem->take(b)) {
            from.modem->hear(b, service);
            any = true;
        }
        quiet = any ? 0 : quiet + 1;
        if (!any) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return all;
}

// The id under which `s` keeps the codress it heard since the last call: its
// own id for a decode, not the sender's.
bool is_decode(const std::string& id) { return id.rfind("DEC-", 0) == 0; }

std::string heard(Station& s, std::set<std::string>& seen) {
    std::string id;
    int n = 0;
    for (auto& m : s.core->list(1000))
        if (m.direction == "in" && !is_decode(m.id) && m.body.find("\nBT") != std::string::npos && seen.insert(m.id).second) {
            id = m.id;
            ++n;
        }
    CHECK(n == 1);
    return id;
}

const std::string kCallA = "QQRAA1", kCallB = "QQRBB2";

std::map<std::string, std::string> compose(const std::string& service, const std::string& key,
                                           const std::string& text,
                                           const std::string& procedure = "ACP127_CODRESS") {
    std::map<std::string, std::string> r = {
        {"cmd", "compose_send"}, {"service", service},     {"template", "FREE_FORM"}, {"procedure", procedure},
        {"prec", "P"},           {"routing", kCallB},      {"originator", kCallA},    {"from", kCallA},
        {"to", kCallB},          {"to_station", kCallB},   {"text", text}};
    if (!key.empty()) r["key"] = key;
    return r;
}

// ---- the cipher alone --------------------------------------------------------

void cipher_alone() {
    const cipher::Published& p = ars::published();
    CHECK(p.indicator == "ARS00" && p.key == kZero && p.notice);
    CHECK(p.slot && p.slot->usable() && p.slot->info().name == "ars-null" && p.slot->info().key_bytes == 32);
    std::string err, ready;
    CHECK(p.slot->load_key("ARS00", kZero, ready, &err));
    for (size_t i = 0; i < 32; ++i) {
        std::string k = kZero;
        k[i] = 1;
        CHECK(!p.slot->load_key("ARS00", k, ready, &err) && has(err, "all zeros"));
    }
    CHECK(!p.slot->load_key("ARS00", crypto::random_bytes(32), ready, &err));
    CHECK(!p.slot->load_key("ARS00", std::string(31, '\0'), ready, &err));
    CHECK(!p.slot->load_key("ARS00", std::string(33, '\0'), ready, &err));

    // pna-aes keeps its guard.
    auto aes = cipher::Slot::builtin();
    CHECK(!aes->load_key("ARS00", kZero, ready, &err) && has(err, "all zeros"));

    // pna-cipher-check --builtin: ars-null passes its checks.
    const auto checks = cipher::run_published_checks(*p.slot, p.key);
    CHECK(cipher::passed(checks));
    for (const char* what : {"the published key loads", "each other key is refused", "a changed cipher is refused",
                             "a changed date-time group is refused", "another key indicator is refused"}) {
        bool found = false;
        for (auto& c : checks) found = found || (c.what == what && c.result == cipher::Result::pass);
        CHECK(found);
    }
    // The checks fail where they must: a cipher that refuses the key, and one
    // that takes other keys too.
    CHECK(!cipher::passed(cipher::run_published_checks(*aes, kZero)));
    auto takes_all = cipher::Slot::open(std::string(PNA_BUILD_DIR) + "/test_text_module.so", &err);
    CHECK(takes_all && !cipher::passed(cipher::run_published_checks(*takes_all, std::string(takes_all->info().key_bytes, 'a'))));

    // A module cannot take the name and go into the station's slot.
    const fs::path dir = fs::temp_directory_path() / ("pna-ars-mod-" + std::to_string(::getpid()));
    fs::create_directories(dir / "from");
    fs::copy_file(std::string(PNA_BUILD_DIR) + "/test_reserved_module.so", dir / "from" / "module.so",
                  fs::copy_options::overwrite_existing);
    CHECK(!cipher::install((dir / "from").string(), (dir / "slot").string(), "", &err));
    CHECK(has(err, "built-in cipher's name"));
    fs::remove_all(dir);

    // No key tape can hold the published indicator; a tape named ARS is a
    // tape like any other.
    keys::Tape t;
    CHECK(keys::make_tape("TEST NET", 1795348800, 1, 24, 1795348800, t, &err));
    t.tape = "ARS";
    t.keys[0].indicator = "ARS00";
    keys::Tape back;
    CHECK(!keys::parse_tape(keys::format_tape(t), back, &err));
    t.keys[0].indicator = "ARS01";
    CHECK(keys::parse_tape(keys::format_tape(t), back, &err));
}

// ---- which service takes which key -------------------------------------------

void selection(const fs::path& dir) {
    const auto s = tables(true);
    const Service *ars = s->find("ars"), *mars = s->find("mars"), *acp = s->find("acp");
    CHECK(cipher::published_for(ars) == &ars::published());
    CHECK(!cipher::published_for(mars) && !cipher::published_for(acp) && !cipher::published_for(nullptr));
    CHECK(msgform::rules_for(ars).published_cipher() == &ars::published());

    auto station = cipher::Slot::builtin();
    CHECK(cipher::slot_for(ars, station)->info().name == "ars-null");
    CHECK(cipher::slot_for(mars, station) == station && cipher::slot_for(acp, station) == station);
    CHECK(cipher::slot_for(nullptr, station) == station);
    // An unusable station slot stays unusable for its services: nothing takes its place.
    auto broken = cipher::Slot::unusable("changed");
    CHECK(!cipher::slot_for(mars, broken)->usable() && !cipher::slot_for(acp, broken)->usable());
    CHECK(cipher::slot_for(ars, broken)->usable());

    keys::Keyring ring((dir / "sel.keys").string());
    std::string err, secret;
    CHECK(ring.load(&err));
    keys::Tape t;
    const int64_t now = ring.now();
    CHECK(keys::make_tape("TEST NET", now - now % 60 - 3600, 1, 24, now, t, &err));
    keys::ImportResult r;
    CHECK(ring.import_tape(keys::format_tape(t), keys::Route::Plain, r, &err));
    const std::string mine = t.keys[0].indicator;

    // A MARS or a no-module service never sends or reads with the published
    // key, with a keyring or without, also after an error.
    for (const Service* sv : {mars, acp, static_cast<const Service*>(nullptr)}) {
        CHECK(!cipher::send_key_for(sv, &ring, "ARS00", secret, &err) && secret.empty());
        CHECK(!cipher::send_key_for(sv, nullptr, "ARS00", secret, &err) && secret.empty());
        CHECK(!cipher::receive_key_for(sv, &ring, "ARS00", secret) && secret.empty());
        CHECK(!cipher::send_key_for(sv, &ring, "ZZZ01", secret, &err) && secret.empty());
        CHECK(cipher::send_key_for(sv, &ring, mine, secret, &err) && secret == t.keys[0].secret && secret != kZero);
    }
    // The ARS service never takes a key of the keyring.
    CHECK(cipher::send_key_for(ars, &ring, "ARS00", secret, &err) && secret == kZero);
    CHECK(cipher::send_key_for(ars, nullptr, "ARS00", secret, &err) && secret == kZero);
    CHECK(!cipher::send_key_for(ars, &ring, mine, secret, &err) && secret.empty() && has(err, "ARS00"));
    CHECK(!cipher::receive_key_for(ars, &ring, mine, secret) && secret.empty());
    CHECK(cipher::receive_key_for(ars, nullptr, "ARS00", secret) && secret == kZero);
}

// ---- the worked example -------------------------------------------------------

void example() {
    const std::string text = "UNCLAS\nWORKED EXAMPLE FROM QQRAA1 TO QQRBB2\n";
    std::string nonce;
    for (int i = 0; i < 12; ++i) nonce += static_cast<char>(i);
    const std::string mk = crypto::hkdf_sha256(kZero, nonce, "PNA CODRESS 2 AES-256-GCM ARS00", 32);
    const std::string out =
        nonce + crypto::aes256gcm_seal(mk, nonce, std::string("PNA CODRESS 2|ARS00|") + kDtg, text);
    std::string back, err, check;
    CHECK(ars::published().slot->decrypt("ARS00", kZero, kDtg, out, back, &err) && back == text);
    CHECK(ars::published().slot->key_check("ARS00", kZero, check, &err));
    std::string padded = out + static_cast<char>(0x80);
    while (padded.size() % 5) padded += '\0';
    const auto groups = codress::to_groups(padded);

    const std::string doc = slurp_file(std::string(PNA_SOURCE_DIR) + "/docs/ars-published-key.md");
    CHECK(has(doc, "`ARS00`") && has(doc, "`" + hex(kZero) + "`") && has(doc, "`" + check + "`"));
    CHECK(has(doc, hex(nonce)) && has(doc, hex(mk)) && has(doc, kDtg));
    const std::string h = hex(out);
    for (size_t i = 0; i < h.size(); i += 64) CHECK(has(doc, "    " + h.substr(i, 64) + "\n"));
    for (size_t i = 0; i < groups.size(); i += 7) {
        std::string line = "   ";
        for (size_t j = i; j < groups.size() && j < i + 7; ++j) line += " " + groups[j];
        CHECK(has(doc, line + "\n"));
    }
}

// ---- two stations ----------------------------------------------------------------

void stations(const fs::path& dir) {
    Station a(dir, kCallA, kCallB, true), b(dir, kCallB, kCallA, true);
    std::string err;

    std::set<std::string> seen;

    // No key tape anywhere yet: ARS sends, the others cannot.
    JsonValue r = a.call(compose("ars", "", "ARS MESSAGE ONE"));
    CHECK(ok(r) && str(r, "codress_key") == "ARS00");
    CHECK(yes(r, "key_published") && str(r, "key_notice") == cipher::kPublishedNotice);
    const std::string ars_air = str(r, "message");
    CHECK(!has(ars_air, "ARS MESSAGE ONE") && codress::indicator_of(ars_air, tables(true)->find("ars")) == "ARS00");
    carry(a, b, "ars");
    r = b.call({{"cmd", "parse_traffic"}, {"id", heard(b, seen)}});
    CHECK(ok(r) && yes(r, "deciphered") && has(str(r, "text"), "ARS MESSAGE ONE"));
    CHECK(str(r, "codress_key") == "ARS00" && yes(r, "key_published"));
    CHECK(str(r, "key_notice") == cipher::kPublishedNotice);

    for (const char* service : {"mars", "acp"}) {
        for (const char* key : {"", "ARS00", "ARS01"}) {
            r = a.call(compose(service, key, "NEVER UNDER THE PUBLISHED KEY"));
            CHECK(!ok(r));
        }
        // And again after those errors.
        r = a.call(compose(service, "ARS00", "NEVER UNDER THE PUBLISHED KEY"));
        CHECK(!ok(r) && !has(str(r, "error"), "published"));
    }
    std::string none;
    CHECK(!a.modem->take(none));

    // The MARS key tape, each station its own copy.
    keys::Tape tape;
    const int64_t now = a.ring->now();
    CHECK(keys::make_tape("TEST NET", now - now % 60 - 3600, 2, 24, now, tape, &err));
    for (Station* s : {&a, &b}) CHECK(ok(s->call({{"cmd", "key_import"}, {"text", keys::format_tape(tape)}})));
    const std::string mars_key = tape.tape + "01";

    // Neither takes the other's key.
    CHECK(!ok(a.call(compose("ars", mars_key, "NOT WITH A TAPE KEY"))));
    CHECK(!ok(a.call(compose("mars", "ARS00", "NOT WITH THE PUBLISHED KEY"))));
    CHECK(!a.modem->take(none));

    // A MARS message under its own key, and another ARS one beside it.
    r = a.call(compose("mars", mars_key, "MARS MESSAGE ONE"));
    CHECK(ok(r) && str(r, "codress_key") == mars_key && !r.get("key_published") && !r.get("key_notice"));
    const std::string mars_air = str(r, "message");
    carry(a, b, "mars");
    r = b.call({{"cmd", "parse_traffic"}, {"id", heard(b, seen)}});
    CHECK(ok(r) && yes(r, "deciphered") && has(str(r, "text"), "MARS MESSAGE ONE") && !r.get("key_published"));
    r = a.call(compose("ars", "ARS00", "ARS MESSAGE TWO"));
    CHECK(ok(r));
    carry(a, b, "ars");
    r = b.call({{"cmd", "parse_traffic"}, {"id", heard(b, seen)}});
    CHECK(ok(r) && yes(r, "deciphered") && has(str(r, "text"), "ARS MESSAGE TWO"));

    // Each cipher text reads with its own key only.
    std::string clear;
    CHECK(!codress::decipher(*ars::published().slot, mars_air, kZero, clear, &err));
    CHECK(!codress::decipher(*cipher::Slot::builtin(), ars_air, tape.keys[0].secret, clear, &err));

    // A file each: queued under transmit hold, sent again under a key, and the
    // queued clear copy cancelled, so that only codress goes on the air.
    const std::string data_b64 = "AAECAwQKDf+AdGVzdA==";
    for (const std::string service : {std::string("ars"), std::string("mars")}) {
        const std::string key = service == "ars" ? "ARS00" : mars_key;
        a.core->emcon_on();
        r = a.call({{"cmd", "send_file"},      {"service", service},       {"to_station", kCallB},
                    {"routing", kCallB},       {"originator_ri", kCallA},  {"from", kCallA},
                    {"to", kCallB},            {"file_name", "test.bin"},  {"file_b64", data_b64},    {"text", "FILE ATTACHED"}});
        CHECK(ok(r));
        const std::string plain_id = str(r, "id");
        const std::string wrong = service == "ars" ? mars_key : "ARS00";
        r = a.call(order::asked(*a.core, {{"cmd", "retransmit"}, {"id", plain_id}, {"to", kCallB}, {"key", wrong}, {"confirm", "Y"}}));
        CHECK(!ok(r));
        r = a.call(order::asked(*a.core, {{"cmd", "retransmit"}, {"id", plain_id}, {"to", kCallB}, {"key", key}, {"confirm", "Y"}}));
        CHECK(ok(r) && str(r, "key") == key && yes(r, "key_published") == (service == "ars"));
        const std::string sealed_id = str(r, "out_id");
        CHECK(ok(a.call({{"cmd", "cancel"}, {"id", plain_id}})));
        release_emcon(*a.core);
        const std::string air = carry(a, b, service);
        CHECK(has(air, "BT") && !has(air, "test.bin") && !has(air, "TEST.BIN"));
        const std::string got = heard(b, seen);
        r = b.call({{"cmd", "parse_traffic"}, {"id", got}});
        CHECK(ok(r) && yes(r, "deciphered") && str(r, "codress_key") == key);
        auto kept = b.core->clear(got);
        bool present = false;
        filemsg::File file;
        CHECK(kept && filemsg::find(kept->first, &present, file, &err) && filemsg::base64(file.data) == data_b64);
        r = b.call({{"cmd", "get_file"}, {"id", got}});
        if (service == "ars") CHECK(ok(r) && str(r, "file_b64") == data_b64);
        else CHECK(!ok(r));  // as before
    }

    // Traffic under the other service's key is not read.
    const auto services = tables(true);
    const std::string plain =
        "VZCZC\r\nRR QQRBB2\r\nDE QQRAA1 #0900 3621200\r\nR 281200Z DEC 2026\r\nFM QQRAA1\r\nTO QQRBB2\r\nBT\r\n"
        "UNCLAS\r\nCROSSED\r\nBT\r\nNNNN";
    std::string air;
    CHECK(codress::encipher(*cipher::Slot::builtin(), plain, mars_key, tape.keys[0].secret, air, &err,
                            services->find("ars")));
    a.modem->take(none);
    b.modem->hear(air + "\r\n", "ars");
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    air.clear();
    CHECK(codress::encipher(*ars::published().slot, plain, "ARS00", kZero, air, &err, services->find("mars")));
    b.modem->hear(air + "\r\n", "mars");
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    int crossed = 0;
    for (auto& m : b.core->list(100))
        if (m.direction == "in" && !is_decode(m.id) && !b.core->clear(m.id) && codress::is_codress(m.body, services->find(m.world))) {
            ++crossed;
            r = b.call({{"cmd", "parse_traffic"}, {"id", m.id}});
            CHECK(ok(r) && !yes(r, "deciphered") && !has(str(r, "text"), "CROSSED"));
            CHECK(has(str(r, "why_not_deciphered"), m.world == "ars" ? "only its published key" : "holds no key"));
        }
    CHECK(crossed == 2);

    // The key lists show it apart, and it stays through a zeroize.
    r = a.call({{"cmd", "keys_list"}});
    const JsonValue* pub = r.get("published");
    CHECK(pub && pub->arr.size() == 1 && str(pub->arr[0], "indicator") == "ARS00" && str(pub->arr[0], "service") == "ars");
    CHECK(pub && str(pub->arr[0], "cipher") == "ars-null" && str(pub->arr[0], "key_notice") == cipher::kPublishedNotice);
    const JsonValue* held = r.get("keys");
    CHECK(held && held->arr.size() == 2);
    r = a.call({{"cmd", "key_zeroize"}, {"which", "ARS00"}});
    CHECK(!ok(r) && has(str(r, "error"), "published key"));
    // A station that does not work the ARS service lists no published key.
    a.core->set_services_on({"mars"});
    CHECK(!a.call({{"cmd", "keys_list"}}).get("published"));
    a.core->set_services_on({"ars", "mars", "acp"});
    CHECK(a.call({{"cmd", "keys_list"}}).get("published"));
    CHECK(ok(a.call({{"cmd", "key_zeroize"}, {"which", tape.tape}})));
    CHECK(a.ring->list().empty());
    CHECK(ok(a.call(compose("ars", "", "ARS AFTER ZEROIZE"))));
    CHECK(!ok(a.call(compose("mars", "", "MARS AFTER ZEROIZE"))));

    // Another module in the station's slot, or none that works: ARS keeps its own.
    auto toy = cipher::Slot::open(std::string(PNA_BUILD_DIR) + "/test_text_module.so", &err);
    CHECK(toy);
    for (auto slot : {toy, cipher::Slot::unusable("changed")}) {
        a.core->set_cipher(slot);
        r = a.call(compose("ars", "", "ARS WHATEVER THE SLOT HOLDS"));
        CHECK(ok(r) && str(r, "codress_key") == "ARS00" &&
              codress::decipher(*ars::published().slot, str(r, "message"), kZero, clear, &err));
    }
}

// A file sent with no message text is read back, in each service (#47).
void file_without_text(const fs::path& dir) {
    fs::create_directories(dir / "notext");
    Station a(dir / "notext", kCallA, kCallB, true), b(dir / "notext", kCallB, kCallA, true);
    const std::string data_b64 = "AAECAwQKDf+AdGVzdA==";
    std::set<std::string> seen;
    for (const std::string service : {std::string("ars"), std::string("mars")}) {
        std::map<std::string, std::string> send = {
            {"cmd", "send_file"},     {"service", service},     {"to_station", kCallB}, {"routing", kCallB},
            {"originator_ri", kCallA}, {"from", kCallA},        {"to", kCallB},         {"file_name", "test.bin"},
            {"file_b64", data_b64}};
        JsonValue r = a.call(send);
        CHECK(ok(r));
        const std::string air = carry(a, b, service);
        CHECK(has(air, "UNCLAS FILE SIZE "));
        r = b.call({{"cmd", "get_file"}, {"id", heard(b, seen)}});
        CHECK(ok(r) && str(r, "name") == "test.bin" && str(r, "file_b64") == data_b64);

        // A message that is not a file is refused with the same words as before.
        r = a.call({{"cmd", "send_acp127"},  {"service", service},    {"to_station", kCallB}, {"routing", kCallB},
                    {"originator_ri", kCallA}, {"from", kCallA},      {"to", kCallB},         {"text", "NO FILE HERE"}});
        CHECK(ok(r));
        carry(a, b, service);
        r = b.call({{"cmd", "get_file"}, {"id", heard(b, seen)}});
        CHECK(!ok(r) && str(r, "error") == "no file in this message");
    }
}

void switched_off(const fs::path& dir) {
    Station a(dir / "off", kCallA, kCallB, false), b(dir / "off", kCallB, kCallA, false);
    std::string none, err;
    CHECK(!ok(a.call(compose("ars", "", "NOT SENT"))));
    CHECK(!ok(a.call(compose("ars", "ARS00", "NOT SENT"))));
    CHECK(!a.modem->take(none));
    JsonValue r = a.call(compose("ars", "", "IN THE CLEAR", "ACP127_PLAINDRESS"));
    CHECK(ok(r) && has(str(r, "message"), "IN THE CLEAR") && !r.get("codress_key") && !r.get("key_published"));
    const std::string id = str(r, "id");
    carry(a, b, "ars");
    r = a.call(order::asked(*a.core, {{"cmd", "retransmit"}, {"id", id}, {"to", kCallB}, {"key", "ARS00"}, {"confirm", "Y"}}));
    CHECK(!ok(r) && has(str(r, "error"), "no enciphered traffic"));

    // Received codress is read with the switch off, as in the other services.
    const std::string plain =
        "VZCZC\r\nRR QQRBB2\r\nDE QQRAA1 #0901 3621200\r\nR 281200Z DEC 2026\r\nFM QQRAA1\r\nTO QQRBB2\r\nBT\r\n"
        "UNCLAS\r\nHEARD WHILE OFF\r\nBT\r\nNNNN";
    std::string air;
    CHECK(codress::encipher(*ars::published().slot, plain, "ARS00", kZero, air, &err, tables(false)->find("ars")));
    b.modem->hear(air + "\r\n", "ars");
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    bool read = false;
    for (auto& m : b.core->list(100)) {
        auto c = b.core->clear(m.id);
        read = read || (c && has(c->first, "HEARD WHILE OFF"));
    }
    CHECK(read);
}

// What the form calls say, with no key tape.
void forms(const fs::path& dir) {
    auto ready = [](const JsonValue& r) {
        std::string out;
        if (const JsonValue* list = r.get("procedures"))
            for (auto& p : list->arr)
                if (str(p, "id") == "ACP127_CODRESS") {
                    out = yes(p, "available") ? "available" : "not available";
                    if (const JsonValue* rs = p.get("ready_services"))
                        for (auto& x : rs->arr) out += " " + x.s;
                }
        return out;
    };
    Station on(dir / "fon", kCallA, kCallB, true), off(dir / "foff", kCallA, kCallB, false);
    CHECK(ready(on.call({{"cmd", "compose_templates"}})) == "not available ars");
    CHECK(ready(off.call({{"cmd", "compose_templates"}})) == "not available");

    JsonValue r = on.call({{"cmd", "compose_form"}, {"service", "ars"}, {"template", "FREE_FORM"},
                           {"procedure", "ACP127_CODRESS"}});
    CHECK(ok(r) && yes(r, "key_published") && str(r, "key_notice") == cipher::kPublishedNotice);
    std::string choices;
    if (const JsonValue* f = r.get("fields"))
        for (auto& x : f->arr)
            if (str(x, "key") == "key")
                if (const JsonValue* c = x.get("choices"))
                    for (auto& v : c->arr) choices += v.s;
    CHECK(choices == "ARS00");
    r = on.call({{"cmd", "compose_form"}, {"service", "mars"}, {"template", "FREE_FORM"},
                 {"procedure", "ACP127_CODRESS"}});
    CHECK(!ok(r));
    auto check = compose("ars", "", "CHECKED");
    check["cmd"] = "compose_check";
    r = on.call(check);
    CHECK(ok(r) && yes(r, "key_published") && has(str(r, "note"), cipher::kPublishedNotice));

    r = on.call({{"cmd", "services_list"}});
    if (const JsonValue* list = r.get("services")) {
        CHECK(list->arr.size() == 3);
        for (auto& s : list->arr) CHECK(yes(s, "key_published") == (str(s, "service") == "ars"));
    } else {
        CHECK(false);
    }
}

}  // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / ("pna-ars-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    for (const char* d : {"off", "fon", "foff"}) fs::create_directories(dir / d);
    cipher_alone();
    selection(dir);
    example();
    stations(dir);
    file_without_text(dir);
    switched_off(dir);
    forms(dir);
    fs::remove_all(dir);
    return check::report("test_ars_cipher");
}
