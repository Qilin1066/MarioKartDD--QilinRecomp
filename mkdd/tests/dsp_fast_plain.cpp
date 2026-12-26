// The native sound routines (dsp_fast.cpp) a second time, in plain C++ whatever the processor: what
// mkdd_dsp_test holds the SSE2 and the NEON ones against.
#define MKDD_SIMD_PLAIN 1
#define MKDD_DSP_FAST fast_plain

#include "dsp_core.hpp"
#include "dsp_simd_ops.hpp"

namespace mkdd::dsp::fast_plain {
using fast::Voices;
}

#include "../src/dsp_fast.cpp"

std::vector<uint16_t> plain_simd_results();
std::vector<uint16_t> plain_simd_results() { return simd_results(); }
