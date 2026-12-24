// The guide in two languages (Contracts v1/guide.md) against the real server:
// every case of api/guide-vectors.json, then what the cases leave out.
//
// This test serves its own made-up built-in pages in place of guide/*.page: it
// defines builtin_texts() and builtin_ste(), so the program's builtin_pages.cpp
// is not linked. Which STE card is current is decided as the build decides it,
// by running cmake/guide_pages.cmake on the cards. All cards and calls here are
// made up.
#include "../src/ale_api.h"
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/first_start.h"
#include "../src/guide.h"
#include "../src/json.h"
#include "../src/loopback_modem.h"
#include "../src/settings.h"
#include "../src/sha256.h"
#include "check.h"
#include "services_fixture.h"

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <unistd.h>

#ifndef PNA_CMAKE
#error "PNA_CMAKE is set by CMakeLists.txt for this test"
#endif

namespace {
std::vector<std::pair<std::string, std::string>> g_english;
std::vector<pna::guide::SteCard> g_ste;
}  // namespace

namespace pna {
namespace guide {
const std::vector<std::pair<std::string, std::string>>& builtin_texts() { return g_english; }
const std::vector<SteCard>& builtin_ste() { return g_ste; }
}  // namespace guide
}  // namespace pna

using namespace pna;
namespace fs = std::filesystem;

namespace {

using Cards = std::map<std::string, std::string>;  // page id -> card

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream o;
    o << in.rdbuf();
    return o.str();
}

