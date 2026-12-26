// The rules of a service stay in its module, not in src/ (msg_form.h). This
// test links the program's sources with its own rules that know nothing beyond
// ACP, in place of the built-in module. A departure from ACP that returns to
// src/ is then still taken on reading, or still written, and fails here. The
// link fails if src/ needs anything of the module but built_in_rules().
#include "../src/acp126.h"
#include "../src/acp127.h"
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
#include <string>
#include <vector>

namespace {

struct AcpOnly : pna::msgform::Rules {
    bool read(const std::string&, pna::received::Message&, std::string*) const override { return false; }
    std::string procedure(const pna::received::Message&) const override { return ""; }
    std::string key_indicator(const std::vector<std::string>&, size_t,
                              const std::vector<std::string>&) const override {
        return "";
    }
    pna::msgform::Digest digest(const std::string&) const override { return {}; }
    std::string digest_of(const std::string&) const override { return ""; }
    bool repeat_request(const pna::received::Message&, const std::string&,
                        pna::msgform::RepeatRequest&) const override {
        return false;
    }
};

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
    for (auto& k : acp127::markings()) CHECK(std::string(k.name) != "UNCLAS FOUO");
    CHECK(!acp127::find_marking("UNCLAS FOUO"));
    CHECK(acp127::marking_words({"UNCLAS", "FOUO"}) == 1);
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
    const std::string built = acp127::build(m, &err);
    CHECK(has(built, "DE UHAAAAA 12 ") && !has(built, "#"));
    m.channel.clear();
    CHECK(acp127::build(m, &err).empty());
    m.channel = "ABC";
    m.originator_ri = "AAR4XX";
    CHECK(acp127::build(m, &err).empty());

    acp126::Message a;
    a.channel = "ABC";
    a.calls = {"UHBBBBB"};
    a.station = "UHAAAAA";
    a.text = "TEST";
    a.unclas_line = false;
    const std::string call = acp126::build(a, &err);
    CHECK(!call.empty() && !has(call, "VZCZC"));
    CHECK(has(call, "UNCLAS"));
    a.procedure = acp126::Message::Procedure::Plaindress;
    a.from.plain = "TEST ONE";
    a.to = {acp127::Address{"UHBBBBB", "TEST TWO"}};
    CHECK(acp126::build(a, &err).empty());

    // Codress: no key indicator on format line 5 and no digest line.
    std::string cod;
    CHECK(codress::encipher(r.message, "QXR01", crypto::random_bytes(32), cod, &err));
    CHECK(!has(cod, "QXR01") && !has(cod, "[DIGEST:"));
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
    const std::string out = acp127::build(m, &err);
    if (out.empty()) std::cout << name << ": " << err << "\n";
    CHECK(!out.empty());
    acp127::Message r;
    const bool read = acp127::parse(out, r, &err);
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
    CHECK(acp127::build(m, &err).empty() && has(err, "205.a"));
    m.from = {"", "TEST ONE"};
    m.info = {{"", "AAR4XY"}};
    CHECK(acp127::build(m, &err).empty() && has(err, "205.a"));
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
    CHECK(acp127::build(m, &err).empty() && has(err, "no text"));

    compose::Result c = composed({{"remarks", "COL  ONE\n\nCOL  TWO"}});
    CHECK(c.ready && has(c.message, "COL  ONE\r\r\n\r\r\nCOL  TWO"));

