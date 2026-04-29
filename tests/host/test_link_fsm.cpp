#include "tb/link_fsm.hpp"
#include "tiny_test.hpp"

using namespace tb;

namespace
{
LinkFsm linkedFsm(uint32_t now = 0)
{
    LinkFsm f;
    f.onEvent(LinkEvent::CredsPresent, now);
    f.onEvent(LinkEvent::WifiConnected, now);
    f.onEvent(LinkEvent::PeerFound, now);
    return f;
}
}  // namespace

TEST_CASE("boot without creds goes to provisioning")
{
    LinkFsm f;
    auto t = f.onEvent(LinkEvent::CredsMissing, 10);
    CHECK(t.has_value());
    CHECK(t->from == LinkState::Boot);
    CHECK(f.state() == LinkState::Provisioning);
    CHECK(!f.wantsWifi());
    CHECK(f.onEvent(LinkEvent::WifiConnected, 20) == std::nullopt);  // no creds: ignore stray event
}

TEST_CASE("happy path boot -> linked")
{
    LinkFsm f;
    CHECK(f.onEvent(LinkEvent::CredsPresent, 0)->to == LinkState::WifiConnecting);
    CHECK(f.wantsWifi());
    CHECK(f.onEvent(LinkEvent::PeerFound, 1) == std::nullopt);  // not valid before IP
    CHECK(f.onEvent(LinkEvent::WifiConnected, 2)->to == LinkState::Discovering);
    CHECK(f.onEvent(LinkEvent::PeerFound, 3)->to == LinkState::Linked);
    CHECK(f.linkUsable());
    CHECK_EQ(f.transitionCount(), 3u);
}

TEST_CASE("provisioning delivers creds")
{
    LinkFsm f;
    f.onEvent(LinkEvent::CredsMissing, 0);
    auto t = f.onEvent(LinkEvent::CredsReceived, 100);
    CHECK(t->to == LinkState::WifiConnecting);
    CHECK(f.hasCreds());
}

TEST_CASE("repeated wifi failures fall back to provisioning but keep retrying")
{
    LinkFsm f;
    f.onEvent(LinkEvent::CredsPresent, 0);
    for (int i = 0; i < 4; ++i) CHECK(f.onEvent(LinkEvent::WifiConnectFailed, i) == std::nullopt);
    CHECK(f.onEvent(LinkEvent::WifiConnectFailed, 5)->to == LinkState::Provisioning);
    CHECK(f.wantsWifi());  // still has creds -> background retries
    CHECK(f.onEvent(LinkEvent::WifiConnected, 9)->to == LinkState::Discovering);
    CHECK_EQ(f.wifiFailures(), 0u);
}

TEST_CASE("degrade after N consecutive losses, not scattered ones")
{
    LinkFsm f = linkedFsm();
    f.onEvent(LinkEvent::FrameLost, 10);
    f.onEvent(LinkEvent::FrameLost, 20);
    f.onEvent(LinkEvent::FrameAcked, 30);  // resets the run
    f.onEvent(LinkEvent::FrameLost, 40);
    f.onEvent(LinkEvent::FrameLost, 50);
    CHECK(f.state() == LinkState::Linked);
    auto t = f.onEvent(LinkEvent::FrameLost, 60);
    CHECK(t && t->to == LinkState::Degraded);
}

TEST_CASE("recovery needs an unbroken run of ACKs (hysteresis)")
{
    LinkFsm f = linkedFsm();
    for (int i = 0; i < 3; ++i) f.onEvent(LinkEvent::FrameLost, 100);
    CHECK(f.state() == LinkState::Degraded);
    f.onEvent(LinkEvent::FrameAcked, 200);
    f.onEvent(LinkEvent::FrameAcked, 300);
    f.onEvent(LinkEvent::FrameLost, 400);
    f.onEvent(LinkEvent::FrameAcked, 500);
    f.onEvent(LinkEvent::FrameAcked, 600);
    CHECK(f.state() == LinkState::Degraded);
    CHECK(f.onEvent(LinkEvent::FrameAcked, 700)->to == LinkState::Linked);
}

TEST_CASE("degraded timeout returns to discovering")
{
    LinkFsm f = linkedFsm();
    for (int i = 0; i < 3; ++i) f.onEvent(LinkEvent::FrameLost, 1000);
    CHECK(f.tick(15999) == std::nullopt);
    auto t = f.tick(16000);
    CHECK(t && t->to == LinkState::Discovering);
}

TEST_CASE("an ACK in degraded postpones the timeout")
{
    LinkFsm f = linkedFsm();
    for (int i = 0; i < 3; ++i) f.onEvent(LinkEvent::FrameLost, 0);
    f.onEvent(LinkEvent::FrameAcked, 10000);
    CHECK(f.tick(20000) == std::nullopt);
    CHECK(f.tick(25000).has_value());
}

TEST_CASE("timeout arithmetic survives millisecond clock wrap")
{
    LinkFsm f;
    const uint32_t t0 = 0xFFFFF000u;
    f.onEvent(LinkEvent::CredsPresent, t0);
    f.onEvent(LinkEvent::WifiConnected, t0);
    f.onEvent(LinkEvent::PeerFound, t0);
    for (int i = 0; i < 3; ++i) f.onEvent(LinkEvent::FrameLost, t0);
    CHECK(f.tick(t0 + 14999u) == std::nullopt);  // wraps past 0
    CHECK(f.tick(t0 + 15000u).has_value());
}

TEST_CASE("wifi loss from any online state goes to connecting")
{
    for (int s = 0; s < 3; ++s) {
        LinkFsm f = linkedFsm();
        if (s == 1)
            for (int i = 0; i < 3; ++i) f.onEvent(LinkEvent::FrameLost, 0);
        if (s == 2)
            f.tick(0), f.onEvent(LinkEvent::ForgetCreds, 0), f.onEvent(LinkEvent::CredsReceived, 0),
                f.onEvent(LinkEvent::WifiConnected, 0);
        auto t = f.onEvent(LinkEvent::WifiDisconnected, 5);
        CHECK(t && t->to == LinkState::WifiConnecting);
    }
}

TEST_CASE("forget creds and fatal are global; error is terminal")
{
    LinkFsm f = linkedFsm();
    CHECK(f.onEvent(LinkEvent::ForgetCreds, 1)->to == LinkState::Provisioning);
    CHECK(!f.hasCreds());
    CHECK(f.onEvent(LinkEvent::Fatal, 2)->to == LinkState::Error);
    CHECK(f.onEvent(LinkEvent::CredsReceived, 3) == std::nullopt);
    CHECK(f.onEvent(LinkEvent::Fatal, 4) == std::nullopt);  // already there
    CHECK(f.state() == LinkState::Error);
}

TEST_CASE("events irrelevant to a state are ignored")
{
    LinkFsm f = linkedFsm();
    const uint32_t n = f.transitionCount();
    CHECK(f.onEvent(LinkEvent::CredsPresent, 1) == std::nullopt);
    CHECK(f.onEvent(LinkEvent::PeerFound, 2) == std::nullopt);
    CHECK(f.onEvent(LinkEvent::WifiConnected, 3) == std::nullopt);
    CHECK_EQ(f.transitionCount(), n);
}

TT_MAIN()
