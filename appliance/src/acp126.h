// The ACP 126 message forms MARS stations send, inside the ACP 127 envelope.
//
// The forms follow CCEB ACP 126(C): plaindress (paras. 106, 404) and
// abbreviated plaindress with the call serving as the address (paras. 107,
// 303.d, 404.e). Some details come from the MARS traffic samples
// (tests/fixtures/mars-samples 43, 44 and 45) and differ from the
// publication. README.md, "Message format: ACP 126", lists each element and
// each difference. The samples' notes name two MSC templates, and this builds
// those two:
//
//   PLAINDRESS (sample 43)                SIMPLE (samples 44, 45)
//   VZCZCMMM999                           VZCZC
//   IRONCRANE DE AAR4WS NR 051            NET DE AAR4WS NR 175
//   R 192109Z FEB 2025                    BT
//   FM AMARS STATION AAR4WS               ...text...
//   TO UHRRRWN/IRONCRANE                  BT
//   BT                                    (8 LF)
//   UNCLAS                                NNNN
//   ...text...
//   BT
//   (8 LF)
//   NNNN
//
// UNCLAS is optional in both (sample 44, a net roster, has none). MSC sent
// sample 45 as "ALL DE NR 001" when the station's own call was not set; this
// refuses an empty calling station instead.
//
// The serial is three digits (051, 175, 001). Line ends, the 69-character
// limit and the character set follow acp127.h. received::parse() reads it.
#pragma once

#include "acp127.h"

#include <string>
#include <vector>

namespace pna {
namespace acp126 {

constexpr const char* kSource =
    "ACP 126(C) paras. 106 and 107, with details from MARS traffic samples 43, 44 and 45 that differ from it";

struct Message {
    std::string channel;              // three letters after VZCZC; empty for bare VZCZC
    int channel_serial = 1;           // 001..999
    std::vector<std::string> calls;   // called stations: call signs, tactical calls, NET, ALL
    std::string station;              // calling station after DE; may not be empty here
    int serial = 1;                   // NR, 1..999
    enum class Procedure { Simple, Plaindress };
    Procedure procedure = Procedure::Simple;
    char prec = 'R';                  // PLAINDRESS: the DTG line's precedence
    // The DTG of PLAINDRESS; its hour and minute are also the time the
    // transmission starts (302), in ZULU, for either form.
    acp127::Dtg dtg;
    acp127::Address from;             // PLAINDRESS only, required
    std::vector<acp127::Address> to;  // PLAINDRESS only, at least one
    bool unclas_line = true;          // start the text with the marking
    std::string marking = "UNCLAS";   // an acp127::markings() name
    std::string text;                 // '\n' starts a new line
    bool limit_lines = true;          // wrap at 69 and refuse longer lines (see acp127.h)
    // The numbers after the first NR: of the second and further called
    // stations (202.x(2)), then of the further transmission sections (410.d),
    // in order. Where one is missing it counts on from the one before.
    std::vector<int> more_serials;
    std::vector<int> more_channel_serials;
};

// The points where a service's rules may depart from the publication on
// writing. The defaults are ACP 126(C) as written. Routing indicators and call
// signs go by acp127::ReadRules::routing_indicator.
class WriteRules : public acp127::WriteRules {
public:
    // Whether each transmission opens with five spaces, two carriage returns
    // and a line feed (104.a) and, on a line before the call, its time group
    // "1234Z" (302). As written: it does.
    virtual bool opens_transmission() const { return true; }
    // The ACP 127 format line 1 before the call. As written: none; 112 keeps
    // it for work with tape relay nets. line is left empty for none; false
    // with *error when the message's channel letters or serial are bad.
    virtual bool line1(const Message& m, std::string& line, std::string* error) const {
        (void)m;
        (void)line;
        (void)error;
        return true;
    }
    // Whether one NR serves every called station. As written (202.x(2)): each
    // has its own, in the order of the call signs.
    virtual bool one_serial_for_all_calls() const { return false; }
    // Whether Message::unclas_line false may leave the marking out. As
    // written (112, line 12) the text starts with the classification or UNCLAS.
    virtual bool may_omit_marking() const { return false; }
    // Whether an address may be written "RI/PLAIN". 112 (lines 6 and 7) shows
    // no such form.
    virtual bool joins_address() const { return false; }
};

// Builds the message as it goes: one string for each transmission section
// (410), one when the text needs none. Empty with *error when a field breaks
// the form.
std::vector<std::string> build_sections(const Message& m, std::string* error, const WriteRules& rules);

// Reads a message as build_sections() writes it under the publication's own
// rules, pages (409) included; text keeps the marking line's section label.
bool parse(const std::string& raw, Message& out, std::string* error);

// Builds a message of one transmission, whole. Returns "" and sets *error when a
// field breaks the form, including FM, TO or a DTG asked of SIMPLE, or any
// of them missing from PLAINDRESS. The station's rules write it (msg_form.h).
std::string build(const Message& m, std::string* error);
// The same with the given rules.
std::string build(const Message& m, std::string* error, const WriteRules& rules);

// "ACP126_PLAINDRESS" or "ACP126_SIMPLE", as SOURCES.csv names them.
const char* procedure_name(Message::Procedure p);
// Reads "plaindress" or "simple" (any case). False for anything else.
bool procedure_from(const std::string& s, Message::Procedure& p);

}  // namespace acp126
}  // namespace pna
