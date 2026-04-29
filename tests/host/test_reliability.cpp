#include <cstring>
#include <deque>
#include <vector>

#include "tb/ack_tracker.hpp"
#include "tb/fault_injector.hpp"
#include "tb/link_fsm.hpp"
#include "tb/seq_window.hpp"
#include "tiny_test.hpp"

using namespace tb;

namespace
{
size_t frameFor(uint32_t seq, uint8_t* out)
{
    Header h;
    h.type = MsgType::Telemetry;
    h.flags = frame_flags::kAckReq;
    h.seq = seq;
    Telemetry t;
    uint8_t p[kMaxPayload];
    const size_t n = encodeTelemetry(t, p, sizeof p);
    return encodeFrame(h, p, n, out, kMaxFrame);
}
}  // namespace

TEST_CASE("markRetransmit sets flag and keeps frame valid")
{
    uint8_t f[kMaxFrame];
    const size_t n = frameFor(7, f);
    CHECK(markRetransmit(f, n));
    FrameView fv;
    CHECK(decodeFrame(f, n, fv) == DecodeError::None);
    CHECK(fv.hdr.flags & frame_flags::kRetransmit);
    CHECK(!markRetransmit(f, 3));
}

TEST_CASE("ack tracker: ack on first try gives RTT and frees slot")
{
    AckTracker t;
    uint8_t f[kMaxFrame];
    const size_t n = frameFor(1, f);
    CHECK(t.track(1, f, n, 1000));
    CHECK_EQ(t.inFlight(), 1u);
    auto rtt = t.onAck(1, 1025);
    CHECK(rtt.has_value() && *rtt == 25u);
    CHECK_EQ(t.inFlight(), 0u);
    CHECK_EQ(t.srttMs(), 25);
    CHECK(!t.onAck(1, 1030).has_value());  // late duplicate ACK
    CHECK_EQ(t.stats().unknown_acks, 1u);
}

TEST_CASE("ack tracker: window limit")
{
    AckTrackerConfig c;
    c.max_in_flight = 2;
    AckTracker t(c);
    uint8_t f[kMaxFrame];
    const size_t n = frameFor(1, f);
    CHECK(t.track(1, f, n, 0));
    CHECK(t.track(2, f, n, 0));
    CHECK(!t.canSend());
    CHECK(!t.track(3, f, n, 0));
}

TEST_CASE("ack tracker: retransmits with backoff, then lost")
{
    AckTracker t;  // base RTO 300, 3 retries
    uint8_t f[kMaxFrame];
    const size_t n = frameFor(9, f);
    t.track(9, f, n, 0);
    std::vector<uint32_t> retx_at;
    std::vector<uint32_t> lost;
    bool saw_flag = false;
    for (uint32_t now = 0; now <= 10000; now += 10) {
        t.poll(
            now,
            [&](const uint8_t* fr, size_t len) {
                retx_at.push_back(now);
                FrameView fv;
                saw_flag = decodeFrame(fr, len, fv) == DecodeError::None && (fv.hdr.flags & frame_flags::kRetransmit);
            },
            [&](uint32_t seq) { lost.push_back(seq); });
    }
    CHECK_EQ(retx_at.size(), 3u);
    CHECK(saw_flag);
    // 300, then +600, then +1200 (exponential backoff); lost after a further 2400.
    CHECK_EQ(retx_at[0], 300u);
    CHECK_EQ(retx_at[1], 900u);
    CHECK_EQ(retx_at[2], 2100u);
    CHECK_EQ(lost.size(), 1u);
    CHECK_EQ(t.stats().lost, 1u);
    CHECK_EQ(t.inFlight(), 0u);
}

TEST_CASE("ack tracker: Karn's rule ignores RTT of retransmitted frames")
{
    AckTracker t;
    uint8_t f[kMaxFrame];
    const size_t n = frameFor(1, f);
    t.track(1, f, n, 0);
    t.poll(300, [](const uint8_t*, size_t) {}, [](uint32_t) {});
    auto r = t.onAck(1, 310);
    CHECK(r.has_value() && *r == 0u);
    CHECK_EQ(t.srttMs(), 0xFFFF);  // never sampled
}

TEST_CASE("ack tracker: adaptive RTO follows a slow link, capped")
{
    AckTracker t;
    uint8_t f[kMaxFrame];
    const size_t n = frameFor(1, f);
    for (uint32_t i = 0; i < 30; ++i) {
        t.track(i, f, n, i * 1000);
        t.onAck(i, i * 1000 + 400);
    }
    CHECK(t.currentRto() >= 780 && t.currentRto() <= 800);  // 2 x ~400
    CHECK(t.nextDeadlineIn(0) == std::nullopt);
    t.track(99, f, n, 50000);
    CHECK(t.nextDeadlineIn(50100).has_value());
}

