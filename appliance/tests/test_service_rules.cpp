// Each service takes the rules that its table names in messages.module
// (msg_form.h). The program here is linked with its modules, so this is the
// test of a service that names none (null: ACP as written) beside them.
//
// The ACP forms that a service with no module composes are compared with
// tests/golden-acp/compose.txt. To write it again: test_service_rules --record DIR.
// Every call, routing indicator and key is invented.
#include "../src/acp126.h"
#include "../src/api_server.h"
#include "../src/compose.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/loopback_modem.h"
#include "../src/msg_form.h"
#include "../src/ops.h"
#include "services_fixture.h"
#include "check.h"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <unistd.h>

using namespace pna;

namespace {

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

std::string table(const std::string& file, const std::string& name, const std::string& was, const std::string& now) {
    std::ifstream in(test_services_source_dir() + "/" + file);
    std::string t(std::istreambuf_iterator<char>(in), {});
    auto swap = [&](const std::string& a, const std::string& b) {
        const size_t p = t.find(a);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.replace(p, a.size(), b);
    };
    const size_t at = t.find("\"service\":");
    CHECK(at != std::string::npos);
    const size_t end = t.find(',', at);
    t.replace(at, end - at, "\"service\": \"" + name + "\"");
    if (!was.empty()) swap(was, now);
    return t;
}

const char* const kNamed = "\"module\": \"mars\"";

std::shared_ptr<const Services> tables() {
    std::vector<std::string> refused;
    auto s = Services::from_texts({{"acp", table("mars.json", "acp", kNamed, "\"module\": null")},
                                   {"mars", table("mars.json", "mars", "", "")},
                                   {"ars", table("../test-services/ars.json", "ars", "", "")},
                                   {"odd", table("mars.json", "odd", kNamed, "\"module\": \"nonesuch\"")},
                                   {"old", table("mars.json", "old", std::string(kNamed) + ",", "")}},
                                  &refused);
    CHECK(refused.empty());
    return s;
}

compose::Context context(const Service* sv) {
    compose::Context c;
    c.station = "UHAAAAA";
    c.channel_designator = "ABC";
    c.now = 1795348800;
    c.codress_keys = {{"QXR01", "TEST NET"}};
    c.service = sv;
    return c;
}

std::string filled(const compose::Field& f) {
    const std::string& k = f.kind;
    if (f.key == "routing") return "UHBBBBB UHCCCCC";
    if (f.key == "calls") return "UHBBBBB UHCCCCC";
    if (f.key == "call" || f.key == "to_station") return "UHBBBBB";
    if (k == "prec") return "P";
    if (k == "choice") return f.def;
    if (k == "yn") return "N";
    if (k == "call" || f.key == "originator") return "UHAAAAA";
    if (k == "stations") return "UHBBBBB UHCCCCC";
    if (k == "address") return "UHAAAAA";
    if (k == "addresses") return "UHBBBBB";
    if (k == "dtg" || k == "dtg_or_dash") return "221200Z";
    if (k == "ddhhmm") return "221200";
    if (k == "number") return "7";
    if (f.key == "refs") return "147 060426Z NOV 2026";
    return "TEST VALUE";
}

// A mark of the MARS rules in bytes of a service that has none.
std::string mars_mark(const std::string& s) {
    for (const char* m : {"[DIGEST:", "UNCLAS FOUO", "chat|", "QSL _", "VZCZC\r", "VZCZC\n"})
        if (has(s, m)) return m;
    for (size_t p = s.find('#'); p != std::string::npos; p = s.find('#', p + 1))
        if (p + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[p + 1]))) return "# serial";
    return {};
}

