#include "compose.h"
#include "first_start.h"
#include "services.h"

namespace pna {
namespace {

// Both --check-services and library clients can load tables before a Core exists.
struct CoreStartup {
    CoreStartup() {
        set_format_validator([](const std::string& id) { return compose::find_procedure(id) != nullptr; });
    }
};

const CoreStartup startup;

}  // namespace

namespace first_start {
// The setup takes what the message program sends. Its 3 to 12 is this
// program's own rule (modules/mars/rules.cpp), with no quoted source.
const CallRule& message_call_rule() {
    static const CallRule rule{compose::own_call,
                               "3 to 12 of A-Z, 0-9 and -, with at least one letter, no - first or last, not ALL"};
    return rule;
}
}  // namespace first_start
}  // namespace pna
