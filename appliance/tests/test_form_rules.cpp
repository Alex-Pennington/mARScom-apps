// The reading rules of a service stay in its module, not in src/ (msg_form.h).
// This test links the program's sources with its own rules that know nothing
// beyond ACP, in place of the built-in module. A departure from ACP that
// returns to src/ is then still taken, and fails here. The link fails if src/
// needs anything of the module but built_in_rules().
#include "../src/acp127.h"
#include "../src/codress.h"
#include "../src/digest.h"
#include "../src/msg_form.h"
#include "../src/received.h"
#include "check.h"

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

    return check::report("test_form_rules");
}
