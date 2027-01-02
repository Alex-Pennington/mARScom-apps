// The digest line. See digest.h. The rules that read and write it are the
// service's (msg_form.h), asked through the port (form_port.cpp).
#include "digest.h"

namespace pna {
namespace digest {

const char* check_name(Check c) {
    switch (c) {
        case Check::Pass: return "pass";
        case Check::Fail: return "fail";
        default: return "none";
    }
}

}  // namespace digest
}  // namespace pna
