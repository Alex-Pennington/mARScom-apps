// Reading received traffic, in any form the stations of a service send.
//
// acp127::parse() reads ACP 127(G). What else is taken, and how a message is
// read, are the service's rules (msg_form.h; the built-in ones are in
// modules/). Anything outside the edition that was taken anyway is listed in
// warnings. A message of any marking is read, and the marking is kept as sent.
//
// Chat lines (ACP 201 style, "<dest>-CM DE <call> // text // HHMMZ K") have
// no envelope; acp201.h reads them.
//
// Anything outside the edition that was taken anyway is listed in warnings.
// A message of any marking is read, and the marking is kept as sent.
#pragma once

#include "acp127.h"

#include <string>
#include <vector>

namespace pna {
struct Service;  // services.h

namespace received {

enum class Form { Acp127, Acp127Folded, Acp126 };
const char* form_name(Form f);

struct Message {
    Form form = Form::Acp127;
    // Format line 1.
    std::string channel;
    int channel_serial = 0;          // 0 when bare VZCZC
    // Header.
    char prec = 0;                   // Z O P R, or 0 when no prosign was sent
    std::vector<std::string> routing;  // FL2 addressees, or the called stations (Acp126)
    std::string originator;          // after DE; may be empty
    std::vector<std::string> relay;  // further RIs after DE (a relay), usually none
    std::string serial;              // after '#' or NR, digits as sent
    std::string time_filed;          // "3102053" (Julian DDDHHMM) or "02/0009Z"; may be empty
    std::string security;            // "ZNR UUUUU", "ZNY EEEEE" or empty
    bool zek = false;
    std::string zek_line;            // "ZEK" or "ZEK ZOB" as sent
    bool has_dtg = false;
    acp127::Dtg dtg;
    std::string key_indicator;       // CODRESS: the group after the DTG
    int group_count = -1;            // "GR nnn" when sent, else -1
    acp127::Address from;
    std::vector<acp127::Address> to, info, xmt;
    // Text.
    std::string class_line;          // the marking as sent ("UNCLAS", "S E C R E T"), empty when none was
    std::vector<std::string> text;   // lines after the marking line, trailing spaces removed
    bool enciphered = false;         // CODRESS: text is cipher groups, kept as received, not read
    // After the closing BT.
    std::string serial_again;        // "0212" when the serial is repeated
    std::string digest;              // MSC [DIGEST:...] value, if any
    std::string signature;           // [SIG:CALL:...] value, if any (station.h)
    std::string correction;
    // A transmission section of a longer message (208.e): which of how many,
    // and its cryptopart when encrypted; 0 when the message is whole.
    int section = 0, sections = 0;
    int part = 0, parts = 0;
    std::vector<std::string> warnings;
};

// Whether a and b are sections of one message: the same heading, date-time
// group and filing time (208.f), and number of sections.
bool same_message(const Message& a, const Message& b);

// The whole message of its sections, given in any order. False with *error
// when one is missing, or they are not of one message. Enciphered sections go
// to codress::decipher_sections instead.
bool join(std::vector<Message> parts, Message& whole, std::string* error);

// The template that composed m, as SOURCES.csv names it (see above).
std::string procedure(const Message& m, const Service* service = nullptr);

// Reads one message. Returns false and sets *error when it can't find the
// envelope (VZCZC, a DE line, BT, text, BT, NNNN).
bool parse(const std::string& raw, Message& out, std::string* error, const Service* service = nullptr);

// The compose format (procedure id) a message's text reads as, for format
// eligibility (docs/api.md, Services): ACP127_CODRESS when it is
// enciphered, the procedure() of traffic parse() reads, ACP201_CHAT for a chat
// line, or "" when it reads as none.
std::string format_of(const std::string& body, const Service* service = nullptr);

// The text as one string, lines joined with '\n'.
std::string text_of(const Message& m);

}  // namespace received
}  // namespace pna
