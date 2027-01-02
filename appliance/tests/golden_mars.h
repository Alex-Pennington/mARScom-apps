// The MARS golden cases that tests/golden does not hold, and what the program
// reads back from every golden message and from every sample in the tree
// (mARScom docs/service-modules.md, 3.2). Part of test_golden.cpp, which
// includes it after its own helpers; the files are in tests/golden-mars.
//
// Every call, routing indicator and key is invented.

// ---- reading ----------------------------------------------------------

std::string address_line(const acp127::Address& a) { return a.ri + "|" + a.plain; }
std::string address_list(const std::vector<acp127::Address>& v) {
    std::string o;
    for (auto& a : v) o += "[" + address_line(a) + "]";
    return o;
}
std::string word_list(const std::vector<std::string>& v) {
    std::string o;
    for (auto& s : v) o += "[" + s + "]";
    return o;
}

const char* digest_name(msgform::DigestState s) {
    switch (s) {
        case msgform::DigestState::Absent: return "absent";
        case msgform::DigestState::Malformed: return "malformed";
        case msgform::DigestState::Unverified: return "unverified";
        case msgform::DigestState::Wrong: return "wrong";
        case msgform::DigestState::Correct: return "correct";
    }
    return "?";
}

std::optional<station::Card> golden_card(const std::string& call) {
    if (call != "AAM497" && call != "AAR9AA") return std::nullopt;
    return station::card_of(*fixed_identity(call));
}

