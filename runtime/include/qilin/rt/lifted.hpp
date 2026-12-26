// The tables qilin lift generates beside the lifted functions (functions.hpp, table.cpp, replaced.cpp).
//
// All that generated code includes is here, in cpu.hpp and in native_memory.hpp, and those are the headers a
// player's computer compiles with: the launcher keeps a compiled file only while every one of them is the
// same, so nothing that changes for other reasons belongs in them.
#pragma once

#include <cstdint>

#include "qilin/rt/cpu.hpp"

namespace qilin::rt {

struct FunctionEntry {
    uint32_t address;
    GuestFn fn;
};
struct ReplacedEntry {
    uint32_t address;
    const char* library;
    bool dropped;  // dropped code never runs; replaced code runs natively
};

}  // namespace qilin::rt
