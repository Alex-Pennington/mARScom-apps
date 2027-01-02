// The rules of a service stay in its module, not in src/ (msg_form.h). This
// test links the program's sources with its own rules that know nothing beyond
// ACP, in place of the built-in module. A departure from ACP that returns to
// src/ is then still taken on reading, or still written, and fails here. The
// link fails if src/ needs anything of a module but built_in_rules() and
// built_in_modules().
#include "../src/acp126.h"
#include "../src/acp127.h"
#include "../src/acp201.h"
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/filemsg.h"
#include "../src/json.h"
#include "../src/keys.h"
#include "../src/loopback_modem.h"
#include "../src/ops.h"
#include "../src/station.h"
#include "services_fixture.h"
#include "../src/cipher_slot.h"
#include "../src/codress.h"
#include "../src/compose.h"
#include "../src/digest.h"
#include "../src/msg_form.h"
#include "../src/received.h"
#include "check.h"

#include "../src/crypto.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <unistd.h>
#include <string>
#include <vector>

namespace {

struct AcpOnly : pna::msgform::Rules {};

std::string message(const std::string& to, const std::string& line3, const std::string& line5,
                    const std::string& after) {
    return "VZCZCABC001\nRR " + to + "\n" + line3 + "\n" + line5 +
           "\nFM TESTA\nTO TESTB\nBT\nUNCLAS\nTEST\nBT\n" + after + "NNNN";
}

}  // namespace

namespace pna {
namespace msgform {
const Rules& built_in_rules() {
    static const AcpOnly rules;
    return rules;
}
const std::vector<Module>& built_in_modules() {
    static const std::vector<Module> none;
    return none;
}
}  // namespace msgform
}  // namespace pna