// Kind, fields, digest state and warnings of one message, by every reader the
// program has: received::parse, the digest, the signature, acp201 and the
// ACP 127 reader of our own messages.
std::string read_of(const std::string& body) {
    const msgform::Rules& rules = msgform::rules_for(nullptr);
    std::ostringstream o;
    o << "format=" << received::format_of(body) << "\n";
    if (codress::is_codress(body)) o << "codress key=" << codress::indicator_of(body) << "\n";
    const msgform::Digest d = rules.digest(body);
    o << "digest=" << digest_name(d.state) << " value=" << d.value << "\n";
    const station::SigCheck sc = station::check_signature(body, golden_card);
    o << "signature=" << sc.state << " signer=" << sc.signer << "\n";

    received::Message m;
    std::string err;
    if (received::parse(body, m, &err)) {
        o << "form=" << received::form_name(m.form) << " procedure=" << received::procedure(m) << "\n"
          << "channel=" << m.channel << " channel_serial=" << m.channel_serial << "\n"
          << "prec=" << (m.prec ? std::string(1, m.prec) : std::string()) << " routing=" << word_list(m.routing)
          << " originator=" << m.originator << " relay=" << word_list(m.relay) << "\n"
          << "serial=" << m.serial << " time_filed=" << m.time_filed << " security=" << m.security
          << " zek=" << m.zek << " " << m.zek_line << "\n";
        if (m.has_dtg)
            o << "dtg=" << m.dtg.day << " " << m.dtg.hour << " " << m.dtg.minute << " " << m.dtg.zone << " "
              << m.dtg.month << " " << m.dtg.year << "\n";
        o << "key_indicator=" << m.key_indicator << " group_count=" << m.group_count
          << " enciphered=" << m.enciphered << "\n"
          << "from=" << address_line(m.from) << " to=" << address_list(m.to) << " info=" << address_list(m.info)
          << " xmt=" << address_list(m.xmt) << "\n"
          << "class_line=" << m.class_line << "\ntext=" << word_list(m.text) << "\n"
          << "serial_again=" << m.serial_again << " digest=" << m.digest << " signature=" << m.signature
          << " correction=" << m.correction << "\n"
          << "section=" << m.section << "/" << m.sections << " part=" << m.part << "/" << m.parts << "\n"
          << "warnings=" << word_list(m.warnings) << "\n";
        msgform::RepeatRequest again;
        if (d.state == msgform::DigestState::Wrong && rules.repeat_request(m, "ID-1", again))
            o << "repeat_request=" << again.form << "|" << again.refs << "|" << again.text << "\n";
    } else {
        o << "not read: " << err << "\n";
    }

    if (acp201::looks_like_chat(body) || body.compare(0, 5, "chat|") == 0) {
        acp201::Chat c;
        std::string why;
        const bool ok = acp201::parse(body, c, &why, true);
        o << "chat ok=" << ok << " " << why << "\n";
        if (ok)
            o << "to=" << c.to << " from=" << c.from << " kind=" << acp201::kind_name(c.kind) << " number=" << c.number
              << " comp=" << c.comp << "\ntext=" << c.text << "\ntime=" << c.hour << ":" << c.minute
              << " zulu=" << c.zulu << " day=" << c.day << " over=" << c.over << "\n"
              << "cp_id=" << c.cp_id << " instructions=" << c.instructions << "\n"
              << "receipt prec=" << (c.prec ? std::string(1, c.prec) : std::string()) << " of=" << c.receipt_of
              << " serial=" << c.receipt_serial << " time=" << c.receipt_time << " by=" << word_list(c.receipt_by)
              << "\nwarnings=" << word_list(c.warnings) << "\n";
    }
    acp201::CpReply r;
    if (acp201::parse_cp_reply(body.substr(0, body.find_first_of("\r\n")), r))
        o << "cp reply kind=" << static_cast<int>(r.kind) << " id=" << r.id << " from=" << r.from << "\n";

    acp127::Message a;
    std::string why;
    if (acp127::parse(body, a, &why, rules, msgform::built_in_rules().markings())) {
        std::ostringstream x;
        x << "acp127 automatic=" << a.automatic << " channel=" << a.channel << " " << a.channel_serial
          << " prec=" << a.prec << " routing=" << word_list(a.routing) << " mars_fl3=" << a.mars_fl3
          << " originator=" << a.originator_ri << " serial=" << a.station_serial << "\nfiled=" << a.filing_day << " "
          << a.filing_yday << " " << a.filing_hour << " " << a.filing_minute << " security_line=" << a.security_line
          << " instructions=" << a.transmission_instructions << " dtg=" << a.dtg.day << " " << a.dtg.hour << " "
          << a.dtg.minute << " " << a.dtg.zone << " " << a.dtg.month << " " << a.dtg.year << "\n"
          << "from=" << address_line(a.from) << " to=" << address_list(a.to) << " info=" << address_list(a.info)
          << " xmt=" << address_list(a.xmt) << " line10=" << a.line10 << " marking=" << a.marking
          << " off_line=" << a.off_line << " correction=" << a.correction << "\ntext=" << a.text << "\n";
        o << x.str();
    } else {
        o << "acp127 not read: " << why << "\n";
    }
    return o.str();
}

// ---- composing: text shapes and address shapes ---------------------------

// The template that goes in a procedure: FREE_FORM where it may.
const compose::Template* template_for(const std::string& proc) {
    auto allows = [&](const compose::Template& x) {
        return std::find(x.procedures.begin(), x.procedures.end(), proc) != x.procedures.end();
    };
    const compose::Template* t = compose::find_template("FREE_FORM");
    if (t && allows(*t)) return t;
    for (auto& x : compose::templates())
        if (allows(x)) return &x;
    return nullptr;
}

std::string many_lines(int n) {
    std::string o;
    for (int i = 1; i <= n; ++i) o += "LINE " + std::to_string(i) + " OF A LONG MESSAGE THAT IS SENT WHOLE\n";
    return o;
}

