// The message engine's ACP 127 format: builds and parses messages in the
// tape relay format of
//
//   ACP 127(G), "Communications Instructions Tape Relay Procedures",
//   November 1988 (frozen by the CCEB on 10 December 1997), as published at
//   commsmuseum.co.uk. Paragraph numbers below are from that edition.
//
// The current ACP series is not used. Only PLAINDRESS messages in the
// automatic (VZCZC) or manual (VV) form are built. A message of any marking
// is read; the marking build() writes is the operator's choice (markings()).
//
// The text form is ASCII, not ITA2. Machine functions are shown as:
//   2CR 1LF (end of each format line, 138)       "\r\r\n"
//   2CR 8LF (before NNNN, 138.b and 138.d)        "\r\r\n\n\n\n\n\n\n\n"
// LTRS and FIGS shifts (format line 1, 202.c; 12 LTRS after NNNN, 138.d) and
// the FLASH bell signal (151.b) have no ASCII character and are not written;
// the parser ignores BEL characters if a sender includes them.
//
// This sits above the core's link framing (frame.h), which carries a built
// message as its body; the two are independent.
#pragma once

#include <string>
#include <vector>

namespace pna {
namespace acp127 {

constexpr const char* kEdition = "ACP 127(G), November 1988";
constexpr size_t kMaxLine = 69;  // 138.f: no line over 69 characters, spaces included
constexpr size_t kPageLines = 20;  // 208.a: lines to a page, from format line 5
constexpr size_t kTextPages = 5;   // 208.e: pages of text alone to a transmission

// An address in format lines 6 to 9: a routing indicator and/or a plain
// language address, written "RI/PLAIN" (215) or either alone.
struct Address {
    std::string ri;
    std::string plain;
    bool operator==(const Address& o) const { return ri == o.ri && plain == o.plain; }
};

// Date-time group (113): DDHHMM, zone letter, month, and the year in four
// digits (from 1 January 2006). year 0 omits it, as older examples do.
struct Dtg {
    int day = 1, hour = 0, minute = 0;
    char zone = 'Z';
    int month = 1;  // 1..12
    int year = 0;
    bool operator==(const Dtg& o) const {
        return day == o.day && hour == o.hour && minute == o.minute && zone == o.zone && month == o.month &&
               year == o.year;
    }
};

struct Message {
    // Format line 1 (202.c): transmission identification.
    bool automatic = true;        // VZCZC (automatic relay) or VV (manual)
    std::string channel;          // three station and channel letters; empty for a bare VZCZC (automatic only)
    int channel_serial = 1;       // 001..999 (112)
    // Format line 2 (151): precedence prosign, twice, then routing indicators.
    char prec = 'R';              // Z FLASH, O IMMEDIATE, P PRIORITY, R ROUTINE (150.b)
    std::vector<std::string> routing;
    // Format line 3: DE, originating station's RI, station serial (129), filing time (115).
    // The edition writes "DE RI 134 02/0009Z". MARS stations write
    // "DE RI #0134 0330009": the serial as four digits after '#' and the
    // time filed as Julian day, hour and minute (traffic samples).
    bool mars_fl3 = false;
    std::string originator_ri;
    std::string station_serial;   // edition: digits, optionally one letter suffix (107A); MARS: 1 to 4 digits
    int filing_day = 1, filing_hour = 0, filing_minute = 0;  // edition form DD/HHMMZ
    int filing_yday = 1;          // MARS form: day of the year, 1..366
    // Format line 4 (203): ZNR UUUUU, then any transmission instructions.
    bool security_line = true;
    std::string transmission_instructions;
    // Format line 5: precedence prosign and date-time group.
    Dtg dtg;
    // Format lines 6-9.
    Address from;
    std::vector<Address> to, info, xmt;
    // Format line 10: accounting symbol or group count (e.g. "GR 37"); empty omits it.
    std::string line10;
    // Format line 12: the text after the marking. '\n' starts a new line.
    std::string text;
    // true: text lines are wrapped at spaces to fit 69 characters and no line
    // may be longer (138.f). false: each line goes as written, the way MARS
    // stations send it (the traffic samples are full of longer lines; Message
    // Creator has the 69-character break as an option).
    bool limit_lines = true;
    // Format line 15 (211.c): correction, e.g. "C LINE 8 WA ...". Empty omits it.
    std::string correction;
    // The marking, by its markings() name. build() writes format lines 1, 4
    // and 12 from it. parse() leaves it empty when line 12 starts with none of
    // them, and keeps those words in text.
    std::string marking = "UNCLAS";
    // Off-line encrypted: format lines 1 and 4 carry UU and ZNR UUUUU whatever
    // the marking of the text inside (124.a.(1), 124.b.(1)).
    bool off_line = false;
    // The numbers of the second and further transmission sections (208.f),
    // in order. Where one is missing it counts on from the one before.
    std::vector<std::string> more_serials;
    std::vector<int> more_channel_serials;
};

// A marking the builder writes.
struct Marking {
    const char* name;   // as the operator picks it
    const char* line1;  // security warning prosign, "" for none
    const char* line4;  // security warning operating signal and letters
    const char* text;   // the first words of format line 12
};
const std::vector<Marking>& markings();  // the station's (msg_form.h)
// The marking of that name; an empty name is UNCLAS. nullptr when unknown.
const Marking* find_marking(const std::string& name);
class WriteRules;
const Marking* find_marking(const std::string& name, const WriteRules& rules);

// How many of the words at the start of a text line are a marking; 0 for none.
// Wider than markings(): it takes every form a received message is known to
// carry, so the reader can name it.
size_t marking_words(const std::vector<std::string>& words);

// Builds the message as it goes: one string from start to NNNN for each
// transmission section, one when the text needs no sections (208.e). Empty,
// with *error set, when a field breaks the format.
std::vector<std::string> build_sections(const Message& m, std::string* error, const WriteRules& rules);

// Builds a message of one transmission, start to NNNN. Returns "" and sets *error when a
// field breaks the format (bad character, line over 69 when limit_lines,
// missing field), and when the text needs transmission sections.
std::string build(const Message& m, std::string* error);
// The same with the given rules in place of the station's.
std::string build(const Message& m, std::string* error, const WriteRules& rules);

// The points of format lines 3 to 16 where a service's rules may depart from
// the edition. The defaults are the edition as written.
class ReadRules {
public:
    virtual ~ReadRules() = default;
    // 204.a: routing indicators are the ACP 117 ones, all letters.
    virtual bool routing_indicator(const std::string& s) const;
    // What routing_indicator() takes, in the words of an error text ("must be
    // ..."). Rules that override the one override the other.
    virtual std::string routing_indicator_form() const { return "3 to 12 letters, A-Z"; }
    // A station designation of ACP 126: a call sign (ACP 126(C) 301.a), which
    // may hold digits, or a routing indicator (301.c). 3 to 12 of A-Z and 0-9,
    // with at least one letter. ACP 127 takes routing_indicator() only.
    virtual bool call_sign(const std::string& s) const;
    // What call_sign() takes, as routing_indicator_form() does for the other.
    virtual std::string call_sign_form() const { return "3 to 12 of A-Z and 0-9, with at least one letter"; }
    // Format line 3 in another form than "serial DD/HHMMZ". Edition: read it
    // as the edition's; Taken: the serial and time filed are set in m;
    // Refused: *error says why.
    enum class Line3 { Edition, Taken, Refused };
    virtual Line3 line3(const std::string& serial, const std::string& filed, Message& m, std::string* error) const {
        (void)serial;
        (void)filed;
        (void)m;
        (void)error;
        return Line3::Edition;
    }
    // Whether a line between the closing BT and NNNN, outside the edition, is
    // passed over.
    virtual bool closing_line(const std::string& line) const {
        (void)line;
        return false;
    }
    // Whether text goes, and is read, exactly as written: runs of spaces,
    // empty lines and tables kept. Edition: 201.b, 138.e and 210.a, so it
    // does. Otherwise runs of spaces become one and empty lines go.
    virtual bool text_as_written() const { return true; }
    // Whether a long message goes, and is read, in pages (208.a to 208.d) and
    // transmission sections (208.e to 208.g).
    virtual bool pages() const { return true; }
    // Whether format line 1 may be a bare VZCZC, with no channel letters, on
    // writing and reading. Edition: 202.a, every message has a transmission
    // identification.
    virtual bool bare_heading() const { return false; }
    // Whether a chat line's ending must carry the time. ACP 201(A) 316.a: not
    // where the application appends it; 316.c: K, AR or "+" ends it.
    virtual bool chat_needs_time() const { return false; }
    // marking_words(). The default takes no form outside ACP 127 and its US
    // supplement.
    virtual size_t marking_words(const std::vector<std::string>& words) const;
};

// The points where a service's rules may depart from the edition on writing.
// The defaults are the edition as written. A writer takes routing indicators
// by the same rule as the reader (ReadRules::routing_indicator).
class WriteRules : public ReadRules {
public:
    // The markings build() writes. UNCLAS first.
    virtual const std::vector<Marking>& markings() const;
    // What closes format line 1 before its end of line, after VZCZC and any
    // channel letters. Edition: 138.a, five spaces, then the security warning
    // prosign where one is used.
    virtual std::string line1_end(const std::string& prosign) const { return "     " + prosign; }
    // Whether format line 2 may carry a routing indicator twice. Edition:
    // 204.c, it appears once.
    virtual bool repeats_routing() const { return false; }
    // Whether the address component (format lines 6 to 9) may hold plain
    // language designators together with call signs. Edition: 205.a, it may
    // not.
    virtual bool mixes_designators() const { return false; }
    // Format line 3 in another form than "serial DD/HHMMZ". Edition: write
    // the edition's; Taken: line is it; Refused: *error says why.
    virtual Line3 write_line3(const Message& m, std::string& line, std::string* error) const {
        (void)m;
        (void)line;
        (void)error;
        return Line3::Edition;
    }
    // Whether a send takes the service's own form of format line 3
    // (Message::mars_fl3); asked is what the request says, "edition" or "".
    virtual bool service_line3(const std::string& asked) const {
        (void)asked;
        return false;
    }
};

// Parses a message built by build() or by another station that follows the
// same edition. Accepts "\r\r\n", "\r\n" or "\n" line ends. Returns false and
// sets *error (naming the format line) on anything it cannot place.
bool parse(const std::string& text, Message& out, std::string* error);
// The same with the given rules in place of the station's (msg_form.h).
bool parse(const std::string& text, Message& out, std::string* error, const ReadRules& rules);

// One line of text as written, cut at spaces into lines of 69 characters or
// fewer when limit is set (138.f); only the spaces at a cut are lost. False
// when a word is too long for any line.
bool wrap_as_written(const std::string& line, bool limit, std::vector<std::string>& out);

// The empty lines of a received message and the lines that are not: CR, LF and
// BEL taken off, trailing spaces gone. gap[i] counts the empty lines of text
// before lines[i].
void received_lines(const std::string& raw, std::vector<std::string>& lines, std::vector<size_t>& gap);

// The lines of a message joined with their machine functions, NNNN after them
// (138.b to 138.d). With page_id set, the lines from `first` to `end` go in
// pages of kPageLines, each further page headed "PAGE n " and page_id
// (208.a to 208.d).
std::string joined(const std::vector<std::string>& lines, size_t first, size_t end, const std::string& page_id);

// The text of a message cut into transmission sections (208.e), each with its
// label (208.e.(2)). `marking` heads each, "" for none. head_lines is the
// number of lines from format line 5 before the text. One section, unchanged,
// when the text fits one transmission.
std::vector<std::vector<std::string>> sections(const std::vector<std::string>& text, const std::string& marking,
                                               size_t head_lines);

// Reads the words of a date-time group, DDHHMMZ MON [YYYY], from words[i].
bool parse_dtg(const std::vector<std::string>& words, size_t i, Dtg& d, std::string* error);

// What heads the text of a transmission section (208.e.(2)) and, in an
// encrypted message, names its cryptopart (208.e.(3)): "SECTION 1 OF 2 PART
// ONE OF TWO", "FINAL SECTION OF 2 FINAL PART OF TWO" (example 223.b).
struct Designation {
    int section = 0, sections = 0;  // 0 when not named
    int part = 0, parts = 0;
};
std::string section_designation(int section, int sections);
std::string cryptopart_designation(int part, int parts);  // parts up to 99
// Reads a designation at words[at]: the number of words it takes, 0 for none.
size_t read_designation(const std::vector<std::string>& words, size_t at, Designation& d);
// ReadRules::chat_needs_time of the station's rules (msg_form.h).
bool chat_needs_time();

// Name of a precedence prosign letter ("IMMEDIATE"), or "" if not one.
const char* prec_name(char p);

// True if s can stand where a routing indicator goes under the station's
// rules (ReadRules::routing_indicator, msg_form.h).
bool valid_ri(const std::string& s);

// True if every character is one ACP 127 text may carry (134, 140): A-Z,
// 0-9, space and - ? : ( ) . , /. Lower case is not allowed; upcase first.
bool valid_chars(const std::string& s, char* bad = nullptr);

}  // namespace acp127
}  // namespace pna
