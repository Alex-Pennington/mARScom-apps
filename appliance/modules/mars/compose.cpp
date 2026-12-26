// The 16L forms MSC stations send, as the MARS traffic samples show them
// (tests/fixtures/mars-samples): format lines 2 and 3 folded into one heading
// line, with no security warning and no format line 5. No 16L publication is
// on file. With them, what the message forms do differently from ACP: the
// templates' 16L defaults, the service message with "#" serials, and lines sent
// as written (no break at 69).
#include "rules.h"

#include <algorithm>
#include <cstdio>

namespace pna {
namespace mars {

using compose::Env;
using compose::F;
using compose::Field;
using compose::ProcInfo;
using compose::join;
using compose::lines_of;
using compose::pad;
using compose::trim;
using compose::two;
using compose::v;
using compose::words;

namespace {

bool is_full(const ProcInfo& pi) { return pi.p.id == "16L_P2P_FULL" || pi.p.id == "16L_RI_FULL"; }
bool is_simple(const ProcInfo& pi) { return pi.p.id == "16L_P2P_SIMPLE"; }
bool is_ri(const ProcInfo& pi) { return pi.p.id.compare(0, 6, "16L_RI") == 0; }
bool is_uh(const std::string& s) { return s.compare(0, 2, "UH") == 0; }

// None is enciphered: no 16L publication on file, and the samples are all
// plain text.
ProcInfo proc(const char* id, const char* title, const char* summary) {
    ProcInfo i;
    i.p.id = id;
    i.p.title = title;
    i.p.summary = summary;
    i.p.available = true;
    i.p.enciphered = false;
    i.env = Env::Service;
    return i;
}

}  // namespace

void Rules::describe(compose::Catalog& cat) const {
    const std::vector<ProcInfo> forms = {
        proc("16L_P2P_FULL", "16L station to station, full",
             "The usual form for a station: one heading line with precedence, addressees, your call sign, serial "
             "and time, then FM and TO lines. Mixed case is allowed."),
        proc("16L_P2P_ABBR", "16L station to station, short",
             "As 16L full, without the FM and TO lines. Used for acknowledgements, status strips and monthly "
             "reports."),
        proc("16L_P2P_SIMPLE", "16L station to station, simple",
             "As 16L short, with no precedence prosign at all. Use it only when your instructions ask for it."),
        proc("16L_RI_FULL", "16L from a routing indicator, full",
             "As 16L full, sent from a routing indicator (UH...) instead of a call sign: region and section "
             "traffic."),
        proc("16L_RI_ABBR", "16L from a routing indicator, short", "As 16L RI full, without the FM and TO lines."),
    };
    cat.procedures.insert(cat.procedures.begin(), forms.begin(), forms.end());

    std::vector<std::string> ids;
    for (auto& f : forms) ids.push_back(f.p.id);
    for (auto& d : cat.templates) {
        const std::string& id = d.t.id;
        if (id == "PLAIN") continue;
        if (id == "SVC") {
            // The samples send these as ACP 127 plaindress with '#' in the
            // text, which ACP 127(G) doesn't allow, so this sends them as 16L
            // only, which carries '#' as MSC does.
            d.t.procedure = "16L_P2P_FULL";
            d.t.procedures = {"16L_P2P_FULL", "16L_P2P_ABBR", "16L_RI_FULL", "16L_RI_ABBR"};
            for (auto& f : d.fields)
                if (f.key == "refs") {
                    f.hint = "Each message you are writing about, one per line: its serial after # and its date-time "
                             "group.";
                    f.example = "#147 060426Z NOV 2026";
                }
            continue;
        }
        d.t.procedures.insert(d.t.procedures.begin(), ids.begin(), ids.end());
        // The form the samples use most for each.
        if (id == "WXOBS" || id == "COMSPOT") continue;
        const bool abbr = id == "GENADMIN_AMARS_MONTHLY" || id == "AKNLDG" || id == "MARSSTATUS" || id == "BARE_STRIP";
        d.t.procedure = abbr ? "16L_P2P_ABBR" : "16L_P2P_FULL";
    }
}

bool Rules::envelope(const ProcInfo& pi, char prec, std::vector<Field>& f) const {
    if (pi.env != Env::Service) return false;
    const bool ri = is_ri(pi);
    if (!is_simple(pi)) f.push_back(compose::f_prec(prec));
    f.push_back(F("routing", "Addressees (heading line)", "stations", true, "",
                  ri ? "The routing indicators this goes to, separated by spaces."
                     : "The call signs, tactical calls or routing indicators this goes to, separated "
                       "by spaces.",
                  ri ? "UHAAAA" : "AAR4XY"));
    f.push_back(F("originator", ri ? "Your routing indicator (after DE)" : "Your call sign (after DE)", "call", true,
                  ri ? "" : "$CALL",
                  ri ? "The routing indicator you send from, starting UH. Your serial numbers count from it."
                     : "Your own call sign. Your serial numbers count from it.",
                  ri ? "UHAAAC" : "AAR4XX"));
    if (is_full(pi)) {
        f.push_back(compose::f_from());
        f.push_back(compose::f_to());
        f.push_back(compose::f_info());
    }
    f.push_back(F("channel", "Channel letters", "text", false, "",
                  "Three station and channel letters after VZCZC. Most 16L traffic leaves this empty and "
                  "sends a bare VZCZC.",
                  "ABC"));
    f.push_back(compose::f_to_station());
    f.push_back(compose::f_class(*this));
    f.push_back(wrap_field());
    return true;
}

// MARS traffic carries lines longer than 69 characters, so each goes as
// written unless the operator asks.
Field Rules::wrap_field() const {
    return F("wrap", "Break lines at 69 characters", "yn", false, "N",
             "N sends each line as you write it, as the traffic samples do. Y breaks long lines at 69 "
             "characters, as ACP 127 asks; use it only when a station or net asks for that. A strip is "
             "never broken, so with Y a strip must fit in 69.",
             "N");
}

std::string Rules::message_procedure() const { return "16L_P2P_FULL"; }
std::string Rules::characters_hint() const { return "; or send it as 16L, which carries them"; }
std::string Rules::build_hint() const { return ", or send it as 16L, which is less strict"; }

// No advice on H and U in the channel letters: no MARS source shows either way.
void Rules::check_channel(compose::Checker&, const std::string&) const {}

void Rules::check_stations(compose::Checker& c, const Field& f, const std::vector<std::string>& stations,
                           const ProcInfo& pi) const {
    if (!is_ri(pi)) return;
    for (auto& s : stations)
        if (!is_uh(s)) {
            c.add(f.key, "warning", f.label + ": " + s + " isn't a routing indicator, and 16L RI messages go to RIs.",
                  "Check the addressee, or send it as 16L station to station.");
            break;
        }
}

// Who the 16L forms come from.
void Rules::check_heading(compose::Checker& c, const ProcInfo& pi, const compose::Values& values,
                          const compose::Context& ctx) const {
    const std::string originator = v(values, "originator");
    if (pi.env != Env::Service || originator.empty()) return;
    const bool ri = is_uh(originator);
    const std::string length = is_full(pi) ? "FULL" : "ABBR";
    if (is_ri(pi) && !ri)
        c.add("originator", "error",
              "16L RI messages are sent from a routing indicator (UH...), and " + originator + " isn't one.",
              "If you send from your call sign, use 16L station to station (16L_P2P_" + length + ").", "UHAAAC");
    if (!is_ri(pi) && ri)
        c.add("originator", "error",
              originator + " is a routing indicator, and 16L station to station is sent from a call sign.",
              "Use 16L RI (16L_RI_" + length + ") to send from a routing indicator.",
              ctx.station.empty() ? "AAR4XX" : ctx.station);
}

// The heading is one line: precedence twice (not in SIMPLE), the addressees,
// DE, the originator, "#" and the station serial, and the time filed as Julian
// day, hour and minute. FM, TO and INFO follow in the full forms only.
std::string Rules::write(const compose::Writing& w, compose::Result& r, std::string*) const {
    const ProcInfo& pi = w.proc;
    const compose::Values& m = w.values;
    const compose::Serials& s = w.serials;
    const std::tm& u = w.time;
    const compose::Body body = w.def.render(m, compose::RenderCtx{std::to_string(s.station_serial)});

    std::vector<std::string> L;
    std::string chan = v(m, "channel");
    L.push_back(chan.empty() ? "VZCZC" : "VZCZC" + chan + pad(s.channel_serial, 3));
    std::string head = is_simple(pi) ? std::string() : std::string(2, w.prec) + " ";
    head += join(words(v(m, "routing")), " ") + " DE " + v(m, "originator") + " #" + pad(s.station_serial, 4) + " " +
            pad(u.tm_yday + 1, 3) + two(u.tm_hour) + two(u.tm_min);
    L.push_back(head);
    if (is_full(pi)) {
        L.push_back("FM " + trim(v(m, "from")));
        auto put = [&](const char* p, const std::string& key) {
            bool first = true;
            for (auto& l : lines_of(v(m, key))) {
                if (trim(l).empty()) continue;
                L.push_back((first ? std::string(p) + " " : std::string()) + trim(l));
                first = false;
            }
        };
        put("TO", "to");
        put("INFO", "info");
    }
    L.push_back("BT");
    const acp127::Marking* mark = acp127::find_marking(v(m, "class"), *this);
    L.push_back(std::string(mark ? mark->text : "UNCLAS") + (body.svc ? " SVC" : ""));
    for (size_t i = 0; i < body.lines.size(); ++i) {
        const std::string& line = body.lines[i];
        if (!w.limit_lines || body.keep_whole.count(i) || line.size() <= acp127::kMaxLine) {
            L.push_back(line);
            continue;
        }
        std::string cur;
        for (auto& word : words(line)) {
            if (cur.empty()) cur = word;
            else if (cur.size() + 1 + word.size() <= acp127::kMaxLine) cur += " " + word;
            else {
                L.push_back(cur);
                cur = word;
            }
        }
        if (!cur.empty()) L.push_back(cur);
    }
    L.push_back("BT");
    std::string out;
    for (size_t i = 0; i < L.size(); ++i) out += L[i] + (i + 1 < L.size() ? "\r\r\n" : "\r\r\n\n\n\n\n\n\n\n");

    r.channel_counter = chan.empty() ? "" : "acp127.channel." + chan;
    r.serial_counter = "acp127.station." + v(m, "originator");
    r.serial_wrap = 9999;
    return out + "NNNN";
}

}  // namespace mars
}  // namespace pna
