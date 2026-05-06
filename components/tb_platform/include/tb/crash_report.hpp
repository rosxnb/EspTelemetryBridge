#pragma once
// Post-mortem: if the previous run panicked, a core dump is waiting in the "coredump" partition.
// checkCrash() reports which task crashed and where, so the host sees it without a debugger.
// The image is kept for `idf.py coredump-info`; the next crash overwrites it.

#include <cstdint>

namespace tb
{

struct CrashSummary
{
    bool present = false;
    char task[16] = {};
    uint32_t pc = 0;
    char reason[64] = {};
};

/// Safe to call when core dumps are disabled (returns present = false).
const CrashSummary& checkCrash();

}  // namespace tb
