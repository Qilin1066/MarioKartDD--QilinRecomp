// The native DSP routines (dsp_fast.cpp) held against the lifted microcode while the game runs, and
// what the game gave the DSP written down to be run again without it (docs/audio.md). For
// development: MKDD_DSP_COMPARE and MKDD_DSP_RECORD (dsp.cpp); mkdd_dsp_check --replay reads the
// recording. Nothing here runs without them.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include "dsp_core.hpp"

namespace mkdd::dsp {

// A data memory word that is the lifted microcode's note to itself, which its native forms don't
// keep: the interrupt handler's saved registers, loop counters and pointers of its routines.
inline bool scratch_word(unsigned a) { return (a >= 0x3FA && a < 0x400) || (a >= 0x2B0 && a < 0x300) || (a >= 0x360 && a < 0x374); }

// A recording: little-endian, a tag and its fields at a time.
//   "MKDSP1\n" then
//   'B' hash, start          a program booted (its image is in the game's main.dol)
//   'A' at, bytes, data      ARAM written by the CPU's DMA
//   'M' address, bytes, data main memory as the DSP is about to find it, where that changed
//   'R' cpu mail, dsp mail, flags (1 the external interrupt)   the DSP runs
class Recorder {
public:
    Recorder() = default;
    ~Recorder() { close(); }
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;
    // Into `file` (taken over; null: nothing is written). `most`: where it ends, whatever still comes.
    bool start(std::FILE* file, uint64_t most);
    bool on() const { return file_ != nullptr; }
    void close();
    void boot(uint32_t hash, uint16_t start);
    void aram(uint32_t at, const uint8_t* data, uint32_t bytes);
    void memory(uint32_t address, const uint8_t* data, uint32_t bytes);
    void run(uint32_t cpu_mail, uint32_t dsp_mail, bool interrupt);
    // The DSP wrote there itself: a replay will too.
    void written(uint32_t address, const uint8_t* data, uint32_t bytes);

private:
    void put(char tag, std::initializer_list<uint32_t> fields, const uint8_t* data = nullptr, uint32_t bytes = 0);
    std::FILE* file_ = nullptr;
    uint64_t size_ = 0, most_ = 0;
    std::vector<uint8_t> known_;  // main memory as a replay has it
};

struct RecordedEvent {
    char tag = 0;  // 0: the end
    uint32_t field[3] = {};
    std::vector<uint8_t> data;
};
// The next event of a recording open at it; false if the file is damaged.
bool read_event(std::FILE* f, RecordedEvent& e);
bool read_recording_header(std::FILE* f);

// A second DSP that runs everything as lifted, ahead of the real one and on the same input: its
// DMAs to main memory are kept aside and compared with what the real one then does.
class Comparison {
public:
    // Run the real DSP, the other one first. Empty: the same; otherwise what first differed.
    std::string run(Core& real);
    // The real one was booted, reset or changed from outside: taken over as it is at the next run.
    void resync() { fresh_ = false; }
    uint64_t runs() const { return runs_; }
    Recorder* recorder = nullptr;

private:
    struct Write {
        uint32_t address;
        std::vector<uint8_t> bytes;
    };
    uint8_t* memory(uint32_t address, uint32_t bytes);
    void take_over(const Core& real);

    std::unique_ptr<Core> lifted_ = std::make_unique<Core>();
    Core* real_ = nullptr;
    bool fresh_ = false, left_ = false;
    uint32_t lifted_irqs_ = 0;
    uint64_t runs_ = 0;
    std::vector<Write> writes_;
    size_t write_count_ = 0;
    std::vector<uint8_t> merged_;
};

}  // namespace mkdd::dsp