// Every field of the form filled, then `over` put on top of it.
void composed(const std::string& name, const compose::Template& t, const std::string& proc,
              const std::map<std::string, std::string>& over) {
    const compose::Context ctx = context(kVariants[1]);
    compose::Draft d{t.id, proc, {}};
    std::string err;
    for (auto& f : compose::form(t.id, proc, ctx, &err))
        if (f.key != "channel" && f.key != "wrap") d.values[f.key] = filled(f, proc);
    for (auto& [k, v] : over)
        if (d.values.count(k) || k == "wrap" || k == "channel") d.values[k] = v;
    const auto r = compose::check(d, ctx, compose::Serials{7, 42, 51, {43, 44, 45, 46}, {8, 9}});
    add("mars/cases.txt", name, describe(r));
    if (r.ready) {
        keep(name, r.message);
        for (size_t i = 1; i < r.sections.size(); ++i) keep(name + " section " + std::to_string(i + 1), r.sections[i]);
    }
}

void mars_compose_cases() {
    const std::map<std::string, std::string> texts = {
        {"long lines", std::string(kLong) + " " + kLong + "\nSHORT\n" + kLong},
        {"long word", "BEFORE\n" + std::string(120, 'X') + "\nAFTER"},
        {"empty lines and runs of spaces",
         "\n\nFIRST    LINE   WITH     RUNS\n\n\n   INDENTED LINE   \n\nLAST\n\n"},
        {"long message", many_lines(130)},
        {"over one link message", many_lines(260)},
    };
    const std::map<std::string, std::string> addresses = {
        {"routing", "UHAAAA UHAAAA UHAAAB UHAAAA"},
        {"calls", "AAR9AA AAR8BB AAR9AA AAR7CC"},
        {"call", "AAR9AA AAR8BB AAR9AA"},
        {"to", "UHAAAA/TEST ONE\nUHAAAA/TEST ONE\nTEST PLAIN NAME\nAAR9AA"},
        {"info", "UHAAAB/TEST TWO\nTEST PLAIN INFO\nUHAAAA/TEST ONE"},
        {"from", "AAR4XX"},
    };
    const std::map<std::string, std::string> many = {
        {"calls", "AAR1AA AAR2AA AAR3AA AAR4AA AAR5AA AAR6AA AAR7AA AAR8AA AAR9AA AAR1BB"},
        {"routing", "UHAAAA UHAAAB UHAAAC UHAAAD UHAAAE UHAAAF UHAAAG UHAAAH UHAAAI UHAAAJ UHAAAK UHAAAL"},
        {"call", "AAR1AA AAR2AA AAR3AA AAR4AA AAR5AA AAR6AA"},
    };
    for (const auto& p : compose::procedures()) {
        const compose::Template* t = template_for(p.id);
        CHECK(t);
        if (!t) continue;
        for (auto& [shape, text] : texts)
            for (const char* wrap : {"N", "Y"})
                composed(p.id + " " + shape + " wrap=" + wrap, *t, p.id, {{"text", text}, {"wrap", wrap}});
        composed(p.id + " repeated and mixed addresses", *t, p.id, addresses);
        composed(p.id + " many addressees", *t, p.id, many);
        composed(p.id + " channel letters", *t, p.id, {{"channel", "XYZ"}});
        composed(p.id + " lower case and symbols", *t, p.id, {{"text", "Mixed Case: a & b # \"c\" ; 100% @ x_y"}});
    }
}

// ---- chat lines --------------------------------------------------------

