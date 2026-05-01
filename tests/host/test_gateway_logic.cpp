#include <cstring>
#include <random>
#include <string>

#include "tb/byte_io.hpp"
#include "tb/host_command.hpp"
#include "tb/json_writer.hpp"
#include "tiny_test.hpp"

using namespace tb;

TEST_CASE("json writer: nested objects, arrays, escaping, milli")
{
    char buf[256];
    JsonWriter j(buf, sizeof buf);
    j.beginObject().str("type", "log").str("msg", "a \"q\"\n\x01").milli("v", -1500).milli("w", 31250);
    j.beginArray("xs").num(nullptr, 1).num(nullptr, -2).endArray();
    j.beginObject("o").boolean("b", true).null("n").endObject();
    j.endObject();
    CHECK(j.ok());
    CHECK(std::string(buf) ==
          R"({"type":"log","msg":"a \"q\"\n\u0001","v":-1.500,"w":31.250,"xs":[1,-2],"o":{"b":true,"n":null}})");
}

TEST_CASE("json writer: overflow reported, never overruns")
{
    char buf[16];
    std::memset(buf, 'X', sizeof buf);
    JsonWriter j(buf, 12);
    j.beginObject().str("key", "a long value").endObject();
    CHECK(!j.ok());
    CHECK(std::strlen(buf) < 12);
    CHECK_EQ(buf[13], 'X');
    JsonWriter u(buf, sizeof buf);
    u.beginObject();
    CHECK(!u.ok());  // unbalanced
}

namespace
{
HostCommand parse(const char* s)
{
    HostCommand c;
    parseHostCommand(s, c);
    return c;
}
}  // namespace

TEST_CASE("host commands: basic verbs and #id")
{
    CHECK(parse("PING").type == HostCmd::Ping);
    auto c = parse("#42 stats reset");
    CHECK(c.type == HostCmd::StatsReset);
    CHECK_EQ(c.id, 42);
    CHECK(parse("  status  ").type == HostCmd::Status);
    CHECK(parse("REBOOT").type == HostCmd::Reboot);
    CHECK(parse("PING extra").type == HostCmd::Invalid);
    CHECK(parse("#x PING").type == HostCmd::Invalid);
    CHECK(parse("").type == HostCmd::Invalid);
    CHECK(parse("FROB").type == HostCmd::Invalid);
}

TEST_CASE("host commands: WIFI with quoted SSID")
{
    auto c = parse(R"(WIFI "My Home Net" "pa ss\"word")");
    CHECK(c.type == HostCmd::Wifi);
    CHECK(std::string(c.ssid) == "My Home Net");
    CHECK(std::string(c.pass) == "pa ss\"word");
    CHECK(parse("WIFI open_net").type == HostCmd::Wifi);
    CHECK(parse(R"(WIFI "unterminated)").type == HostCmd::Invalid);
    {
        HostCommand c;
        CHECK(!parseHostCommand(R"(#42 WIFI "unterminated)", c));
        CHECK(c.id == 42);  // error must still reach the requester
        CHECK(!parseHostCommand("#43 A B C D E F G H", c));
        CHECK(c.id == 43);
    }
    CHECK(parse("WIFI 123456789012345678901234567890123").type == HostCmd::Invalid);  // 33 chars
}

TEST_CASE("host commands: FAULT variants and validation")
{
    auto c = parse("FAULT DROP_ACK 30");
    CHECK(c.type == HostCmd::Fault && c.fault == FaultMode::DropAck && c.pct == 30);
    c = parse("fault blackout 8000");
    CHECK(c.type == HostCmd::Fault && c.fault == FaultMode::Blackout && c.duration_ms == 8000u);
    CHECK(parse("FAULT NONE").type == HostCmd::Fault);
    CHECK(parse("FAULT NONE 5").type == HostCmd::Invalid);
    CHECK(parse("FAULT CORRUPT 101").type == HostCmd::Invalid);
    CHECK(parse("FAULT CORRUPT -1").type == HostCmd::Invalid);
    CHECK(parse("FAULT DROP_PKT").type == HostCmd::Invalid);
    CHECK(parse("FAULT LASER 5").type == HostCmd::Invalid);
}

TEST_CASE("host commands: INJECT builds the wire command")
{
    auto c = parse("INJECT light 1234.5 30");
    CHECK(c.type == HostCmd::NodeCmd);
    CHECK_EQ(c.node_cmd.cmd_id, static_cast<uint8_t>(CommandId::Inject));
    ByteReader r(c.node_cmd.args.data(), c.node_cmd.arg_len);
    CHECK_EQ(r.u8(), 3);
    CHECK_EQ(r.i32(), 1234500);
    CHECK_EQ(r.u16(), 30);
    CHECK(parse("INJECT 1 -12.25").type == HostCmd::NodeCmd);
    CHECK(parse("INJECT 9 1").type == HostCmd::Invalid);
    CHECK(parse("INJECT light nan").type == HostCmd::Invalid);
    CHECK(parse("INJECT light 1e20").type == HostCmd::Invalid);
    CHECK(parse("INJECT light 12abc").type == HostCmd::Invalid);
}

TEST_CASE("host commands: CMD sub-commands")
{
    auto c = parse("CMD PERIOD 500");
    CHECK(c.type == HostCmd::NodeCmd && c.node_cmd.cmd_id == static_cast<uint8_t>(CommandId::SetPeriod));
    CHECK(parse("CMD PERIOD 50").type == HostCmd::Invalid);
    CHECK(parse("CMD LED breathe").node_cmd.args[0] == 4);
    CHECK(parse("CMD LED 2").node_cmd.args[0] == 2);
    CHECK(parse("CMD PROFILE failing").node_cmd.args[0] == 3);
    CHECK(parse("CMD PROFILE 4").type == HostCmd::Invalid);
    CHECK(parse("CMD CLEAR").node_cmd.args[0] == 0xFF);
    CHECK(parse("CMD CLEAR ir").node_cmd.args[0] == 4);
    CHECK(parse("CMD REBOOT").node_cmd.cmd_id == static_cast<uint8_t>(CommandId::Reboot));
    CHECK(parse("CMD FORGET_WIFI").node_cmd.cmd_id == static_cast<uint8_t>(CommandId::ForgetWifi));
    CHECK(parse("CMD").type == HostCmd::Invalid);
    CHECK(parse("CMD DANCE").type == HostCmd::Invalid);
}

TEST_CASE("host commands: oversize and token overflow rejected")
{
    std::string longline(500, 'A');
    CHECK(parse(longline.c_str()).type == HostCmd::Invalid);
    CHECK(parse("a b c d e f g h").type == HostCmd::Invalid);
}

TEST_CASE("host commands: fuzz never crashes, errors always terminated")
{
    std::mt19937 rng(99);
    const char alphabet[] = "#\" \tABCDEFINJECTWIFIFAULTCMD0123456789.-\\xyz";
    char line[260];
    for (int i = 0; i < 100000; ++i) {
        const size_t n = rng() % 255;
        for (size_t k = 0; k < n; ++k) line[k] = alphabet[rng() % (sizeof alphabet - 1)];
        line[n] = '\0';
        HostCommand c;
        const bool ok = parseHostCommand(line, c);
        CHECK(ok == (c.type != HostCmd::Invalid));
        CHECK(std::strlen(c.error) < sizeof c.error);
        CHECK(c.node_cmd.arg_len <= kMaxCommandArgs);
    }
}

TT_MAIN()
