// The lifted microcode beside its native forms, and recordings of the game's commands (dsp_compare.hpp).
#include "dsp_compare.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <new>
#include <utility>

namespace mkdd::dsp {

namespace {
constexpr char kHeader[] = "MKDSP1\n";
constexpr uint32_t kMainSize = 24u << 20;
constexpr uint32_t kMostData = 16u << 20;

uint32_t le32(const uint8_t* p) { return p[0] | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
unsigned fields_of(char tag) { return tag == 'R' ? 3 : tag == 'B' || tag == 'A' || tag == 'M' ? 2 : 0; }
}  // namespace

bool Recorder::start(std::FILE* file, uint64_t most) {
    close();
    file_ = file;
    if (!file_) return false;
    known_.assign(kMainSize, 0);
    most_ = most, size_ = sizeof kHeader - 1;
    if (std::fwrite(kHeader, 1, sizeof kHeader - 1, file_) != sizeof kHeader - 1) close();
    return on();
}
void Recorder::close() {
    if (file_) std::fclose(file_);
    file_ = nullptr;
}
void Recorder::put(char tag, std::initializer_list<uint32_t> fields, const uint8_t* data, uint32_t bytes) {
    if (!file_) return;
    uint8_t head[13] = {static_cast<uint8_t>(tag)};
    size_t n = 1;
    for (const uint32_t v : fields)
        for (unsigned shift = 0; shift < 32; shift += 8) head[n++] = static_cast<uint8_t>(v >> shift);
    size_ += n + bytes;
    // (Ends whole, between two events: a full disk or the limit costs what comes after, not the file.)
    if (size_ > most_ || std::fwrite(head, 1, n, file_) != n || (bytes && std::fwrite(data, 1, bytes, file_) != bytes)) close();
}
void Recorder::boot(uint32_t hash, uint16_t start) { put('B', {hash, start}); }
void Recorder::aram(uint32_t at, const uint8_t* data, uint32_t bytes) { put('A', {at, bytes}, data, bytes); }
void Recorder::memory(uint32_t address, const uint8_t* data, uint32_t bytes) {
    const uint32_t a = address & 0x1FFFFFFFu;
    if (!on() || a > kMainSize || bytes > kMainSize - a || !std::memcmp(known_.data() + a, data, bytes)) return;
    std::memcpy(known_.data() + a, data, bytes);
    put('M', {a, bytes}, data, bytes);
}
void Recorder::written(uint32_t address, const uint8_t* data, uint32_t bytes) {
    const uint32_t a = address & 0x1FFFFFFFu;
    if (on() && a <= kMainSize && bytes <= kMainSize - a) std::memcpy(known_.data() + a, data, bytes);
}
void Recorder::run(uint32_t cpu_mail, uint32_t dsp_mail, bool interrupt) { put('R', {cpu_mail, dsp_mail, interrupt ? 1u : 0u}); }

bool read_recording_header(std::FILE* f) {
    char head[sizeof kHeader - 1];
    return std::fread(head, 1, sizeof head, f) == sizeof head && !std::memcmp(head, kHeader, sizeof head);
}
bool read_event(std::FILE* f, RecordedEvent& e) {
    const int tag = std::fgetc(f);
    e.tag = tag == EOF ? '\0' : static_cast<char>(tag);
    e.data.clear();
    if (tag == EOF) return std::ferror(f) == 0;
    const unsigned n = fields_of(e.tag);
    uint8_t fields[12];
    if (!n || std::fread(fields, 4, n, f) != n) return false;
    for (unsigned i = 0; i < n; ++i) e.field[i] = le32(fields + 4 * i);
    if (e.tag != 'A' && e.tag != 'M') return true;
    const uint32_t bytes = e.field[1], room = e.tag == 'A' ? static_cast<uint32_t>(kAramSize) : kMainSize;
    if (bytes > kMostData || e.field[0] > room || bytes > room - e.field[0]) return false;
    e.data.resize(bytes);
    return std::fread(e.data.data(), 1, bytes, f) == bytes;
}

uint8_t* Comparison::memory(uint32_t address, uint32_t bytes) {
    if (lifted_->ifx[0xC9] & 1) {  // to main memory: kept aside
        if (write_count_ == writes_.size()) writes_.emplace_back();
        Write& w = writes_[write_count_++];
        w.address = address & 0x1FFFFFFFu;
        w.bytes.resize(bytes);
        return w.bytes.data();
    }
    uint8_t* const real = real_->memory(real_->user, address, bytes);
    if (recorder) recorder->memory(address, real, bytes);
    // What this run has written itself lies over it.
    const uint32_t a = address & 0x1FFFFFFFu;
    bool any = false;
    for (size_t i = 0; i < write_count_; ++i) {
        const Write& w = writes_[i];
        const uint32_t from = std::max(a, w.address), to = std::min(a + bytes, w.address + static_cast<uint32_t>(w.bytes.size()));
        if (from >= to) continue;
        if (!std::exchange(any, true)) merged_.assign(real, real + bytes);
        std::memcpy(merged_.data() + (from - a), w.bytes.data() + (from - w.address), to - from);
    }
    return any ? merged_.data() : real;
}

void Comparison::take_over(const Core& real) {
    // (A new one in the place of the old: a Core can't be assigned, it holds atomics.)
    Core& l = *lifted_;
    std::destroy_at(&l);
    std::construct_at(&l);
    l.r = real.r;
    std::memcpy(l.stack, real.stack, sizeof l.stack);
    std::memcpy(l.sp, real.sp, sizeof l.sp);
    l.pc = real.pc, l.progress = real.progress;
    std::memcpy(l.ifx, real.ifx, sizeof l.ifx);
    l.acc_start = real.acc_start, l.acc_end = real.acc_end, l.acc_current = real.acc_current;
    std::memcpy(l.dram, real.dram, sizeof l.dram);
    std::memcpy(l.iram, real.iram, sizeof l.iram);
    l.program = real.program;
    l.aram = real.aram;
    l.fatal = real.fatal;
    l.fast = false;
    l.user = this;
    l.memory = [](void* self, uint32_t address, uint32_t bytes) { return static_cast<Comparison*>(self)->memory(address, bytes); };
    l.irq = [](void* self) { ++static_cast<Comparison*>(self)->lifted_irqs_; };
    // A jump into the ROM changes the program: the real one does it, and this one takes it over after.
    l.rom = [](void* self, Core&, uint16_t) {
        static_cast<Comparison*>(self)->left_ = true;
        return false;
    };
    fresh_ = true;
}

std::string Comparison::run(Core& real) {
    if (!fresh_ || lifted_->program != real.program) {
        take_over(real);
        if (recorder && real.program) recorder->boot(real.program->hash, real.pc);
    }
    Core& l = *lifted_;
    real_ = &real;
    write_count_ = 0;
    lifted_irqs_ = 0, left_ = false;
    l.cpu_mail = real.cpu_mail.load(), l.dsp_mail = real.dsp_mail.load();
    l.ext_int = real.ext_int.load(), l.halted = real.halted.load();
    const uint32_t cpu_mail = l.cpu_mail, dsp_mail = l.dsp_mail;
    const bool interrupt = l.ext_int;
    const uint64_t reads = l.aram_reads, real_reads = real.aram_reads;
    l.run();
    if (recorder) {
        recorder->run(cpu_mail, dsp_mail, interrupt);
        for (size_t i = 0; i < write_count_; ++i) recorder->written(writes_[i].address, writes_[i].bytes.data(), static_cast<uint32_t>(writes_[i].bytes.size()));
    }
    real.run();
    ++runs_;
    if (left_) {
        fresh_ = false;
        return {};
    }

    char text[160];
    const auto differ = [&](const char* what, uint32_t at, uint32_t native, uint32_t lifted) {
        std::snprintf(text, sizeof text, "%s at %04X is %04X natively, %04X as lifted (run %llu)", what, at, native, lifted,
                      static_cast<unsigned long long>(runs_));
        return std::string(text);
    };
    for (size_t i = write_count_; i-- > 0;) {
        const Write& w = writes_[i];
        const auto size = static_cast<uint32_t>(w.bytes.size());
        const uint8_t* const now = real.memory(real.user, w.address, size);
        if (!std::memcmp(now, w.bytes.data(), size)) continue;
        for (uint32_t k = 0; k < size; ++k) {
            const uint32_t a = w.address + k;
            const bool again = std::any_of(writes_.begin() + static_cast<std::ptrdiff_t>(i) + 1, writes_.begin() + static_cast<std::ptrdiff_t>(write_count_),
                                           [a](const Write& later) { return a - later.address < later.bytes.size(); });
            if (!again && now[k] != w.bytes[k]) return differ("main memory", a, now[k], w.bytes[k]);
        }
    }
    for (unsigned a = 0; a < std::size(l.dram); ++a)
        if (real.dram[a] != l.dram[a] && !scratch_word(a)) return differ("data memory", a, real.dram[a], l.dram[a]);
    if (real.dsp_mail != l.dsp_mail) return differ("the mail", 0, real.dsp_mail, l.dsp_mail);
    if (real.cpu_mail != l.cpu_mail || real.ext_int != l.ext_int || real.halted != l.halted) return differ("what was taken from the CPU", 0, real.cpu_mail, l.cpu_mail);
    // (Not where each waits: the native loop over the channels does so at its top, the lifted one a few instructions on.)
    if (real.aram_reads - real_reads != l.aram_reads - reads)
        return differ("ARAM reads", 0, static_cast<uint32_t>(real.aram_reads - real_reads), static_cast<uint32_t>(l.aram_reads - reads));
    return {};
}

}  // namespace mkdd::dsp