void mars_chat_cases() {
    struct Line {
        const char* name;
        const char* text;
    };
    const Line kLines[] = {
        {"ver", "VER"},
        {"qru", "QRU U,A"},
        {"qru comp", "QRU U,A [COMP]"},
        {"zee", "ZEE 2"},
        {"qsl", "QSL 3"},
        {"traffic complete", "TRAFFIC COMPLETE"},
        {"sql", "SQL SELECT * FROM TEST"},
        {"text with slashes", "MARSSTATUS/AAR9AA/OH//"},
        {"text", "Free text, lower case & symbols # \"here\""},
    };
    const std::string cp_id = acp201::cp_chat_id("AAR9AA", kNow * 1000 + 123);
    add("mars/cases.txt", "chat id", cp_id);
    auto build = [&](const std::string& name, const acp201::Chat& c) {
        std::string err;
        const std::string line = acp201::build(c, &err);
        add("mars/cases.txt", name, line.empty() ? "not built: " + err : line);
        if (!line.empty()) keep(name, line);
    };
    auto base = [&](const std::string& text) {
        acp201::Chat c;
        c.to = "AAR9AA";
        c.from = "AAM497";
        c.text = text;
        c.hour = 12;
        c.minute = 34;
        return c;
    };
    for (auto& l : kLines) {
        build(std::string("chat line ") + l.name, base(l.text));
        acp201::Chat cp = base(l.text);
        cp.cp_id = cp_id;
        cp.day = 22;
        build(std::string("chat CP form ") + l.name, cp);
        cp.over = true;
        cp.instructions = "PLEASE RECEIPT";
        build(std::string("chat CP form over with instructions ") + l.name, cp);
    }
    acp201::Chat several = base("TO SEVERAL");
    several.to = "AAR9AA AAR8BB AAR7CC";
    build("chat line to several", several);
    // CP's text may run over several lines. build() writes one line only, so
    // this one is written out as CP sends it, to be read.
    keep("chat CP form several lines heard", "chat|" + cp_id +
                                                 "|AAM497 DE AAR9AA // \r\n\r\nFIRST LINE\r\nSECOND LINE\r\n\r\n"
                                                 "FOURTH LINE\r\n\r\n // K 22-1234Z");

    for (char prec : {'Z', 'O', 'P', 'R'}) {
        acp201::Chat c = base("");
        c.to = "ALL-CM";
        c.from = "AAR4XR-CM";
        c.kind = acp201::Kind::Receipt;
        c.prec = prec;
        c.receipt_of = "UHSCTZ";
        c.receipt_serial = "25";
        c.receipt_time = "3051616";
        c.receipt_by = {"AAR4XR"};
        build(std::string("receipt line ") + prec, c);
        c.receipt_by = {"AAR4XR", "AAR9AA"};
        build(std::string("receipt line two stations ") + prec, c);
        c.receipt_time = "";
        build(std::string("receipt line no time filed ") + prec, c);
    }

    using R = acp201::CpReply::Kind;
    const std::pair<const char*, acp201::CpReply> replies[] = {
        {"ack", {R::Ack, cp_id, ""}},
        {"ack by relay", {R::Ack, cp_id, "AAR8BB"}},
        {"nack", {R::Nack, cp_id, ""}},
        {"canx", {R::Canx, cp_id, ""}},
    };
    for (auto& [name, r] : replies) {
        const std::string line = acp201::build_cp_reply(r);
        add("mars/cases.txt", std::string("cp reply ") + name, line);
        keep(std::string("cp reply ") + name, line);
    }
}

// ---- a station ----------------------------------------------------------

// bbs::stop releases the core's BBS engine (test_golden.cpp, bbs_paths).
struct StopCore {
    void operator()(Core* c) const {
        bbs::stop(*c);
        delete c;
    }
};
using MarsCore = std::unique_ptr<Core, StopCore>;

MarsCore mars_core(const fs::path& dir, const std::string& name, const std::string& call,
                                std::unique_ptr<ModemDriver> modem = std::make_unique<LoopbackModem>(0),
                                int quiet_s = 0) {
    CoreConfig cfg{call, (dir / (name + ".db")).string(), 3, 1, true};
    if (quiet_s) cfg.loose_quiet_s = quiet_s;
    MarsCore core(new Core(on_mars_link(cfg), std::move(modem)));
    core->set_services(test_services());
    core->set_ops(std::make_shared<Ops>(core->station(), core->db_path()));
    release_quietly(*core);
    return core;
}

