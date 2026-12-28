// The ARS golden cases: each form that the amateur service sends, and what the
// program reads from it. Part of test_golden.cpp, which includes it after its
// own helpers; the files are in tests/golden-ars.
//
// Every call, routing indicator and key is invented.

// The ARS test table. The station's call is its address here, so that no
// identity file is needed, and encryption is on, so that codress is covered.
std::shared_ptr<const Services> ars_services() {
    std::string t = slurp(test_services_source_dir() + "/../test-services/ars.json");
    auto swap = [&](const std::string& was, const std::string& now) {
        const size_t p = t.find(was);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.replace(p, was.size(), now);
    };
    swap(R"("identity_file": "ars/own_address.txt")", R"("identity_file": null)");
    swap(R"("listen_only_without_call": true)", R"("listen_only_without_call": false)");
    swap(R"("encryption": false)", R"("encryption": true)");
    swap(R"("automatic_modes": [])", R"("automatic_modes": ["auto_qsl", "machine"])");
    std::vector<std::string> refused;
    auto s = Services::from_texts({{"ars", t}}, &refused);
    CHECK(refused.empty());
    return s;
}

// What the ARS service reads from one message.
std::string ars_read(const std::string& body, const Service* sv) {
    std::ostringstream o;
    o << "format=" << received::format_of(body, sv) << " digest=" << digest::check_name(digest::check(body, sv));
    if (codress::is_codress(body, sv)) o << " codress key=" << codress::indicator_of(body, sv);
    received::Message m;
    std::string err;
    if (!received::parse(body, m, &err, sv)) return o.str() + "\nnot read: " + err;
    o << "\nform=" << received::form_name(m.form) << " procedure=" << received::procedure(m, sv) << " prec="
      << (m.prec ? std::string(1, m.prec) : std::string()) << " originator=" << m.originator << " serial=" << m.serial
      << " time_filed=" << m.time_filed << " channel=" << m.channel << " " << m.channel_serial
      << "\nrouting=" << word_list(m.routing) << " from=" << address_line(m.from) << " to=" << address_list(m.to)
      << " info=" << address_list(m.info) << "\nclass_line=" << m.class_line << " security=" << m.security
      << " enciphered=" << m.enciphered << " group_count=" << m.group_count << "\ntext=" << word_list(m.text)
      << "\nwarnings=" << word_list(m.warnings);
    return o.str();
}

// A form composed for the ARS service, with fixed serials.
void ars_composed(const Service* sv, const std::string& name, const std::string& tmpl, const std::string& proc,
                  const std::map<std::string, std::string>& values) {
    compose::Context ctx = context(kVariants[1]);
    ctx.station = "QQRAA1";
    ctx.service = sv;
    compose::Draft d{tmpl, proc, values};
    const auto r = compose::check(d, ctx, compose::Serials{7, 42, 51, {43, 44}, {8, 9}});
    add("ars/forms.txt", name, describe(r));
    if (!r.ready) return;
    add("ars/read.txt", name, ars_read(r.message, sv));
}