// Items 1, 2 and 4: each template in each procedure that the service shows.
void composed(const Service& acp, const char* record) {
    std::string now;
    int count = 0;
    for (const auto& t : compose::templates()) {
        if (!compose::service_has_template(acp, t.id)) continue;
        for (const auto& proc : compose::service_template_procedures(acp, t.id)) {
            CHECK(proc.rfind("16L", 0) != 0);
            if (!compose::service_has_procedure(acp, proc) || !compose::format_refusal(proc, acp).empty()) continue;
            const compose::Context ctx = context(&acp);
            compose::Draft d{t.id, proc, {}};
            std::string err;
            for (const auto& f : compose::form(t.id, proc, ctx, &err))
                if (f.key != "channel" && f.key != "class") d.values[f.key] = filled(f);
            const auto r = compose::check(d, ctx, compose::Serials{7, 42, 51, {43, 44}, {8, 9}});
            if (!r.ready)
                for (const auto& i : r.issues) std::cout << t.id << " " << proc << ": " << i.field << " " << i.text << "\n";
            CHECK(r.ready);
            const std::string mark = mars_mark(r.message);
            if (!mark.empty()) std::cout << t.id << " " << proc << ": " << mark << "\n";
            CHECK(mark.empty());
            now += "### " + t.id + " " + proc + " [" + std::to_string(r.message.size()) + " bytes]\n" + r.message + "\n";
            ++count;
        }
    }
    CHECK(count > 0);
    if (record) {
        std::ofstream(std::string(record) + "/compose.txt", std::ios::binary) << now;
        return;
    }
    std::ifstream in(std::string(PNA_SOURCE_DIR) + "/tests/golden-acp/compose.txt", std::ios::binary);
    const std::string was(std::istreambuf_iterator<char>(in), {});
    if (was != now) std::cout << "golden file differs: compose.txt\n";
    CHECK(was == now);
}

// A module name that is no name refuses the table.
void refused_names() {
    for (const char* bad : {"\"A B\"", "\"\"", "7", "\"ARS\""}) {
        std::vector<std::string> refused;
        Services::from_texts({{"bad", table("mars.json", "bad", kNamed, std::string("\"module\": ") + bad)}},
                             &refused);
        if (refused.empty()) std::cout << "module " << bad << " was taken\n";
        CHECK(!refused.empty());
    }
}

void modules(const Services& s) {
    const msgform::Rules& built_in = msgform::built_in_rules();
    const msgform::Rules& acp = msgform::rules_for(s.find("acp"));
    const msgform::Rules& mars = msgform::rules_for(s.find("mars"));
    const msgform::Rules& ars = msgform::rules_for(s.find("ars"));
    const msgform::Rules& odd = msgform::rules_for(s.find("odd"));

    // A table with no column, and no table, keep the rules from before it.
    CHECK(&msgform::rules_for(s.find("old")) == &built_in && &msgform::rules_for(nullptr) == &built_in);
    CHECK(&mars == &built_in && &acp != &built_in && &ars != &built_in && &ars != &acp);
    CHECK(acp.refusal().empty() && mars.refusal().empty() && ars.refusal().empty());
    CHECK(has(odd.refusal(), "nonesuch"));

    CHECK(!acp.signs() && !acp.cp_chat());
    CHECK(mars.signs() && mars.cp_chat() && ars.signs() && ars.cp_chat());

    // ARS has none of the MARS forms.
    for (const auto& t : compose::templates())
        CHECK(compose::service_has_template(*s.find("ars"), t.id) ==
              (t.id == "FREE_FORM" || t.id == "SVC" || t.id == "PLAIN"));
    for (const char* proc : {"16L_P2P_FULL", "16L_P2P_ABBR", "16L_P2P_SIMPLE", "16L_RI_FULL", "16L_RI_ABBR"}) {
        CHECK(!compose::service_has_procedure(*s.find("ars"), proc));
        CHECK(!compose::service_has_procedure(*s.find("acp"), proc));
        CHECK(compose::service_has_procedure(*s.find("mars"), proc));
    }

    // An unknown module composes nothing, and says so.
    const compose::Context ctx = context(s.find("odd"));
    std::string err;
    CHECK(compose::form("FREE_FORM", "ACP127_PLAINDRESS", ctx, &err).empty() && has(err, "nonesuch"));
    const auto r = compose::check({"FREE_FORM", "ACP127_PLAINDRESS", {{"text", "TEST"}}}, ctx);
    CHECK(!r.ready && r.message.empty());
}

using Fields = std::vector<std::pair<std::string, std::string>>;

JsonValue call(Core& core, const Fields& f) {
    JsonWriter w;
    w.begin_object();
    for (const auto& [k, v] : f) w.field(k, v);
    w.end_object();
    JsonValue v;
    CHECK(parse_json(ApiServer::handle(core, w.str()), v));
    return v;
}

std::string error_of(const JsonValue& v) {
    const JsonValue* e = v.get("error");
    return e ? e->s : std::string();
}

