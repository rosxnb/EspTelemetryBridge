#include <cstdio>
#include <cstring>
#include <string>

#include "tb/debouncer.hpp"
#include "tb/led_pattern.hpp"
#include "tb/mono_framebuffer.hpp"
#include "tb/util.hpp"
#include "tb/virtual_sensors.hpp"
#include "tiny_test.hpp"

using namespace tb;

TEST_CASE("every link state has a distinct LED pattern")
{
    LedPattern seen[7];
    for (int s = 0; s <= 6; ++s) {
        seen[s] = patternForState(static_cast<LinkState>(s));
        for (int j = 0; j < s; ++j) CHECK(seen[j] != seen[s]);
    }
}

TEST_CASE("led waveforms: duty cycles and bounds")
{
    for (int p = 0; p <= static_cast<int>(LedPattern::Sos); ++p) {
        for (uint32_t t = 0; t < 10000; t += 7) CHECK(ledBrightness(static_cast<LedPattern>(p), t) <= 1000);
    }
    int on = 0;
    for (uint32_t t = 0; t < 1000; ++t) on += ledBrightness(LedPattern::SlowBlink, t) > 0;
    CHECK_EQ(on, 500);
    on = 0;
    for (uint32_t t = 0; t < 1200; ++t) on += ledBrightness(LedPattern::DoubleBlink, t) > 0;
    CHECK_EQ(on, 160);
    CHECK(ledBrightness(LedPattern::Breathe, 1500) == 1000);
    CHECK(ledBrightness(LedPattern::Breathe, 0) == 20);
    CHECK(ledBrightness(LedPattern::Breathe, 750) < 400);  // gamma: quarter way is dim
}

TEST_CASE("sos timeline: 3 short, 3 long, 3 short")
{
    // Count rising edges and the length of each on-pulse over one 34-unit cycle.
    int pulses = 0, longp = 0, run = 0;
    bool prev = false;
    for (uint32_t t = 0; t < 34 * 150; t += 10) {
        const bool on = ledBrightness(LedPattern::Sos, t) > 0;
        if (on) ++run;
        if (!on && prev) {
            ++pulses;
            if (run >= 40) ++longp;  // 450 ms / 10
            run = 0;
        }
        prev = on;
    }
    CHECK_EQ(pulses, 9);
    CHECK_EQ(longp, 3);
}

TEST_CASE("led mode override")
{
    CHECK(patternForMode(LedMode::Off, LinkState::Linked) == LedPattern::Off);
    CHECK(patternForMode(LedMode::Auto, LinkState::Degraded) == LedPattern::TripleBurst);
}

TEST_CASE("debouncer ignores bounce and classifies presses")
{
    Debouncer d(30, 1500);
    uint32_t t = 0;
    // bounce for 20 ms then stable press 100 ms then release
    for (int i = 0; i < 4; ++i) CHECK(d.update(i % 2 == 0, t += 5) == ButtonEvent::None);
    ButtonEvent ev = ButtonEvent::None;
    for (int i = 0; i < 20; ++i) CHECK(d.update(true, t += 5) == ButtonEvent::None);
    for (int i = 0; i < 10 && ev == ButtonEvent::None; ++i) ev = d.update(false, t += 5);
    CHECK(ev == ButtonEvent::ShortPress);

    // long press fires once while held and no short press on release
    int longs = 0, shorts = 0;
    for (int i = 0; i < 400; ++i) {
        auto e = d.update(true, t += 5);
        longs += e == ButtonEvent::LongPress;
    }
    for (int i = 0; i < 20; ++i) shorts += d.update(false, t += 5) == ButtonEvent::ShortPress;
    CHECK_EQ(longs, 1);
    CHECK_EQ(shorts, 0);
}