void ars_compose_cases() {
    const auto services = ars_services();
    const Service* sv = services->find("ars");
    CHECK(sv);
    if (!sv) return;
    const std::string lines = std::string("TEST LINE ONE\nQQRBB2 AND QQRCC3\n\n") + kLong;
    const std::map<std::string, std::string> envelope = {
        {"routing", "QQRBB2 QQRCC3"}, {"originator", "QQRAA1"}, {"from", "QQRAA1"},
        {"to", "QQRBB2/TEST ONE\nTEST PLAIN NAME"}, {"info", "QQRCC3"}, {"calls", "QQRBB2 QQRCC3"},
        {"station", "QQRAA1"}, {"to_station", "QQRBB2"}, {"prec", "P"}};
    for (const char* proc : {"ACP127_PLAINDRESS", "ACP127_CODRESS", "ACP126_PLAINDRESS", "ACP126_SIMPLE"})
        for (const char* wrap : {"N", "Y"}) {
            auto v = envelope;
            v["text"] = lines;
            if (std::string(proc) != "ACP127_CODRESS") v["wrap"] = wrap;
            else if (std::string(wrap) == "Y") continue;
            else v["key"] = "QXR01";
            ars_composed(sv, std::string("free text ") + proc + " wrap=" + wrap, "FREE_FORM", proc, v);
        }
    for (const char* mark : {"UNCLAS", "UNCLAS EFTO", "CLEAR"})
        for (const char* proc : {"ACP127_PLAINDRESS", "ACP126_PLAINDRESS", "ACP126_SIMPLE"}) {
            auto v = envelope;
            v["text"] = "MARKING TEST";
            v["class"] = mark;
            ars_composed(sv, std::string("marking ") + mark + " " + proc, "FREE_FORM", proc, v);
        }
    for (const char* proc : {"ACP127_PLAINDRESS", "ACP126_PLAINDRESS", "ACP126_SIMPLE"}) {
        auto v = envelope;
        v["refs"] = "147 060426Z NOV 2026";
        v["svc_text"] = "PLEASE SEND THIS MESSAGE AGAIN.";
        ars_composed(sv, std::string("service message ") + proc, "SVC", proc, v);
    }
    ars_composed(sv, "chat line", "FREE_FORM", "ACP201_CHAT",
                 {{"call", "QQRBB2"}, {"station", "QQRAA1"}, {"text", "Test chat # 1"}});
    ars_composed(sv, "plain text", "PLAIN", "PLAIN", {{"text", lines}, {"to_station", "QQRBB2"}});
}