void write_file(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

// Makes the built-in set as the build does, and serves it from here on.
void build(const fs::path& dir, const Cards& english, const Cards& ste) {
    fs::remove_all(dir);
    fs::create_directories(dir / "guide");
    for (auto& [id, card] : english) write_file(dir / "guide" / (id + ".page"), card);
    for (auto& [id, card] : ste) write_file(dir / "guide" / "ste" / (id + ".page"), card);
    const std::string out = (dir / "pages.cpp").string();
    const std::string cmd = std::string("\"") + PNA_CMAKE + "\" -DPNA_GUIDE_DIR=\"" + (dir / "guide").string() +
                            "\" -DPNA_PAGES_CPP=\"" + out + "\" -DPNA_GUIDE_H=guide.h -P \"" + PNA_SOURCE_DIR +
                            "/cmake/guide_pages.cmake\"";
    CHECK(std::system(cmd.c_str()) == 0);
    const std::string made = read_file(out);
    g_english.assign(english.begin(), english.end());
    g_ste.clear();
    const size_t from = made.find("builtin_ste()");
    CHECK(from != std::string::npos);
    for (auto& [id, card] : ste) {
        const std::string head = "{\"" + id + "\", R\"PNAPAGE(", tail = ")PNAPAGE\", ";
        const size_t a = made.find(head, from);
        const size_t b = a == std::string::npos ? a : made.find(tail, a);
        CHECK(b != std::string::npos);
        if (b == std::string::npos) continue;
        CHECK(made.substr(a + head.size(), b - a - head.size()) == card);
        g_ste.push_back({id, card, made.compare(b + tail.size(), 4, "true") == 0});
    }
}

std::string marked(const std::string& english, const std::string& card) {
    return "; EN_SHA256 " + sha256_hex(english) + "\n" + card;
}

std::string line_of(const Cards& fields) {
    JsonWriter w;
    w.begin_object();
    for (auto& [k, v] : fields) w.field(k.c_str(), v);
    w.end_object();
    return w.str();
}

JsonValue parsed(const std::string& reply) {
    JsonValue v;
    CHECK(parse_json(reply, v));
    return v;
}
JsonValue call(Core& c, const Cards& fields) { return parsed(ApiServer::handle(c, line_of(fields))); }
JsonValue ale(Core& c, const Cards& fields) { return parsed(AleApi::handle(c, line_of(fields))); }

const JsonValue& sub(const JsonValue& v, const std::string& k) {
    static const JsonValue none;
    const JsonValue* x = v.get(k);
    return x ? *x : none;
}
std::string str(const JsonValue& v, const std::string& k) {
    const JsonValue& x = sub(v, k);
    return x.type == JsonValue::Type::String ? x.s : "";
}
bool is_bool(const JsonValue& v, const std::string& k, bool want) {
    const JsonValue& x = sub(v, k);
    return v.get(k) && x.type == JsonValue::Type::Bool && x.b == want;
}
bool ok(const JsonValue& v) { return is_bool(v, "ok", true); }

// The three members of a reply or of a guide_list row.
bool served(const JsonValue& v, const std::string& language, bool fallback, bool stale) {
    return str(v, "language") == language && is_bool(v, "fallback", fallback) && is_bool(v, "stale", stale);
}
bool no_members(const JsonValue& v) { return !v.get("language") && !v.get("fallback") && !v.get("stale"); }

const JsonValue* row(const JsonValue& list, const std::string& id) {
    for (auto& p : sub(list, "pages").arr)
        if (str(p, "id") == id) return &p;
    return nullptr;
}

std::string all_lines(const JsonValue& page) {
    std::string out;
    for (auto& l : sub(page, "lines").arr) out += l.s + "\n";
    return out;
}

void profile(const fs::path& dir, const std::string& value) {
    settings::Start st;
    st.db_dir = dir.string();
    st.gale_dir = dir.string();
    st.config = {{"screen-profile", value}};
    settings::init(st);
}

// ---- the cases of guide-vectors.json ----

void vectors(Core& core, const fs::path& dir) {
    JsonValue doc;
    CHECK(parse_json(read_file(fs::path(PNA_SOURCE_DIR) / "api" / "guide-vectors.json"), doc));
    const JsonValue& cards = sub(doc, "cards");
    int run = 0;
    for (auto& v : sub(doc, "vectors").arr) {
        const std::string name = str(v, "name");
        Cards english, ste, local, request;
        for (auto& [k, card] : sub(v, "builtin").obj) (k.rfind("ste/", 0) == 0 ? ste : english)[k.substr(k.find('/') + 1)] = str(cards, card.s);
        for (auto& [k, card] : sub(v, "local").obj) local[k.substr(k.find('/') + 1)] = str(cards, card.s);
        for (auto& [k, x] : sub(v, "request").obj) request[k] = x.s;
        build(dir / "build", english, ste);
        profile(dir, str(v, "profile"));
        fs::remove_all(core.guide_dir());
        for (auto& [id, card] : local) CHECK(ok(call(core, {{"cmd", "guide_page_put"}, {"text", card}})));

        const JsonValue r = call(core, request);
        bool good = ok(r);
        for (auto& [id, want] : sub(v, "expect").obj) {
            const bool list = request["cmd"] == "guide_list";
            const JsonValue* at = list ? row(r, id) : &r;
            if (!at) {
                good = false;
                continue;
            }
            const std::string language = str(want, "language");
            good = good && served(*at, language, sub(want, "fallback").b, sub(want, "stale").b);
            if (!list) good = good && str(sub(r, "page"), "id") == id && no_members(sub(r, "page"));
            // And the words are those of the card the members name.
            if (id.rfind("FORM-", 0) == 0 || id.rfind("TYPE-", 0) == 0) continue;
            guide::Page words;
            const std::string card = language == "ste" ? ste[id] : local.count(id) ? local[id] : english[id];
            CHECK(guide::parse(card, words, nullptr));
            good = good && (list ? str(*at, "title") == words.title
                                 : str(sub(r, "page"), "title") == words.title && str(sub(r, "page"), "text") == words.text);
        }
        if (!good) std::cerr << "  vector " << name << " failed\n";
        CHECK(good);
        ++run;
    }
    std::cout << "guide vectors: " << run << " run\n";
    CHECK(run >= 19);
}

// ---- what the vectors leave out ----

const std::string kMain =
    "PAGE MAIN\nTITLE Main screen\nKIND screen\nSCREENS MAIN\nHELP q quit\nKEY q Leaves the screen.\nSEE EMCON\n"
    "BEGIN_TEXT\nThe top line shows your call.\nEND\nBEGIN_EXAMPLE\nPress q.\nEND\n";
const std::string kMainSte =
    "PAGE MAIN\nTITLE Primary screen\nKIND screen\nSCREENS OTHER\nHELP q stop\nKEY q Stop.\nKEY r Start.\nSEE OTHER\n"
    "BEGIN_TEXT\nThe first line shows your call sign.\nEND\nBEGIN_EXAMPLE\nPush q.\nEND\n";
const std::string kPlain = "PAGE EMCON\nTITLE EMCON\nKIND topic\nBEGIN_TEXT\nNothing is sent.\nEND\n";

void words_and_keys(Core& core, const fs::path& dir) {
    build(dir / "build", {{"MAIN", kMain}, {"EMCON", kPlain}}, {{"MAIN", marked(kMain, kMainSte)}});
    profile(dir, "new:en");
    fs::remove_all(core.guide_dir());

    // The STE card gives title, help, keys, text and example; the screens and
    // see-also are the English page's.
    JsonValue r = call(core, {{"cmd", "guide_get"}, {"id", "MAIN"}, {"language", "ste"}});
    const JsonValue& p = sub(r, "page");
    CHECK(ok(r) && served(r, "ste", false, false));
    CHECK(str(p, "title") == "Primary screen" && str(p, "help") == "q stop" && sub(p, "keys").arr.size() == 2);
    CHECK(str(p, "text") == "The first line shows your call sign." && str(p, "example") == "Push q.");
    CHECK(sub(p, "screens").arr.size() == 1 && sub(p, "screens").arr[0].s == "MAIN");
    CHECK(sub(p, "see").arr.size() == 1 && sub(p, "see").arr[0].s == "EMCON");

    // No Keys block is laid out: the card's keys are in `keys` only.
    for (const char* language : {"en", "ste"}) {
        r = call(core, {{"cmd", "guide_get"}, {"id", "MAIN"}, {"language", language}});
        const std::string lines = all_lines(sub(r, "page"));
        CHECK(!sub(sub(r, "page"), "keys").arr.empty() && !str(sub(r, "page"), "help").empty());
        CHECK(lines.find("Keys:") == std::string::npos && lines.find("  q  ") == std::string::npos);
        CHECK(lines.find(str(sub(r, "page"), "text")) != std::string::npos && lines.find("Example:") != std::string::npos);
    }
    // A card with no KEY or HELP line: both empty, the page as usual.
    r = call(core, {{"cmd", "guide_get"}, {"id", "EMCON"}});
    CHECK(ok(r) && str(sub(r, "page"), "help").empty() && sub(r, "page").get("keys") &&
          sub(sub(r, "page"), "keys").arr.empty() && all_lines(sub(r, "page")).find("Nothing is sent.") != std::string::npos);

    // On the compose screen the members describe `page`, not the made `type`.
    r = call(core, {{"cmd", "guide_help"}, {"screen", "MAIN"}, {"type", "FREE_FORM"}, {"language", "ste"}});
    CHECK(ok(r) && served(r, "ste", false, false) && str(sub(r, "type"), "id") == "TYPE-FREE_FORM" &&
          no_members(sub(r, "type")));
    // Every row of guide_list has the members, the made pages too.
    r = call(core, {{"cmd", "guide_list"}, {"language", "ste"}});
    CHECK(ok(r) && no_members(r) && !sub(r, "pages").arr.empty());
    for (auto& x : sub(r, "pages").arr)
        CHECK(str(x, "id") == "MAIN" ? served(x, "ste", false, false) : served(x, "en", true, false));

    // Any other language is refused, by the four calls that take one.
    for (const char* bad : {"fr", "", "STE", "new:ste"})
        for (Cards req : {Cards{{"cmd", "guide_get"}, {"id", "MAIN"}}, Cards{{"cmd", "guide_help"}, {"screen", "MAIN"}},
                          Cards{{"cmd", "guide_list"}}, Cards{{"cmd", "guide_start"}}}) {
            req["language"] = bad;
            r = call(core, req);
            CHECK(!ok(r) && !str(r, "error").empty() && !r.get("page") && !r.get("pages"));
            CHECK(!ok(ale(core, req)));
        }
    // The page calls work on the English page, whatever the profile says.
    profile(dir, "new:ste");
    r = call(core, {{"cmd", "guide_page_get"}, {"id", "MAIN"}});
    CHECK(ok(r) && str(r, "text") == kMain && no_members(r));
    // classic:en, and a profile with no language, read as English.
    for (const char* value : {"classic:en", "new"}) {
        profile(dir, value);
        CHECK(served(call(core, {{"cmd", "guide_get"}, {"id", "MAIN"}}), "en", false, false));
    }
}

void odd_cards(Core& core, const fs::path& dir) {
    // A current mark over a card that can't be read; a card for no English page.
    const std::string broken = "PAGE EMCON\nTITLE EMCON\nBEGIN_TEXT\nno end\n";
    const std::string orphan = "PAGE ORPHAN\nTITLE Orphan\nBEGIN_TEXT\nx\nEND\n";
    build(dir / "build", {{"MAIN", kMain}, {"EMCON", kPlain}},
          {{"EMCON", marked(kPlain, broken)}, {"ORPHAN", marked(orphan, orphan)}});
    profile(dir, "new:ste");
    fs::remove_all(core.guide_dir());
    JsonValue r = call(core, {{"cmd", "guide_get"}, {"id", "EMCON"}});
    CHECK(ok(r) && served(r, "en", true, false) && str(sub(r, "page"), "text") == "Nothing is sent.");
    r = call(core, {{"cmd", "guide_get"}, {"id", "ORPHAN"}});
    CHECK(ok(r) && is_bool(r, "found", false) && str(sub(r, "page"), "id") == "MAIN" && served(r, "en", true, false));
    CHECK(!row(call(core, {{"cmd", "guide_list"}}), "ORPHAN"));
    // With no MAIN page there is no page, and no members.
    build(dir / "build", {{"EMCON", kPlain}}, {});
    r = call(core, {{"cmd", "guide_help"}, {"screen", "NO-PAGE"}});
    CHECK(ok(r) && !r.get("page") && no_members(r));
}

// A card written from English that the box holds and the program was not built
// with: only the digest passed to the guide can tell that it is current. Both
// the message core's path and the ALE side's must pass it.
void digest_on_the_box(Core& core, const fs::path& dir) {
    std::string newer = kMain;
    newer.replace(newer.find("your call."), 10, "your call and the time.");
    build(dir / "build", {{"MAIN", kMain}}, {{"MAIN", marked(newer, kMainSte)}});
    profile(dir, "new:ste");
    fs::remove_all(core.guide_dir());
    const Cards get = {{"cmd", "guide_get"}, {"id", "MAIN"}};
    CHECK(served(call(core, get), "en", true, true));
    CHECK(served(ale(core, get), "en", true, true));
    CHECK(ok(call(core, {{"cmd", "guide_page_put"}, {"text", newer}})));
    CHECK(served(call(core, get), "ste", false, false));
    CHECK(served(ale(core, get), "ste", false, false));
    CHECK(ok(call(core, {{"cmd", "guide_page_reset"}, {"id", "MAIN"}})));
    CHECK(served(call(core, get), "en", true, true));
}

// Before the call is set: the built-in pages, in the profile's language.
void setup_mode(const fs::path& dir) {
    build(dir / "build", {{"MAIN", kMain}}, {{"MAIN", marked(kMain, kMainSte)}});
    profile(dir, "new:ste");
    const fs::path box = dir / "setup";
    fs::create_directories(box);
    std::string call_set;
    const JsonValue r = parsed(first_start::handle(box.string(), static_cast<int64_t>(std::time(nullptr)),
                                                   line_of({{"cmd", "guide_get"}, {"id", "MAIN"}}), &call_set));
    CHECK(ok(r) && served(r, "ste", false, false) && str(sub(r, "page"), "title") == "Primary screen");
}

}  // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / ("pna_guide_language_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        Core core(CoreConfig{"TEST-APA", (dir / "g.db").string(), 3, 1, true}, std::make_unique<LoopbackModem>(0));
        core.set_services(test_services());
        core.start();
        vectors(core, dir);
        words_and_keys(core, dir);
        odd_cards(core, dir);
        digest_on_the_box(core, dir);
        core.stop();
    }
    setup_mode(dir);
    fs::remove_all(dir);
    return check::report("test_guide_language");
}
