// The rules that a service table may name (messages.module).
#include "msg_form.h"

#include "ars/rules.h"

namespace pna {
namespace msgform {

const std::vector<Module>& built_in_modules() {
    static const ars::Rules ars_rules;
    static const std::vector<Module> modules = {{"mars", &built_in_rules()}, {"ars", &ars_rules}};
    return modules;
}

}  // namespace msgform
}  // namespace pna