    acp126::Message a;
    a.calls = {"UHBBBBB"};
    a.station = "UHAAAAA";
    a.text = "NR   GRADE\n\n1    E2";
    const std::string sent = acp126::build(a, &err);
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
    CHECK(acp127::build(m, &err).empty() && has(err, "3 transmission sections"));
    const std::vector<std::string> parts = acp127::build_sections(m, &err, msgform::built_in_rules());
    CHECK(parts.size() == 3);
    std::string all;
    for (size_t i = 0; i < parts.size(); ++i) {
        golden("sections.txt", "section " + std::to_string(i + 1), parts[i]);
        CHECK(acp127::parse(parts[i], r, &err));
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
    const std::string clear = acp127::build(m, &err);
    CHECK(!clear.empty() && !has(clear, "PAGE"));
    std::string cod, back;
    const std::string key = crypto::random_bytes(32);
    CHECK(codress::encipher(clear, "QXR01", key, cod, &err));
    CHECK(has(cod, "\r\r\n\n\n\nPAGE 2 UHAAAAA 12\r\r\n"));
    // The default format line 5 carries no key indicator and decipher() needs
    // one, so it is put there by hand; the page lines are passed over.
    const size_t gr = cod.find("\r\r\nGR ");
    CHECK(gr != std::string::npos);
    cod.insert(gr, " QXR01");
    CHECK(codress::decipher(cod, key, back, &err));
    CHECK(back == clear);
    // More than five pages of cipher text: not sent as one transmission.
    m.text = lines_of_text(900);
    CHECK(!codress::encipher(acp127::build(m, &err), "QXR01", key, cod, &err) && has(err, "208.e"));

    // ACP 126(C) 409 and 410.
    acp126::Message a;
    a.calls = {"UHBBBBB"};
    a.station = "UHAAAAA";
    a.serial = 6;
    a.text = lines_of_text(30).substr(1);
    acp126::Message got;
    const std::string two = acp126::build(a, &err);
    CHECK(has(two, "PAGE 2 UHAAAAA NR 006 UNCLAS\r\r\n"));
    golden("acp126.txt", "two pages", two);
    CHECK(acp126::parse(two, got, &err) && got.text == a.text && got.serial == 6 && got.station == "UHAAAAA");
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
        CHECK(acp126::parse(secs[i], got, &err));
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
    const std::string sent = acp126::build(a, &err);
    CHECK(has(sent, "UHBBBBB UHCCCCC DE UHAAAAA NR 016 NR 013\r\r\n"));
    golden("acp126.txt", "a multiple call", sent);
    CHECK(acp126::parse(sent, got, &err) && got.calls == a.calls && got.serial == 16 && got.more_serials == a.more_serials);
    a.more_serials.clear();
    a.text = lines_of_text(150).substr(1);
    const std::vector<std::string> secs = acp126::build_sections(a, &err, msgform::built_in_rules());
    CHECK(secs.size() == 2 && has(secs[0], "NR 016 NR 017") && has(secs[1], "NR 018 NR 019"));
}

}  // namespace

int main(int argc, char** argv) {
    using namespace pna;
    const char* record = argc == 3 && std::string(argv[1]) == "--record" ? argv[2] : nullptr;
    const std::string line3 = "DE UHAAAAA 12 02/0009Z", line5 = "R 020009Z NOV 2026";
    acp127::Message m;
    std::string err;

    // The message as ACP 127 has it is read.
    CHECK(acp127::parse(message("UHBBBBB", line3, line5, ""), m, &err));
    // 204.a: call signs and tactical calls do not stand for routing indicators.
    CHECK(!acp127::valid_ri("AAR4XX"));
    CHECK(!acp127::valid_ri("UHAAAAA-OP"));
    CHECK(!acp127::parse(message("AAR4XX", line3, line5, ""), m, &err));
    // No "#0012" serial with a Julian time filed.
    CHECK(!acp127::parse(message("UHBBBBB", "DE UHAAAAA #0012 0330009", line5, ""), m, &err));
    // No digest line, in the reader or the check.
    const std::string digest_line = "[DIGEST:00000000000000000000000000000000]\n";
    CHECK(!acp127::parse(message("UHBBBBB", line3, line5, digest_line), m, &err));
    CHECK(digest::check(message("UHBBBBB", line3, line5, digest_line)) == digest::Check::None);
    CHECK(digest::written(message("UHBBBBB", line3, line5, digest_line)).empty());
    // No key indicator on format line 5.
    CHECK(!codress::is_codress("VZCZC\nRR UHBBBBB\n" + line3 + "\n" + line5 + " QXR01\nGR 1\nBT\nABCDEFGH\nBT\nNNNN"));
    // Nothing else reads a message.
    received::Message r;
    CHECK(!received::parse(message("UHBBBBB", line3, line5, ""), r, &err));
    CHECK(received::format_of(message("UHBBBBB", line3, line5, "")).empty());

    writing();
    line1();
    channel_letters();
    routing_once();
    designators();
    as_written();
    long_messages();
    multiple_call();
    compare_golden(record);

    return check::report("test_form_rules");
}