// An error text asks for what the service's rule takes: ACP as written takes no
// digit in a routing indicator and no "-" in a call sign.
void station_texts(const Services& s) {
    struct Want {
        const char *service, *tape_call, *tape_stations, *slash, *call, *stations, *example, *call_up;
    };
    const char* const mars = "Use 3 to 12 capital letters, digits and -, with at least one letter.";
    const char* const many = "Use 3 to 12 capital letters, digits and -, separated by spaces.";
    const char* const slash = "Before the slash goes a routing indicator: 3 to 12 capital letters and digits.";
    const Want wants[] = {
        {"acp", "Use 3 to 12 capital letters.", "Use 3 to 12 capital letters, separated by spaces.",
         "Before the slash goes a routing indicator: 3 to 12 capital letters.",
         "Use 3 to 12 capital letters and digits, with at least one letter.",
         "Use 3 to 12 capital letters and digits, with at least one letter, separated by spaces.", "",
         "3 to 12 of A-Z and 0-9, with at least one letter"},
        {"mars", mars, many, slash, mars, many, "AAR4XX", "3 to 12 of A-Z, 0-9 and -"},
        {"ars", mars, many, slash, mars, many, "AAR4XX", "3 to 12 of A-Z, 0-9 and -"},
    };
    for (const Want& w : wants) {
        const compose::Context ctx = context(s.find(w.service));
        auto issue = [&](const char* proc, const compose::Values& values, const std::string& field) {
            for (const auto& i : compose::check({"FREE_FORM", proc, values}, ctx).issues)
                if (i.field == field && i.level == "error") return i;
            return compose::Issue{};
        };
        auto same = [&](const std::string& got, const std::string& want) {
            if (got != want) std::cout << w.service << ": got \"" << got << "\", want \"" << want << "\"\n";
            CHECK(got == want);
        };
        const compose::Values tape = {{"originator", "TEST-"}, {"routing", "TEST-"}, {"to", "TEST-/NAME"}};
        const compose::Issue from = issue("ACP127_PLAINDRESS", tape, "originator");
        same(from.fix, w.tape_call);
        same(from.example, w.example);
        same(issue("ACP127_PLAINDRESS", tape, "routing").fix, w.tape_stations);
        same(issue("ACP127_PLAINDRESS", tape, "to").fix, w.slash);
        const compose::Values voice = {{"station", "TEST-"}, {"calls", "TEST-"}};
        same(issue("ACP126_SIMPLE", voice, "station").fix, w.call);
        same(issue("ACP126_SIMPLE", voice, "calls").fix, w.stations);

        const msgform::Rules& rules = msgform::rules_for(s.find(w.service));
        acp126::Message m;
        m.calls = {"TEST-"};
        m.station = "TESTAA";
        m.serial = 1;
        m.text = "TEST";
        std::string err;
        CHECK(acp126::build(m, &err, rules).empty());
        same(err, std::string("call-up: 'TEST-' must be ") + w.call_up);
        m.calls = {"TESTAA"};
        m.station = "TEST-";
        CHECK(acp126::build(m, &err, rules).empty());
        same(err, std::string("call-up: calling station must be ") + w.call_up);
    }
}

// A send that names no service takes the rules of the one the route picks.
void routed(const std::shared_ptr<const Services>& s) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("pna_service_rules_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        Core core(CoreConfig{"UHAAAAA", (dir / "a.db").string(), 3, 1, true}, std::make_unique<LoopbackModem>(0));
        core.set_services(s);
        core.set_ops(std::make_shared<Ops>(core.station(), core.db_path()));
        call(core, {{"cmd", "book_put"}, {"name", "UHBBBBB"}, {"kind", "station"}, {"call", "UHBBBBB"}, {"service", "odd"}});
        CHECK(core.route_for("", "UHBBBBB").service == "odd");
        const Fields head = {{"to_station", "UHBBBBB"}, {"routing", "UHBBBBB"}, {"originator_ri", "UHAAAAA"},
                             {"from", "UHAAAAA"},       {"to", "UHBBBBB"},      {"calls", "UHBBBBB"},
                             {"station", "UHAAAAA"},    {"call", "UHBBBBB"},    {"text", "TEST MESSAGE"}};
        for (const char* cmd : {"send_acp127", "send_acp126", "send_chat"}) {
            Fields f{{"cmd", cmd}};
            f.insert(f.end(), head.begin(), head.end());
            const std::string e = error_of(call(core, f));
            if (!has(e, "nonesuch")) std::cout << cmd << ": " << e << "\n";
            CHECK(has(e, "nonesuch"));
        }
        const std::string e = error_of(call(core, {{"cmd", "compose_form"}, {"template", "FREE_FORM"},
                                                   {"procedure", "ACP127_PLAINDRESS"}, {"to_station", "UHBBBBB"}}));
        CHECK(has(e, "nonesuch"));
        CHECK(core.list(10).empty());
    }
    fs::remove_all(dir);
}