namespace {

bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

bool is_16l(const std::string& id) { return id.compare(0, 3, "16L") == 0; }

// What src/ composes and builds with no rules beyond ACP: no 16L form, no
// "#" serial, no digest line, and none of the other departures.
void writing() {
    using namespace pna;
    std::string err;

    // describe: ACP's procedures only.
    for (auto& p : compose::procedures()) CHECK(!is_16l(p.id));
    for (auto& t : compose::templates()) {
        CHECK(!is_16l(t.procedure));
        for (auto& p : t.procedures) CHECK(!is_16l(p));
    }
    for (auto& k : msgform::built_in_rules().markings()) CHECK(std::string(k.name) != "UNCLAS FOUO");
    CHECK(!acp127::find_marking("UNCLAS FOUO", msgform::built_in_rules()));
    CHECK(msgform::built_in_rules().marking_words({"UNCLAS", "FOUO"}) == 1);
    compose::Context ctx;
    ctx.station = "UHAAAAA";
    ctx.now = 1795348800;
    ctx.channel_designator = "ABC";
    for (auto& f : compose::form("SVC", "", ctx, &err)) {
        CHECK(!has(f.hint, "#") && !has(f.example, "#"));
        if (f.key == "wrap") CHECK(f.def == "Y");
    }
    CHECK(compose::form("GENADMIN_SIMPLE", "16L_P2P_FULL", ctx, &err).empty());

    // write and seal.
    const compose::Draft d{"GENADMIN_SIMPLE",
                           "ACP127_PLAINDRESS",
                           {{"routing", "UHBBBBB"},
                            {"originator", "UHAAAAA"},
                            {"from", "UHAAAAA/TEST ONE"},
                            {"to", "UHBBBBB/TEST TWO"},
                            {"msgid_from", "TEST ONE"},
                            {"subj", "TEST"},
                            {"remarks", "TEST"}}};
    const compose::Result r = compose::check(d, ctx);
    CHECK(r.ready);
    CHECK(has(r.message, "DE UHAAAAA 1 "));
    CHECK(!has(r.message, "#"));
    CHECK(!has(r.message, "[DIGEST:"));
    CHECK(digest::append(r.message) == r.message);
    // A bare VZCZC: the form has no channel letters, and ACP asks for them.
    compose::Draft bare = d;
    bare.values["channel"] = "";
    CHECK(!compose::check(bare, ctx).ready);

    acp127::Message m;
    m.channel = "ABC";
    m.routing = {"UHBBBBB"};
    m.originator_ri = "UHAAAAA";
    m.station_serial = "12";
    m.from.plain = "TEST ONE";
    m.to = {acp127::Address{"UHBBBBB", "TEST TWO"}};
    m.text = "\nTEST";
    m.mars_fl3 = true;
    const std::string built = acp127::build(m, &err, msgform::built_in_rules());
    CHECK(has(built, "DE UHAAAAA 12 ") && !has(built, "#"));
    m.channel.clear();
    CHECK(acp127::build(m, &err, msgform::built_in_rules()).empty());
    m.channel = "ABC";
    m.originator_ri = "AAR4XX";
    CHECK(acp127::build(m, &err, msgform::built_in_rules()).empty());

    acp126::Message a;
    a.channel = "ABC";
    a.calls = {"UHBBBBB"};
    a.station = "UHAAAAA";
    a.text = "TEST";
    a.unclas_line = false;
    const std::string call = acp126::build(a, &err, msgform::built_in_rules());
    CHECK(!call.empty() && !has(call, "VZCZC"));
    CHECK(has(call, "UNCLAS"));
    a.procedure = acp126::Message::Procedure::Plaindress;
    a.from.plain = "TEST ONE";
    a.to = {acp127::Address{"UHBBBBB", "TEST TWO"}};
    CHECK(acp126::build(a, &err, msgform::built_in_rules()).empty());

    // Codress: the key indicator in the text, not on format line 5, and no
    // digest line.
    std::string cod;
    CHECK(codress::encipher(r.message, "QXR01", crypto::random_bytes(32), cod, &err));
    CHECK(has(cod, "BT\r\r\nQXR01\r\r\n") && !has(cod, "Z NOV 2026 QXR01") && !has(cod, "[DIGEST:"));
}

// The ACP messages the default rules write, compared with tests/golden-acp.
// Every call and routing indicator is invented.
std::map<std::string, std::string> g_golden;

void golden(const std::string& file, const std::string& name, const std::string& bytes) {
    g_golden[file] += "### " + name + " [" + std::to_string(bytes.size()) + " bytes]\n" + bytes + "\n";
}

void compare_golden(const char* record) {
    for (auto& [name, now] : g_golden) {
        if (record) {
            std::ofstream(std::string(record) + "/" + name, std::ios::binary) << now;
            continue;
        }
        std::ifstream in(std::string(PNA_SOURCE_DIR) + "/tests/golden-acp/" + name, std::ios::binary);
        const std::string was(std::istreambuf_iterator<char>(in), {});
        if (was != now) std::cout << "golden file differs: " << name << "\n";
        CHECK(was == now);
    }
}

pna::acp127::Message sample() {
    pna::acp127::Message m;
    m.channel = "ABC";
    m.channel_serial = 7;
    m.routing = {"UHBBBBB"};
    m.originator_ri = "UHAAAAA";
    m.station_serial = "12";
    m.filing_day = 2;
    m.filing_minute = 9;
    m.dtg = pna::acp127::Dtg{2, 0, 9, 'Z', 11, 2026};
    m.from.plain = "TEST ONE";
    m.to = {pna::acp127::Address{"UHBBBBB", "TEST TWO"}};
    m.text = "TEST MESSAGE";
    return m;
}

// The message built with the default rules, checked, read back by the default
// reader and recorded.
std::string built(const std::string& file, const std::string& name, const pna::acp127::Message& m,
                  pna::acp127::Message* back = nullptr) {
    using namespace pna;
    std::string err;
    const std::string out = acp127::build(m, &err, msgform::built_in_rules());
    if (out.empty()) std::cout << name << ": " << err << "\n";
    CHECK(!out.empty());
    acp127::Message r;
    const bool read = acp127::parse(out, r, &err, msgform::built_in_rules(), msgform::built_in_rules().markings());
    if (!read) std::cout << name << " read back: " << err << "\n";
    CHECK(read);
    golden(file, name, out);
    if (back) *back = r;
    return out;
}

// 138.a: five spaces in line 1, with and without a security prosign.
void line1() {
    using namespace pna;
    acp127::Message m = sample();
    CHECK(has(built("line1.txt", "UNCLAS", m), "VZCZCABC007     UU\r\r\n"));
    m.marking = "UNCLAS EFTO";
    CHECK(has(built("line1.txt", "UNCLAS EFTO", m), "VZCZCABC007     \r\r\n"));
    m.automatic = false;
    CHECK(has(built("line1.txt", "UNCLAS EFTO, manual", m), "VV   ABC007     \r\r\n"));
}

pna::compose::Result composed(const std::map<std::string, std::string>& changes) {
    using namespace pna;
    compose::Context ctx;
    ctx.station = "UHAAAAA";
    ctx.now = 1795348800;
    compose::Draft d{"GENADMIN_SIMPLE",
                     "ACP127_PLAINDRESS",
                     {{"channel", "ABC"},
                      {"routing", "UHBBBBB"},
                      {"originator", "UHAAAAA"},
                      {"from", "UHAAAAA/TEST ONE"},
                      {"to", "UHBBBBB/TEST TWO"},
                      {"msgid_from", "TEST ONE"},
                      {"subj", "TEST"},
                      {"remarks", "TEST"}}};
    for (auto& kv : changes) d.values[kv.first] = kv.second;
    return compose::check(d, ctx);
}

// 203.e: H or U in the transmission identification is advised against, and
// sent all the same.
void channel_letters() {
    for (const char* letters : {"ABH", "UBC"}) {
        const pna::compose::Result r = composed({{"channel", letters}});
        CHECK(r.ready);
        bool advised = false;
        for (auto& i : r.issues)
            if (i.field == "channel") advised = i.level == "tip";
        CHECK(advised);
    }
    for (auto& i : composed({}).issues) CHECK(i.field != "channel");
}

// 204.c: a routing indicator appears once in format line 2.
void routing_once() {
    using namespace pna;
    acp127::Message m = sample();
    m.routing = {"UHBBBBB", "UHCCCCC", "UHBBBBB"};
    CHECK(has(built("routing.txt", "a repeated indicator", m), "RR UHBBBBB UHCCCCC\r\r\n"));
}

// 205.a: plain language and call signs do not go together in the address
// component.
void designators() {
    using namespace pna;
    std::string err;
    acp127::Message m = sample();
    m.from = {"", "AAR4XX"};
    m.to = {{"UHBBBBB", "AAR4XY"}};
    built("addresses.txt", "call signs", m);
    m.to = {{"UHBBBBB", "TEST TWO"}};
    CHECK(acp127::build(m, &err, msgform::built_in_rules()).empty() && has(err, "205.a"));
    m.from = {"", "TEST ONE"};
    m.info = {{"", "AAR4XY"}};
    CHECK(acp127::build(m, &err, msgform::built_in_rules()).empty() && has(err, "205.a"));
    m.info = {{"UHCCCCC", ""}};
    built("addresses.txt", "plain language and a routing indicator", m);
}

// 201.b, 138.e, 210.a: text goes and comes back as written, a table with it.
const char* kTable =
    "\nFOR TEST ONE  FROM TEST TWO\n\n\nNR   GRADE      FOR ASG\n\n1    E2         TEST ONE\n"
    "                BY/TO\n5    E3         TEST TWO";

void as_written() {
    using namespace pna;
    acp127::Message m = sample(), r;
    m.text = kTable;
    built("text.txt", "a table", m, &r);
    CHECK(r.text == kTable);
    m.text = std::string("\nLEAD  \n\n") + "  INDENTED\n\nEND";
    built("text.txt", "empty lines and indents", m, &r);
    CHECK(r.text == "\nLEAD\n\n  INDENTED\n\nEND");
    // 138.f: only a line over 69 is cut, at a space.
    const std::string long_line = std::string("A  B ") + std::string(60, 'C') + "  DDDD  E";
    m.text = "\n" + long_line;
    built("text.txt", "a long line", m, &r);
    CHECK(r.text == "\nA  B " + std::string(60, 'C') + "\nDDDD  E");
    m.text = "\n\n  ";
    std::string err;
    CHECK(acp127::build(m, &err, msgform::built_in_rules()).empty() && has(err, "no text"));

    compose::Result c = composed({{"remarks", "COL  ONE\n\nCOL  TWO"}});
    CHECK(c.ready && has(c.message, "COL  ONE\r\r\n\r\r\nCOL  TWO"));

    acp126::Message a;
    a.calls = {"UHBBBBB"};
    a.station = "UHAAAAA";
    a.text = "NR   GRADE\n\n1    E2";
    const std::string sent = acp126::build(a, &err, msgform::built_in_rules());
    CHECK(has(sent, "UNCLAS\r\r\nNR   GRADE\r\r\n\r\r\n1    E2\r\r\nBT"));
    golden("acp126.txt", "a table", sent);
}

std::string lines_of_text(int n) {
    std::string s = "\n";
    for (int i = 1; i <= n; ++i) s += (i > 1 ? "\n" : "") + std::string("LINE ") + std::to_string(i) + ".";
    return s;
}

int count(const std::string& s, const std::string& part) {
    int n = 0;
    for (size_t at = s.find(part); at != std::string::npos; at = s.find(part, at + 1)) ++n;
    return n;
}

// 208.a to 208.d: pages of 20 lines from format line 5.
void long_messages() {
    using namespace pna;
    std::string err;
    acp127::Message m = sample(), r;
    // Format lines 5 to 7, BT and the marking make 5 lines: 15 more fit.
    m.text = lines_of_text(15);
    CHECK(!has(built("pages.txt", "20 lines, one page", m, &r), "PAGE"));
    CHECK(r.text == m.text);
    m.text = lines_of_text(16);
    CHECK(has(built("pages.txt", "21 lines", m, &r),
              "LINE 15.\r\r\n\n\n\nPAGE 2 UHAAAAA 12 UNCLAS\r\r\nLINE 16.\r\r\nBT\r\r\n"));
    CHECK(r.text == m.text);
    m.marking = "SECRET";
    m.text = lines_of_text(50);
    const std::string three = built("pages.txt", "three pages, SECRET", m, &r);
    CHECK(has(three, "PAGE 2 UHAAAAA 12 S E C R E T\r\r\n"));
    CHECK(has(three, "PAGE 3 UHAAAAA 12 S E C R E T\r\r\n"));
    CHECK(r.text == m.text && r.marking == "SECRET");
    // An empty line at the head of a page is kept.
    m = sample();
    m.text = lines_of_text(15) + "\n\nAFTER";
    built("pages.txt", "an empty line at a page break", m, &r);
    CHECK(r.text == m.text);

    // 208.e to 208.g: five pages of text to a transmission; each section its
    // own serial and group count, the same date-time group.
    m = sample();
    m.text = lines_of_text(114);
    CHECK(count(built("pages.txt", "six pages", m, &r), "PAGE ") == 5);
    CHECK(r.text == m.text);
    m.text = lines_of_text(260);
    m.line10 = "GR 520";
    CHECK(acp127::build(m, &err, msgform::built_in_rules()).empty() && has(err, "3 transmission sections"));
    const std::vector<std::string> parts = acp127::build_sections(m, &err, msgform::built_in_rules());
    CHECK(parts.size() == 3);
    std::string all;
    for (size_t i = 0; i < parts.size(); ++i) {
        golden("sections.txt", "section " + std::to_string(i + 1), parts[i]);
        CHECK(acp127::parse(parts[i], r, &err, msgform::built_in_rules(), msgform::built_in_rules().markings()));
        CHECK(r.station_serial == std::to_string(12 + i) && r.channel_serial == static_cast<int>(7 + i));
        CHECK(r.dtg == m.dtg && r.filing_minute == 9);
        CHECK(count(parts[i], "PAGE ") <= 5);
        const std::string label = i < 2 ? "SECTION " + std::to_string(i + 1) + " OF 3\n" : "FINAL SECTION OF 3\n";
        CHECK(r.text.compare(0, label.size(), label) == 0);
        std::string body = r.text.substr(label.size());
        all += "\n" + body;
        CHECK(r.line10 == "GR " + std::to_string(2 * (count(body, "\n") + 1)));
    }
    CHECK(all == m.text);

    // Codress: pages after encipherment, with no marking.
    m = sample();
    m.off_line = true;
    m.text = lines_of_text(150);
    const std::string clear = acp127::build(m, &err, msgform::built_in_rules());
    CHECK(!clear.empty() && !has(clear, "PAGE"));
    std::string cod, back;
    const std::string key = crypto::random_bytes(32);
    CHECK(codress::encipher(clear, "QXR01", key, cod, &err));
    CHECK(has(cod, "\r\r\n\n\n\nPAGE 2 UHAAAAA 12\r\r\n"));
    // The key indicator heads the text; the page lines are passed over.
    CHECK(has(cod, "BT\r\r\nQXR01\r\r\n"));
    CHECK(codress::is_codress(cod));
    CHECK(codress::decipher(cod, key, back, &err));
    CHECK(back == clear);
    // ACP 126(C) 409 and 410.
    acp126::Message a;
    a.calls = {"UHBBBBB"};
    a.station = "UHAAAAA";
    a.serial = 6;
    a.text = lines_of_text(30).substr(1);
    acp126::Message got;
    const std::string two = acp126::build(a, &err, msgform::built_in_rules());
    CHECK(has(two, "PAGE 2 UHAAAAA NR 006 UNCLAS\r\r\n"));
    golden("acp126.txt", "two pages", two);
    CHECK(acp126::parse(two, got, &err, msgform::built_in_rules()) && got.text == a.text && got.serial == 6 && got.station == "UHAAAAA");
    a.procedure = acp126::Message::Procedure::Plaindress;
    a.prec = 'P';
    a.dtg = sample().dtg;
    a.from = {"", "TEST ONE"};
    a.to = {acp127::Address{"", "TEST TWO"}, acp127::Address{"UHCCCCC", ""}};
    a.text = lines_of_text(250).substr(1);
    const std::vector<std::string> secs = acp126::build_sections(a, &err, msgform::built_in_rules());
    CHECK(secs.size() == 3);
    all.clear();
    for (size_t i = 0; i < secs.size(); ++i) {
        golden("acp126.txt", "section " + std::to_string(i + 1), secs[i]);
        CHECK(acp126::parse(secs[i], got, &err, msgform::built_in_rules()));
        CHECK(got.serial == static_cast<int>(6 + i) && got.from == a.from && got.to == a.to && got.prec == 'P');
        all += (i ? "\n" : "") + got.text.substr(got.text.find('\n') + 1);
    }
    CHECK(all == a.text);
}

// ACP 126(C) 202.x(2): a serial number for each called station, in the order
// of the call.
void multiple_call() {
    using namespace pna;
    std::string err;
    acp126::Message a, got;
    a.calls = {"UHBBBBB", "UHCCCCC"};
    a.station = "UHAAAAA";
    a.serial = 16;
    a.more_serials = {13};
    a.text = "TEST";
    const std::string sent = acp126::build(a, &err, msgform::built_in_rules());
    CHECK(has(sent, "UHBBBBB UHCCCCC DE UHAAAAA NR 016 NR 013\r\r\n"));
    golden("acp126.txt", "a multiple call", sent);
    CHECK(acp126::parse(sent, got, &err, msgform::built_in_rules()) && got.calls == a.calls && got.serial == 16 && got.more_serials == a.more_serials);
    a.more_serials.clear();
    a.text = lines_of_text(150).substr(1);
    const std::vector<std::string> secs = acp126::build_sections(a, &err, msgform::built_in_rules());
    CHECK(secs.size() == 2 && has(secs[0], "NR 016 NR 017") && has(secs[1], "NR 018 NR 019"));
}

// The default reader: what the default writer makes, and what another station
// that follows the editions would send.
pna::received::Message read_as(const std::string& raw, const char* procedure) {
    using namespace pna;
    received::Message m;
    std::string err;
    const bool ok = received::parse(raw, m, &err);
    if (!ok) std::cout << "not read: " << err << "\n" << raw << "\n";
    CHECK(ok);
    CHECK(received::procedure(m) == procedure);
    CHECK(received::format_of(raw) == procedure);
    for (auto& w : m.warnings) std::cout << "warning: " << w << "\n";
    CHECK(m.warnings.empty());
    return m;
}

// ACP 126(C) 301.a: call signs are station designations, and they hold digits.
// Every call here is invented. ACP 127 204.a still takes letters only (main).
void call_signs() {
    using namespace pna;
    std::string err;
    acp126::Message a, got;
    a.calls = {"XX1AAA"};
    a.station = "XX2BBB";
    a.serial = 5;
    a.dtg = acp127::Dtg{2, 0, 9, 'Z', 11, 2026};
    a.text = "TEST MESSAGE";
    const std::string simple = acp126::build(a, &err, msgform::built_in_rules());
    CHECK(has(simple, "XX1AAA DE XX2BBB NR 005\r\r\n"));
    golden("callsigns.txt", "simple", simple);
    CHECK(acp126::parse(simple, got, &err, msgform::built_in_rules()) && got.calls == a.calls && got.station == a.station);
    received::Message r = read_as(simple, "ACP126_SIMPLE");
    CHECK(r.routing == a.calls && r.originator == "XX2BBB");

    // Several called, one of them a tactical call that starts with a figure.
    a.calls = {"5G7", "PQ6", "XX1AAA"};
    a.more_serials = {6, 7};
    const std::string several = acp126::build(a, &err, msgform::built_in_rules());
    CHECK(has(several, "5G7 PQ6 XX1AAA DE XX2BBB NR 005 NR 006 NR 007"));
    golden("callsigns.txt", "a multiple call", several);
    r = read_as(several, "ACP126_SIMPLE");
    CHECK(r.routing == a.calls);

    a.procedure = acp126::Message::Procedure::Plaindress;
    a.calls = {"XX1AAA"};
    a.more_serials.clear();
    a.from = {"XX2BBB", ""};
    a.to = {acp127::Address{"XX1AAA", ""}};
    const std::string plain = acp126::build(a, &err, msgform::built_in_rules());
    CHECK(has(plain, "FM XX2BBB\r\r\nTO XX1AAA\r\r\n"));
    golden("callsigns.txt", "plaindress", plain);
    CHECK(acp126::parse(plain, got, &err, msgform::built_in_rules()) && got.calls == a.calls && got.station == a.station);
    read_as(plain, "ACP126_PLAINDRESS");

    // Neither figures alone nor a mark of punctuation makes a call sign.
    for (const char* bad : {"1234", "XX1-A", "X1", "xx1aaa"}) {
        acp126::Message b = a;
        b.calls = {bad};
        CHECK(acp126::build(b, &err, msgform::built_in_rules()).empty());
        CHECK(!received::parse(std::string(bad) + " DE XX2BBB NR 001\r\nBT\r\nUNCLAS\r\nTEST\r\nBT\r\nNNNN", r, &err));
    }
    // ACP 127 does not take a call sign (204.a).
    acp127::Message m = sample();
    m.routing = {"XX1AAA"};
    CHECK(acp127::build(m, &err, msgform::built_in_rules()).empty());
    CHECK(!received::parse("VZCZCABC001\nRR XX1AAA\nDE UHAAAAA 12 02/0009Z\nBT\nUNCLAS\nTEST\nBT\nNNNN", r, &err));

    // The composed forms, checked and read back.
    compose::Context ctx;
    ctx.station = "XX2BBB";
    ctx.now = 1795348800;
    for (const char* proc : {"ACP126_SIMPLE", "ACP126_PLAINDRESS"}) {
        std::map<std::string, std::string> values = {{"calls", "XX1AAA PQ6"}, {"to_station", "XX1AAA"},
                                                     {"msgid_from", "TEST ONE"}, {"subj", "TEST"},
                                                     {"remarks", "TEST"}};
        if (std::string(proc) == "ACP126_PLAINDRESS") {
            values["from"] = "XX2BBB";
            values["to"] = "XX1AAA";
        }
        const compose::Result c = compose::check({"GENADMIN_SIMPLE", proc, values}, ctx);
        for (auto& i : c.issues)
            if (i.level == "error") std::cout << proc << ": " << i.field << ": " << i.text << "\n";
        CHECK(c.ready);
        if (!c.ready) continue;
        golden("callsigns.txt", std::string("composed ") + proc, c.message);
        read_as(c.message, proc);
    }
    const compose::Result no = compose::check(
        {"GENADMIN_SIMPLE", "ACP127_PLAINDRESS",
         {{"routing", "XX1AAA"}, {"originator", "UHAAAAA"}, {"from", "UHAAAAA/TEST ONE"}, {"to", "UHBBBBB/TEST TWO"},
          {"msgid_from", "TEST ONE"}, {"subj", "TEST"}, {"remarks", "TEST"}, {"channel", "ABC"}}},
        ctx);
    CHECK(!no.ready);
}

void reading() {
    using namespace pna;
    std::string err;
    acp127::Message m = sample();
    m.text = "\nFIRST LINE\n\n  SECOND";
    received::Message r = read_as(acp127::build(m, &err, msgform::built_in_rules()), "ACP127_PLAINDRESS");
    CHECK(r.originator == "UHAAAAA" && r.serial == "12" && r.time_filed == "02/0009Z" && r.class_line == "UNCLAS");
    CHECK(r.channel == "ABC" && r.channel_serial == 7 && r.prec == 'R' && r.has_dtg && r.dtg == m.dtg);
    CHECK(received::text_of(r) == "FIRST LINE\n\n  SECOND");
    m.marking = "UNCLAS EFTO";
    m.automatic = false;
    CHECK(read_as(acp127::build(m, &err, msgform::built_in_rules()), "ACP127_PLAINDRESS").class_line == "UNCLAS EFTO");

    // ACP 127(G) 145 and example 217: abbreviated plaindress, no FM or TO; a
    // Julian filing time (115); "GR9".
    r = read_as(
        "VZCZCABC008     UU\r\r\nRR UHBBBBB\r\r\nDE UHAAAAA 134 2111145\r\r\nZNR UUUUU\r\r\n"
        "R 291131Z MAR\r\r\nBT\r\r\nUNCLAS WHAT IS THE TIME OF\r\r\nARRIVAL\r\r\nBT\r\r\n\n\n\nNNNN",
        "ACP127_PLAINDRESS");
    CHECK(r.time_filed == "2111145" && r.to.empty() && r.text.size() == 2);
    // No date-time group and no filing time (405.b).
    r = read_as("VZCZCABC009     UU\nRR UHBBBBB\nDE UHAAAAA 13\nBT\nUNCLAS SVC ZBO\nBT\nNNNN",
                "ACP127_PLAINDRESS");
    CHECK(!r.has_dtg && r.class_line == "UNCLAS SVC" && received::text_of(r) == "ZBO");

    // ACP 126, as the default writer makes it.
    acp126::Message a;
    a.calls = {"UHBBBBB"};
    a.station = "UHAAAAA";
    a.serial = 6;
    a.text = "TEST";
    r = read_as(acp126::build(a, &err, msgform::built_in_rules()), "ACP126_SIMPLE");
    CHECK(r.originator == "UHAAAAA" && r.serial == "006" && received::text_of(r) == "TEST");
    a.procedure = acp126::Message::Procedure::Plaindress;
    a.prec = 'P';
    a.dtg = sample().dtg;
    a.from = {"", "TEST ONE"};
    a.to = {acp127::Address{"", "TEST TWO"}};
    r = read_as(acp126::build(a, &err, msgform::built_in_rules()), "ACP126_PLAINDRESS");
    CHECK(r.prec == 'P' && r.from.plain == "TEST ONE" && r.to.size() == 1);
    // ACP 126(C) 404.e and 404.c: the call serves as the address, no NR; the
    // prosign against the group.
    r = read_as("     \r\r\n0735Z\r\r\nUHBBBBB DE UHAAAAA\r\r\nBT\r\r\nUNCLAS\r\r\nTHE CALL SERVES\r\r\nBT\r\r\n0735Z\r\r\n\nNNNN",
                "ACP126_SIMPLE");
    CHECK(r.serial.empty() && received::text_of(r) == "THE CALL SERVES");
    r = read_as("UHBBBBB\nDE UHAAAAA NR 120\nP022320Z MAR\nFM TEST ONE\nTO TEST TWO\nBT\nUNCLAS\nTEXT\nBT\nNNNN",
                "ACP126_PLAINDRESS");
    CHECK(r.prec == 'P' && r.has_dtg);
    received::Message bad;
    CHECK(!received::parse("UHBBBBB DE UHAAAAA\nBT\nUNCLAS\nCUT OFF", bad, &err));
    CHECK(!received::parse("JUST SOME WORDS", bad, &err));

    // 208.e to 208.g: sections are recognised, and joined in any order.
    m = sample();
    m.text = lines_of_text(260);
    const std::vector<std::string> parts = acp127::build_sections(m, &err, msgform::built_in_rules());
    std::vector<received::Message> got;
    for (size_t i : {size_t(2), size_t(0), size_t(1)}) got.push_back(read_as(parts[i], "ACP127_PLAINDRESS"));
    CHECK(got[0].section == 3 && got[0].sections == 3 && got[1].section == 1);
    CHECK(received::same_message(got[0], got[1]));
    received::Message whole;
    CHECK(received::join(got, whole, &err));
    CHECK("\n" + received::text_of(whole) == m.text && whole.sections == 0);
    got.pop_back();
    CHECK(!received::join(got, whole, &err) && has(err, "missing"));

    // ACP 201(A) 313 to 316: chat.
    acp201::Chat c;
    CHECK(acp201::parse("All de XJ // Sitreps required by 1200Z// CHA Ack K", c, &err, false));
    CHECK(c.from == "XJ" && c.text == "Sitreps required by 1200Z" && c.instructions == "CHA Ack" && c.hour == -1);
    CHECK(acp201::parse("XJ de CHA // R +", c, &err, false) && c.text == "R" && c.over);
    CHECK(acp201::parse("ORS/ANZ de XJ // INT SITREP // 2305Z K", c, &err, false) && c.hour == 23 && c.minute == 5);
    // The program passes acp201::parse timed, whatever the service: one "//"
    // is no chat to it.
    CHECK(received::format_of("XJ de CHA // R +").empty());
    CHECK(!acp201::parse("XJ de CHA // R", c, &err, false));
}

std::vector<std::string> ciphered(const std::string& clear, const std::string& key) {
    std::vector<std::string> out;
    std::string err;
    const bool ok = pna::codress::encipher_sections(*pna::cipher::Slot::builtin(), clear, "QXR01", key, out, &err);
    if (!ok) std::cout << "encipher: " << err << "\n";
    CHECK(ok);
    return out;
}

// Codress and its sections (208.e.(2) and (3)) round-trip with the PN cipher.
void codress_messages() {
    using namespace pna;
    std::string err, back;
    const std::string key = crypto::random_bytes(32);
    auto slot = cipher::Slot::builtin();
    for (int lines : {1, 90, 400, 900, 2500}) {
        acp127::Message m = sample();
        m.off_line = true;
        m.text = lines_of_text(lines);
        const std::string clear = acp127::build(m, &err, msgform::built_in_rules());
        const std::vector<std::string> out = ciphered(clear, key);
        CHECK((out.size() > 1) == (lines >= 900));
        std::vector<std::string> shuffled(out.rbegin(), out.rend());
        for (size_t i = 0; i < out.size(); ++i) {
            const received::Message r = read_as(out[i], "ACP127_CODRESS");
            CHECK(r.enciphered && r.key_indicator == "QXR01" && r.from.plain.empty() && r.to.empty());
            CHECK(r.serial == std::to_string(12 + i) && r.channel_serial == static_cast<int>(7 + i) && r.dtg == m.dtg);
            CHECK(count(out[i], "PAGE ") <= 5);
            if (out.size() == 1) continue;
            CHECK(r.section == static_cast<int>(i) + 1 && r.sections == static_cast<int>(out.size()));
            CHECK(r.part == r.section && r.parts == r.sections);
        }
        CHECK(codress::decipher_sections(*slot, shuffled, key, back, &err, msgform::built_in_rules()));
        CHECK(back == clear);
        if (out.size() == 1) {
            CHECK(codress::decipher(out[0], key, back, &err) && back == clear);
        } else {
            CHECK(has(out[0], "BT\r\r\nSECTION 1 OF ") && has(out[0], " PART ONE OF "));
            CHECK(has(out.back(), "BT\r\r\nFINAL SECTION OF ") && has(out.back(), " FINAL PART OF "));
            std::string one;
            CHECK(!codress::encipher(clear, "QXR01", key, one, &err) && has(err, "208.e"));
            shuffled.pop_back();
            CHECK(!codress::decipher_sections(*slot, shuffled, key, back, &err, msgform::built_in_rules()));
        }
    }
    // "GRn", as the edition's examples write format line 10.
    std::string one = ciphered(acp127::build(sample(), &err, msgform::built_in_rules()), key)[0];
    one.erase(one.find("\r\r\nGR ") + 5, 1);
    CHECK(codress::decipher(one, key, back, &err) && back == acp127::build(sample(), &err, msgform::built_in_rules()));
}

// The send calls of the API under these rules, with more than one
// transmission section and more than one NR.
using Fields = std::vector<std::pair<std::string, std::string>>;

pna::JsonValue call(pna::Core& core, const Fields& fields) {
    pna::JsonWriter w;
    w.begin_object();
    for (auto& kv : fields) w.field(kv.first.c_str(), kv.second);
    w.end_object();
    pna::JsonValue v;
    const std::string reply = pna::ApiServer::handle(core, w.str());
    pna::parse_json(reply, v);
    const pna::JsonValue* ok = v.get("ok");
    if (!ok || !ok->b) std::cout << fields[0].second << ": " << reply.substr(0, 600) << "\n";
    CHECK(ok && ok->b);
    return v;
}

std::string text_field(const pna::JsonValue& v, const char* k) {
    const pna::JsonValue* x = v.get(k);
    return x ? x->s : std::string();
}

// The bodies of the messages a send queued.
std::vector<std::string> queued(pna::Core& core, const pna::JsonValue& v) {
    std::vector<std::string> out;
    const pna::JsonValue* ids = v.get("ids");
    CHECK(ids && ids->arr.size() > 1);
    if (!ids) return out;
    for (auto& id : ids->arr) {
        auto m = core.get(id.s);
        CHECK(m);
        if (m) out.push_back(m->body);
    }
    return out;
}

// The sections read back, their serials all different, joined.
std::string joined_sections(const std::vector<std::string>& bodies) {
    using namespace pna;
    std::vector<received::Message> parts;
    std::set<std::string> serials;
    std::string err;
    for (auto it = bodies.rbegin(); it != bodies.rend(); ++it) {
        received::Message m;
        CHECK(received::parse(*it, m, &err));
        serials.insert(m.serial);
        parts.push_back(m);
    }
    CHECK(serials.size() == bodies.size());
    received::Message whole;
    const bool ok = received::join(parts, whole, &err);
    if (!ok) std::cout << "join: " << err << "\n";
    CHECK(ok);
    return received::text_of(whole);
}

// The fixture's table with encryption, less the forms only a module makes, and
// with no messages.module, so that the test's rules are its rules.
std::shared_ptr<const pna::Services> acp_services() {
    std::ifstream in(test_services_source_dir() + "/mars.json");
    std::string table(std::istreambuf_iterator<char>(in), {});
    for (size_t at; (at = table.find("\"16L_")) != std::string::npos;)
        table.erase(at, table.find('"', table.find(',', at)) - at);
    const std::string named = "\"module\": \"mars\",";
    const size_t p = table.find(named);
    CHECK(p != std::string::npos);
    if (p != std::string::npos) table.erase(p, named.size());
    auto s = pna::Services::from_texts({{"mars", table}}, nullptr);
    CHECK(s && s->find("mars"));
    return s;
}

void send_paths() {
    using namespace pna;
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("pna_form_rules_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        Core core(on_mars_link(CoreConfig{"UHAAAAA", (dir / "a.db").string(), 3, 1, true}),
                  std::make_unique<LoopbackModem>(0));
        core.set_services(acp_services());
        core.set_ops(std::make_shared<Ops>(core.station(), core.db_path()));
        std::string err;
        auto me = std::make_shared<station::Identity>();  // so that compose_send signs
        CHECK(station::make_identity("UHAAAAA", 1795348800, *me, &err));
        core.set_identity(me, (dir / "a.identity").string());
        const std::string text = lines_of_text(260).substr(1);

        // send_acp127.
        const Fields head = {{"service", "mars"}, {"to_station", "UHBBBBB"}, {"channel", "ABC"},    {"routing", "UHBBBBB"},
                             {"originator_ri", "UHAAAAA"}, {"from", "TEST ONE"}, {"to", "UHBBBBB/TEST TWO"}};
        auto with = [&](const std::string& cmd, const Fields& more) {
            Fields f{{"cmd", cmd}};
            f.insert(f.end(), head.begin(), head.end());
            f.insert(f.end(), more.begin(), more.end());
            return f;
        };
        JsonValue v = call(core, with("send_acp127", {{"text", text}}));
        std::vector<std::string> sent = queued(core, v);
        CHECK(sent.size() == 3 && joined_sections(sent) == text);
        CHECK(!call(core, with("send_acp127", {{"text", "SHORT"}})).get("ids"));
        // Full lines: each section still fits one message on the link.
        std::string dense;
        for (int i = 0; i < 300; ++i) dense += (i ? "\n" : "") + std::to_string(1000 + i) + " " + std::string(63, 'X') + ".";
        sent = queued(core, call(core, with("send_acp127", {{"text", "\n" + dense}})));
        CHECK(!sent.empty() && joined_sections(sent) == dense);
        for (const std::string& s : sent) CHECK(s.size() <= kMaxBody);

        // A file in sections, and read back from one of them.
        std::string data;
        for (int i = 0; i < 12000; ++i) data += static_cast<char>(i * 7);
        v = call(core, with("send_file", {{"file_name", "TEST.BIN"}, {"file_b64", filemsg::base64(data)}}));
        CHECK(queued(core, v).size() > 1);
        const pna::JsonValue* ids = v.get("ids");
        if (ids && !ids->arr.empty())
            CHECK(text_field(call(core, {{"cmd", "get_file"}, {"id", ids->arr.back().s}}), "file_b64") ==
                  filemsg::base64(data));

        // send_acp126: two called stations, so two NR to each section.
        v = call(core, {{"cmd", "send_acp126"}, {"service", "mars"}, {"to_station", "UHBBBBB"}, {"calls", "UHBBBBB UHCCCCC"},
                        {"station", "UHAAAAA"}, {"text", text}});
        sent = queued(core, v);
        CHECK(sent.size() == 3 && joined_sections(sent) == text);
        std::set<int> numbers;
        for (const std::string& s : sent) {
            acp126::Message got;
            CHECK(acp126::parse(s, got, &err, msgform::built_in_rules()) && got.more_serials.size() == 1);
            numbers.insert(got.serial);
            if (!got.more_serials.empty()) numbers.insert(got.more_serials[0]);
        }
        CHECK(numbers.size() == 6);

        // compose_send: ACP 127 plaindress, ACP 126, and codress.
        Fields draft = {{"cmd", "compose_send"},   {"template", "GENADMIN_SIMPLE"}, {"procedure", "ACP127_PLAINDRESS"},
                        {"service", "mars"},
                        {"to_station", "UHBBBBB"}, {"channel", "ABC"},              {"routing", "UHBBBBB"},
                        {"originator", "UHAAAAA"}, {"from", "UHAAAAA/TEST ONE"},    {"to", "UHBBBBB/TEST TWO"},
                        {"msgid_from", "TEST ONE"}, {"subj", "TEST"},               {"remarks", text}};
        sent = queued(core, call(core, draft));
        CHECK(sent.size() == 3 && has(joined_sections(sent), "LINE 260."));
        sent = queued(core, call(core, {{"cmd", "compose_send"}, {"service", "mars"},
                                        {"template", "GENADMIN_SIMPLE"}, {"procedure", "ACP126_SIMPLE"}, {"to_station", "UHBBBBB"},
                                        {"calls", "UHBBBBB UHCCCCC"}, {"station", "UHAAAAA"}, {"msgid_from", "TEST ONE"},
                                        {"subj", "TEST"}, {"remarks", text}}));
        CHECK(sent.size() == 3 && has(joined_sections(sent), "LINE 260."));

        auto ring = std::make_shared<keys::Keyring>((dir / "a.keys").string());
        CHECK(ring->load(&err));
        core.set_keyring(ring);
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        keys::Tape tape;
        CHECK(keys::make_tape("TEST NET", now - now % 3600 - 86400, 3, 24, now, tape, &err));
        call(core, {{"cmd", "key_import"}, {"text", keys::format_tape(tape)}});
        CHECK(!ring->for_sending().empty());
        if (!ring->for_sending().empty()) {
            const std::string indicator = ring->for_sending()[0].indicator;
            // Free text is the template codress takes.
            draft[1].second = "FREE_FORM";
            draft[2].second = "ACP127_CODRESS";
            draft.back() = {"text", lines_of_text(2000).substr(1)};
            draft.push_back({"key", indicator});
            v = call(core, draft);
            sent = queued(core, v);
            CHECK(sent.size() > 1);
            std::string key, plain;
            CHECK(ring->receive_key(indicator, key));
            CHECK(codress::decipher_sections(*cipher::Slot::builtin(), sent, key, plain, &err, msgform::built_in_rules()));
            CHECK(has(plain, "LINE 1.") && has(plain, "LINE 2000."));
            for (const std::string& s : sent) {
                std::string part;
                CHECK(codress::decipher(s, key, part, &err));
                const auto sig =
                    station::check_signature(part, [&](const std::string& c) { return core.card_for(c); });
                CHECK(sig.state == "good");
            }
        }

        // net_callup: a long call-up to two stations.
        call(core, {{"cmd", "book_put"}, {"name", "STA-B"}, {"kind", "station"}, {"call", "UHBBBBB"}, {"service", "mars"}});
        call(core, {{"cmd", "book_put"}, {"name", "STA-C"}, {"kind", "station"}, {"call", "UHCCCCC"}, {"service", "mars"}});
        call(core, {{"cmd", "net_open"}, {"name", "TEST NET"}, {"roster", "UHBBBBB,UHCCCCC"}});
        std::string words;
        for (int i = 0; i < 1500; ++i) words += "WORD" + std::to_string(i) + " ";
        v = call(core, {{"cmd", "net_callup"}, {"service", "mars"}, {"text", words}});
        sent = queued(core, v);
        CHECK(sent.size() == 2 && has(joined_sections(sent), "WORD1499"));
        numbers.clear();
        for (const std::string& s : sent) {
            acp126::Message got;
            CHECK(acp126::parse(s, got, &err, msgform::built_in_rules()) && got.calls.size() == 2 && got.more_serials.size() == 1);
            numbers.insert(got.serial);
            if (!got.more_serials.empty()) numbers.insert(got.more_serials[0]);
        }
        CHECK(numbers.size() == 4);
    }
    fs::remove_all(dir);
}

}  // namespace

