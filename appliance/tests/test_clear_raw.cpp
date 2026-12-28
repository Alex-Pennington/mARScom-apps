// The raw decrypted bytes of a received codress message are kept as the
// cipher gave them (codress.h, clear_raw), beside the plain copy, which has
// the message's line endings. Every call and key here is made up.
#include "../src/api_server.h"
#include "../src/cipher_slot.h"
#include "../src/codress.h"
#include "../src/compose.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/keys.h"
#include "../src/loopback_modem.h"
#include "check.h"
#include "services_fixture.h"

#include <sqlite3.h>
#include <unistd.h>

#include <chrono>
#include <ctime>
#include <filesystem>
#include <functional>
#include <iostream>
#include <thread>

using namespace pna;
namespace fs = std::filesystem;

namespace {

// NUL, CR alone, CR before newline, and bytes that are not UTF-8.
const char kBytes[] = "FM AAR7ZZ\nTO AAM497\nBT\nUNCLAS\nNUL \0 HERE\nCR \r ALONE\nCRLF\r\nHIGH \xff\xfe\x80\nBT";
const std::string kRaw(kBytes, sizeof kBytes - 1);

// The built-in cipher, enciphering kRaw whatever text it is handed: the
// sender's side writes text, so binary plaintext can't come through it.
const pna_cipher_module* g_builtin = nullptr;
int encrypt_raw(const char* ind, const unsigned char* ready, size_t rl, const char* dtg, const unsigned char*, size_t,
                unsigned char* out, size_t* ol, char* err, size_t cap) {
    return g_builtin->encrypt(ind, ready, rl, dtg, reinterpret_cast<const unsigned char*>(kRaw.data()), kRaw.size(),
                              out, ol, err, cap);
}

bool wait_for(const std::function<bool()>& cond, int ms = 10000) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return cond();
}

bool utf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!n || i + n > s.size()) return false;
        for (size_t k = 1; k < n; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xc0) != 0x80) return false;
        i += n;
    }
    return true;
}

std::string one(const std::string& db, const char* sql) {
    sqlite3* h = nullptr;
    sqlite3_stmt* q = nullptr;
    std::string out;
    if (sqlite3_open(db.c_str(), &h) == SQLITE_OK && sqlite3_prepare_v2(h, sql, -1, &q, nullptr) == SQLITE_OK &&
        sqlite3_step(q) == SQLITE_ROW) {
        const void* b = sqlite3_column_blob(q, 0);
        if (b) out.assign(static_cast<const char*>(b), static_cast<size_t>(sqlite3_column_bytes(q, 0)));
    }
    sqlite3_finalize(q);
    sqlite3_close(h);
    return out;
}

}  // namespace

int main() {
    CHECK(kRaw.size() == 69 && kRaw.substr(kRaw.size() - 3) == "\nBT");
    const fs::path dir = fs::path(PNA_BUILD_DIR) / ("clear-raw-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string db = (dir / "a.db").string();

    auto ma = std::make_unique<LoopbackModem>(0);
    auto mb = std::make_unique<LoopbackModem>(0);
    LoopbackModem::share({ma.get(), mb.get()});
    Core a(on_mars_link(CoreConfig{"AAM497", db, 3, 1, true}), std::move(ma));
    Core b(on_mars_link(CoreConfig{"AAR7ZZ", (dir / "b.db").string(), 3, 1, true}), std::move(mb));
    a.set_services(test_services());
    b.set_services(test_services());

    std::string err;
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    keys::Tape tape;
    CHECK(keys::make_tape("TEST NET", now - now % 3600 - 86400, 3, 24, now, tape, &err));
    auto ring = std::make_shared<keys::Keyring>((dir / "a.keys").string());
    CHECK(ring->load(&err));
    a.set_keyring(ring);
    start_released(a);
    start_released(b);
    ApiServer::handle(a, [&] {
        JsonWriter w;
        w.begin_object().field("cmd", "key_import").field("text", keys::format_tape(tape)).end_object();
        return w.str();
    }());
    CHECK(b.set_link_format("AAM497", "plain", &err));

    // A codress message whose plaintext is kRaw.
    const keys::Key& key = tape.keys[1];  // today's
    g_builtin = cipher::Slot::builtin()->table();
    pna_cipher_module table = *g_builtin;
    table.encrypt = encrypt_raw;
    auto slot = cipher::Slot::from_table(&table, "test", &err);
    CHECK(slot);
    compose::Context ctx;
    ctx.station = "AAR7ZZ";
    const auto built = compose::check(compose::Draft{"FREE_FORM", "ACP127_PLAINDRESS",
                                                     {{"routing", "AAM497"}, {"to", "AAM497"}, {"text", "PLACE"}}},
                                      ctx);
    CHECK(built.ready);
    std::string air;
    CHECK(slot && codress::encipher(*slot, built.message, key.indicator, key.secret, air, &err));

    // decipher gives both: the text as before, and the bytes as they were.
    std::string text, raw;
    CHECK(codress::decipher(*cipher::Slot::builtin(), air, key.secret, text, &err, &raw));
    CHECK(raw == kRaw);
    CHECK(text.find("CR \r ALONE\r\r\nCRLF\r\r\r\nHIGH") != std::string::npos);
    std::string none = "stale";
    CHECK(!codress::decipher(*cipher::Slot::builtin(), air, tape.keys[2].secret, text, &err, &none) && none.empty());
    CHECK(codress::decipher(*cipher::Slot::builtin(), air, key.secret, text, &err));

    // Received: the bytes are kept in their own table.
    CHECK(!b.submit("AAM497", 'R', air, &err, SendOpts::in("mars")).empty());
    std::string id;
    CHECK(wait_for([&] {
        for (auto& m : a.list(10))
            if (m.direction == "in" && codress::raw_of(db, m.id)) id = m.id;
        return !id.empty();
    }));
    CHECK(codress::raw_of(db, id) == kRaw);
    const auto clear = a.clear(id);
    CHECK(clear && clear->first == text && clear->second == key.indicator);
    CHECK(one(db, "SELECT text FROM clear") == text);
    CHECK(one(db, "SELECT bytes FROM clear_raw") == kRaw);
    CHECK(one(db, "SELECT count(*) FROM pragma_table_info('clear')") == "3");

    // The replies that carry the plain copy stay well formed: they parse, and
    // hold no unescaped control byte. Bytes that are not UTF-8 pass through
    // the JSON writer as they are (json.cpp, the network repo's), so the
    // state of that is printed, not asserted.
    for (const char* cmd : {"get", "parse_traffic", "list"}) {
        JsonWriter w;
        w.begin_object().field("cmd", cmd).field("id", id).end_object();
        const std::string reply = ApiServer::handle(a, w.str());
        JsonValue v;
        CHECK(parse_json(reply, v) && v.is_object());
        bool control = false;
        for (unsigned char c : reply) control = control || c < 0x20;
        CHECK(!control);
        std::cout << cmd << ": reply is " << (utf8(reply) ? "valid UTF-8" : "NOT valid UTF-8") << "\n";
    }

    // A purge takes the bytes with the message.
    CHECK(a.purge({id}, "test") == 1);
    CHECK(!codress::raw_of(db, id));
    CHECK(one(db, "SELECT count(*) FROM clear_raw") == "0");

    a.stop();
    b.stop();
    fs::remove_all(dir);
    return check::report("test_clear_raw");
}