void ars_station_cases(const fs::path& dir) {
    const std::string db = (dir / "ars.db").string();
    CoreConfig cfg{"QQRAA1", db, 3, 1, true};
    cfg.loose_quiet_s = 1;
    cfg.rx_service = "ars";
    auto modem = std::make_unique<TapeModem>();
    TapeModem* tape = modem.get();
    Core core(cfg, std::move(modem));
    core.set_services(ars_services());
    release_quietly(core);
    core.set_ops(std::make_shared<Ops>(core.station(), core.db_path()));
    core.set_identity(fixed_identity("QQRAA1"), (dir / "ars.id").string());
    auto ring = std::make_shared<keys::Keyring>((dir / "ars.keys").string());
    std::string err;
    CHECK(ring->load(&err));
    core.set_keyring(ring);
    auto slot = cipher::Slot::open(std::string(PNA_BUILD_DIR) + "/test_fixed_module.so", &err);
    CHECK(slot);
    if (!slot) return;
    core.set_cipher(slot);
    // ars-null draws a fresh nonce each time, so for the recorded bytes the
    // same fixed module and tape key stand in the place of the published key
    // (test_ars_cipher covers ars-null itself). It is not a published key:
    // the replies say nothing of one.
    static cipher::Published fixed;
    fixed.slot = slot;
    fixed.indicator = fixed_tape().keys[0].indicator;
    fixed.key = fixed_tape().keys[0].secret;
    fixed.net = fixed_tape().net;
    fixed.notice = false;
    pna::ars::replace_published_for_test(&fixed);
    struct PutBack {
        ~PutBack() { pna::ars::replace_published_for_test(nullptr); }
    } put_back;
    CHECK(core.set_link_format("QQRCC3", "plain", &err));
    const auto services = ars_services();
    const Service* sv = services->find("ars");

    Station s{core, "ars/station.txt", {}};
    s.run("key_import", {{"cmd", "key_import"}, {"text", keys::format_tape(fixed_tape())}}, 0);
    for (const char* proc : {"ACP127_PLAINDRESS", "ACP127_CODRESS", "ACP126_PLAINDRESS", "ACP126_SIMPLE",
                             "ACP201_CHAT", "PLAIN"}) {
        const std::string p = proc;
        std::map<std::string, std::string> req = {
            {"cmd", "compose_send"}, {"service", "ars"}, {"template", p == "PLAIN" ? "PLAIN" : "FREE_FORM"},
            {"procedure", p}, {"to_station", "QQRBB2"}, {"text", "TEST MESSAGE"}};
        if (p.rfind("ACP127", 0) == 0) req["routing"] = "QQRBB2";
        if (p == "ACP127_PLAINDRESS" || p == "ACP127_CODRESS" || p == "ACP126_PLAINDRESS") req["to"] = "QQRBB2/TEST ONE";
        if (p.rfind("ACP126", 0) == 0) req["calls"] = "QQRBB2";
        if (p == "ACP201_CHAT") req["call"] = "QQRBB2";
        if (p == "ACP127_CODRESS") req["key"] = "QXR01";
        s.run("compose_send " + p, req);
    }
    const std::map<std::string, std::string> d127 = {
        {"cmd", "send_acp127"}, {"service", "ars"}, {"to_station", "QQRBB2"}, {"routing", "QQRBB2"},
        {"originator_ri", "QQRAA1"}, {"from", "QQRAA1"}, {"to", "QQRBB2"}, {"text", "TEST LINE ONE\nTEST LINE TWO"}};
    s.run("send_acp127", d127);
    auto file = d127;
    file["cmd"] = "send_file";
    file["file_name"] = "test.bin";
    file["file_b64"] = "AAECAwQKDf+AdGVzdA==";
    s.run("send_file", file);
    const std::map<std::string, std::string> d126 = {
        {"cmd", "send_acp126"}, {"service", "ars"}, {"to_station", "QQRBB2"}, {"calls", "QQRBB2 QQRCC3"},
        {"station", "QQRAA1"}, {"text", "TEST LINE ONE"}};
    s.run("send_acp126 simple", d126);
    auto p126 = d126;
    p126["procedure"] = "plaindress";
    p126["from"] = "QQRAA1";
    p126["to"] = "QQRBB2";
    s.run("send_acp126 plaindress", p126);
    s.run("send_chat", {{"cmd", "send_chat"}, {"service", "ars"}, {"to_station", "QQRBB2"}, {"call", "QQRBB2"},
                        {"station", "QQRAA1"}, {"text", "TEST CHAT"}});
    s.run("send_chat plain link", {{"cmd", "send_chat"}, {"service", "ars"}, {"to_station", "QQRCC3"},
                                   {"call", "QQRCC3"}, {"station", "QQRAA1"}, {"text", "TEST CHAT"}});
    s.run("book station", {{"cmd", "book_put"}, {"service", "ars"}, {"name", "QQRBB2"}, {"kind", "station"},
                           {"call", "QQRBB2"}}, 0);
    s.run("net_open", {{"cmd", "net_open"}, {"name", "TEST NET"}, {"roster", "QQRBB2"}}, 0);
    s.run("net_callup", {{"cmd", "net_callup"}, {"service", "ars"}, {"who", "all"}, {"text", "TEST NET CALL"}});

    Store inbox(db);
    received_row(inbox, "IN-1", "QQRBB2", "QQRAA1",
                 "VZCZC\r\nRR QQRAA1 DE QQRBB2 #0031 3261200\r\nBT\r\nUNCLAS\r\nPLEASE RECEIPT\r\nBT\r\nNNNN\r\n",
                 "ars");
    s.run("receipt", {{"cmd", "qsl"}, {"id", "IN-1"}, {"send", "Y"}});
    add("ars/read.txt", "received traffic", ars_read(inbox.get("IN-1")->body, sv));
    for (const auto& m : core.list(1000))
        if (m.direction == "out") {
            auto c = core.clear(m.id);
            add("ars/read.txt", "sent " + std::to_string(seq_of(m.id)), ars_read(c ? c->first : m.body, sv));
        }

    core.start();
    release_quietly(core);
    acp201::Chat c;
    c.to = "QQRAA1";
    c.from = "QQRBB2";
    c.text = "TEST CHAT";
    c.hour = 12;
    c.minute = 0;
    c.day = 22;
    c.cp_id = "ABC123";
    const std::string line = acp201::build(c, &err);
    // What the station sends before the answer (queued above) is drained.
    tape->hear(line + "\r\n");
    std::string answer;
    for (int i = 0; i < 100; ++i) {
        answer = tape->next();
        if (answer.empty() || answer.rfind("ack|", 0) == 0) break;
    }
    CHECK(answer.rfind("ack|", 0) == 0);
    add("ars/station.txt", "CP ack", answer);
    tape->hear("chat|ABC124|QQRAA1 DE QQRBB2 // CUT SHORT");
    for (int i = 0; i < 100; ++i) {
        answer = tape->next();
        if (answer.empty() || answer.rfind("nack|", 0) == 0) break;
    }
    CHECK(answer.rfind("nack|", 0) == 0);
    add("ars/station.txt", "CP nack", answer);
    core.stop();
}