TEST_CASE("seq window: new, duplicate, stale, reorder, wrap")
{
    SeqWindow w;
    CHECK(w.check(100) == SeqVerdict::New);
    CHECK(w.check(101) == SeqVerdict::New);
    CHECK(w.check(101) == SeqVerdict::Duplicate);
    CHECK(w.check(105) == SeqVerdict::New);
    CHECK(w.check(103) == SeqVerdict::New);  // late arrival inside window
    CHECK(w.check(103) == SeqVerdict::Duplicate);
    CHECK(w.check(105 - 64) == SeqVerdict::Stale);
    CHECK(w.check(105 + 200) == SeqVerdict::New);  // big jump clears the bitmap
    CHECK(w.check(105) == SeqVerdict::Stale);

    SeqWindow wrap;
    CHECK(wrap.check(0xFFFFFFFE) == SeqVerdict::New);
    CHECK(wrap.check(0xFFFFFFFF) == SeqVerdict::New);
    CHECK(wrap.check(0) == SeqVerdict::New);
    CHECK(wrap.check(0xFFFFFFFF) == SeqVerdict::Duplicate);
    CHECK_EQ(wrap.inOrderRun(), 3);
}

TEST_CASE("peer rx: detects reboot by uptime but tolerates old retransmits")
{
    PeerRx p;
    CHECK(p.onFrame(50, 600000) == SeqVerdict::New);
    CHECK(p.onFrame(51, 601000) == SeqVerdict::New);
    // retransmit of 51 carrying its original (older) uptime: duplicate, not a reboot
    CHECK(p.onFrame(51, 601000) == SeqVerdict::Duplicate);
    CHECK(p.onFrame(49, 595000) == SeqVerdict::New);
    CHECK_EQ(p.rebootsDetected(), 0u);
    // sender rebooted: seq restarts, uptime small
    CHECK(p.onFrame(0, 3000) == SeqVerdict::New);
    CHECK_EQ(p.rebootsDetected(), 1u);
    CHECK(p.onFrame(1, 4000) == SeqVerdict::New);
}

TEST_CASE("fault injector: modes and statistics")
{
    FaultInjector f(42);
    uint8_t buf[32] = {};
    CHECK(f.onRx(buf, sizeof buf, 0));
    CHECK(f.allowAck(0));

    f.set(FaultMode::DropPacket, 100);
    CHECK(!f.onRx(buf, sizeof buf, 0));
    f.set(FaultMode::DropAck, 30);
    int dropped = 0;
    for (int i = 0; i < 10000; ++i) dropped += !f.allowAck(0);
    CHECK(dropped > 2700 && dropped < 3300);

    f.set(FaultMode::Corrupt, 100);
    uint8_t c[32] = {};
    CHECK(f.onRx(c, sizeof c, 0));
    int ones = 0;
    for (uint8_t b : c) ones += __builtin_popcount(b);
    CHECK_EQ(ones, 1);  // exactly one bit flipped

    f.set(FaultMode::Blackout, 0, 1000, 5000);
    CHECK(!f.onRx(buf, 4, 2000));
    CHECK(!f.allowAck(5999));
    CHECK(!f.allowTx(5999));
    CHECK_EQ(f.blackoutRemainingMs(5000), 1000u);
    CHECK(f.onRx(buf, 4, 6000));  // expired by itself
    CHECK(f.mode() == FaultMode::None);

    FaultMode m;
    CHECK(parseFaultMode("drop_ack", m) && m == FaultMode::DropAck);
    CHECK(!parseFaultMode("bogus", m));
}

TEST_CASE("backoff doubles and caps")
{
    Backoff b(1000, 8000);
    CHECK_EQ(b.next(), 1000u);
    CHECK_EQ(b.next(), 2000u);
    CHECK_EQ(b.next(), 4000u);
    CHECK_EQ(b.next(), 8000u);
    CHECK_EQ(b.next(), 8000u);
    b.reset();
    CHECK_EQ(b.next(), 1000u);
}

