// The amateur service's message rules. See rules.h.
#include "rules.h"

#include <algorithm>

namespace pna {
namespace ars {

bool Rules::repeat_request(const received::Message& m, const std::string& id, msgform::RepeatRequest& out) const {
    if (!mars_.repeat_request(m, id, out)) return false;
    out.refs.erase(std::remove(out.refs.begin(), out.refs.end(), '#'), out.refs.end());
    return true;
}

}  // namespace ars
}  // namespace pna