TEST_CASE("framebuffer page layout matches ssd1306")
{
    MonoFramebuffer fb;
    fb.setPixel(0, 0, true);
    fb.setPixel(1, 9, true);
    fb.setPixel(127, 63, true);
    CHECK_EQ(fb.data()[0], 0x01);
    CHECK_EQ(fb.data()[128 + 1], 0x02);
    CHECK_EQ(fb.data()[1023], 0x80);
    fb.setPixel(200, 5, true);  // clipped, no crash
    fb.setPixel(-1, -1, true);
    CHECK(!fb.getPixel(200, 5));
}

TEST_CASE("font renders readable glyphs")
{
    MonoFramebuffer fb;
    fb.drawText(0, 0, "TB-01");
    std::string art;
    for (int y = 0; y < 7; ++y) {
        for (int x = 0; x < 30; ++x) art += fb.getPixel(x, y) ? '#' : '.';
        art += '\n';
    }
    std::printf("%s", art.c_str());
    // 'T' top row is 5 px wide; '-' is a single middle row.
    CHECK(art.substr(0, 5) == "#####");
    CHECK(fb.getPixel(12 + 2, 3) && !fb.getPixel(12 + 2, 2));
    CHECK(std::memcmp(glyph5x7('\x01'), glyph5x7('?'), 5) == 0);
}

TEST_CASE("text clipped at right edge and invert row")
{
    MonoFramebuffer fb;
    const int x = fb.drawText(0, 0, "0123456789012345678901234567890");
    CHECK(x <= MonoFramebuffer::kWidth);
    fb.textRow(2, "", true);
    CHECK(fb.getPixel(100, 16) && fb.getPixel(100, 23));
}

TEST_CASE("sine approximation within 0.5 %")
{
    CHECK_EQ(sinePermille(0), 0);
    CHECK(sinePermille(250) >= 995 && sinePermille(250) <= 1000);
    CHECK(sinePermille(750) <= -995);
    CHECK(sinePermille(1250) == sinePermille(250));
}

TEST_CASE("virtual light follows the day cycle and profiles")
{
    VirtualLight l(7, 120000);
    const auto night = l.sample(90000);  // phase 0.75 -> night
    const auto noon = l.sample(30000);   // phase 0.25 -> noon
    CHECK(night.valid && noon.valid);
    CHECK(night.value_milli < 10000);
    CHECK(noon.value_milli > 700000);

    l.setProfile(SensorProfile::Stuck);
    const auto s1 = l.sample(60000);
    const auto s2 = l.sample(61000);
    CHECK_EQ(s1.value_milli, s2.value_milli);

    l.setProfile(SensorProfile::Failing);
    int invalid = 0;
    for (uint32_t i = 0; i < 1000; ++i) invalid += !l.sample(i).valid;
    CHECK(invalid > 300 && invalid < 500);
}

TEST_CASE("virtual ir produces bounded presence episodes")
{
    VirtualIr ir(3);
    int present = 0, edges = 0;
    bool prev = false;
    for (uint32_t t = 0; t < 600000; t += 250) {
        auto r = ir.sample(t);
        CHECK(r.valid);
        const bool p = r.value_milli == 1000;
        present += p;
        edges += p && !prev;
        prev = p;
    }
    CHECK(edges > 5);
    CHECK(present < 2400 / 2);  // present well under half the time
}

TEST_CASE("ewma and rng")
{
    Ewma e(3);
    CHECK(!e.primed());
    e.add(100);
    CHECK_EQ(e.value(), 100u);
    for (int i = 0; i < 100; ++i) e.add(20);
    CHECK(e.value() >= 20 && e.value() <= 21);

    Rng a(5), b(5);
    for (int i = 0; i < 10; ++i) CHECK_EQ(a.next(), b.next());
    int hits = 0;
    for (int i = 0; i < 10000; ++i) hits += a.chance(30);
    CHECK(hits > 2700 && hits < 3300);
    CHECK(a.chance(100));
    for (int i = 0; i < 1000; ++i) {
        const int32_t j = a.jitter(5);
        CHECK(j >= -5 && j <= 5);
    }
}

TT_MAIN()
