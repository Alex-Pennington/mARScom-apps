// A received Codec2 700C clip on a station whose controller has no c2dec (issue
// #4): the operator is told why it can't be played, and the clip is kept. The
// clip comes up from the controller as an S_UNIDATA_INDICATION, its voice
// report from status.heard, and voice_audio is refused with the controller's
// own words (mARScom-station tools/gale_rx.py req_voice_audio, whose reason is
// gale_voice.decoder_problem). The controller here is a stand-in. Every value
// is made up.
#include "../src/gale_key.h"
#include "../src/s5066.h"
#include "../src/s5066_client.h"
#include "../src/sha256.h"
#include "radio_calls_fixture.h"
#include "emcon_release.h"

#include <chrono>

using namespace rc;

static bool wait_for(const std::function<bool()>& cond, int ms) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < until) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return cond();
}

// The controller's SIS socket for one service: accepts the core's bind, then
// sends it one burst.
class FakeSis {
public:
    explicit FakeSis(const fs::path& path) {
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        CHECK(path.string().size() < sizeof a.sun_path);
        std::strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
        lfd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        CHECK(::bind(lfd_, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
        CHECK(::listen(lfd_, 1) == 0);
        th_ = std::thread([this] { run(); });
    }
    ~FakeSis() {
        ::shutdown(lfd_, SHUT_RDWR);
        if (fd_ >= 0) ::shutdown(fd_, SHUT_RDWR);
        th_.join();
        ::close(lfd_);
        if (fd_ >= 0) ::close(fd_);
    }
    bool indicate(const std::string& data) {
        const std::string p = pna::s5066::unidata_indication(0, 13, pna::s5066::kBroadcastAddress,
                                                             pna::s5066::kNonArqBroadcast, 0, 0, data);
        return ::send(fd_, p.data(), p.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(p.size());
    }

private:
    void run() {
        fd_ = ::accept(lfd_, nullptr, nullptr);
        pna::s5066::Reader rd;
        char buf[1024];
        for (ssize_t n; fd_ >= 0 && (n = ::recv(fd_, buf, sizeof buf, 0)) > 0;)
            for (auto& raw : rd.feed(std::string(buf, static_cast<size_t>(n)))) {
                pna::s5066::Prim p;
                if (!pna::s5066::parse(raw, p) || p.type != pna::s5066::kBindRequest) continue;
                const std::string out = pna::s5066::bind_accepted(p.sap, 2048);
                ::send(fd_, out.data(), out.size(), MSG_NOSIGNAL);
            }
    }
    int lfd_ = -1;
    std::atomic<int> fd_{-1};
    std::thread th_;
};

int main() {
    Scratch s("pna_voice_no_dec");
    // One Codec2 700C frame: the .c2 header (mode 8), then 28 bits in 4 bytes.
    const std::string clip("\xc0\xde\xc2\x01\x02\x08\x00\x00\x00\x00\x00", 11);
    const std::string id = "DEC-" + pna::sha256_hex(clip).substr(0, 12);
    // As the in-box keeps a decode's bytes: core.cpp decode_text, which loses none.
    const std::string kept = R"(\xC0\xDE\xC2\x01\x02\x08\x00\x00\x00\x00\x00)";

    std::atomic<bool> heard{false}, c2dec{false};
    FakeSocket control((s.dir / "control.sock").string(), [&](const std::string& line) -> std::string {
        const std::string cmd = str(parsed(line), "cmd");
        if (cmd == "voice_audio")
            return c2dec ? R"({"ok":true,"pcm":"AAA=","rate":8000,"channels":1,"seconds":0.000125,"next_sample":1,"done":true})"
                         : R"({"ok":false,"reason":"c2dec not found"})";
        if (cmd != "status") return R"({"ok":false,"reason":"not asked for here"})";
        // One burst heard before the core started (seq 1), then the clip's (seq 2).
        return R"({"ok":true,"radios":[],"voice_decoders":{"codec2-700c":"c2dec not found"},"heard":[)" +
               (heard ? R"({"seq":2,"boot":"BENCHBOOT","sha256":")" + pna::sha256_hex(clip) +
                            R"(","bytes":11,"service":"amateur","channel":"AMX","radio":"rx-1","waveform":"110A",)"
                            R"("mode":"1200S","delivered":1,"voice":{"profile":"codec2-700c","seconds":0.04}},)"
                      : std::string()) +
               R"({"seq":1,"boot":"BENCHBOOT","sha256":")" + std::string(64, '0') +
               R"(","bytes":1,"service":"amateur","delivered":1}]})";
    });
    FakeSis sis(s.dir / "sis-amateur.sock");

    auto core = make_core(s.dir);
    // Codec2 700C is enabled on the service the clip comes in on.
    bool enabled = false;
    const pna::JsonValue listed = parsed(api(*core, R"({"cmd":"services_list"})"));
    for (auto& row : sub(listed, "services").arr)
        if (str(row, "service") == "amateur")
            for (auto& m : sub(row, "voice_modes").arr) enabled = enabled || m.s == "codec2-700c";
    CHECK(enabled);

    pna::SisLinkConfig sc;
    sc.dir = s.dir.string();
    sc.reconnect_ms = 100;
    auto link = std::make_shared<pna::SisControllerLink>(sc);
    link->add("amateur", false);
    auto gk = std::make_shared<pna::GaleKey>(
        std::make_shared<pna::GaleKeySocket>((s.dir / "control.sock").string(), 2000), (s.dir / "outbox").string());
    gk->set_sis(link);
    core->set_gale_key(gk);
    start_released(*core);
    CHECK(wait_for([&] { return link->bound("amateur", false); }, 5000));

    // The core's first read of the heard list counts what is there as heard
    // before it started. Publish the clip's entry only after that read.
    CHECK(wait_for([&] {
        for (auto& e : core->events(0, 100000))
            if (e.text.find("were heard before this start") != std::string::npos) return true;
        return false;
    }, 10000));
    // As gale-rx: the heard entry first, then the burst.
    heard = true;
    CHECK(sis.indicate(clip));
    const std::string get = R"({"cmd":"get","id":")" + id + R"("})";
    // The report names the voice profile: the operator's page offers Play on it.
    CHECK(wait_for([&] {
        return str(sub(sub(parsed(api(*core, get)), "reception"), "voice"), "profile") == "codec2-700c";
    }, 10000));
    const auto before = core->get(id);
    CHECK(before && before->direction == "in" && before->body == kept);

    // Play: refused, and the reason says what is missing.
    const std::string play = R"({"cmd":"voice_audio","id":")" + id + R"(","from_sample":0,"max_samples":16000})";
    pna::JsonValue v = parsed(api(*core, play));
    CHECK(!okv(v) && str(v, "error") == "c2dec not found");

    // The clip is kept, and still offered as voice.
    const auto after = core->get(id);
    CHECK(after && after->body == kept && after->state == before->state);
    CHECK(str(sub(sub(parsed(api(*core, get)), "reception"), "voice"), "profile") == "codec2-700c");

    // With c2dec there, the same clip plays.
    c2dec = true;
    v = parsed(api(*core, play));
    CHECK(okv(v) && str(v, "pcm") == "AAA=" && bl(v, "done"));

    core->stop();
    core->set_gale_key(nullptr);
    core.reset();
    return check::report("test_voice_no_decoder");
}