// A received message, read by the API as an operator sees it.
void heard_and_read(Station& s, Store& inbox, const std::string& id, const std::string& src, const std::string& body) {
    received_row(inbox, id, src, "AAM497", body);
    keep("received " + id, body);
    for (const char* cmd : {"parse_traffic", "parse_acp127", "get", "reply_draft"})
        add(s.file, id + std::string(" ") + cmd, ApiServer::handle(s.core, json_line({{"cmd", cmd}, {"id", id}})));
}

std::string with_digest(const std::string& message, const std::string& digest) {
    const size_t p = message.rfind("NNNN");
    return message.substr(0, p) + "[DIGEST:" + digest + "]\r\n" + message.substr(p);
}

void mars_station_cases(const fs::path& dir) {
    std::string err;
    auto core = mars_core(dir, "cases", "AAM497");
    core->set_identity(fixed_identity("AAM497"), (dir / "cases.id").string());
    auto ring = std::make_shared<keys::Keyring>((dir / "cases.keys").string());
    CHECK(ring->load(&err));
    core->set_keyring(ring);
    auto slot = cipher::Slot::open(std::string(PNA_BUILD_DIR) + "/test_fixed_module.so", &err);
    CHECK(slot);
    if (!slot) return;
    core->set_cipher(slot);
    CHECK(core->set_link_format("AAR6PL", "plain", &err));
    Station s{*core, "mars/station.txt", {}};
    s.run("key_import", {{"cmd", "key_import"}, {"text", keys::format_tape(fixed_tape())}}, 0);
    s.run("book collective",
          {{"cmd", "book_put"}, {"service", "mars"}, {"name", "TESTGROUP"}, {"kind", "collective"},
           {"members", "AAR9AA;AAR8BB;AAR7CC"}}, 0);
    Store inbox(core->db_path());

    // Codress: repeated routing, long text, a group, signed inside.
    const std::map<std::string, std::string> codress = {
        {"cmd", "compose_send"}, {"service", "mars"}, {"template", "FREE_FORM"}, {"procedure", "ACP127_CODRESS"},
        {"to_station", "AAR9AA"}, {"routing", "UHAAAA UHAAAA UHAAAB"}, {"to", "UHAAAA/TEST ONE\nUHAAAB/TEST TWO"},
        {"info", "UHAAAC/TEST THREE"}, {"key", "QXR01"}, {"sign", "Y"}, {"text", many_lines(20)}};
    s.run("codress long", codress);
    auto group = codress;
    group["to_station"] = "TESTGROUP";
    group["sign"] = "N";
    group["text"] = "TO THE GROUP";
    s.run("codress group", group, 3);

    // The direct commands.
    const std::map<std::string, std::string> d127 = {
        {"cmd", "send_acp127"}, {"service", "mars"}, {"to_station", "AAR9AA"},
        {"routing", "UHAAAA UHAAAA UHAAAB"}, {"originator_ri", "AAM497"}, {"from", "AAR4XX"},
        {"to", "UHAAAA/TEST ONE\nTEST PLAIN NAME"},
        {"text", "\nFIRST    LINE\n\n\n   INDENTED\n" + std::string(kLong) + "\n"}};
    s.run("send_acp127 repeated routing and spaces", d127);
    for (const char* prec : {"Z", "O", "P", "R"}) {
        auto r = d127;
        r["prec"] = prec;
        s.run(std::string("send_acp127 ") + prec, r);
    }
    s.run("send_acp126 repeated calls",
          {{"cmd", "send_acp126"}, {"service", "mars"}, {"to_station", "AAR9AA"},
           {"calls", "AAR9AA AAR8BB AAR9AA AAR7CC"}, {"station", "AAM497"}, {"procedure", "plaindress"},
           {"from", "TEST ORIGIN"}, {"to", "UHAAAA/TEST ONE\nTEST TWO"},
           {"text", "\nFIRST    LINE\n\n\n   INDENTED\n" + std::string(kLong) + "\n"}});

    // Chat through compose: a plain-link station and several called.
    for (const char* to : {"AAR6PL", "AAR9AA"})
        s.run(std::string("compose_send chat ") + to,
              {{"cmd", "compose_send"}, {"service", "mars"}, {"template", "FREE_FORM"}, {"procedure", "ACP201_CHAT"},
               {"to_station", to}, {"call", "AAR9AA AAR8BB"}, {"text", "TEST CHAT"}});

    // Net call-up: exercise, a long roster, missing stations only.
    s.run("sched_put", {{"cmd", "sched_put"}, {"name", "TEST DRILL"}, {"days", "daily"}, {"time", "1200"},
                        {"exercise", "true"}, {"roster", "AAR9AA,AAR8BB,AAR7CC"}}, 0);
    s.run("sched_open", {{"cmd", "sched_open"}, {"name", "TEST DRILL"}}, 0);
    s.run("net_checkin", {{"cmd", "net_checkin"}, {"station", "AAR8BB"}}, 0);
    s.run("net_callup exercise missing", {{"cmd", "net_callup"}, {"service", "mars"}, {"prec", "O"}});
    s.run("net_callup exercise all", {{"cmd", "net_callup"}, {"service", "mars"}, {"who", "all"}, {"text", "LINE ONE\nLINE TWO"}});
    s.run("net_close", {{"cmd", "net_close"}}, 0);
    s.run("net_open long", {{"cmd", "net_open"}, {"name", "TEST LONG"},
                            {"roster", "AAR1AA,AAR2AA,AAR3AA,AAR4AA,AAR5AA,AAR6AA,AAR7AA,AAR8AA,AAR9AA,AAR1BB,AAR2BB"}}, 0);
    s.run("net_callup long roster", {{"cmd", "net_callup"}, {"service", "mars"}, {"unclas", "false"}});
    s.run("net_callup long roster unclas", {{"cmd", "net_callup"}, {"service", "mars"}, {"unclas", "true"},
                                            {"channel", "XYZ"}, {"prec", "Z"}});

    // Received traffic: the receipt for each precedence and form, then the
    // digest that fails and the repeat request.
    for (const char* prec : {"ZZ", "OO", "PP", "RR"}) {
        const std::string id = std::string("IN-") + prec;
        std::string body = traffic("AAM497", "AAR9AA", 71, "RECEIPT THIS");
        body.replace(body.find("RR "), 2, prec);
        heard_and_read(s, inbox, id, "AAR9AA", body);
        s.run("qsl " + id, {{"cmd", "qsl"}, {"id", id}, {"send", "Y"}});
    }
    heard_and_read(s, inbox, "IN-PL", "AAR6PL", traffic("AAM497", "AAR6PL", 72, "FROM A PLAIN LINK"));
    s.run("qsl plain link", {{"cmd", "qsl"}, {"id", "IN-PL"}, {"send", "Y"}});
    heard_and_read(s, inbox, "IN-126", "AAR9AA", "VZCZC\r\nAAM497 DE AAR9AA NR 012\r\nBT\r\nUNCLAS\r\nCALL UP\r\nBT\r\nNNNN\r\n");
    s.run("qsl ACP 126", {{"cmd", "qsl"}, {"id", "IN-126"}, {"send", "Y"}}, -1);

    // A message the program composed, with one character changed on the way.
    compose::Context ctx = context(kVariants[1]);
    compose::Draft d{"FREE_FORM", "16L_P2P_FULL", {}};
    for (auto& f : compose::form(d.template_id, d.procedure, ctx, &err))
        if (f.key != "channel" && f.key != "wrap") d.values[f.key] = filled(f, d.procedure);
    const std::string good = compose::check(d, ctx, compose::Serials{7, 42, 51}).message;
    CHECK(!good.empty());
    std::string garbled = good;
    const size_t at = garbled.find("LONG TEST");
    CHECK(at != std::string::npos);
    if (at != std::string::npos) garbled[at] = 'S';
    heard_and_read(s, inbox, "IN-GOOD", "AAR4XX", good);
    heard_and_read(s, inbox, "IN-BAD", "AAR4XX", garbled);
    const std::string plain = "RR AAM497\r\nDE AAR9AA 3261200\r\nBT\r\nUNCLAS\r\nNO SERIAL HERE\r\nBT\r\nNNNN\r\n";
    heard_and_read(s, inbox, "IN-NOSERIAL", "AAR9AA", with_digest("VZCZC\r\n" + plain, "0000"));
    heard_and_read(s, inbox, "IN-LOWER", "AAR9AA",
                   with_digest("VZCZC\r\n" + plain, "d41d8cd98f00b204e9800998ecf8427e"));
    heard_and_read(s, inbox, "IN-EMPTY", "AAR9AA", with_digest("VZCZC\r\n" + plain, ""));
    for (const char* id : {"IN-BAD", "IN-NOSERIAL"}) {
        JsonValue reply;
        CHECK(parse_json(ApiServer::handle(*core, json_line({{"cmd", "parse_traffic"}, {"id", id}})), reply));
        const JsonValue* again = reply.get("repeat_request");
        CHECK(again);
        if (!again) continue;
        auto str = [&](const char* k) { return again->get(k) ? again->get(k)->s : std::string(); };
        for (const char* proc : {"16L_P2P_FULL", "16L_P2P_ABBR"})
            s.run(std::string("repeat request ") + id + " " + proc,
                  {{"cmd", "compose_send"}, {"service", "mars"}, {"template", str("template")}, {"procedure", proc},
                   {"to_station", str("to_station")}, {"routing", "AAR9AA"}, {"to", "UHAAAA/TEST ONE"},
                   {"refs", str("refs")}, {"svc_text", str("svc_text")}});
    }
}