// End-to-end model of the radio link: Node A's tracker + FSM against Node B's PeerRx and fault
// injector, with a fixed one-way latency. Verifies the properties the HIL suite checks on hardware.
namespace
{
struct SimResult
{
    uint32_t sent = 0, delivered = 0, dup_suppressed = 0, lost = 0, retx = 0;
    bool degraded_seen = false;
    LinkState final_state = LinkState::Boot;
};

SimResult simulate(FaultMode mode, uint8_t pct, uint32_t blackout_ms, uint32_t seconds)
{
    AckTracker tx;
    LinkFsm fsm;
    PeerRx rx;
    FaultInjector fi(7);
    fsm.onEvent(LinkEvent::CredsPresent, 0);
    fsm.onEvent(LinkEvent::WifiConnected, 0);
    fsm.onEvent(LinkEvent::PeerFound, 0);
    if (mode == FaultMode::Blackout)
        fi.set(mode, 0, 5000, blackout_ms);
    else
        fi.set(mode, pct);

    struct InFlight
    {
        uint32_t at;
        std::vector<uint8_t> bytes;
        bool to_b;
    };
    std::deque<InFlight> air;
    SimResult r;
    uint32_t seq = 0;
    constexpr uint32_t kLatency = 15;
    std::vector<bool> seen(seconds + 10, false);

    for (uint32_t now = 0; now < seconds * 1000; ++now) {
        if (now % 1000 == 0 && fsm.linkUsable() && tx.canSend()) {
            uint8_t f[kMaxFrame];
            const size_t n = frameFor(seq, f);
            tx.track(seq, f, n, now);
            air.push_back({now + kLatency, std::vector<uint8_t>(f, f + n), true});
            ++seq;
            ++r.sent;
        }
        while (!air.empty() && air.front().at <= now) {
            InFlight m = air.front();
            air.pop_front();
            FrameView fv;
            if (m.to_b) {
                if (!fi.onRx(m.bytes.data(), m.bytes.size(), now)) continue;
                if (decodeFrame(m.bytes.data(), m.bytes.size(), fv) != DecodeError::None) continue;
                const SeqVerdict v = rx.onFrame(fv.hdr.seq, fv.hdr.uptime_ms);
                if (v == SeqVerdict::New) {
                    ++r.delivered;
                    if (fv.hdr.seq < seen.size()) {
                        CHECK(!seen[fv.hdr.seq]);  // never forwarded twice
                        seen[fv.hdr.seq] = true;
                    }
                } else {
                    ++r.dup_suppressed;
                }
                if (fi.allowAck(now)) {
                    Ack a;
                    a.acked_seq = fv.hdr.seq;
                    uint8_t p[Ack::kSize];
                    encodeAck(a, p, sizeof p);
                    Header h;
                    h.type = MsgType::Ack;
                    uint8_t out[kMaxFrame];
                    const size_t n = encodeFrame(h, p, sizeof p, out, sizeof out);
                    air.push_back({now + kLatency, std::vector<uint8_t>(out, out + n), false});
                }
            } else if (decodeFrame(m.bytes.data(), m.bytes.size(), fv) == DecodeError::None) {
                Ack a;
                decodeAck(fv.payload, fv.hdr.payload_len, a);
                if (tx.onAck(a.acked_seq, now)) {
                    if (auto t = fsm.onEvent(LinkEvent::FrameAcked, now)) (void)t;
                }
            }
        }
        tx.poll(
            now,
            [&](const uint8_t* f, size_t n) {
                ++r.retx;
                air.push_back({now + kLatency, std::vector<uint8_t>(f, f + n), true});
            },
            [&](uint32_t) {
                ++r.lost;
                fsm.onEvent(LinkEvent::FrameLost, now);
            });
        fsm.tick(now);
        if (fsm.state() == LinkState::Degraded) r.degraded_seen = true;
    }
    r.final_state = fsm.state();
    return r;
}
}  // namespace

TEST_CASE("sim: clean link delivers everything with no retransmits")
{
    const SimResult r = simulate(FaultMode::None, 0, 0, 60);
    CHECK_EQ(r.delivered, r.sent);
    CHECK_EQ(r.retx, 0u);
    CHECK_EQ(r.lost, 0u);
    CHECK(r.final_state == LinkState::Linked);
}

TEST_CASE("sim: 30% ACK loss -> retransmits, duplicates suppressed, no data loss")
{
    const SimResult r = simulate(FaultMode::DropAck, 30, 0, 120);
    CHECK(r.retx > 0);
    CHECK(r.dup_suppressed > 0);
    CHECK_EQ(r.delivered, r.sent);  // each frame forwarded exactly once
    CHECK(r.final_state == LinkState::Linked);
}

TEST_CASE("sim: 50% corruption -> CRC rejects, retransmits recover most frames")
{
    const SimResult r = simulate(FaultMode::Corrupt, 50, 0, 120);
    CHECK(r.retx > 0);
    CHECK(r.delivered + r.lost >= r.sent - 4);  // 4 may still be in flight at the end
    CHECK(r.delivered * 10 >= r.sent * 8);      // >= 80 % delivered despite 50 % corruption
}

TEST_CASE("sim: 8 s blackout -> DEGRADED then recovers to LINKED")
{
    const SimResult r = simulate(FaultMode::Blackout, 0, 8000, 40);
    CHECK(r.degraded_seen);
    CHECK(r.lost >= 3);
    CHECK(r.final_state == LinkState::Linked);
}

TEST_CASE("sim: 20 s blackout -> degraded timeout to DISCOVERING")
{
    const SimResult r = simulate(FaultMode::Blackout, 0, 20000, 40);
    CHECK(r.degraded_seen);
    CHECK(r.final_state == LinkState::Discovering);
}

TT_MAIN()
