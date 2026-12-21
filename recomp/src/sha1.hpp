// SHA-1 (FIPS 180-4): only to recognise a build by the hash its
// decompilation records (builds.hpp); SHA-256 pins a build. Runtime code:
// no std::format.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace qilin {

std::array<uint8_t, 20> sha1(std::span<const uint8_t> data);
std::string sha1_hex(std::span<const uint8_t> data);  // lower-case hex

}  // namespace qilin
