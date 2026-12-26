// Which rules a service reads by. See msg_form.h.
#include "msg_form.h"

namespace pna {
namespace msgform {

const Rules& rules_for(const Service*) { return built_in_rules(); }

}  // namespace msgform
}  // namespace pna
