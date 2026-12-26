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

}  // namespace

int main() {
    using namespace pna;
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

    return check::report("test_form_rules");
}
