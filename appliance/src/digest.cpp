// The digest line. See digest.h. The rules that read and write it are the
// service's (msg_form.h).
#include "digest.h"

#include "msg_form.h"

namespace pna {
namespace digest {

std::string compute(const std::string& message) { return msgform::rules_for(nullptr).digest_of(message); }

std::string written(const std::string& message) { return msgform::rules_for(nullptr).digest(message).value; }

const char* check_name(Check c) {
    switch (c) {
        case Check::Pass: return "pass";
        case Check::Fail: return "fail";
        default: return "none";
    }
}

Check check(const std::string& message, const Service* service) {
    switch (msgform::rules_for(service).digest(message).state) {
        case msgform::DigestState::Correct: return Check::Pass;
        case msgform::DigestState::Wrong: return Check::Fail;
        default: return Check::None;
    }
}

std::string append(const std::string& message, const Service* service) {
    return msgform::rules_for(service).seal(message);
}

}  // namespace digest
}  // namespace pna
