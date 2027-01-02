// The guide's calls on a running station (guide.h, docs/guide.md):
// guide_list, guide_get, guide_help, guide_start and the guide_page_* calls.
#pragma once

#include "guide.h"

#include <map>
#include <optional>
#include <string>

namespace pna {
class Core;
struct Message;

// A message an operator wrote, not one the box sends for itself (a card,
// a tape, a bundle or a part of one, a request for parts).
bool operator_message(const Message& m);

// This station's own copies of guide pages: DB_DIR/CALL.guide.
std::string guide_dir(const Core& core);

std::optional<std::string> handle_guide(Core& core, const std::string& cmd, std::map<std::string, std::string>& req,
                                        bool training = false);
}  // namespace pna