int main(int argc, char** argv) {
    using namespace pna;
    const char* record = argc == 3 && std::string(argv[1]) == "--record" ? argv[2] : nullptr;
    const std::string line3 = "DE UHAAAAA 12 02/0009Z", line5 = "R 020009Z NOV 2026";
    acp127::Message m;
    std::string err;

    // The message as ACP 127 has it is read.
    CHECK(acp127::parse(message("UHBBBBB", line3, line5, ""), m, &err, msgform::built_in_rules(), msgform::built_in_rules().markings()));
    // 204.a: call signs and tactical calls do not stand for routing indicators.
    CHECK(!msgform::built_in_rules().routing_indicator("AAR4XX"));
    CHECK(!msgform::built_in_rules().routing_indicator("UHAAAAA-OP"));
    CHECK(!acp127::parse(message("AAR4XX", line3, line5, ""), m, &err, msgform::built_in_rules(), msgform::built_in_rules().markings()));
    // No "#0012" serial with a Julian time filed.
    CHECK(!acp127::parse(message("UHBBBBB", "DE UHAAAAA #0012 0330009", line5, ""), m, &err, msgform::built_in_rules(), msgform::built_in_rules().markings()));
    // No digest line, in the reader or the check.
    const std::string digest_line = "[DIGEST:00000000000000000000000000000000]\n";
    CHECK(!acp127::parse(message("UHBBBBB", line3, line5, digest_line), m, &err, msgform::built_in_rules(), msgform::built_in_rules().markings()));
    CHECK(digest::check(message("UHBBBBB", line3, line5, digest_line)) == digest::Check::None);
    CHECK(msgform::built_in_rules().digest(message("UHBBBBB", line3, line5, digest_line)).value.empty());
    // No key indicator on format line 5.
    CHECK(!codress::is_codress("VZCZC\nRR UHBBBBB\n" + line3 + "\n" + line5 + " QXR01\nGR 1\nBT\nABCDEFGH\nBT\nNNNN"));

    writing();
    line1();
    channel_letters();
    routing_once();
    designators();
    as_written();
    long_messages();
    multiple_call();
    call_signs();
    reading();
    codress_messages();
    send_paths();
    compare_golden(record);

    return check::report("test_form_rules");
}