// The BBS commands the bbs golden file does not give: pages of ZEE, ZDK, SYNC.
void mars_bbs_cases(const fs::path& dir) {
    auto core = mars_core(dir, "bbs2", "AAM499");
    Station s{*core, "mars/bbs.txt", {}};
    s.run("bbs_set", {{"cmd", "bbs_set"}, {"machine_mode", "true"}, {"accept", "all"}, {"commands_ct_only", "false"},
                      {"ack_delay_ms", "0"}, {"zee_max_bytes", "256"}}, 0);
    bbs::Engine& engine = bbs::engine(*core);
    Store inbox(core->db_path());
    int n = 0;
    auto hear = [&](const std::string& name, const std::string& src, const std::string& body) {
        received_row(inbox, "IN-" + std::to_string(++n), src, "AAM499", body);
        for (int i = 0; i < 3; ++i) engine.pump();
        s.queued(name);
    };
    hear("long traffic held", "AAR7ZZ", traffic("AAM499 AAR9AA", "AAR7ZZ", 41, many_lines(12)));
    hear("second traffic held", "AAR7ZZ", traffic("AAM499 AAR9AA", "AAR7ZZ", 42, "SHORT ONE"));
    auto command = [&](const std::string& words) {
        hear("command " + words, "AAR9AA", "AAM499-CM DE AAR9AA // " + words + " // 1200Z K");
    };
    for (const char* words : {"QRU U,A", "ZEE 1", "ZDK 2", "ZDK", "ZDK 99", "ZEE 2 9", "ZEE", "QSL 9", "SYNC",
                              "QRU AAR9AA"})
        command(words);
}

