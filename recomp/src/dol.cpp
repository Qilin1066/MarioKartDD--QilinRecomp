#include "dol.hpp"

#include <algorithm>
#include <fstream>
#include <system_error>
#include <iterator>

#include "builds.hpp"
#include "sha1.hpp"
#include "sha256.hpp"
#include "qilin/rt/file.hpp"

namespace qilin {

namespace {

constexpr KnownBuild kKnownBuilds[] = {
    // USA, disc revision 0 (GM4E01; Redump: "Mario Kart: Double Dash!! (USA)").
    // docs/recompiler-core.md has what was checked.
    {"e96b8578451b9157e2b68fe5e918ebb572940c3ea54d6c8c7d45c24382bf12ae", "GM4E01", 0,
     "Mario Kart: Double Dash!! (USA)"},
};

constexpr size_t kHeaderSize = 0x100;
constexpr unsigned kTextSlots = 7, kDataSlots = 11;

std::string hex32(uint32_t v) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string s = "0x";
    for (int shift = 28; shift >= 0; shift -= 4) s += kHex[(v >> shift) & 15];
    return s;
}

std::unexpected<std::string> fail(std::string message) { return std::unexpected(std::move(message)); }

}  // namespace

std::string DolSection::name() const { return (text ? "text" : "data") + std::to_string(index); }

const KnownBuild* known_build(std::string_view sha256_hex) {
    for (const KnownBuild& b : kKnownBuilds)
        if (b.sha256 == sha256_hex) return &b;
    return nullptr;
}

std::span<const KnownBuild> known_builds() { return kKnownBuilds; }

std::expected<Dol, std::string> Dol::load(const std::filesystem::path& path) {
    if (!rt::valid_file_path(path)) return fail("invalid DOL path");
    const auto native = path.u8string();
    const std::string shown(native.begin(), native.end());
    const auto readable = rt::storage_path(path);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(readable, ec)) {
        if (ec) return fail("cannot inspect " + shown + ": " + ec.message());
        return fail("not a regular DOL file: " + shown);
    }
    std::ifstream f(readable, std::ios::binary | std::ios::ate);
    if (!f) return fail("cannot open " + shown);
    const std::streamoff size = f.tellg();
    if (size < 0) return fail("cannot measure " + shown);
    if (size < static_cast<std::streamoff>(kHeaderSize)) return fail("not a DOL: shorter than its 256-byte header");
    if (size > static_cast<std::streamoff>(kMem1Size + kHeaderSize)) return fail("not a DOL: larger than MEM1");
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!f) return fail("cannot read the complete DOL: " + shown);
    if (f.peek() != std::char_traits<char>::eof() || f.bad()) return fail("DOL changed while being read: " + shown);
    return parse(bytes);
}

std::expected<Dol, std::string> Dol::parse(std::span<const uint8_t> file) {
    if (file.size() < kHeaderSize) return fail("not a DOL: shorter than its 256-byte header");
    if (file.size() > kMem1Size + kHeaderSize) return fail("not a DOL: larger than the console's 24 MB of RAM");

    Dol dol;
    dol.file_size = static_cast<uint32_t>(file.size());
    const uint8_t* h = file.data();
    for (unsigned slot = 0; slot < kTextSlots + kDataSlots; ++slot) {
        DolSection s;
        s.text = slot < kTextSlots;
        s.index = s.text ? slot : slot - kTextSlots;
        s.offset = read_be32(h + 4 * slot);
        s.address = read_be32(h + 0x48 + 4 * slot);
        s.size = read_be32(h + 0x90 + 4 * slot);
        if (s.size == 0) continue;
        const std::string what = s.name() + " (" + hex32(s.address) + ", " + std::to_string(s.size) + " bytes)";
        if (s.offset < kHeaderSize || uint64_t(s.offset) + s.size > file.size())
            return fail(what + ": its bytes lie outside the file");
        if (s.address < kMem1Base || uint64_t(s.address) + s.size > uint64_t(kMem1Base) + kMem1Size)
            return fail(what + ": loads outside MEM1");
        if (s.text && (s.address % 4 || s.size % 4)) return fail(what + ": code is not word-aligned");
        dol.sections.push_back(s);
    }
    if (dol.sections.empty()) return fail("not a DOL: no sections");
    auto file_sections = dol.sections;
    std::ranges::sort(file_sections, {}, &DolSection::offset);
    for (size_t i = 1; i < file_sections.size(); ++i) {
        const auto& previous = file_sections[i - 1];
        const auto& next = file_sections[i];
        if (next.offset < previous.offset + previous.size)
            return fail(previous.name() + " and " + next.name() + " overlap in the file");
    }
    std::ranges::sort(dol.sections, {}, &DolSection::address);
    for (size_t i = 1; i < dol.sections.size(); ++i)
        if (dol.sections[i].address < dol.sections[i - 1].end())
            return fail(dol.sections[i - 1].name() + " and " + dol.sections[i].name() + " overlap in memory");

    dol.bss_address = read_be32(h + 0xD8);
    dol.bss_size = read_be32(h + 0xDC);
    dol.entry = read_be32(h + 0xE0);
    if (dol.bss_size && (dol.bss_address < kMem1Base ||
                         uint64_t(dol.bss_address) + dol.bss_size > uint64_t(kMem1Base) + kMem1Size))
        return fail("BSS (" + hex32(dol.bss_address) + ", " + std::to_string(dol.bss_size) + " bytes) lies outside MEM1");

    const DolSection* entry = dol.text_section_at(dol.entry);
    if (!entry || dol.entry % 4) return fail("the entry point " + hex32(dol.entry) + " is not an instruction in a text section");

    uint32_t lo = dol.sections.front().address, hi = 0;
    for (const DolSection& s : dol.sections) hi = std::max(hi, s.end());
    if (dol.bss_size) {
        lo = std::min(lo, dol.bss_address);
        hi = std::max(hi, dol.bss_address + dol.bss_size);
    }
    dol.base_ = lo;
    dol.image_.assign(hi - lo, 0);
    for (const DolSection& s : dol.sections)
        std::copy_n(file.begin() + s.offset, s.size, dol.image_.begin() + (s.address - lo));

    dol.sha256 = sha256_hex(file);
    if (!build_for(dol.sha256, {})) dol.sha1 = sha1_hex(file);  // (a build known by the first needs no second pass over 3.7 MB)
    return dol;
}

uint8_t Dol::u8(uint32_t a) const {
    if (!mapped(a)) throw DolError("read outside the DOL image at " + hex32(a));
    return image_[a - base_];
}

uint32_t Dol::u32(uint32_t a) const {
    if (!mapped(a, 4)) throw DolError("read outside the DOL image at " + hex32(a));
    return read_be32(image_.data() + (a - base_));
}

const DolSection* Dol::section_at(uint32_t a) const {
    // Sorted and disjoint: the last section starting at or below a.
    auto it = std::ranges::upper_bound(sections, a, {}, &DolSection::address);
    if (it == sections.begin()) return nullptr;
    --it;
    return it->contains(a) ? &*it : nullptr;
}

const DolSection* Dol::text_section_at(uint32_t a) const {
    const DolSection* s = section_at(a);
    return s && s->text ? s : nullptr;
}

}  // namespace qilin
