// Each service has its own message rules (msg_form.h): the module its table
// names, the module that claims its name when the table names none, else ACP.
// The store keeps which rules wrote a message. Every call here is invented.
#include "../src/compose.h"
#include "../src/msg_form.h"
#include "../src/services.h"
#include "../src/sqlite_stmt.h"
#include "../src/store.h"
#include "check.h"

#include <sqlite3.h>
#include <unistd.h>

#include <cstdio>
#include <string>

using namespace pna;

namespace {

Service service(const std::string& name, const std::string& module = "") {
    Service s;
    s.name = name;
    s.module = module;
    return s;
}

std::string rules(const Service& s) { return msgform::rules_for(&s).name(); }

compose::Result composed(const Service& s) {
    compose::Context ctx;
    ctx.station = "TESTA";
    ctx.service = &s;
    ctx.now = 1795348800;
    ctx.channel_designator = "ABC";
    const compose::Draft d{"FREE_FORM", "ACP127_PLAINDRESS",
                           {{"routing", "TESTB"},
                            {"originator", "TESTA"},
                            {"from", "TESTA"},
                            {"to", "TESTB"},
                            {"text", "COL  ONE   TWO"}}};
    return compose::check(d, ctx);
}

}  // namespace

int main() {
    // Tables without messages.module: the shipped names keep their rules.
    CHECK(rules(service("mars")) == "mars");
    CHECK(rules(service("shares")) == "mars");
    CHECK(rules(service("amateur")) == "amateur");
    CHECK(rules(service("drill")) == "acp");
    // The key decides, whatever the name.
    CHECK(rules(service("drill", "mars")) == "mars");
    CHECK(rules(service("mars", "acp")) == "acp");

    // Two services, two sets of rules, one program.
    const Service a = service("mars", "mars"), b = service("drill");
    const compose::Result ra = composed(a), rb = composed(b);
    CHECK(ra.ready);
    CHECK(rb.ready);
    CHECK(ra.message.find("COL ONE TWO") != std::string::npos);
    CHECK(rb.message.find("COL  ONE   TWO") != std::string::npos);

    // A module the program lacks: nothing is written.
    const Service gone = service("drill", "absent");
    CHECK(rules(gone) == "absent");
    CHECK(!msgform::rules_for(&gone).unusable().empty());
    const compose::Result rg = composed(gone);
    CHECK(!rg.ready);
    CHECK(rg.message.empty());
    acp127::Message m;
    std::string err;
    CHECK(acp127::build_sections(m, &err, msgform::rules_for(&gone)).empty());
    CHECK(err.find("'absent'") != std::string::npos);

    // The store keeps the module; a changed table does not change how a
    // stored message is read.
    const std::string db = std::string(PNA_BUILD_DIR) + "/service_rules_" + std::to_string(::getpid()) + ".db";
    std::remove(db.c_str());
    {
        Store store(db, false);
        store.module_of = [&](const std::string&) { return rules(a); };
        Message in;
        in.id = "IN-1";
        in.direction = "in";
        in.body = "COL  ONE";
        in.state = "received";
        in.world = "mars";
        store.insert(in);
        const auto row = store.get("IN-1");
        CHECK(row && row->module == "mars");
        const Service changed = service("mars", "acp");
        const Service* read = msgform::stored_service(&changed, row->module);
        CHECK(msgform::rules_for(read).name() == "mars");
        CHECK(rules(changed) == "acp");
    }
    // A store from before the column: the column is added empty, the text is
    // not rewritten, and the row follows the table.
    {
        sqlite3* raw = nullptr;
        CHECK(sqlite3_open(db.c_str(), &raw) == SQLITE_OK);
        CHECK(sqlite3_exec(raw, "ALTER TABLE messages DROP COLUMN module", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(raw);
        Store store(db, false);
        const auto row = store.get("IN-1");
        CHECK(row && row->module.empty());
        CHECK(row && row->body == "COL  ONE");
        const Service changed = service("mars", "acp");
        CHECK(msgform::stored_service(&changed, row->module) == &changed);
    }
    std::remove(db.c_str());
    return check::report("test_service_rules");
}
