#include "tb/host_command.hpp"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

namespace tb
{
namespace
{

constexpr int kMaxTokens = 6;
constexpr size_t kMaxLine = 200;

struct Tokens
{
    char storage[kMaxLine + 1];
    const char* t[kMaxTokens];
    int n = 0;
    bool overflow = false;
    bool bad_quote = false;
};

// Split on spaces/tabs. "double quoted" tokens may contain spaces (SSIDs often do); \" and \\ escape.
void tokenize(const char* line, Tokens& tk)
{
    size_t w = 0;
    const char* p = line;
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        if (tk.n == kMaxTokens) {
            tk.overflow = true;
            return;
        }
        tk.t[tk.n++] = &tk.storage[w];
        if (*p == '"') {
            ++p;
            while (*p && *p != '"') {
                if (*p == '\\' && (p[1] == '"' || p[1] == '\\')) ++p;
                tk.storage[w++] = *p++;
            }
            if (*p != '"') {
                tk.bad_quote = true;
                return;
            }
            ++p;
        } else {
            while (*p && *p != ' ' && *p != '\t') tk.storage[w++] = *p++;
        }
        tk.storage[w++] = '\0';
    }
}

bool eq(const char* a, const char* b)
{
    return strcasecmp(a, b) == 0;
}

bool parseU32(const char* s, uint32_t& out, uint32_t lo, uint32_t hi)
{
    if (s == nullptr || *s == '\0' || *s == '-') return false;
    errno = 0;
    char* end = nullptr;
    const unsigned long v = std::strtoul(s, &end, 10);
    if (errno != 0 || *end != '\0' || v < lo || v > hi) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

bool parseMilli(const char* s, int32_t& out)
{
    if (s == nullptr || *s == '\0') return false;
    errno = 0;
    char* end = nullptr;
    const double v = std::strtod(s, &end);
    if (errno != 0 || *end != '\0' || !std::isfinite(v)) return false;
    const double m = std::round(v * 1000.0);
    if (m < -2147483648.0 || m > 2147483647.0) return false;
    out = static_cast<int32_t>(m);
    return true;
}

template <size_t N>
bool pick(const char* s, const char* const (&names)[N], uint8_t& out)
{
    for (size_t i = 0; i < N; ++i) {
        if (eq(s, names[i])) {
            out = static_cast<uint8_t>(i);
            return true;
        }
    }
    uint32_t v = 0;
    if (parseU32(s, v, 0, N - 1)) {
        out = static_cast<uint8_t>(v);
        return true;
    }
    return false;
}

bool fail(HostCommand& out, const char* msg)
{
    out.type = HostCmd::Invalid;
    std::snprintf(out.error, sizeof out.error, "%s", msg);
    return false;
}

constexpr const char* kLedModes[] = {"AUTO", "OFF", "ON", "BLINK", "BREATHE"};
constexpr const char* kProfiles[] = {"NORMAL", "NOISY", "STUCK", "FAILING"};

bool parseNodeCmd(const Tokens& tk, HostCommand& out)
{
    // tk.t[0] == "CMD"
    if (tk.n < 2) return fail(out, "usage: CMD <PERIOD|CLEAR|LED|PROFILE|REBOOT|FORGET_WIFI> ...");
    const char* sub = tk.t[1];
    out.type = HostCmd::NodeCmd;
    if (eq(sub, "PERIOD")) {
        uint32_t ms = 0;
        if (tk.n != 3 || !parseU32(tk.t[2], ms, 200, 60000)) return fail(out, "usage: CMD PERIOD <200..60000 ms>");
        out.node_cmd = makeSetPeriod(ms);
        out.name = "CMD PERIOD";
    } else if (eq(sub, "CLEAR")) {
        uint8_t id = 0xFF;
        if (tk.n > 3 || (tk.n == 3 && !parseSensor(tk.t[2], id))) return fail(out, "usage: CMD CLEAR [sensor]");
        out.node_cmd = makeClearInject(id);
        out.name = "CMD CLEAR";
    } else if (eq(sub, "LED")) {
        uint8_t m = 0;
        if (tk.n != 3 || !pick(tk.t[2], kLedModes, m)) return fail(out, "usage: CMD LED <AUTO|OFF|ON|BLINK|BREATHE>");
        out.node_cmd = makeSetLed(m);
        out.name = "CMD LED";
    } else if (eq(sub, "PROFILE")) {
        uint8_t p = 0;
        if (tk.n != 3 || !pick(tk.t[2], kProfiles, p))
            return fail(out, "usage: CMD PROFILE <NORMAL|NOISY|STUCK|FAILING>");
        out.node_cmd = makeSetProfile(p);
        out.name = "CMD PROFILE";
    } else if (eq(sub, "REBOOT") && tk.n == 2) {
        out.node_cmd = makeSimple(CommandId::Reboot);
        out.name = "CMD REBOOT";
    } else if (eq(sub, "FORGET_WIFI") && tk.n == 2) {
        out.node_cmd = makeSimple(CommandId::ForgetWifi);
        out.name = "CMD FORGET_WIFI";
    } else {
        return fail(out, "unknown CMD");
    }
    return true;
}

}  // namespace

bool parseSensor(const char* s, uint8_t& id)
{
    static const struct
    {
        const char* name;
        uint8_t id;
    } kNames[] = {{"temp_chip", 1}, {"temp", 1}, {"adc_mv", 2},  {"adc", 2}, {"light_lux", 3},
                  {"light", 3},     {"lux", 3},  {"ir_prox", 4}, {"ir", 4}};
    for (const auto& n : kNames) {
        if (eq(s, n.name)) {
            id = n.id;
            return true;
        }
    }
    uint32_t v = 0;
    if (parseU32(s, v, 1, 4)) {
        id = static_cast<uint8_t>(v);
        return true;
    }
    return false;
}

bool parseHostCommand(const char* line, HostCommand& out)
{
    out = HostCommand{};
    if (line == nullptr) return fail(out, "empty");
    if (std::strlen(line) > kMaxLine) return fail(out, "line too long");

    Tokens tk;
    tokenize(line, tk);
    // Take the #id first so that every later error is still delivered to the right requester.
    int first = 0;
    if (tk.n > 0 && tk.t[0][0] == '#') {
        uint32_t id = 0;
        if (!parseU32(tk.t[0] + 1, id, 0, 0x7FFFFFFF)) return fail(out, "bad #id");
        out.id = static_cast<int32_t>(id);
        first = 1;
    }
    if (tk.bad_quote) return fail(out, "unterminated quote");
    if (tk.overflow) return fail(out, "too many arguments");
    // Shift so tokens start at the verb.
    Tokens v;
    for (int i = first; i < tk.n; ++i) v.t[v.n++] = tk.t[i];
    if (v.n == 0) return fail(out, "empty");
    const char* verb = v.t[0];

    if (eq(verb, "HELP")) {
        out.type = HostCmd::Help;
        out.name = "HELP";
    } else if (eq(verb, "PING") && v.n == 1) {
        out.type = HostCmd::Ping;
        out.name = "PING";
    } else if (eq(verb, "STATUS") && v.n == 1) {
        out.type = HostCmd::Status;
        out.name = "STATUS";
    } else if (eq(verb, "STATS") && v.n == 1) {
        out.type = HostCmd::Stats;
        out.name = "STATS";
    } else if (eq(verb, "STATS") && v.n == 2 && eq(v.t[1], "RESET")) {
        out.type = HostCmd::StatsReset;
        out.name = "STATS RESET";
    } else if (eq(verb, "REBOOT") && v.n == 1) {
        out.type = HostCmd::Reboot;
        out.name = "REBOOT";
    } else if (eq(verb, "WIFI")) {
        if (v.n < 2 || v.n > 3) return fail(out, "usage: WIFI <ssid> [password]");
        const size_t sl = std::strlen(v.t[1]);
        const size_t pl = v.n == 3 ? std::strlen(v.t[2]) : 0;
        if (sl == 0 || sl > 32 || pl > 64) return fail(out, "ssid 1..32, password <= 64 bytes");
        std::memcpy(out.ssid, v.t[1], sl + 1);
        if (v.n == 3) std::memcpy(out.pass, v.t[2], pl + 1);
        out.type = HostCmd::Wifi;
        out.name = "WIFI";
    } else if (eq(verb, "SEED")) {
        if (v.n != 2 || !parseU32(v.t[1], out.seed, 1, 0xFFFFFFFF)) return fail(out, "usage: SEED <1..2^32-1>");
        out.type = HostCmd::Seed;
        out.name = "SEED";
    } else if (eq(verb, "FAULT")) {
        if (v.n < 2 || !parseFaultMode(v.t[1], out.fault))
            return fail(out, "usage: FAULT NONE|DROP_ACK p|DROP_PKT p|CORRUPT p|BLACKOUT ms");
        uint32_t arg = 0;
        switch (out.fault) {
            case FaultMode::None:
                if (v.n != 2) return fail(out, "FAULT NONE takes no argument");
                break;
            case FaultMode::Blackout:
                if (v.n != 3 || !parseU32(v.t[2], arg, 1, 600000))
                    return fail(out, "usage: FAULT BLACKOUT <1..600000 ms>");
                out.duration_ms = arg;
                break;
            default:
                if (v.n != 3 || !parseU32(v.t[2], arg, 0, 100)) return fail(out, "percentage must be 0..100");
                out.pct = static_cast<uint8_t>(arg);
        }
        out.type = HostCmd::Fault;
        out.name = "FAULT";
    } else if (eq(verb, "INJECT")) {
        uint8_t sid = 0;
        int32_t milli = 0;
        uint32_t hold = 0;
        if (v.n < 3 || v.n > 4 || !parseSensor(v.t[1], sid) || !parseMilli(v.t[2], milli) ||
            (v.n == 4 && !parseU32(v.t[3], hold, 0, 65535))) {
            return fail(out, "usage: INJECT <sensor> <value> [hold_s]");
        }
        out.type = HostCmd::NodeCmd;
        out.node_cmd = makeInject(sid, milli, static_cast<uint16_t>(hold));
        out.name = "INJECT";
    } else if (eq(verb, "CMD")) {
        return parseNodeCmd(v, out);
    } else {
        return fail(out, "unknown command (try HELP)");
    }
    return true;
}

}  // namespace tb
