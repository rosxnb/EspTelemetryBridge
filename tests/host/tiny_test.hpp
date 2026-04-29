#pragma once
// Minimal self-registering test framework: no external downloads, works offline in CI.
#include <cstdio>
#include <functional>
#include <vector>

namespace tt
{
struct Case
{
    const char* name;
    std::function<void()> fn;
};
inline std::vector<Case>& registry()
{
    static std::vector<Case> r;
    return r;
}
inline int& failures()
{
    static int f = 0;
    return f;
}
struct Registrar
{
    Registrar(const char* n, std::function<void()> f) { registry().push_back({n, std::move(f)}); }
};
inline int runAll()
{
    int failed_cases = 0;
    for (auto& c : registry()) {
        const int before = failures();
        c.fn();
        const bool ok = failures() == before;
        if (!ok) ++failed_cases;
        std::printf("[%s] %s\n", ok ? " OK " : "FAIL", c.name);
    }
    std::printf("%zu cases, %d failed\n", registry().size(), failed_cases);
    return failed_cases == 0 ? 0 : 1;
}
}  // namespace tt

#define TT_CAT2(a, b) a##b
#define TT_CAT(a, b) TT_CAT2(a, b)
#define TEST_CASE(name)                                                             \
    static void TT_CAT(tt_fn_, __LINE__)();                                         \
    static tt::Registrar TT_CAT(tt_reg_, __LINE__)(name, TT_CAT(tt_fn_, __LINE__)); \
    static void TT_CAT(tt_fn_, __LINE__)()

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            ++tt::failures();                                                      \
            std::printf("  %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
        }                                                                          \
    } while (0)

#define CHECK_EQ(a, b)                                                                                  \
    do {                                                                                                \
        const auto tt_a = (a);                                                                          \
        const auto tt_b = (b);                                                                          \
        if (!(tt_a == tt_b)) {                                                                          \
            ++tt::failures();                                                                           \
            std::printf("  %s:%d: CHECK_EQ(%s, %s) failed: %lld vs %lld\n", __FILE__, __LINE__, #a, #b, \
                        static_cast<long long>(tt_a), static_cast<long long>(tt_b));                    \
        }                                                                                               \
    } while (0)

#define TT_MAIN()            \
    int main()               \
    {                        \
        return tt::runAll(); \
    }