// COMPOSE's check of a message in the amateur service, with the keys the screen
// sends and no service named: the first station's service judges it, so no
// MARS form is asked of it.
void screen_service_message() {
    namespace fs = std::filesystem;
    // The amateur table with no identity file, so that the service takes the station's address.
    std::vector<std::string> refused;
    const auto s = Services::from_texts(
        {{"ars", table("../test-services/ars.json", "ars", R"("identity_file": "ars/own_address.txt")",
                       R"("identity_file": null)")},
         {"mars", table("mars.json", "mars", "", "")}},
        &refused);
    CHECK(refused.empty());
    const fs::path dir = fs::temp_directory_path() / ("pna_service_screen_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        Core core(CoreConfig{"UHAAAAA", (dir / "a.db").string(), 3, 1, true}, std::make_unique<LoopbackModem>(0));
        core.set_services(s);
        core.set_ops(std::make_shared<Ops>(core.station(), core.db_path()));
        call(core, {{"cmd", "book_put"}, {"name", "UHBBBBB"}, {"kind", "station"}, {"call", "UHBBBBB"}, {"service", "ars"}});
        CHECK(core.route_for("", "UHBBBBB").service == "ars");

        const Fields acp127 = {{"template", "SVC"}, {"procedure", "ACP127_PLAINDRESS"}, {"routing", "UHBBBBB"},
                               {"to", "UHBBBBB"}, {"to_station", ""}, {"originator", "UHAAAAA"}, {"from", "UHAAAAA"}};
        const Fields acp126 = {{"template", "SVC"}, {"procedure", "ACP126_PLAINDRESS"}, {"calls", "UHBBBBB"},
                               {"to", "UHBBBBB"}, {"to_station", ""}, {"station", "UHAAAAA"}, {"from", "UHAAAAA"}};
        for (const Fields* screen : {&acp127, &acp126}) {
            Fields f{{"cmd", "compose_check"}, {"refs", "147 060426Z NOV 2026"}, {"svc_text", "PLEASE SEND AGAIN"}};
            f.insert(f.end(), screen->begin(), screen->end());
            for (const char* cmd : {"compose_check", "compose_send"}) {
                f[0].second = cmd;
                const JsonValue v = call(core, f);
                const JsonValue* procedure = v.get("procedure");
                // compose_check says ready, compose_send says ok.
                const JsonValue* took = v.get(std::string(cmd) == "compose_check" ? "ready" : "ok");
                const bool sent = procedure && procedure->s == (*screen)[1].second && took &&
                                  took->type == JsonValue::Type::Bool && took->b;
                if (!sent) std::cout << cmd << " " << (*screen)[1].second << ": " << error_of(v) << "\n";
                CHECK(sent);
            }
        }
        CHECK(core.list(10).size() == 2);

        // With none picked, the form and the list name the service's own usual
        // procedure, not the station's 16L one.
        const JsonValue form = call(core, {{"cmd", "compose_form"}, {"template", "SVC"}, {"service", "ars"}});
        CHECK(form.get("procedure") && form.get("procedure")->s == "ACP127_PLAINDRESS");
        for (const char* t : {"SVC", "FREE_FORM"}) {
            CHECK(compose::service_template_usual(*s->find("ars"), t) == "ACP127_PLAINDRESS");
            CHECK(compose::service_template_usual(*s->find("mars"), t) == "16L_P2P_FULL");
        }
        CHECK(compose::service_template_usual(*s->find("ars"), "GENADMIN_SIMPLE").empty());
    }
    fs::remove_all(dir);
}

}  // namespace

int main(int argc, char** argv) {
    const char* record = argc == 3 && std::string(argv[1]) == "--record" ? argv[2] : nullptr;
    const auto s = tables();
    CHECK(s && s->find("acp") && s->find("mars") && s->find("ars") && s->find("odd") && s->find("old"));
    if (s && s->find("acp") && s->find("old")) {
        composed(*s->find("acp"), record);
        modules(*s);
        station_texts(*s);
        routed(s);
        screen_service_message();
        refused_names();
    }
    return check::report("test_service_rules");
}