// A stream of bare text, cut into messages as the program cuts it.
void mars_stream_cases(const fs::path& dir) {
    auto tape_modem = std::make_unique<TapeModem>();
    TapeModem* tape = tape_modem.get();
    auto core = mars_core(dir, "stream", "AAM497", std::move(tape_modem), 1);
    std::string err;
    CHECK(core->set_link_format("AAR9AA", "plain", &err));
    core->start();
    release_quietly(*core);
    // The `due` sends are waited for, however long the disk takes (60 s is only
    // for a failure); then what else follows within 2 s.
    auto sent = [&](const std::string& name, int due) {
        int n = 0;
        for (std::string out; !(out = tape->next(n < due ? 3000 : 100)).empty();) {
            add("mars/stream.txt", name + " sent " + std::to_string(++n), out);
            keep(name + " sent " + std::to_string(n), out);
        }
        CHECK(n >= due);
    };
    add("mars/stream.txt", "send_chat",
        ApiServer::handle(*core, json_line({{"cmd", "send_chat"}, {"service", "mars"}, {"to_station", "AAR9AA"},
                                            {"call", "AAR9AA"}, {"station", "AAM497"}, {"text", "OUR CHAT"}})));
    sent("our chat", 1);
    const std::string id = acp201::cp_chat_id("AAM497", kNow * 1000 + 123);
    const std::string one = traffic("AAM497", "AAR9AA", 81, "FIRST IN THE BURST");
    const std::string two = traffic("AAM497", "AAR9AA", 82, "SECOND IN THE BURST");
    const std::string chat = "chat|AAR9AA221200000|AAM497 DE AAR9AA //\r\n\r\nCP CHAT IN THE BURST\r\n\r\n// K 22-1200Z\r\n";
    const std::string old = "AAM497 DE AAR8BB // OLD CHAT LINE // 1200Z K\r\n";
    const std::string burst = "NOISE BEFORE\r\n" + old + one + chat + "ZCZC\r\n" + two + "ack|" + id + "\r\nnack|" +
                              id + "\r\ncanx|" + id + "\r\nack|NOT-OURS\r\nnoise after\r\n";
    tape->hear(burst);
    sent("burst", 1);
    // Traffic cut off by the next start, and one cut off at the end.
    tape->hear(one.substr(0, one.size() / 2) + two.substr(0, two.size() - 8) +
               "chat|AAR9AA221200001|AAM497 DE AAR9AA // CUT SHORT");
    sent("cut off", 1);
    std::this_thread::sleep_for(std::chrono::seconds(3));
    sent("after quiet", 0);
    core->stop();
    auto rows = core->list(1000);
    std::sort(rows.begin(), rows.end(), [](const Message& a, const Message& b) {
        return std::tie(a.direction, a.id, a.body) < std::tie(b.direction, b.id, b.body);
    });
    for (auto& m : rows) {
        add("mars/stream.txt", "row " + m.direction + " " + m.id, row_text(*core, m));
        keep("stream " + m.id, m.body);
    }
    // The configured quiet time is the one in force: with an hour, cut-off text
    // is held, where the program's own 5 s would answer. A slow disk can only
    // delay a send, so it cannot turn this red.
    auto held_modem = std::make_unique<TapeModem>();
    TapeModem* held = held_modem.get();
    auto quiet = mars_core(dir, "quiet", "AAM497", std::move(held_modem), 3600);
    CHECK(quiet->set_link_format("AAR9AA", "plain", &err));
    quiet->start();
    release_quietly(*quiet);
    held->hear("chat|AAR9AA221200002|AAM497 DE AAR9AA // CUT SHORT");
    CHECK(held->next(300).empty());  // 6 s
    quiet->stop();
}

// ---- the read results ---------------------------------------------------

void mars_read_results() {
    for (auto& [name, body] : g_messages) add("mars/read.txt", name, read_of(body));
    std::vector<fs::path> files;
    for (const char* set : {"mars-samples", "mars-samples-b2"})
        for (auto& e : fs::directory_iterator(fs::path(PNA_SOURCE_DIR) / "tests" / "fixtures" / set))
            if (e.path().extension() == ".txt") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    CHECK(files.size() > 50);
    for (auto& f : files)
        add("mars/read.txt", f.parent_path().filename().string() + "/" + f.filename().string(), read_of(slurp(f)));
}
