// The renderer (renderer.hpp).
//
// The EFB is an RGBA8 colour image and a depth image at `scale` times the
// console's 640x528; both stay in the GENERAL layout, drawn to with dynamic
// rendering and read by EFB copies. Draws use one pipeline layout and the GX
// shaders (mkdd/shaders/), with the frame's states in a storage buffer;
// a pipeline is made for each blend and topology combination the game uses
// (the rest is dynamic state). EFB copies become textures (sampled later by
// the id the recorder gave them) or external frame buffers, kept by address
// for VI to show.
//
// With multisampling (set_msaa) the draws go into a multisampled twin of each (efb_ms,
// efb_depth_ms), which keeps its samples from one EFB pass to the next; a pass that something
// reads the EFB after (a copy, a conversion, MKDD_PROBE) resolves into the two above at its end,
// in the pass (a tiled GPU writes the resolved pixels from its tile memory): colour averaged,
// depth from sample 0. Every reader reads those as without.
//
// A tiled GPU (every phone's) reads a pass's area into its tile memory as the pass begins and
// writes it back as it ends, so what a frame costs one has as much to do with its passes as with its
// draws. The EFB's passes are therefore planned (begin_planned): one begins only when something
// is drawn, covers no more than that, starts from the clear before it instead of from memory, and
// doesn't write back a depth that is cleared before anything reads it.
//
// Two frames are in flight at most: each has its own command buffer, fence,
// buffers and descriptor pool, and frees what the guest released once its
// fence says the GPU is done with it.
//
// Runtime code: no std::format (macOS 10.15).
#include "renderer.hpp"
#include "qilin/host/cache_file.hpp"
#include "gpu_load.hpp"
#include "interp.hpp"
#include "kept_geometry.hpp"
#include "memory_keeper.hpp"
#include "recorder.hpp"
#include "priority.hpp"
#include "profile.hpp"
#include "texture.hpp"
#include "fsr3/fsr3_fg.hpp"
#include "fsr3/fsr3_inputs.hpp"
#include "fsr3/fsr3_upscale.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <future>
#include <map>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <span>
#include <thread>
#include <type_traits>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "qilin/host/paths.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/flight.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/thread.hpp"
#include "qilin/rt/system.hpp"
#include "shaders.inc"
#include "pipeline_seed.inc"  // kPipelineSeed: pipelines.keys as this build's runs left it

namespace mkdd {
namespace host = qilin::host;
namespace rt = qilin::rt;
using host::Buffer;
using host::check;
using host::Image;

namespace {

constexpr uint32_t kEfbWidth = 640, kEfbHeight = 528;
constexpr VkFormat kColor = VK_FORMAT_R8G8B8A8_UNORM;

struct Push {  // (state.glsl's Draw)
    uint32_t has, flags;
    float scale;
    float point_size;
    float scale_x;
};

// A draw's gx::State as the shaders take it (state.glsl): seven parts of whole blocks of gx::States, each a
// uniform buffer at an offset of its own (a device takes eight at least). The matrices; the projection,
// materials and XF registers; the normals' matrices; the dual texture matrices, only where the state uses
// them; the lights; the pixel's colours, sizes and last BP registers; the BP registers before those, which
// only the ubershader reads (a specialised one has them as constants, or needs_registers): written when it is first to draw
// with them (place_registers).
constexpr unsigned kParts = 7;
struct Stretch {
    size_t first, blocks;
    constexpr uint32_t bytes() const { return uint32_t(blocks * gx::States::kBlock); }
};
constexpr Stretch kPart[kParts] = {{0, 4}, {12, 2}, {4, 2}, {6, 4}, {10, 3}, {17, 3}, {13, 4}};
enum : unsigned { kPartMatrices, kPartTransform, kPartNormals, kPartDual, kPartLights, kPartPixel, kPartRegisters };
constexpr unsigned kMotionParts = 2;           // the first of them, all FSR 3's motion pass reads
constexpr uint32_t kNotPlaced = ~uint32_t{0};  // (kPartRegisters)
// What pictures between frames move, as interp::Blender writes it: all matrices, and lights with projection.
constexpr Stretch kMatricesStretch{0, 6}, kLightsStretch{10, 4};
constexpr uint32_t stretch_offset(unsigned part, const Stretch& in) { return uint32_t((kPart[part].first - in.first) * gx::States::kBlock); }
static_assert(offsetof(gx::State, postmtx) == 6 * gx::States::kBlock && offsetof(gx::State, lights) == 10 * gx::States::kBlock &&
              offsetof(gx::State, materials) + 3 * 16 == 13 * gx::States::kBlock && gx::States::kBlocks == 20);
struct StateParts {
    std::array<uint32_t, kParts> at;  // each part's place in the frame's buffer
    bool operator==(const StateParts&) const = default;
};

// GX's logic ops as blending, for GPUs without logic ops. On single bits each op is a polynomial in
// the source s and the destination d (and is s d; xor is s (1 - d) + d (1 - s)), and blending makes
// s times one factor plus d times another. So each op's factors are its polynomial's, for alpha as for
// colour; where it needs another source than s, the shader puts it out (help: 1 zero, 2 one, 3 the
// inverse of s). `subtract` is Vulkan's reverse subtract, which none of them needs.
//
// Exact for clear, copy, no-op, invert, copy-inverted and set. The others are exact where a channel
// is all zeros or all ones, and between those in between, but for or-reverse and nand: with d = 0
// both are one whatever s is, so that s would have to be put out as a one and be lost where d = 1.
// They are drawn as the copy that is right in three of the four cases.
struct LogicBlend {
    bool blend, subtract;
    VkBlendFactor src, dst;
    uint32_t help;
};
constexpr LogicBlend kLogicBlend[16] = {
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 1},                                        // clear: 0
    {true, false, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ZERO, 0},                                   // and: s d
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ZERO, 0},                         // and reverse: s (1 - d)
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 0},                                        // copy: s
    {true, false, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 0},                         // and inverted: d (1 - s)
    {true, false, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, 0},                                         // no-op: d
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 0},          // xor: s (1 - d) + d (1 - s)
    {true, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 0},                          // or: s + d (1 - s)
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ZERO, 3},                         // nor: s' (1 - d), s' = 1 - s
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 3},          // equivalent: s' xor d
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ZERO, 2},                         // invert: 1 - d
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 0},                                        // or reverse: as copy (wrong for s = d = 0)
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 3},                                        // copy inverted: s'
    {true, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 3},                          // or inverted: s' + d (1 - s')
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 3},                                        // nand: as copy inverted (wrong for s = 1, d = 0)
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 2},                                        // set: 1
};

// Once per run: something drawn differently from the console on this GPU.
void approximated(bool& said, const char* what) {
    if (said) return;
    said = true;
    rt::log("render: %s", what);
}
struct FullscreenPush {
    float src[4];
    float color[4];
    float depth;
    uint32_t format, flags;
    float gamma;
    uint32_t filter[3];   // copies: the copy filter's weights for the line above, the line, the line below
    float clamp_top, clamp_bottom;  // copies: the lines the filter may read, in the EFB's 0..1
    float line;           // copies: one line of the console's EFB, in the EFB's 0..1
};

// An image no longer in use, kept to be used again rather than destroyed:
// creating and destroying images every frame (EFB copies, textures that
// change) costs more than drawing them.
// What a pass's draws may do with the depth.
struct DepthUse {
    bool tested = true, written = true;
};
struct Spare {
    Image image;
    VkImageUsageFlags usage = 0;
    uint64_t since = 0;  // the frame it became spare
    int8_t lod_shift = 0;  // a texture pack's replacement: its draws' LOD range moves by this (gx::Texture::lod_shift)
    int64_t only = -1;  // the bytes R, G, B, A (R lowest) all its texels have, if they are the same and it is small
};
constexpr VkImageUsageFlags kUploaded = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kCopied = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;  // read back by MKDD_PROBE
constexpr VkImageUsageFlags kEfbUsage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kXfb = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;  // sampled: the window draws it through a look
constexpr uint64_t kSpareFrames = 120;  // spares unused for two seconds are destroyed
constexpr size_t kMaxSpares = 64;
// What the main thread does in a frame, for the flight recorder: which part a late picture stood still in.
constexpr rt::flight::Stage kGeometryStage{"the frame's vertices and states, to the GPU's memory", rt::flight::Kind::work},
    kTexturesStage{"the frame's textures, to the GPU's memory", rt::flight::Kind::work}, kRecordStage{"recording the frame's draws for the GPU", rt::flight::Kind::work},
    kBufferStage{"the driver, giving memory for a buffer", rt::flight::Kind::work}, kImageStage{"the driver, making an image", rt::flight::Kind::work},
    kSparesStage{"giving images back", rt::flight::Kind::work};

struct Slot {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    Buffer large;  // in `staging`'s place for a frame with more textures than that holds (Impl::large_spare)
    Buffer rows[2], vertices, indices, states, staging;  // rows: the tiny and the small vertices, those kept for all frames before the frame's own; vertices: the full ones, then zeros
    gx::KeptGeometry::Held kept;  // what `rows` and `indices` have of the geometry kept for all frames
    std::vector<StateParts> parts_at;  // where `states` has each state's parts (pack_states)
    Buffer before;  // FSR 3: the states with last frame's matrices (the scene's motion)
    std::vector<StateParts> before_at;
    // Copies the CPU reads (gx::Copy::to_memory): four bytes a pixel in
    // `readback`, the work up to them submitted at once (submit_cpu_copies), and written to
    // guest memory when the GPU has passed them (texture.hpp).
    struct Readback {
        VkDeviceSize at;
        uint32_t dest, width, height;
        gx::CpuPixels pixels;
    };
    Buffer readback;
    std::vector<Readback> readbacks;
    size_t readbacks_handed = 0;                // those of `readbacks` submitted
    std::vector<VkCommandBuffer> parts;         // a frame's command buffers after `cmd`, where it was split
    unsigned parts_used = 0;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    // More descriptor sets for a frame that needs more than `descriptors` holds (made as they're
    // first needed, kept for the frames after); `more_used`: those this frame has drawn from.
    std::vector<VkDescriptorPool> more_descriptors;
    size_t more_used = 0;
    struct CopyDescriptor { VkDescriptorImageInfo image; VkDescriptorSet set; };
    std::array<CopyDescriptor, 4> copy_descriptors;
    size_t copies_bound = 0;
    std::vector<Spare> garbage;  // images this frame stopped using: spare once its fence has passed
};

// Whether two small things have the same bytes, compared where it stands, eight at a time: each draw compares
// some two hundred with the draw's before, and a call of the C library's memcmp for each came to a twentieth
// of the drawing thread's time.
template <class T>
inline bool alike(const T& a, const T& b) {
    static_assert(std::is_trivially_copyable_v<T>);
    const auto *x = reinterpret_cast<const unsigned char*>(&a), *y = reinterpret_cast<const unsigned char*>(&b);
    uint64_t differs = 0;
    size_t i = 0;
    for (; i + 8 <= sizeof(T); i += 8) {
        uint64_t p, q;
        std::memcpy(&p, x + i, 8), std::memcpy(&q, y + i, 8);
        differs |= p ^ q;
    }
    if constexpr (sizeof(T) % 8 != 0 && sizeof(T) > 8) {  // (the last eight, some of them again)
        uint64_t p, q;
        std::memcpy(&p, x + sizeof(T) - 8, 8), std::memcpy(&q, y + sizeof(T) - 8, 8);
        differs |= p ^ q;
    } else {
        for (; i < sizeof(T); ++i) differs |= uint64_t(x[i] ^ y[i]);
    }
    return differs == 0;
}

struct SamplerKey {
    gx::Sampler s;
    bool operator<(const SamplerKey& o) const { return std::memcmp(&s, &o.s, sizeof s) < 0; }
};
// GX's three kinds of primitive as Vulkan lists (a pipeline's class).
constexpr VkPrimitiveTopology kTopologyLists[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                   VK_PRIMITIVE_TOPOLOGY_POINT_LIST};

struct TextureBinding {
    VkImageView view;
    VkSampler sampler;
    bool operator==(const TextureBinding&) const = default;
};
// A draw's eight (view, sampler) pairs: its texture descriptor set's key.
struct TextureSetKey {
    std::array<TextureBinding, 8> bindings;
    bool operator==(const TextureSetKey&) const = default;
};
struct TextureSetHash {
    size_t operator()(const TextureSetKey& k) const {
        uint64_t h = 1469598103934665603ull;  // FNV-1a over the words
        for (const TextureBinding& binding : k.bindings) {
            h = (h ^ reinterpret_cast<uint64_t>(binding.view)) * 1099511628211ull;
            h = (h ^ reinterpret_cast<uint64_t>(binding.sampler)) * 1099511628211ull;
        }
        return size_t(h ^ (h >> 32));
    }
};
// A pipeline's key: the game's (pipelines.keys keeps these) and the samples a pixel it draws with
// (Renderer::set_msaa; the device's choice, not the game's, so not in the file).
struct PipelineKey {
    gx::PipelineKey k;
    uint32_t samples = 1;
    bool operator<(const PipelineKey& o) const {
        const int c = std::memcmp(&k, &o.k, sizeof k);
        return c != 0 ? c < 0 : samples < o.samples;
    }
};

// A pixel shader's SPIR-V with early fragment tests declared: the depth test
// and write come before the shader, and its discard then only keeps the
// colour from being written. (One more execution mode beside the entry
// point's own, rather than a second copy of every module in shaders.inc.)
std::vector<uint32_t> with_early_tests(const uint32_t* code, size_t bytes) {
    std::vector<uint32_t> out(code, code + bytes / 4);
    for (size_t i = 5; i < out.size();) {
        const uint32_t op = out[i] & 0xFFFFu, words = out[i] >> 16;
        if (words == 0) break;
        if (op == 16) {  // OpExecutionMode: entry point, mode
            const uint32_t early[3] = {(3u << 16) | 16u, out[i + 1], 9u};  // EarlyFragmentTests
            out.insert(out.begin() + long(i), early, early + 3);
            return out;
        }
        i += words;
    }
    rt::fatal(nullptr, "render: a pixel shader with no execution mode to put early tests beside");
}

// gx.frag's inputs (the colours and texture coordinates: every Input variable with a Location and
// not Flat) interpolated at the centroid, for multisampled draws: a pixel whose centre is outside
// the triangle but some of whose samples are inside is shaded from inside it, not from values
// carried past the edge (which, where a mesh's texture coordinates or colours jump at an edge,
// left dots of the wrong colour along it). One Centroid decoration a variable, beside its
// Location, rather than a second copy of every module in shaders.inc.
std::vector<uint32_t> with_centroid(std::vector<uint32_t> spv) {
    std::set<uint32_t> inputs, located, skip;
    size_t first_decorate = 0;
    for (size_t i = 5; i < spv.size() && (spv[i] >> 16);) {
        const uint32_t op = spv[i] & 0xFFFFu, words = spv[i] >> 16;
        if (op == 59 && i + 3 < spv.size() && spv[i + 3] == 1) inputs.insert(spv[i + 2]);  // OpVariable, Input
        if (op == 71 && words >= 3) {                                                     // OpDecorate
            if (!first_decorate) first_decorate = i;
            if (spv[i + 2] == 30) located.insert(spv[i + 1]);                              // Location
            if (spv[i + 2] == 14 || spv[i + 2] == 11 || spv[i + 2] == 16) skip.insert(spv[i + 1]);  // Flat, BuiltIn, Centroid already
        }
        i += words;
    }
    if (!first_decorate) rt::fatal(nullptr, "render: a pixel shader with no decorations to put centroid inputs beside");
    std::vector<uint32_t> add;
    for (uint32_t id : inputs)
        if (located.contains(id) && !skip.contains(id)) add.insert(add.end(), {(3u << 16) | 71u, id, 16u});  // OpDecorate Centroid
    spv.insert(spv.begin() + long(first_decorate), add.begin(), add.end());
    return spv;
}

// gx.frag's second output (an output at location 1) moved to location 0, index 1: the
// blend's second source, with dual-source blending. (Its decoration is rewritten and an Index
// one added beside it, rather than a second copy of every module in shaders.inc.)
std::vector<uint32_t> with_second_output(std::vector<uint32_t> spv) {
    std::set<uint32_t> outputs;
    for (size_t i = 5; i < spv.size() && (spv[i] >> 16);) {
        if ((spv[i] & 0xFFFFu) == 59 && i + 3 < spv.size() && spv[i + 3] == 3) outputs.insert(spv[i + 2]);  // OpVariable, Output
        i += spv[i] >> 16;
    }
    for (size_t i = 5; i < spv.size() && (spv[i] >> 16);) {
        const uint32_t op = spv[i] & 0xFFFFu, words = spv[i] >> 16;
        if (op == 71 && words == 4 && spv[i + 2] == 30 && spv[i + 3] == 1 && outputs.contains(spv[i + 1])) {  // OpDecorate Location 1
            spv[i + 3] = 0;
            const uint32_t index[4] = {(4u << 16) | 71u, spv[i + 1], 32u, 1u};  // OpDecorate Index 1
            spv.insert(spv.begin() + long(i + 4), index, index + 4);
            return spv;
        }
        i += words;
    }
    rt::fatal(nullptr, "render: the pixel shader has no second output at location 1 to blend with");
}

VkShaderModule module(VkDevice dev, const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m;
    check(vkCreateShaderModule(dev, &ci, nullptr, &m), "vkCreateShaderModule");
    return m;
}

}  // namespace

struct Renderer::Impl {
    host::Gpu& gpu;
    unsigned scale;
    // The EFB's columns for each of the console's (`scale` lines for each line): more than
    // `scale` when the picture is shown wider than the game drew it for (request_widening), so
    // the stretch across the screen doesn't cost sharpness. A whole number, so pixel positions
    // stay exact. Lines' widths and points' sizes go by `scale`.
    unsigned xscale;
    float widening = 1.0f;
    unsigned asked_scale = 0;  // the last scale asked for (request_scale; 0: the first), for fitting's log
    // The EFB's columns at `to` times the console's lines (request_widening).
    unsigned columns(unsigned to) const { return std::max(to, unsigned(std::ceil(float(to) * widening - 0.01f))); }
    // The largest scale, `to` at most, whose EFB the device can make and draw into: a Raspberry Pi's
    // GPU takes 4096 pixels each way and many phones' 8192, past which 8x (4224 lines), or a wide
    // picture's columns (3x at 21:9 is 640 x 6 = 3840 across, 8x at 16:9 is 7680), made no image
    // (vkCreateImage: the game stopped with a Vulkan error when the setting was raised).
    unsigned fitting(unsigned to) {
        const VkPhysicalDeviceLimits& l = gpu.properties.limits;
        const uint32_t most_w = std::min(l.maxImageDimension2D, l.maxFramebufferWidth);
        const uint32_t most_h = std::min(l.maxImageDimension2D, l.maxFramebufferHeight);
        unsigned fit = to;
        while (fit > 1 && (uint64_t{kEfbWidth} * columns(fit) > most_w || uint64_t{kEfbHeight} * fit > most_h)) --fit;
        if (fit < to && asked_scale != to)
            rt::log("render: %ux is larger than this GPU's images (%u x %u at most): %ux", to, most_w, most_h, fit);
        asked_scale = to;
        return fit;
    }
    // MKDD_PROBE: the captured frame's texture copies, read back as they're made.
    struct CopyDump {
        Buffer buf;
        uint32_t w, h, format;
    };
    std::vector<CopyDump>* copy_dumps = nullptr;
    float anisotropy = 1.0f;  // for filtered textures (set_anisotropy)
    float lod_bias = 0.0f;    // added to mipmapped textures' own (set_lod_bias)
    bool true_color = false;  // set_true_color: the shaders' flag
    VkFormat depth_format = VK_FORMAT_D32_SFLOAT;
    // GX's constant destination alpha with a blend that reads the pixel's own alpha (BP 0x42
    // beside a blend by source alpha): with dual-source blending the shader gives the blend
    // the TEV's alpha as a second output and writes the constant. Without (a Pi 4), the draw
    // marks the pixels it writes in a stencil buffer beside the depth, and a second pass writes
    // the constant alpha into exactly those (constant_alpha_pass). `stencil`: that buffer is
    // there; the EFB's depth images then have views of both aspects to draw into.
    bool dual = false;  // dual-source blending used (MKDD_NO_DUAL_SOURCE=1: not, as on a GPU without it)
    bool stencil = false;
    bool depth_resolves_alone = false;  // the depth's samples can be resolved without the stencil's (begin_pass)
    VkImageView efb_depth_rt = VK_NULL_HANDLE, efb_depth_between_rt = VK_NULL_HANDLE;
    uint32_t stencil_ref = 0;    // the last draw's mark (0: the stencil not cleared yet this pass)
    bool stencil_valid = false;  // the stencil's dynamic state is set on the command buffer
    Image efb, efb_depth, white;
    Image efb_other;  // made at the first change of pixel format: convert() draws into it, and the two swap
    uint64_t other_used = 0;  // ... in this frame, last: given back kUnusedFrames later (a second EFB, for a movie or a menu)
    // Multisampling (set_msaa): `samples` a pixel (1: none). With more, the draws go into efb_ms and
    // efb_depth_ms (efb_depth_ms_rt: its view of both aspects, with a stencil), and an EFB pass
    // resolves into efb and efb_depth at its end what efb_resolve says (begin_efb: what reads the
    // EFB after it; nothing at a frame's end). The pictures between frames have twins of their own.
    static constexpr unsigned kResolveColor = 1, kResolveDepth = 2, kResolveAll = 3;
    uint32_t samples = 1, wanted_samples = 1, max_samples = 1;
    VkSampleCountFlags sample_counts = VK_SAMPLE_COUNT_1_BIT;  // the device's (create)
    Image efb_ms, efb_depth_ms, efb_ms_between, efb_depth_ms_between;
    VkImageView efb_depth_ms_rt = VK_NULL_HANDLE, efb_depth_ms_between_rt = VK_NULL_HANDLE;
    unsigned efb_resolve = 0;
    std::vector<uint8_t> resolve_need;  // render(): what each pass resolves (its own comment there)
    // The EFB's passes (begin_planned). `lazy`: this frame's are planned; if not (FSR 3's
    // scenes, MKDD_PROBE, MKDD_EFB_PASSES=whole) each takes in the whole EFB, begun as soon as the
    // last one ends. `owed`: what a copy clears, not done yet: the next pass begins with it, in the
    // next frame if this one has none left. settle() does it without waiting for one.
    bool lazy = false, in_pass = false, efb_done = false;
    std::optional<gx::Copy> owed;
    VkRect2D pass_area{};
    // With multisampling: where the resolved colour and depth are behind the samples (drawn since they were
    // last resolved). A planned pass that resolves takes these in with its own area.
    VkRect2D color_behind{}, depth_behind{};
    uint64_t passes_begun = 0;  // since the start (Renderer::efb_passes)
    uint64_t pass_count = 0, pass_read = 0, pass_written = 0, pass_frames = 0;  // since the last log line: passes, and bytes in and out of memory
    // The most samples at or below `n` the device has for the EFB's colour, depth and stencil.
    uint32_t supported_samples(unsigned n) const {
        uint32_t s = 1;
        for (uint32_t c = 2; c <= 8; c *= 2)
            if (c <= n && (sample_counts & c)) s = c;
        return s;
    }
    // Multisampled colour and depth for the EFB's size (none without multisampling), and their end.
    // False: no memory for them (nothing is left made).
    // `passing`: they hold nothing between passes (the pictures between frames), so a tiled GPU keeps
    // them in its tiles and never gives them memory.
    bool make_samples(Image& color, Image& depth, VkImageView& depth_rt, bool passing = false) {
        if (samples == 1) return true;
        color = Image::try_create(gpu, efb.width, efb.height, kColor,
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                      (passing ? VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT : VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT),
                                  1, VkSampleCountFlagBits(samples));
        if (color.image) depth = make_depth(efb.width, efb.height, depth_rt, samples, passing);
        if (color.image && depth.image) return true;
        color.destroy(gpu);
        return false;
    }
    // The EFB's images for `scale`, `xscale` and `samples` as they are now. False: the device has no
    // memory for them (nothing is left made).
    bool make_efb() {
        efb = Image::try_create(gpu, kEfbWidth * xscale, kEfbHeight * scale, kColor, kEfbUsage);
        efb_depth = {}, efb_depth_rt = VK_NULL_HANDLE;
        efb_ms = efb_depth_ms = {}, efb_depth_ms_rt = VK_NULL_HANDLE;
        if (efb.image) efb_depth = make_depth(efb.width, efb.height, efb_depth_rt);
        if (efb.image && efb_depth.image && make_samples(efb_ms, efb_depth_ms, efb_depth_ms_rt)) return true;
        if (efb_depth.image) destroy_depth(efb_depth, efb_depth_rt);
        if (efb.image) efb.destroy(gpu);
        return false;
    }
    // What the graphics memory had no room for, to be told on the screen (Renderer::take_notice).
    std::string notice;
    void destroy_samples(Image& color, Image& depth, VkImageView& depth_rt) {
        if (color.image) color.destroy(gpu), destroy_depth(depth, depth_rt);
        color = depth = {}, depth_rt = VK_NULL_HANDLE;
    }
    // Multisampled images just made, into GENERAL: the depth at the far plane, the colour `c`
    // (none: left for fill_samples). Nothing without them.
    void clear_samples(VkCommandBuffer cmd, Image& color, Image& depth, const VkClearColorValue* c) {
        if (!color.image) return;
        host::transition(cmd, color.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        host::transition(cmd, depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, depth_aspects());
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (c) vkCmdClearColorImage(cmd, color.image, VK_IMAGE_LAYOUT_GENERAL, c, 1, &all);
        const VkClearDepthStencilValue far{1.0f, 0};
        const VkImageSubresourceRange d{depth_aspects(), 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(cmd, depth.image, VK_IMAGE_LAYOUT_GENERAL, &far, 1, &d);
    }
    // The resolved EFB's picture drawn into every sample of efb_ms (made anew at a change of scale
    // or of samples), so the next frame goes on from it: the copy shader's RGBA8 in true colour,
    // a byte for a byte. (Outside the EFB's rendering; `s`: the slot whose descriptors it takes.)
    void fill_samples(VkCommandBuffer cmd, Slot& s) {
        if (!efb_ms.image) return;
        s.copies_bound = 0;  // this one-time pass follows an EFB recreation
        barrier(cmd);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = efb_ms.view;
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {efb.width, efb.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        bind_copy(cmd, s, VkDescriptorImageInfo{efb_sampler, efb.view, VK_IMAGE_LAYOUT_GENERAL}, samples);
        FullscreenPush p{};
        p.src[2] = p.src[3] = 1.0f;
        p.format = 6;     // RGBA8
        p.flags = 4 | 8;  // with alpha, all eight bits
        p.gamma = 1.0f;
        p.filter[1] = 64;
        p.line = 1.0f / float(kEfbHeight);
        p.clamp_bottom = 1.0f;
        vkCmdPushConstants(cmd, copy_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        const VkViewport vp{0, 0, float(efb.width), float(efb.height), 0, 1};
        const VkRect2D sc{{0, 0}, {efb.width, efb.height}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        barrier(cmd);
    }
    Slot slots[2];
    unsigned slot = 0;
    // Copies the CPU reads: the GPU's progress through them (a timeline semaphore, its
    // value the last ticket passed) and the last ticket handed out.
    VkSemaphore cpu_timeline = VK_NULL_HANDLE;
    uint64_t cpu_ticket = 0;
    // Pictures between frames (render_held, render_between): the two frames
    // held, how the newer one's draws were drawn (to draw them again), an EFB
    // of their own, command buffers and state buffers of their own, and three
    // pictures in turn (one may be on screen while the next is drawn).
    struct Replay {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet textures = VK_NULL_HANDLE;
        int32_t clear = -1;  // of replay_clears: the draw is one (clears)
    };
    std::vector<gx::Copy> replay_clears;
    std::unique_ptr<gx::Frame> held, held_prev;
    std::vector<Replay> replay;  // one for each of the held frame's draws
    bool keep_replay = false, can_blend = false;
    bool between_refused = false;  // (no memory for efb_between: said once)
    bool can_replay = false;    // the held frame can be drawn again (it starts from the clear the frame before ended with)
    uint64_t real_taken = 0;    // the last frame the real copy of was taken (recorder.hpp's real_copy)
    int why_not = -1;
    interp::Blender blender;

    // ---- FSR 3 (fsr3/; docs/graphics.md, "FSR 3")
    // A frame's 3D scene, from its first packet to its last draw of the scene (interp's
    // scene_state: a camera's own perspective, not a separate perspective pass such as the
    // countdown's), is drawn moved by AMD's sub-pixel jitter and, upscaling, at the render size
    // (the EFB's over the ratio) in the EFB's top left: its viewports, scissors, clears and copies
    // alike. At its end the motion vectors are drawn (each draw of the scene again, placed by this
    // frame's matrices and by last frame's, paired as for the pictures between frames), FSR 3
    // makes the whole EFB from it, and what follows (the effects that copy the EFB, the HUD) is
    // drawn as ever.
    float fsr3_ratio = 0.0f;  // set_fsr3: 0 off, 1 anti-aliasing alone, above 1 upscaling
    bool fsr3_frame_generation = false;
    float fsr3_sharpness = -1.0f;
    float field_hz = 59.94f;  // the game's ticks a second (set_field_rate)
    // Its pipelines being made (plan_scene), and what came of frame generation's.
    static constexpr const char* kNoFsr3 = "AMD FSR 3 can't be used here: the anti-aliasing chosen besides it is used. The log says why.";
    static constexpr const char* kNoFsr3Frames = "FSR 3's frame generation can't be used here: the game's own pictures are shown. The log says why.";
    void fsr3_lost() { fsr3_ready = 0, notice = kNoFsr3; }
    void fg_lost() { fg_ready = 0, notice = kNoFsr3Frames; }
    std::future<void> fsr3_warm;
    int fg_warm = -1;
    std::string fg_warm_why;
    void fsr3_join() {
        if (!fsr3_warm.valid()) return;
        fsr3_warm.get();
        if (fg_warm >= 0 && fg_ready < 0) {
            fg_ready = fg_warm;
            if (!fg_ready) fg_lost(), rt::log("render: FSR 3 frame generation is off: %s", fg_warm_why.c_str());
        }
    }
    int fsr3_ready = -1;  // made (1), not to be had on this device (0), not tried yet (-1)
    bool depth_blits = false;  // the depth's format can be scaled by a blit (upscaling needs it)
    qilin::gfx::fsr3::Inputs fsr3_inputs;  // the motion image and the upscaler's output
    struct Scene {
        bool on = false;       // the frame being drawn (or the last one) has one
        bool drawing = false;  // its packets are being recorded
        bool reset = true;     // the next one starts its history afresh
        bool paired = false;   // last frame's matrices were found
        size_t end = 0;        // its last packet
        uint32_t width = 0, height = 0;  // the render size
        float kx = 1.0f, ky = 1.0f;      // that over the EFB's
        float jitter_x = 0.0f, jitter_y = 0.0f;  // render pixels
        uint32_t index = 0;    // into the jitter's sequence
        float near_z = 1.0f, far_z = 100000.0f, fov_y = 1.0f;
        std::vector<uint8_t> draws;  // by packet: 1 a draw of the scene, 3 one that writes depth (its motion is drawn)
        uint64_t frames = 0, motion_draws = 0, resets = 0;  // MKDD_FSR3_LOG
    } scene;
    std::unique_ptr<gx::Frame> motion_prev;  // the last frame with a scene (keep_for_motion)
    interp::Blender motion_blender;
    Image scene_depth;  // the scene's depth at the render size: the upscaler's, frame generation's, the upscaled depth's source
    VkPipelineLayout motion_layout = VK_NULL_HANDLE;
    VkShaderModule motion_vs = VK_NULL_HANDLE, motion_fs = VK_NULL_HANDLE;
    VkPipeline motion_pipelines[3] = {};  // by vertex layout
    bool motion_off = false;
    // Frame generation: after a frame whose scene FSR 3 made, the frame halfway between the one
    // before and it, from the scene before the HUD (fg_hudless) and the EFB at the copy to the
    // frame buffer (fg_with_hud); that copy made from it too (made_picture), shown first.
    int fg_ready = -1;
    bool fg_due = false;
    uint64_t fg_frame = 0, fg_made = 0;
    Image fg_hudless, fg_with_hud, fg_out, made_picture;
    uint32_t made_for = 0;  // the frame buffer's address it goes before (0: none waiting)
    qilin::gfx::Fsr3UpscaleInput fg_last{};

    // FSR 3's plan for a frame (render(), its states resolved): whether it has a scene and where
    // it ends, its render size and jitter, the camera's lens, and last frame's matrices.
    void plan_scene(const gx::Frame& f, Slot& s) {
        const bool was = scene.on;
        scene.drawing = false;
        if (fsr3_ratio <= 0.0f || keep_replay || samples > 1 || f.captured) {
            scene.on = false, scene.reset = true;
            return;
        }
        if (fsr3_ready < 0) {
            std::string why;
            qilin::gfx::Fsr3UpscaleDevice dev;
            dev.gpu = gpu.physical, dev.device = gpu.device, dev.cache = pipeline_cache, dev.storage_without_format = gpu.storage_without_format;
            qilin::gfx::fsr3_upscale_init(dev);
            if (!qilin::gfx::fsr3_upscale_available(&why) && why.empty()) why = "no FSR 3 upscaler (its formats or features)";
            fsr3_ready = why.empty() && fsr3_inputs.init(gpu.physical, gpu.device, pipeline_cache, 2, &why) ? 1 : 0;
            if (!fsr3_ready) {
                fsr3_lost();
                rt::log("render: FSR 3 is off: this device has %s", why.c_str());
                fsr3_inputs.destroy();
            }
            VkFormatProperties fp{};
            vkGetPhysicalDeviceFormatProperties(gpu.physical, depth_format, &fp);
            const VkFormatFeatureFlags blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
            depth_blits = (fp.optimalTilingFeatures & blit) == blit && !stencil;
            // The pipelines (the upscaler's, and frame generation's when it's on) made on a thread of their
            // own from the first frame FSR 3 is on for, a menu's or a movie's: the first 3D scene waited for
            // them. Taken up (fsr3_join) before anything else of FSR 3's is called. (The pipeline cache is
            // safe to share with the threads compiling the game's pipelines.)
            if (fsr3_ready == 1) {
                const bool fg = fsr3_frame_generation && fg_ready < 0;
                try {
                    fsr3_warm = std::async(std::launch::async, [this, fg] {
                        qilin::gfx::fsr3_upscale_prepare();
                        if (fg) fg_warm = qilin::gfx::fsr3_fg_init(gpu.physical, gpu.device, pipeline_cache, 2, &fg_warm_why) ? 1 : 0;
                    });
                } catch (const std::system_error&) {}  // (no thread to give: made when the first scene needs them)
            }
        }
        if (f.draws.empty()) return;  // a frame of copies alone (the real copy of a foretold one): the history stays
        scene.on = false;
        scene.draws.assign(f.packets.size(), 0);
        size_t end = SIZE_MAX, last_state = 0;
        for (size_t i = 0; i < f.packets.size(); ++i) {
            if (f.packets[i].kind != gx::Packet::kDraw) continue;
            const gx::Draw& d = f.draws[f.packets[i].index];
            if (d.pipeline.topology != 0 || !d.depth_test || !interp::scene_state(f, d.state)) continue;
            scene.draws[i] = d.depth_write ? 3 : 1;
            end = i, last_state = d.state;
        }
        if (end == SIZE_MAX) {  // menus, movies: drawn as they are
            scene.reset = true;
            return;
        }
        if (fsr3_ready != 1) return;
        // Upscaling needs the depth scaled up after the scene (what follows reads and tests it).
        const float ratio = depth_blits ? std::clamp(fsr3_ratio, 1.0f, 3.0f) : 1.0f;
        const uint32_t w = std::max(uint32_t(float(efb.width) / ratio), 1u), h = std::max(uint32_t(float(efb.height) / ratio), 1u);
        if (!was || w != scene.width || h != scene.height) scene.reset = true;
        scene.width = w, scene.height = h;
        scene.kx = float(w) / float(efb.width), scene.ky = float(h) / float(efb.height);
        qilin::gfx::fsr3_upscale_jitter(int32_t(scene.index++), std::max(qilin::gfx::fsr3_upscale_phase_count(w, efb.width), 1), &scene.jitter_x,
                                        &scene.jitter_y);
        // The lens, from the scene's projection (GX's: a = -n / (f - n), b = -f n / (f - n)).
        float p[4][4];
        f.states.read(last_state, offsetof(gx::State, projection), sizeof p, p);
        const float a = p[2][2], b = p[2][3], fz = b / a, nz = b / (a - 1.0f), fov = 2.0f * std::atan(1.0f / p[1][1]);
        const bool lens = std::isfinite(fz) && std::isfinite(nz) && nz > 0.0f && fz > nz && std::isfinite(fov) && fov > 0.0f;
        scene.near_z = lens ? nz : 1.0f, scene.far_z = lens ? fz : 100000.0f, scene.fov_y = lens ? fov : 1.0f;
        // Last frame's matrices for this frame's draws: interp's pairing at phase 0 (the camera's
        // views and each model's own; what has no partner stays put in the world under last
        // frame's view). A cut or nothing paired: no motion, the history starts again.
        scene.paired = motion_prev && motion_blender.pair(*motion_prev, f) && motion_blender.counts().cuts == 0;
        if (!scene.paired) scene.reset = true;
        if (scene.paired) {
            blended.resize(f.states.size());
            motion_blender.states(f, 0.0f, blended.data());
            pack_blended(f.states, s.before, s.before_at);
        }
        scene.end = end;
        scene.on = scene.drawing = true;
        // MKDD_FSR3_LOG=1: what FSR 3 did, every 600 frames with a scene.
        static const bool log = [] { const char* e = std::getenv("MKDD_FSR3_LOG"); return e && *e && *e != '0'; }();
        if (log && ++scene.frames % 600 == 0)
            rt::log("render: FSR 3: %llu frames with a scene, %llu draws' motion drawn, %llu history restarts, %llu frames made; "
                    "render size %ux%u, jitter %.3f %.3f, near %.3g far %.3g fov %.3f",
                    static_cast<unsigned long long>(scene.frames), static_cast<unsigned long long>(scene.motion_draws),
                    static_cast<unsigned long long>(scene.resets), static_cast<unsigned long long>(fg_made), w, h, double(scene.jitter_x),
                    double(scene.jitter_y), double(scene.near_z), double(scene.far_z), double(scene.fov_y));
        else if (!log) ++scene.frames;
    }

    // A draw's viewport in the EFB: in FSR 3's scene, where the scene is drawn and moved by the jitter.
    bool scene_viewport(const gx::Draw& d, VkViewport& vp) const {
        if (!scene.drawing) return draw_viewport(d, float(xscale), float(scale), vp);
        if (!draw_viewport(d, float(xscale) * scene.kx, float(scale) * scene.ky, vp)) return false;
        vp.x += scene.jitter_x, vp.y += scene.jitter_y;
        return true;
    }

    bool make_motion() {
        const VkDescriptorSetLayout sets[] = {motion_states_layout, motion_states_layout};
        VkPushConstantRange pr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push) + 12};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 2;
        pli.pSetLayouts = sets;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pr;
        if (vkCreatePipelineLayout(gpu.device, &pli, nullptr, &motion_layout) != VK_SUCCESS) return false;
        size_t bytes = 0;
        const uint32_t* code = qilin::gfx::fsr3::object_motion_vertex_shader(&bytes);
        motion_vs = module(gpu.device, code, bytes);
        code = qilin::gfx::fsr3::object_motion_shader(&bytes);
        motion_fs = module(gpu.device, code, bytes);
        VkPipelineColorBlendAttachmentState b{};
        b.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
        for (uint8_t layout = 0; layout < 3; ++layout)
            motion_pipelines[layout] = make_pipeline(motion_vs, motion_fs, motion_layout, true, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, b, true, true, -1,
                                                     false, nullptr, layout, false, false, 1, VK_FORMAT_R16G16_SFLOAT, nullptr, false);
        for (const VkPipeline p : motion_pipelines)
            if (!p) return false;
        return true;
    }

    // The scene's motion: each of its draws that writes depth drawn again into the motion image
    // (which holds none elsewhere), tested less-or-equal against the depth it left (the same
    // position, rounded alike: fsr3_object_motion.vert), nothing written to the depth.
    void draw_motion(VkCommandBuffer cmd, Slot& s, const gx::Frame& f) {
        if (!motion_layout && !make_motion()) {
            rt::log("render: FSR 3: no motion vectors (their pipelines couldn't be made)");
            motion_off = true;
            return;
        }
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = fsr3_inputs.motion_view();
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingAttachmentInfo depth = color;
        depth.imageView = stencil ? efb_depth_rt : efb_depth.view;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_NONE;  // (only tested)
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {scene.width, scene.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        ri.pDepthAttachment = &depth;
        if (stencil) ri.pStencilAttachment = &depth;
        vkCmdBeginRendering(cmd, &ri);
        const VkDescriptorSet sets[2] = {motion_descriptors(s, s.states.buffer), motion_descriptors(s, s.before.buffer)};
        uint32_t state_bound = UINT32_MAX;
        vkCmdBindIndexBuffer(cmd, s.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdSetDepthTestEnable(cmd, VK_TRUE);
        vkCmdSetDepthWriteEnable(cmd, VK_FALSE);
        vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_LESS_OR_EQUAL);
        set_stencil(cmd, Stencil::kOff, 0);
        int bound = -1;
        VkViewport last_viewport{};  // (what each draw sets, set only where it changes)
        VkRect2D last_scissor{};
        int last_cull = -1, last_topology = -1;
        std::optional<uint32_t> last_has;
        const auto topology = [&](VkPrimitiveTopology t) {
            if (std::exchange(last_topology, int(t)) != int(t)) vkCmdSetPrimitiveTopology(cmd, t);
        };
        for (size_t pi = 0; pi <= scene.end; ++pi) {
            if (scene.draws[pi] != 3) continue;
            const gx::Draw& d = f.draws[f.packets[pi].index];
            VkViewport vp;
            if (!scene_viewport(d, vp) || d.scissor[2] <= 0 || d.scissor[3] <= 0) continue;
            const VkRect2D r = efb_rect(d.scissor);
            if (r.extent.width == 0 || r.extent.height == 0) continue;
            const uint8_t layout = std::min<uint8_t>(d.pipeline.small_vertices, 2);
            if (int(layout) != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, motion_pipelines[layout]);
                bind_vertices(cmd, s, layout);
                bound = layout;
            }
            const bool same_viewport = last_has && std::memcmp(&vp, &last_viewport, sizeof vp) == 0;
            if (!same_viewport) vkCmdSetViewport(cmd, 0, 1, &vp);
            if (!last_has || std::memcmp(&r, &last_scissor, sizeof r) != 0) vkCmdSetScissor(cmd, 0, 1, &r), last_scissor = r;
            if (int(d.cull) != last_cull) vkCmdSetCullMode(cmd, VkCullModeFlags(d.cull)), last_cull = d.cull;
            if (d.state != state_bound) {
                std::array<uint32_t, 2 * kMotionParts> at;
                std::copy_n(s.parts_at[d.state].at.begin(), kMotionParts, at.begin());
                std::copy_n(s.before_at[d.state].at.begin(), kMotionParts, at.begin() + kMotionParts);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, motion_layout, 0, 2, sets, uint32_t(at.size()), at.data());
                state_bound = d.state;
            }
            struct {
                Push p;
                uint32_t unused;
                float half[2];
            } push{{d.has, 0, float(scale) * scene.ky, 1.0f, float(xscale) * scene.kx}, 0, {vp.width * 0.5f, vp.height * 0.5f}};
            if (!same_viewport || *last_has != d.has)
                vkCmdPushConstants(cmd, motion_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
            last_viewport = vp, last_has = d.has;
            if (d.direct) {
                topology(d.direct == 2 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
                vkCmdDraw(cmd, d.index_count, 1, d.first_index, 0);
            } else {
                topology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
                vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
            }
            ++scene.motion_draws;
        }
        vkCmdEndRendering(cmd);
        barrier(cmd);
    }

    // The end of FSR 3's scene (inside the EFB's rendering, which goes on after): its depth kept,
    // the motion vectors, the upscaler into the whole EFB, and upscaling, the depth scaled up.
    void finish_scene(VkCommandBuffer cmd, Slot& s, const gx::Frame& f) {
        fsr3_join();
        const uint32_t w = scene.width, h = scene.height;
        end_efb(cmd);
        barrier(cmd);
        if (fsr3_inputs.needs_images(w, h, efb.width, efb.height) || scene_depth.width != w || scene_depth.height != h) {
            vkDeviceWaitIdle(gpu.device);  // (the old images may be in use by a frame on its way)
            if (scene_depth.image) scene_depth.destroy(gpu);
            scene_depth = Image::try_create(gpu, w, h, depth_format,
                                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
            if (scene_depth.image) host::transition(cmd, scene_depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, depth_aspects());
            if (!scene_depth.image || !fsr3_inputs.make_images(cmd, w, h, efb.width, efb.height)) {
                rt::log("render: FSR 3 is off: its images couldn't be made");
                fsr3_lost();
                scene.drawing = false;
                begin_efb(cmd);
                return;
            }
            scene.reset = true;
        }
        VkImageCopy dc{};
        dc.srcSubresource = dc.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        dc.extent = {w, h, 1};
        vkCmdCopyImage(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, scene_depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &dc);
        fsr3_inputs.motion(cmd, slot, scene_depth.view, VK_IMAGE_LAYOUT_GENERAL, nullptr, scene.jitter_x, scene.jitter_y);  // (none: zeros)
        barrier(cmd);
        if (scene.paired && !motion_off) draw_motion(cmd, s, f);
        scene.drawing = false;
        qilin::gfx::Fsr3UpscaleInput in{};
        in.color = efb.view, in.depth = scene_depth.view, in.motion = fsr3_inputs.motion_view(), in.output = fsr3_inputs.output_view();
        in.render_w = w, in.render_h = h, in.out_w = efb.width, in.out_h = efb.height;
        in.jitter_x = scene.jitter_x, in.jitter_y = scene.jitter_y;
        in.dt_ms = 1000.0f / field_hz;  // (the game's tick: it steps by retraces, not by the clock)
        in.near_z = scene.near_z, in.far_z = scene.far_z, in.fov_y = scene.fov_y;
        in.reset = scene.reset;
        in.hdr = false;
        in.sharpness = fsr3_sharpness;
        scene.resets += scene.reset;
        if (!qilin::gfx::fsr3_upscale_record(cmd, in)) {
            rt::log("render: FSR 3 is off: the upscaler failed");  // (from the next frame: this one's scene stays as drawn)
            fsr3_lost();
            begin_efb(cmd);
            return;
        }
        scene.reset = false;
        barrier(cmd);
        VkImageBlit whole{};
        whole.srcSubresource = whole.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        whole.srcOffsets[1] = whole.dstOffsets[1] = {int32_t(efb.width), int32_t(efb.height), 1};
        vkCmdBlitImage(cmd, fsr3_inputs.output_image(), VK_IMAGE_LAYOUT_GENERAL, efb.image, VK_IMAGE_LAYOUT_GENERAL, 1, &whole, VK_FILTER_NEAREST);
        if (w != efb.width || h != efb.height) {  // the depth, for what follows (nearest: depths aren't blended)
            VkImageBlit db{};
            db.srcSubresource = db.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
            db.srcOffsets[1] = {int32_t(w), int32_t(h), 1};
            db.dstOffsets[1] = {int32_t(efb.width), int32_t(efb.height), 1};
            vkCmdBlitImage(cmd, scene_depth.image, VK_IMAGE_LAYOUT_GENERAL, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &db, VK_FILTER_NEAREST);
        }
        if (fsr3_frame_generation && fg_ready != 0) {  // frame generation's scene before the HUD: the output as it is
            if (fg_hudless.width != efb.width || fg_hudless.height != efb.height) {
                vkDeviceWaitIdle(gpu.device);
                for (Image* im : {&fg_hudless, &fg_with_hud, &fg_out})
                    if (im->image) im->destroy(gpu);
                const VkImageUsageFlags use =
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                for (Image* im : {&fg_hudless, &fg_with_hud, &fg_out}) {
                    *im = Image::try_create(gpu, efb.width, efb.height, kColor, use);
                    if (im->image) host::transition(cmd, im->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
                    else fg_ready = 0;
                }
            }
            if (fg_ready == 0) {  // no memory for them (those made stay until the end: the commands name them)
                rt::log("render: FSR 3 frame generation is off: no graphics memory for its images");
                fg_lost();
                barrier(cmd);
                begin_efb(cmd);
                return;
            }
            VkImageCopy c{};
            c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            c.extent = {efb.width, efb.height, 1};
            vkCmdCopyImage(cmd, fsr3_inputs.output_image(), VK_IMAGE_LAYOUT_GENERAL, fg_hudless.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
            fg_due = true;
            fg_last = in;
        }
        barrier(cmd);
        begin_efb(cmd);
    }

    // FSR 3's frame generation, at the frame's copy to the frame buffer (inside the EFB's
    // rendering, which goes on after): the frame halfway between the last one and this one, made
    // from this one's EFB as it is now (the HUD drawn) and the scene before it, and that copy
    // made from it into made_picture, which main.cpp shows before this frame's.
    void make_frame_between(VkCommandBuffer cmd, Slot& s, const gx::Copy& c) {
        fg_due = false;
        fsr3_join();
        if (fg_ready < 0) {
            std::string why;
            fg_ready = qilin::gfx::fsr3_fg_init(gpu.physical, gpu.device, pipeline_cache, 2, &why) ? 1 : 0;
            if (!fg_ready) fg_lost(), rt::log("render: FSR 3 frame generation is off: %s", why.c_str());
        }
        if (fg_ready != 1 || !fg_hudless.image) return;
        end_efb(cmd);
        barrier(cmd);
        VkImageCopy ic{};
        ic.srcSubresource = ic.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        ic.extent = {efb.width, efb.height, 1};
        vkCmdCopyImage(cmd, efb.image, VK_IMAGE_LAYOUT_GENERAL, fg_with_hud.image, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
        barrier(cmd);
        qilin::gfx::Fsr3FgInput in{};
        in.hudless = fg_hudless.image, in.with_hud = fg_with_hud.image, in.out = fg_out.image;
        in.hudless_v = fg_hudless.view, in.with_hud_v = fg_with_hud.view, in.out_v = fg_out.view;
        in.fmt = kColor;
        in.w = efb.width, in.h = efb.height;
        in.depth = scene_depth.view, in.motion = fsr3_inputs.motion_view();
        in.render_w = fg_last.render_w, in.render_h = fg_last.render_h;
        in.jitter_x = fg_last.jitter_x, in.jitter_y = fg_last.jitter_y;
        in.near_z = fg_last.near_z, in.far_z = fg_last.far_z, in.fov_y = fg_last.fov_y, in.dt_ms = fg_last.dt_ms;
        in.reset = fg_last.reset;
        in.frame_id = ++fg_frame;
        in.slot = slot;
        if (qilin::gfx::fsr3_fg_needs_images(in)) vkDeviceWaitIdle(gpu.device);
        const bool made = qilin::gfx::fsr3_fg_record(cmd, in);
        if (!made) {
            rt::log("render: FSR 3 frame generation is off: it failed");
            fg_lost();
        }
        barrier(cmd);
        begin_efb(cmd);
        // Not after a reset (a cut, a new scene): nothing to go from.
        if (made && !in.reset) {
            copy(cmd, s, c, &made_picture, fg_out.view);
            made_for = c.dest & 0x1FFFFFFFu;
            ++fg_made;
        }
    }

    // The frame just drawn, for the next one's pairing (FSR 3's motion): kept while FSR 3 draws
    // scenes; the rest goes back to the recorder.
    void keep_for_motion(std::unique_ptr<gx::Frame> f) {
        if (f && f->draws.empty()) {  // (copies alone: the last scene's frame stays)
            gx::recycle_frame(std::move(f));
            return;
        }
        if (motion_prev) gx::recycle_frame(std::move(motion_prev));
        if (f && scene.on) motion_prev = std::move(f);
        else if (f) gx::recycle_frame(std::move(f));
    }
    gx::Copy between_clear{};    // the clearing copy the frame before ended with
    Slot between[2];
    unsigned between_slot = 0, between_next = 0;
    // The held frame's draws as its pictures between have them: recorded once, for the first, and run again
    // by each picture after it, which only brings its own matrices, lights and projections: they are written
    // to its slot's `states` and copied on the GPU to the one buffer the draws read. (Two: the last held
    // frame's may still be running.)
    Slot drawings[2];
    unsigned kept_drawing = 0;
    bool drawing_recorded = false;       // drawings[kept_drawing].cmd is the held frame's
    uint64_t held_number = 0, drawing_of = 0;  // the frames held so far; the one drawings[kept_drawing]'s states are laid out for
    uint64_t between_holds[2] = {};      // the held frame whose whole states each slot's `states` has (0: none)
    bool drawing_used[2][2] = {};        // [drawing][slot]: a picture of that slot runs it, and may not be done
    uint32_t drawing_bytes = 0;          // the states'
    bool drawing_true_color = false;
    Image efb_between, efb_depth_between, between_xfb[3];
    bool between_timed[2] = {};
    uint64_t between_gpu_ns = 0, between_gpu_timed = 0;
    uint64_t between_draw_ns = 0, between_drawn = 0;  // this thread's time for them, its waits for the GPU not counted
    uint64_t cost_frames = 0, cost_pictures = 0, cost_cpu_ns = 0, cost_gpu_ns = 0, cost_gpu_timed = 0;  // MKDD_INTERP_LOG
    // GPU time per frame: two timestamps a slot, where the queue has them.
    VkQueryPool timestamps = VK_NULL_HANDLE;
    double ns_per_tick = 0;
    uint64_t tick_mask = 0;
    bool timed[2] = {};
    uint64_t last_end = 0;  // the timestamp the last frame timed ended at
    bool last_end_known = false;
    uint64_t frames = 0;

    VkShaderModule gx_vert{}, fs_vert{}, clear_frag{}, copy_frag{};  // (none: destroy may come before create is through)
    // gx.frag's modules (tev_module): the ubershader, the same writing depth, the alpha test for each
    // sample (COVERAGE), then those specialised to 1-16 TEV stages and COVERAGE's to 1-4 (more: the
    // ubershader's, specialised by its constants).
    static constexpr unsigned kCoverStages = 4;
    enum TevShader : unsigned { kTev, kTevDepth, kTevCover, kTevStages, kTevCoverStages = kTevStages + 16, kTevShaders = kTevCoverStages + kCoverStages };
    std::mutex tev_lock;
    VkShaderModule tev_modules[kTevShaders][2][2][2]{};  // [early depth test][centroid inputs][second output], as pipelines ask for them
    VkDescriptorSetLayout states_layout{}, motion_states_layout{}, textures_layout{}, copy_set_layout{};
    VkPipelineLayout gx_layout{}, clear_layout{}, copy_layout{};
    std::map<PipelineKey, VkPipeline> pipelines;  // the ubershader's (main thread)
    // Pipelines specialised to a draw's shape (gx.hpp, gx.frag): compiled by
    // worker threads into a pipeline cache kept on disk, the ubershader's
    // pipeline drawing until each is ready, so a new shape never stalls a
    // frame. MKDD_UBERSHADER=1 keeps to the ubershader.
    //
    // The ubershader's own pipelines (one per blend, write mask, logic op,
    // topology and vertex layout) can't wait: a draw needs one. So every
    // pipeline the game has used is remembered in pipelines.keys beside the
    // cache (and those seen while making this build are built in,
    // pipeline_seed.inc): the ubershader's are built before the first frame,
    // the specialised ones by the workers as the game starts; from the
    // driver's cache after the first run, a few milliseconds each. A draw
    // only compiles on the drawing thread when its pipeline is new to every
    // run so far, and the log says how long it took.
    enum class Specialize { kOff, kAsync, kSync } specialize = Specialize::kAsync;
    bool specialize_on = true;  // set_specialization
    struct SpecKey {
        gx::PipelineKey k;
        uint32_t shape;
        uint32_t samples;  // (PipelineKey's)
        uint8_t output = 0;  // gx.frag's OUTPUT (known_output), 0: the pipeline for any; never in pipelines.keys
        bool operator<(const SpecKey& o) const {
            // (The shape first: with the blend set per draw nearly all of them have the same key otherwise.)
            if (shape != o.shape) return shape < o.shape;
            const int c = std::memcmp(&k, &o.k, sizeof k);
            return c != 0 ? c < 0 : samples != o.samples ? samples < o.samples : output < o.output;
        }
    };
    std::map<SpecKey, VkPipeline> specialized;  // ready (main thread)
    std::set<SpecKey> requested;                 // asked of the worker (main thread)
    std::mutex spec_lock;
    std::condition_variable spec_wake;
    struct Job {
        bool uber;  // the ubershader's pipeline for key.k, or key specialised
        SpecKey key;
    };
    std::deque<Job> spec_queue;                                     // to compile
    // Those for a draw's output too (output_pipeline): one at a time, when a worker has nothing else to do.
    std::deque<Job> spec_later;
    unsigned spec_working = 0;                                      // jobs being compiled now (under spec_lock, as both)
    GpuBusy gpu_busy;                                               // (main thread) whether they are worth making
    uint64_t frames_gpu_ns = 0;                                     // the GPU's time for the game's frames so far
    // Shapes a draw is waiting for (drawn by the ubershader meanwhile): the
    // workers take these before the rest of the queue, so what's on screen now
    // (a new effect, the first time) is specialised first, not after the
    // remembered ones queued at start. A job taken from either is done once.
    std::deque<SpecKey> spec_urgent;
    std::set<SpecKey> spec_started;                                 // taken by a worker (under spec_lock)
    std::set<SpecKey> promoted;                                     // already sent to spec_urgent (main thread)
    std::vector<std::pair<SpecKey, VkPipeline>> spec_done;          // compiled, not yet taken
    std::vector<std::pair<PipelineKey, VkPipeline>> uber_done;      // the same, the ubershader's
    // The start's own (start_warmup): the ubershader's pipelines the remembered draws have, and two clears. Those the
    // first pictures need are waited for; the others are finished beside the game, and a draw that comes to one of
    // them first waits for that one (await_first).
    std::vector<Job> first_jobs;                                    // (not changed while the makers run)
    std::vector<unsigned> first_clears;
    std::atomic<size_t> next_first{0};
    std::vector<std::thread> first_makers;
    std::set<PipelineKey> first_making;                             // under spec_lock: not there yet
    std::set<unsigned> first_clears_making;                         // the same, the clears' (clear_pipelines' keys)
    std::vector<std::pair<unsigned, VkPipeline>> clears_done;       // under spec_lock
    std::condition_variable first_made;
    bool making_first = false;                                      // main thread: some may still be missing
    decltype(spec_done) spec_taken;
    decltype(uber_done) uber_taken;
    std::atomic<bool> pipeline_results{false};
    std::set<PipelineKey> uber_promoted;                            // ahead of the queue, as a draw wanted it (main thread)
    std::set<PipelineKey> uber_requested;                           // queued or built (main thread)
    bool spec_quit = false;
    std::vector<std::thread> spec_workers;
    // pipelines.keys: what the game used, appended to as new ones appear.
    std::filesystem::path keys_path;
    // Records not yet handed to the saver (under spec_lock: the main thread adds them; the program
    // ending, on whichever thread, writes them with Renderer::save_now). keys_waiting: some are.
    std::vector<uint8_t> keys_new;
    std::atomic<bool> keys_waiting{false};
    std::mutex save_io;  // one writer of the files at a time (the saver, or the program ending)
    // Writing the cache and the keys: a thread of its own, at most every 20 s and then ever less (save_every)
    // (and at the end), never the drawing thread.
    std::thread saver;
    std::condition_variable save_wake;
    bool save_wanted = false, save_quit = false;
    bool save_cache_too = false;  // (under spec_lock) the cache as well as the keys
    std::atomic<bool> save_retry{false};
    host::SaveFailures save_failures;    // under spec_lock
    std::atomic<bool> saves_off{false};  // (save_failures gave up: nothing is written again)
    std::vector<uint8_t> keys_to_write;  // under spec_lock
    std::chrono::steady_clock::time_point last_save = std::chrono::steady_clock::now(), last_keys = last_save;
    // A race is on (Renderer::set_racing). The driver hands the whole cache over as one piece, tens of megabytes
    // (20 MB, fetched, hashed and written, are 0.7 s of a background thread's): that waits for the race's end
    // (kLongestRace at most). The keys, a few kilobytes, don't.
    bool racing = false;
    static constexpr std::chrono::minutes kLongestRace{10};
    static constexpr size_t kFewPipelines = size_t{256} << 10;  // some thirty (save_now)
    size_t cache_file_bytes = 0;  // of pipelines.bin's cache, as read or last written (the saver's, after the start)
    // Each save writes the whole cache (tens of MB) and waits for the disk: ever more seldom as the game goes on
    // finding a few more pipelines. (At the end it is always saved.)
    std::chrono::seconds save_every{20};
    uint64_t stalls = 0;      // pipelines compiled on the drawing thread
    double stall_ms = 0;
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
    std::filesystem::path cache_path;
    size_t cache_saved_at = 0;  // pipelines (both kinds) when the cache was last written
    uint64_t draws_specialized = 0, draws_total = 0;
    VkDeviceSize zeros_at = 0;  // this frame's zeros in Slot::vertices, for the attributes the compact layouts lack
    double spec_ms = 0;      // time the worker spent compiling (under spec_lock)
    uint64_t spec_count = 0;
    double taken_spec_ms = 0;
    uint64_t taken_spec_count = 0;
    std::map<unsigned, VkPipeline> clear_pipelines;  // colour mask | samples << 8
    std::map<uint32_t, VkPipeline> copy_pipelines;   // by the samples a pixel they draw into
    std::map<SamplerKey, VkSampler> samplers;
    struct SamplerChoice { gx::Sampler raw{}; VkSampler handle = VK_NULL_HANDLE; };
    std::array<SamplerChoice, 32> sampler_choices;
    // The draws' texture sets, kept from frame to frame (most draws have the textures they had in the last)
    // until an image or sampler they may name is destroyed, or there are kTextureSets. Then all go: their
    // pool is reset once the frames that may use it are done.
    static constexpr uint32_t kTextureSets = 2048;
    std::unordered_map<TextureSetKey, VkDescriptorSet, TextureSetHash> texture_sets;
    bool texture_sets_stale = false;
    VkDescriptorPool texture_pool = VK_NULL_HANDLE;
    std::vector<std::pair<VkDescriptorPool, uint64_t>> texture_pools_old;  // ... and the frame (`frames`) each was last used in
    void retire_texture_sets() {
        texture_sets_stale = false;
        texture_sets.clear();
        if (texture_pool) texture_pools_old.push_back({texture_pool, frames});
        texture_pool = VK_NULL_HANDLE;
        // (The frame before last is done when a frame begins, and so are the pictures made between.)
        if (!texture_pools_old.empty() && texture_pools_old.front().second + 2 <= frames) {
            texture_pool = texture_pools_old.front().first;
            texture_pools_old.erase(texture_pools_old.begin());
            check(vkResetDescriptorPool(gpu.device, texture_pool, 0), "vkResetDescriptorPool");
        } else {
            texture_pool = descriptor_pool(kTextureSets, 8 * kTextureSets, 0);
        }
    }
    VkDescriptorSet texture_set(const TextureSetKey& key) {
        if (texture_sets_stale || !texture_pool || texture_sets.size() >= kTextureSets) retire_texture_sets();
        VkDescriptorSet& set = texture_sets[key];
        if (set) return set;
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = texture_pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &textures_layout;
        check(vkAllocateDescriptorSets(gpu.device, &ai, &set), "vkAllocateDescriptorSets");
        VkDescriptorImageInfo infos[8];
        for (size_t m = 0; m < key.bindings.size(); ++m)
            infos[m] = {key.bindings[m].sampler, key.bindings[m].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.descriptorCount = 8;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = infos;
        vkUpdateDescriptorSets(gpu.device, 1, &w, 0, nullptr);
        return set;
    }
    VkSampler efb_sampler = VK_NULL_HANDLE, efb_depth_sampler = VK_NULL_HANDLE;  // linear for colour, nearest for depth

    // A table's entries kept when they are taken out and used for the next put in: each frame's copies come and
    // go, and each came with an allocation and a free on the drawing thread.
    template <class Map>
    struct KeptNodes {
        std::vector<typename Map::node_type> spare;
        void put(Map& map, int32_t id, const typename Map::mapped_type& value) {  // (there or not)
            if (const auto it = map.find(id); it != map.end()) {
                it->second = value;
            } else if (spare.empty()) {
                map.emplace(id, value);
            } else {
                typename Map::node_type node = std::move(spare.back());
                spare.pop_back();
                node.key() = id, node.mapped() = value;
                map.insert(std::move(node));
            }
        }
        void take(Map& map, typename Map::iterator it) {
            if (spare.size() < 256) spare.push_back(map.extract(it));
            else map.erase(it);
        }
    };
    KeptNodes<std::unordered_map<int32_t, Spare>> texture_nodes;
    std::unordered_map<int32_t, Spare> textures;  // by id, with the usage they were made for
    // Buffers and images made ahead of the frame that needs them, and those done with given back, off this thread.
    MemoryKeeper keeper{gpu};
    // A frame with more than kSmallStaging of textures (a course's first) puts them in this one, made as the
    // program starts and kept for whichever slot needs it next.
    static constexpr VkDeviceSize kLargeStaging = VkDeviceSize{8} << 20;
    Buffer large_spare;
    uint64_t large_used = 0;  // the frame it last was
    std::vector<MemoryKeeper::Picture> copies_missing;  // this frame's copies that no spare image fitted
    static constexpr VkDeviceSize kMostCopiesAhead = VkDeviceSize{64} << 20;
    bool copies_due = false;                            // some are being made ahead,
    uint64_t copies_asked = 0;                          // since this frame
    // Each has memory of its own, slow to get: those a course has done with are kept for the next one, five
    // minutes and kMostCopiesAhead at most, and the first course's are made while the title is shown.
    static constexpr uint64_t kCopyFrames = 5 * 60 * 60;
    uint64_t stock_at = 60;  // the frame to do that in
    void stock_copies() {
        stock_at = UINT64_MAX;
        // A one-player race copies 304x224 of the console's pixels three times a frame, and three frames' are in use.
        const uint32_t w = 304 * xscale, h = 224 * scale;
        constexpr size_t n = 9;
        if (VkDeviceSize{w} * h * 4 * n > kMostCopiesAhead) return;
        const auto same = [w, h](const Image& im) { return im.width == w && im.height == h; };
        if (std::any_of(spares.begin(), spares.end(), [&](const Spare& sp) { return sp.usage == kCopied && same(sp.image); }) ||
            std::any_of(textures.begin(), textures.end(), [&](const auto& t) { return t.second.usage == kCopied && same(t.second.image); }))
            return;
        if (keeper.prepare(std::vector<MemoryKeeper::Picture>(n, {w, h, kColor, kCopied}))) copies_due = true, copies_asked = frames;
        else stock_at = frames + 60, copies_due = true, copies_asked = frames;  // (busy with others, or they wait to be taken)
    }
    uint64_t grown_at = 0;  // the frame a buffer was last outgrown: the keeper may have one for the other slot
    std::vector<Spare> spares;
    uint64_t next_spare_expiry = UINT64_MAX;
    std::vector<VkImageMemoryBarrier2> upload_barriers;
    std::map<uint32_t, Image> xfbs;  // by guest address
    // The picture the display shows (Renderer::set_shown): never handed out again or destroyed
    // as a spare, since the display draws it again under the menu and for a capture.
    VkImage shown = VK_NULL_HANDLE;
    // Frame buffers the CPU writes (JUTDirectPrint, JUTException's crash screen: pixels straight
    // into guest memory, the GPU stopped). Our copies to a frame buffer don't write guest memory,
    // so the memory a copy went to keeps what it held then unless the CPU writes it: its hash is
    // taken at the first copy (and again at the first after a look), and looked at again only
    // when copies to it have stopped for a while (cpu_wrote_xfb). Normal drawing costs nothing.
    struct XfbWatch {
        uint64_t hash = 0, copied_ns = 0;
        uint32_t bytes = 0;
        bool baseline = false, looked = false;
    };
    std::map<uint32_t, XfbWatch> xfb_watch;
    static uint64_t hash_memory(uint32_t address, uint32_t bytes) {  // (four lanes, as texture.cpp's)
        const uint8_t* p = rt::guest_ptr(0x80000000u | address);
        uint64_t h[4] = {0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull, 0x27D4EB2F165667C5ull};
        size_t i = 0;
        for (; i + 32 <= bytes; i += 32)
            for (int k = 0; k < 4; ++k) {
                uint64_t v;
                std::memcpy(&v, p + i + 8 * k, 8);
                h[k] = (h[k] ^ v) * 0x100000001B3ull;
            }
        for (; i < bytes; ++i) h[0] = (h[0] ^ p[i]) * 0x100000001B3ull;
        return h[0] ^ (h[1] << 1) ^ (h[2] << 2) ^ (h[3] << 3);
    }
    void watch_xfb(const gx::Copy& c) {
        const uint32_t address = c.dest & 0x01FFFFFFu;
        XfbWatch& w = xfb_watch[address];
        w.copied_ns = gx::now_ns();
        w.bytes = std::min(c.dest_width * c.dest_height * 2, gx::kMem1Size - std::min(address, gx::kMem1Size));
        if (!w.baseline || w.looked) w.hash = hash_memory(address, w.bytes), w.baseline = true, w.looked = false;
    }
    bool cpu_wrote_xfb(uint32_t address) {
        const auto it = xfb_watch.find(address & 0x01FFFFFFu);
        if (it == xfb_watch.end()) return false;
        XfbWatch& w = it->second;
        if (gx::now_ns() - w.copied_ns < 100'000'000ull) return false;  // copies still coming: the GPU's picture
        w.looked = true;
        return hash_memory(address & 0x01FFFFFFu, w.bytes) != w.hash;
    }

    // No graphics memory left: the spares given back (none is in use).
    void give_back_spares(const char* why = "the graphics memory is full") {
        rt::log("render: %s: %zu spare images given back", why, spares.size());
        keeper.finish();
        texture_sets_stale = true;
        std::erase_if(spares, [this](Spare& sp) {
            if (sp.image.image == shown) return false;
            sp.image.destroy(gpu);
            return true;
        });
    }

    // Images of a feature that hasn't been used for ten seconds (FSR 3 or the pictures between frames, switched
    // off in the menu) go: at 3x the pictures between hold some 60 MB, FSR 3 more. Waits for the GPU, once.
    static constexpr uint64_t kUnusedFrames = 600;
    uint64_t between_used = 0, fsr3_used = 0;  // the frame each last was
    void give_back_unused(uint64_t after = kUnusedFrames) {
        if (fsr3_ratio > 0.0f) fsr3_used = frames;
        if (keep_replay || held) between_used = frames;
        const bool fsr3 = scene_depth.image && frames - fsr3_used > after;
        const bool pictures = efb_between.image && frames - between_used > after;
        if (!fsr3 && !pictures) return;
        vkDeviceWaitIdle(gpu.device);
        const auto drop = [&](Image& im) {
            if (im.image && im.image != shown) im.destroy(gpu);
        };
        if (fsr3) {
            fsr3_join();
            qilin::gfx::fsr3_upscale_release();
            qilin::gfx::fsr3_fg_release();
            fsr3_inputs.release_images();
            for (Image* im : {&scene_depth, &fg_hudless, &fg_with_hud, &fg_out, &made_picture}) drop(*im);
            made_for = 0;
            scene.reset = true;
        }
        if (pictures) {
            efb_between.destroy(gpu), destroy_depth(efb_depth_between, efb_depth_between_rt);
            destroy_samples(efb_ms_between, efb_depth_ms_between, efb_depth_ms_between_rt);
            for (Image& x : between_xfb) drop(x);
        }
        rt::log("render: the graphics memory of %s given back", fsr3 && pictures ? "FSR 3 and the pictures between frames" : fsr3 ? "FSR 3" : "the pictures between frames");
    }

    // What a texture's pixels need: all four channels; one, which all four are (I4, I8); or grey and alpha (IA4,
    // IA8). A quarter or half the memory to keep and to read for the same samples: 26% of the bytes of a
    // one-player race's textures are grey, 11% of a four-player one's.
    enum class Texels : uint8_t { kColour, kGrey, kGreyAlpha };
    static constexpr VkFormat kTexelFormats[3] = {kColor, VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM};
    static constexpr size_t kTexelBytes[3] = {4, 1, 2};

    // Copies of one size beyond the thirty-second within eight frames are made many at once, in one allocation, the others
    // kept as spares: a frame of 5,000 copies held as many allocations, more than many drivers give (Image::create_together).
    std::unordered_map<uint64_t, uint32_t> crowd;  // by size: how many were made
    uint64_t crowd_since = 0;
    Image crowded(uint32_t w, uint32_t h) {
        if (frames - crowd_since > 8) crowd.clear(), crowd_since = frames;
        const uint64_t bytes = uint64_t(w) * h * 4;
        if (++crowd[uint64_t(w) << 32 | h] <= 32) return {};
        const uint32_t count = uint32_t(std::min<uint64_t>(32, (uint64_t(32) << 20) / std::max<uint64_t>(bytes, 1)));
        if (count < 2) return {};
        keeper.making();
        const std::vector<Image> made = Image::create_together(gpu, w, h, kColor, kCopied, count);
        for (size_t i = 1; i < made.size(); ++i) spares.push_back({made[i], kCopied, frames});
        next_spare_expiry = std::min(next_spare_expiry, frames + kSpareFrames + 1);
        return made.empty() ? Image{} : made[0];
    }
    // An image of this size and use: a spare one if there is one.
    // `shared`: its memory may be part of a block shared with others (textures, EFB copies:
    // Image::create); a spare that is never goes to an image that may not (a picture shown).
    // `or_none`: nothing where there is no memory, rather than the end.
    Image obtain(uint32_t w, uint32_t h, uint32_t levels, VkImageUsageFlags usage, bool shared = false, Texels texels = Texels::kColour, bool or_none = false) {
        const VkFormat format = kTexelFormats[size_t(texels)];
        for (size_t i = 0; i < spares.size(); ++i) {
            const Image& im = spares[i].image;
            if (spares[i].usage == usage && im.format == format && im.width == w && im.height == h && im.levels == levels && im.image != shown &&
                (shared || !im.pool_block)) {
                Image found = im;
                spares[i] = spares.back();
                spares.pop_back();
                return found;
            }
        }
        gx::recorder_stats().images_made.fetch_add(1, std::memory_order_relaxed);
        if (usage == kCopied && format == kColor && levels == 1)
            if (const Image im = crowded(w, h); im.image) return im;
        if (usage == kCopied) copies_missing.push_back({w, h, format, usage});
        const rt::flight::Scope making(kImageStage);
        keeper.making();
        Image im = Image::try_create(gpu, w, h, format, usage, levels, VK_SAMPLE_COUNT_1_BIT, shared);
        if (!im.image) {
            give_back_spares();
            im = (or_none ? Image::try_create : Image::create)(gpu, w, h, format, usage, levels, VK_SAMPLE_COUNT_1_BIT, shared);
            if (!im.image) return im;
        }
        if (texels != Texels::kColour) {  // read as the four channels it stands for
            vkDestroyImageView(gpu.device, im.view, nullptr);
            im.view = VK_NULL_HANDLE;
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = im.image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = format;
            vci.components = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R,
                              texels == Texels::kGrey ? VK_COMPONENT_SWIZZLE_R : VK_COMPONENT_SWIZZLE_G};
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
            check(vkCreateImageView(gpu.device, &vci, nullptr, &im.view), "vkCreateImageView");
        }
        return im;
    }
    static Texels texels_of(std::span<const uint8_t> rgba) {
        uint32_t coloured = 0, apart = 0;
        for (size_t at = 0; at < rgba.size() && !coloured;) {  // (a colour texture is known by its first pixels, mostly)
            for (const size_t end = std::min(rgba.size(), at + 1024); at < end; at += 4) {
                uint32_t p;
                std::memcpy(&p, rgba.data() + at, sizeof p);
                coloured |= (p ^ (p >> 8)) & 0xFFFFu, apart |= (p ^ (p >> 24)) & 0xFFu;  // (little-endian: red lowest)
            }
        }
        return coloured ? Texels::kColour : apart ? Texels::kGreyAlpha : Texels::kGrey;
    }
    static void put_texels(uint8_t* to, std::span<const uint8_t> rgba, Texels texels) {
        const uint8_t* const from = rgba.data();
        const size_t n = rgba.size() / 4;
        if (texels == Texels::kColour) std::memcpy(to, from, rgba.size());
        else if (texels == Texels::kGrey) for (size_t i = 0; i < n; ++i) to[i] = from[4 * i];
        else for (size_t i = 0; i < n; ++i) to[2 * i] = from[4 * i], to[2 * i + 1] = from[4 * i + 3];
    }
    std::vector<Texels> upload_texels;  // (upload)
    std::vector<bool> upload_short;     // (upload: no memory for the texture, which has its first pixel alone)
    // A frame's garbage, its fence passed: spare now. Old spares go.
    void recycle(Slot& s) {
        // The cap: at least a frame's worth of what comes back. A fight makes
        // ~75 EFB copies a frame, each replacing last frame's image; capping
        // below that destroyed images every frame only to make them again.
        const size_t cap = std::max(kMaxSpares, 2 * s.garbage.size());
        if (!s.garbage.empty()) {
            next_spare_expiry = std::min(next_spare_expiry, frames + kSpareFrames + 1);
            for (Spare& g : s.garbage) {
                g.since = frames;
                spares.push_back(g);
            }
            s.garbage.clear();
        }
        if (copies_due) {  // (made ahead by the keeper: copies_missing)
            keeper.take_pictures([this](const Image& im) {
                spares.push_back({im, kCopied, frames});
                next_spare_expiry = std::min(next_spare_expiry, frames + kSpareFrames + 1);
            });
            copies_due = frames - copies_asked < kSpareFrames;
        }
        const rt::flight::Scope giving(kSparesStage);
        if (frames >= next_spare_expiry) {
            next_spare_expiry = UINT64_MAX;
            VkDeviceSize copies = 0;
            for (const Spare& sp : spares) copies += sp.usage == kCopied ? sp.image.pool_size : 0;
            const uint64_t copies_for = copies <= kMostCopiesAhead ? kCopyFrames : kSpareFrames;
            std::erase_if(spares, [this, copies_for](Spare& sp) {
                const uint64_t expiry = sp.since + (sp.usage == kCopied ? copies_for : kSpareFrames) + 1;
                if (frames < expiry || sp.image.image == shown) {
                    next_spare_expiry = std::min(next_spare_expiry, std::max(expiry, frames + 1));
                    return false;
                }
                keeper.give_back(sp.image);
                texture_sets_stale = true;
                return true;
            });
        }
        if (spares.size() > cap) {
            const auto age = [this](const Spare& sp) { return sp.image.image == shown ? UINT64_MAX : sp.since + (sp.usage == kCopied ? kCopyFrames : 0); };
            const auto keep = spares.end() - static_cast<std::ptrdiff_t>(cap);
            std::nth_element(spares.begin(), keep, spares.end(), [&](const Spare& a, const Spare& b) { return age(a) < age(b); });
            for (auto it = spares.begin(); it != keep; ++it) keeper.give_back(it->image);
            texture_sets_stale = true;
            spares.erase(spares.begin(), keep);
        }
    }

    explicit Impl(host::Gpu& g, unsigned s) : gpu(g), scale(s), xscale(s) {}
    unsigned wanted_scale = 0;  // Renderer::request_scale: applied by the next render (0: none)

    void set_texture_filtering(float level, float bias) {
        const float a = std::clamp(level, 1.0f, std::max(1.0f, gpu.max_anisotropy));  // (0 or less: no anisotropy on this GPU)
        const float b = std::clamp(bias, -2.0f, 2.0f);
        if (a == anisotropy && b == lod_bias) return;
        if (!samplers.empty()) {
            vkDeviceWaitIdle(gpu.device);  // the samplers may be in use
            discard_held();  // replay descriptor sets still name the old samplers
            sampler_choices.fill({});
            for (auto& [k, v] : samplers) vkDestroySampler(gpu.device, v, nullptr);
            samplers.clear();
            texture_sets_stale = true;
        }
        anisotropy = a;
        lod_bias = b;
    }

    // ---- setup

    // An EFB depth image, and with a stencil its view of both aspects for drawing into (the
    // image's own view, of the depth alone, is the one copies sample).
    // `n` samples: a multisampled one's (drawn into, cleared; never sampled). Either is cleared
    // whole with vkCmdClearDepthStencilImage. FSR 3 and the probe also copy from the resolved image.
    // `passing`: one for a pass alone (make_samples).
    Image make_depth(uint32_t w, uint32_t h, VkImageView& both, uint32_t n = 1, bool passing = false) {
        constexpr VkImageUsageFlags attachment = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        const VkImageUsageFlags usage = passing ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT
                                        : n > 1 ? attachment
                                                : attachment | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        Image im = Image::try_create(gpu, w, h, depth_format, usage, 1, VkSampleCountFlagBits(n));  // (empty: no memory left)
        both = VK_NULL_HANDLE;
        if (!im.image) return im;
        if (stencil) {
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = im.image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = depth_format;
            vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
            check(vkCreateImageView(gpu.device, &vci, nullptr, &both), "vkCreateImageView");
        }
        return im;
    }
    void destroy_depth(Image& im, VkImageView& both) {
        if (both) vkDestroyImageView(gpu.device, both, nullptr);
        both = VK_NULL_HANDLE;
        im.destroy(gpu);
    }
    VkImageAspectFlags depth_aspects() const { return VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VkImageAspectFlags{VK_IMAGE_ASPECT_STENCIL_BIT} : VkImageAspectFlags{0}); }

    static constexpr struct {
        const uint32_t* code;
        size_t bytes;
    } kTevCode[kTevShaders] = {
        {kGxFrag, sizeof kGxFrag}, {kGxFragDepth, sizeof kGxFragDepth}, {kGxFragCoverage, sizeof kGxFragCoverage},
        {kGxFragStages1, sizeof kGxFragStages1}, {kGxFragStages2, sizeof kGxFragStages2}, {kGxFragStages3, sizeof kGxFragStages3}, {kGxFragStages4, sizeof kGxFragStages4},
        {kGxFragStages5, sizeof kGxFragStages5}, {kGxFragStages6, sizeof kGxFragStages6}, {kGxFragStages7, sizeof kGxFragStages7}, {kGxFragStages8, sizeof kGxFragStages8},
        {kGxFragStages9, sizeof kGxFragStages9}, {kGxFragStages10, sizeof kGxFragStages10}, {kGxFragStages11, sizeof kGxFragStages11}, {kGxFragStages12, sizeof kGxFragStages12},
        {kGxFragStages13, sizeof kGxFragStages13}, {kGxFragStages14, sizeof kGxFragStages14}, {kGxFragStages15, sizeof kGxFragStages15}, {kGxFragStages16, sizeof kGxFragStages16},
        {kGxFragCoverStages1, sizeof kGxFragCoverStages1}, {kGxFragCoverStages2, sizeof kGxFragCoverStages2}, {kGxFragCoverStages3, sizeof kGxFragCoverStages3}, {kGxFragCoverStages4, sizeof kGxFragCoverStages4},
    };

    // A pixel shader's module, made when a pipeline first needs it (any thread): there are
    // 92 kinds, most never drawn with, and each is thousands of words for the driver to read and keep.
    // `second`: blended by the shader's second output (dual-source blending), which only a constant alpha needs.
    VkShaderModule tev_module(unsigned which, bool early_tests, bool centroid, bool second) {
        std::lock_guard lock(tev_lock);
        VkShaderModule& m = tev_modules[which][early_tests][centroid][second];
        if (m) return m;
        const auto& [code, bytes] = kTevCode[which];
        if (!early_tests && !second && !centroid) return m = module(gpu.device, code, bytes);  // (the embedded one as it is)
        std::vector<uint32_t> spv = early_tests ? with_early_tests(code, bytes) : std::vector<uint32_t>(code, code + bytes / 4);
        if (second) spv = with_second_output(std::move(spv));
        if (centroid) spv = with_centroid(std::move(spv));
        return m = module(gpu.device, spv.data(), spv.size() * sizeof(uint32_t));
    }

    void create() {
        keeper.start([this](VkDeviceSize size, VkBufferUsageFlags usage) {
            Buffer b;
            if (usage & kGeometryUsage) b = card_buffer(size, usage);
            return b.buffer ? b : Buffer::try_make(gpu, size, usage, false);
        });
        keeper.prepare(&large_spare, kLargeStaging, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        for (Slot& s : slots) {
            keeper.prepare(&s.states, kLeastStates, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
            keeper.prepare(&s.staging, kSmallStaging, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        }
        dual = gpu.dual_src_blend && !std::getenv("MKDD_NO_DUAL_SOURCE");
        start_specialization();
        {
            VkSemaphoreTypeCreateInfo ti{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
            ti.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &ti};
            check(vkCreateSemaphore(gpu.device, &si, nullptr, &cpu_timeline), "vkCreateSemaphore (timeline)");
            gx::set_ticket_wait(wait_ticket, this);
        }
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(gpu.physical, VK_FORMAT_D32_SFLOAT, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) depth_format = VK_FORMAT_X8_D24_UNORM_PACK32;
        if (!dual) {  // the constant alpha's second pass needs a stencil buffer
            for (VkFormat f : {VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT}) {
                vkGetPhysicalDeviceFormatProperties(gpu.physical, f, &fp);
                const VkFormatFeatureFlags want = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
                if ((fp.optimalTilingFeatures & want) == want) {
                    depth_format = f, stencil = true;
                    break;
                }
            }
            VkPhysicalDeviceDepthStencilResolveProperties alone{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES};
            VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &alone};
            vkGetPhysicalDeviceProperties2(gpu.physical, &p2);
            // (MKDD_STENCIL_RESOLVE=1: as on a device that resolves the two together or not at all.)
            const char* e = std::getenv("MKDD_STENCIL_RESOLVE");
            depth_resolves_alone = alone.independentResolveNone && !(e && *e == '1');
        }
        gx::set_largest_texture(gpu.properties.limits.maxImageDimension2D);  // (texture packs' replacements)
        {  // the samples the EFB's colour, depth and stencil can all have
            const VkPhysicalDeviceLimits& l = gpu.properties.limits;
            VkSampleCountFlags counts = l.framebufferColorSampleCounts & l.framebufferDepthSampleCounts;
            if (stencil) counts &= l.framebufferStencilSampleCounts;
            VkImageFormatProperties ip;
            const auto format_counts = [&](VkFormat f, VkImageUsageFlags usage) {
                return vkGetPhysicalDeviceImageFormatProperties(gpu.physical, f, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &ip) == VK_SUCCESS
                           ? ip.sampleCounts : VkSampleCountFlags{VK_SAMPLE_COUNT_1_BIT};
            };
            counts &= format_counts(kColor, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
            counts &= format_counts(depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
            sample_counts = counts | VK_SAMPLE_COUNT_1_BIT;
            for (uint32_t c = 2; c <= 8; c *= 2)
                if (counts & c) max_samples = c;
            if (max_samples > 1 && !l.standardSampleLocations)  // (gx.frag's COVERAGE assumes them: a cut-out's edge a little off)
                rt::log("render: the GPU's sample locations aren't Vulkan's standard ones: alpha-tested edges are smoothed as if they were");
            samples = wanted_samples = supported_samples(wanted_samples);
            if (samples > 1) rt::log("render: %ux multisampling (the device has up to %ux)", samples, max_samples);
        }
        scale = xscale = fitting(scale);
        // The settings' resolution may be more than the graphics memory has room for now: the largest that
        // fits, without multisampling first, rather than an end at every start.
        const unsigned asked = scale, asked_samples = samples;
        while (!make_efb()) {
            if (samples > 1) samples = wanted_samples = 1;
            else if (scale > 1) scale = xscale = scale - 1;
            else host::check(VK_ERROR_OUT_OF_DEVICE_MEMORY, "vkAllocateMemory (the frame buffer)");
        }
        if (scale != asked || samples != asked_samples) refuse(asked, columns(asked), asked_samples);
        white = Image::create(gpu, 1, 1, kColor, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        {
            uint32_t qn = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &qn, nullptr);
            std::vector<VkQueueFamilyProperties> qs(qn);
            vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &qn, qs.data());
            const uint32_t bits = gpu.family < qn ? qs[gpu.family].timestampValidBits : 0;
            if (bits && gpu.properties.limits.timestampPeriod > 0) {
                VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
                qi.queryCount = 8;  // two a slot, and two for each of the slots pictures between frames use
                check(vkCreateQueryPool(gpu.device, &qi, nullptr, &timestamps), "vkCreateQueryPool");
                ns_per_tick = gpu.properties.limits.timestampPeriod;
                tick_mask = bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1;
            }
        }
        for (Slot* each : {&slots[0], &slots[1], &between[0], &between[1], &drawings[0], &drawings[1]}) {
            Slot& s = *each;
            VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            pci.queueFamilyIndex = gpu.family;
            check(vkCreateCommandPool(gpu.device, &pci, nullptr, &s.pool), "vkCreateCommandPool");
            VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            cai.commandPool = s.pool;
            cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cai.commandBufferCount = 1;
            check(vkAllocateCommandBuffers(gpu.device, &cai, &s.cmd), "vkAllocateCommandBuffers");
            VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            check(vkCreateFence(gpu.device, &fi, nullptr, &s.fence), "vkCreateFence");
            s.descriptors = descriptor_pool();
        }
        gx_vert = module(gpu.device, kGxVert, sizeof kGxVert);
        fs_vert = module(gpu.device, kFullscreenVert, sizeof kFullscreenVert);
        clear_frag = module(gpu.device, kClearFrag, sizeof kClearFrag);
        copy_frag = module(gpu.device, kCopyFrag, sizeof kCopyFrag);
        // Layouts.
        VkDescriptorSetLayoutBinding b0[kParts];
        for (uint32_t i = 0; i < kParts; ++i)
            b0[i] = {i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VkShaderStageFlags(i >= kPartPixel ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT), nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = kParts;
        li.pBindings = b0;
        check(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &states_layout), "vkCreateDescriptorSetLayout");
        li.bindingCount = kMotionParts;
        check(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &motion_states_layout), "vkCreateDescriptorSetLayout");
        li.bindingCount = 1;
        VkDescriptorSetLayoutBinding b1{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        li.pBindings = &b1;
        check(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &textures_layout), "vkCreateDescriptorSetLayout");
        VkDescriptorSetLayoutBinding b2{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        li.pBindings = &b2;
        check(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &copy_set_layout), "vkCreateDescriptorSetLayout");
        const VkDescriptorSetLayout gx_sets[] = {states_layout, textures_layout};
        VkPushConstantRange pr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 2;
        pli.pSetLayouts = gx_sets;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pr;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &gx_layout), "vkCreatePipelineLayout");
        VkPushConstantRange fpr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(FullscreenPush)};
        pli.setLayoutCount = 0;
        pli.pPushConstantRanges = &fpr;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &clear_layout), "vkCreatePipelineLayout");
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &copy_set_layout;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &copy_layout), "vkCreatePipelineLayout");
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &efb_sampler), "vkCreateSampler");
        sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;  // depth: many GPUs can't filter D32
        check(vkCreateSampler(gpu.device, &sci, nullptr, &efb_depth_sampler), "vkCreateSampler");
        // First use: the EFB in GENERAL, cleared; the white texture filled.
        one_time([&](VkCommandBuffer cmd) {
            host::transition(cmd, efb.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            host::transition(cmd, efb_depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, depth_aspects());
            host::transition(cmd, white.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            const VkClearColorValue black{{0, 0, 0, 1}}, one{{1, 1, 1, 1}};
            const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(cmd, efb.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
            vkCmdClearColorImage(cmd, white.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &one, 1, &all);
            const VkClearDepthStencilValue far{1.0f, 0};
            const VkImageSubresourceRange d{depth_aspects(), 0, 1, 0, 1};
            vkCmdClearDepthStencilImage(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, &far, 1, &d);
            host::transition(cmd, white.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            clear_samples(cmd, efb_ms, efb_depth_ms, &black);
        });
        start_warmup();
    }

    template <class F>
    void one_time(F&& record) {
        Slot& s = slots[0];
        host::wait_fence(gpu.device, s.fence, "a frame of the game");
        check(vkResetFences(gpu.device, 1, &s.fence), "vkResetFences");
        check(vkResetCommandBuffer(s.cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        check(vkBeginCommandBuffer(s.cmd, &bi), "vkBeginCommandBuffer");
        record(s.cmd);
        check(vkEndCommandBuffer(s.cmd), "vkEndCommandBuffer");
        submit(s);
    }

    void submit(Slot& s) { submit(s.cmd, s.fence); }
    // `ticket`: the value cpu_timeline takes when the GPU has done this (and all before it); 0: none.
    void submit(VkCommandBuffer cmd, VkFence fence, uint64_t ticket = 0) { submit(std::span(&cmd, 1), fence, ticket); }
    void submit(std::span<const VkCommandBuffer> cmds, VkFence fence, uint64_t ticket = 0) {  // (three at most)
        VkCommandBufferSubmitInfo cbi[3];
        for (size_t i = 0; i < cmds.size(); ++i) cbi[i] = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cmds[i], 0};
        VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        signal.semaphore = cpu_timeline;
        signal.value = ticket;
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        si.commandBufferInfoCount = uint32_t(cmds.size());
        si.pCommandBufferInfos = cbi;
        if (ticket) si.signalSemaphoreInfoCount = 1, si.pSignalSemaphoreInfos = &signal;
        host::queue_submit(gpu, si, fence, [this] { give_back_spares(); });
    }

    template<class V>
    static constexpr std::array<VkVertexInputAttributeDescription, 15> vertex_attributes() {
        constexpr uint32_t uvs = uint32_t(std::extent_v<decltype(V::uv)>);
        std::array<VkVertexInputAttributeDescription, 15> attrs{{
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(V, pos)},
            {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(V, normal)},
            {2, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},  // compact layouts read missing attributes from binding 1
            {3, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},
            {4, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(V, color0)},
            {5, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(V, color1)},
        }};
        if constexpr (std::is_same_v<V, gx::Vertex>) {
            attrs[2] = {2, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(V, tangent)};
            attrs[3] = {3, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(V, binormal)};
        }
        for (uint32_t i = 0; i < uvs; ++i)
            attrs[6 + i] = {6 + i, 0, VK_FORMAT_R32G32_SFLOAT, uint32_t(offsetof(V, uv) + 8 * i)};
        for (uint32_t i = uvs; i < 8; ++i)
            attrs[6 + i] = {6 + i, 1, VK_FORMAT_R32G32_SFLOAT, 0};
        attrs[14] = {14, 0, VK_FORMAT_R32G32B32_UINT, offsetof(V, matrices)};
        return attrs;
    }

    VkPipeline make_pipeline(VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout, bool vertices, VkPrimitiveTopology topology,
                             const VkPipelineColorBlendAttachmentState& blend, bool depth, bool depth_dynamic, int logic_op = -1,
                             bool line_width_dynamic = false, const VkSpecializationInfo* fs_constants = nullptr,
                             uint8_t vertex_layout = gx::kLayoutFull, bool blend_dynamic = false, bool depth_clamp = false,
                             uint32_t samples_here = 1, VkFormat color_format = kColor, const VkSpecializationInfo* vs_constants = nullptr,
                             bool needed = true) {
        const VkPipelineShaderStageCreateInfo stages[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", vs_constants},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", fs_constants}};
        VkVertexInputBindingDescription binds[2] = {{0, sizeof(gx::Vertex), VK_VERTEX_INPUT_RATE_VERTEX},
                                                    {1, 0, VK_VERTEX_INPUT_RATE_VERTEX}};  // binding 1: zeros, stride 0
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        if (vertices) {
            static constexpr auto full = vertex_attributes<gx::Vertex>();
            static constexpr auto small = vertex_attributes<gx::SmallVertex>();
            static constexpr auto tiny = vertex_attributes<gx::TinyVertex>();
            const auto& attrs = vertex_layout == gx::kLayoutSmall ? small : vertex_layout == gx::kLayoutTiny ? tiny : full;
            if (vertex_layout == gx::kLayoutSmall) binds[0].stride = sizeof(gx::SmallVertex);
            else if (vertex_layout == gx::kLayoutTiny) binds[0].stride = sizeof(gx::TinyVertex);
            vi.vertexBindingDescriptionCount = vertex_layout != gx::kLayoutFull ? 2 : 1;
            vi.pVertexBindingDescriptions = binds;
            vi.vertexAttributeDescriptionCount = uint32_t(attrs.size());
            vi.pVertexAttributeDescriptions = attrs.data();
        }
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = topology;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
        rs.lineWidth = 1.0f;
        rs.depthClampEnable = depth_clamp;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VkSampleCountFlagBits(samples_here);
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = depth;
        ds.depthWriteEnable = depth;
        ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &blend;
        if (logic_op >= 0) {
            cb.logicOpEnable = VK_TRUE;
            cb.logicOp = VkLogicOp(logic_op);  // GX numbers its logic ops as Vulkan does
        }
        VkDynamicState dyn[18] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        uint32_t dynamic_count = 2;
        if (line_width_dynamic) dyn[dynamic_count++] = VK_DYNAMIC_STATE_LINE_WIDTH;
        if (blend_dynamic) {
            dyn[dynamic_count++] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT;
            dyn[dynamic_count++] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT;
            dyn[dynamic_count++] = VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT;
            if (gpu.dynamic_logic) {
                dyn[dynamic_count++] = VK_DYNAMIC_STATE_LOGIC_OP_ENABLE_EXT;
                dyn[dynamic_count++] = VK_DYNAMIC_STATE_LOGIC_OP_EXT;
            }
        }
        if (depth_dynamic) {  // the GX pipelines
            dyn[dynamic_count++] = VK_DYNAMIC_STATE_CULL_MODE;
            dyn[dynamic_count++] = VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE;
            dyn[dynamic_count++] = VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE;
            dyn[dynamic_count++] = VK_DYNAMIC_STATE_DEPTH_COMPARE_OP;
            dyn[dynamic_count++] = VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY;  // list or strip within its class
            if (stencil) {  // (set_stencil: the constant alpha's marks)
                dyn[dynamic_count++] = VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE;
                dyn[dynamic_count++] = VK_DYNAMIC_STATE_STENCIL_OP;
                dyn[dynamic_count++] = VK_DYNAMIC_STATE_STENCIL_REFERENCE;
                dyn[dynamic_count++] = VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK;
                dyn[dynamic_count++] = VK_DYNAMIC_STATE_STENCIL_WRITE_MASK;
            }
        }
        VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = dynamic_count;
        dy.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &color_format;
        ri.depthAttachmentFormat = depth ? depth_format : VK_FORMAT_UNDEFINED;
        ri.stencilAttachmentFormat = depth && stencil ? depth_format : VK_FORMAT_UNDEFINED;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
        pci.stageCount = 2;
        pci.pStages = stages;
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pDepthStencilState = &ds;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &dy;
        pci.layout = layout;
        if (gpu.counters) pci.flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
        VkPipeline p = VK_NULL_HANDLE;
        static constexpr rt::flight::Stage kCompile{"the driver, compiling a pipeline a picture waits for", rt::flight::Kind::work},
            kAhead{"compiling a pipeline", rt::flight::Kind::background};
        const rt::flight::Scope compiling(compile_worker ? kAhead : kCompile);
        VkResult result = vkCreateGraphicsPipelines(gpu.device, pipeline_cache, 1, &pci, nullptr, &p);
        compile_result = result;
        if (result == VK_SUCCESS) return p;
        // A worker's is a head start: without it the ubershader draws, or the drawing thread makes it. A lost
        // device the drawing thread's next submission reports. (Any other refusal, one shader of a thousand a phone's
        // compiler can't make, ended the game as it started.)
        if (compile_worker) {
            compile_worker_lost = result == VK_ERROR_DEVICE_LOST;
            return VK_NULL_HANDLE;
        }
        if (result != VK_ERROR_DEVICE_LOST) {  // once more without the saved pipelines, which may be what it stumbles over
            if (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY) give_back_spares();
            p = VK_NULL_HANDLE;
            compile_result = result = vkCreateGraphicsPipelines(gpu.device, VK_NULL_HANDLE, 1, &pci, nullptr, &p);
            if (result == VK_SUCCESS) return p;
            if (!needed && result != VK_ERROR_DEVICE_LOST) return VK_NULL_HANDLE;  // (the caller draws without, and says so)
        }
        check(result, "vkCreateGraphicsPipelines");
        return p;
    }
    // What the driver answered to this thread's last pipeline.
    static inline thread_local VkResult compile_result = VK_SUCCESS;
    std::atomic<unsigned> pipelines_refused{0};
    // A pipeline the driver won't make, for the log: which, so that it can be tried elsewhere.
    void say_refused(const char* what, const gx::PipelineKey& k, uint32_t shape, unsigned module_index, uint32_t n) {
        if (pipelines_refused.fetch_add(1, std::memory_order_relaxed) >= 12) return;
        rt::log("pipelines: the driver refuses %s: %s (%d). Shader %u, shape %u, topology %u, depth %u, vertices %u, blend %u %u %u %u, mask %u, logic %u, "
                "%u samples%s. Drawn without it",
                what, host::result_name(compile_result), int(compile_result), module_index, shape, k.topology, k.depth_out, k.small_vertices, k.blend, k.src, k.dst,
                k.op, k.write_mask, k.logic, n, compile_worker ? ", made ahead" : "");
    }
    // Draws whose pipelines the driver refused, all of them: left out, as the game goes on.
    uint64_t draws_undrawn = 0;
    // What was refused on the drawing thread isn't asked for at every draw: not again, or after five seconds where it
    // was for want of memory. (By the frame from which it may be.)
    std::map<PipelineKey, uint64_t> uber_refused;
    std::map<unsigned, uint64_t> clear_refused;
    uint64_t ask_again() const {
        return compile_result == VK_ERROR_OUT_OF_HOST_MEMORY || compile_result == VK_ERROR_OUT_OF_DEVICE_MEMORY ? frames + 300 : ~uint64_t{0};
    }
    template <class Key>
    bool still_refused(const std::map<Key, uint64_t>& table, const Key& key) const {
        if (table.empty()) return false;
        const auto it = table.find(key);
        return it != table.end() && frames < it->second;
    }

    // The blend state for a key, and its logic op (-1: none, or approximated
    // by blending where the GPU has no logic ops).
    VkPipelineColorBlendAttachmentState blend_for(const gx::PipelineKey& k, int& logic) const {
        VkPipelineColorBlendAttachmentState b{};
        b.blendEnable = k.blend;
        b.srcColorBlendFactor = VkBlendFactor(k.src);
        b.dstColorBlendFactor = VkBlendFactor(k.dst);
        b.colorBlendOp = VkBlendOp(k.op);
        b.srcAlphaBlendFactor = VkBlendFactor(k.src_alpha);
        b.dstAlphaBlendFactor = VkBlendFactor(k.dst_alpha);
        b.alphaBlendOp = VkBlendOp(k.op_alpha);
        b.colorWriteMask = k.write_mask;
        logic = -1;
        if (k.logic) {
            const unsigned op = k.logic - 1u;
            if (gpu.logic_op) {
                logic = int(op);
                b.blendEnable = VK_FALSE;
            } else {
                static bool said = false;
                approximated(said, "logic ops are approximated with blending: this GPU has none");
                const LogicBlend& l = kLogicBlend[op];
                b.blendEnable = l.blend;
                b.srcColorBlendFactor = b.srcAlphaBlendFactor = l.src;
                b.dstColorBlendFactor = b.dstAlphaBlendFactor = l.dst;
                b.colorBlendOp = b.alphaBlendOp = l.subtract ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
            }
        }
        return b;
    }

    // With dynamic blend state (Gpu::dynamic_blend), the part of a key that
    // still needs a pipeline of its own: the blend (and the logic op, where
    // it's dynamic too or only approximated by blending) is set per draw.
    // Without depth clamping, GX's clipping turned off is drawn clipped all the same (the
    // nearest the GPU comes: a vertex can't be moved without changing what's between).
    // What is left of the blend is whether it is by the shader's second output (as `src`): a pixel with two
    // colours costs AMD's and Intel's GPUs half their fill rate and more registers, and with the blend set
    // per draw the driver can't see that it isn't used.
    static bool by_second_output(const gx::PipelineKey& k) {
        const auto src1 = [](uint8_t factor) { return factor >= VK_BLEND_FACTOR_SRC1_COLOR && factor <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; };
        return src1(k.src) || src1(k.dst);
    }
    gx::PipelineKey base_key(gx::PipelineKey k) const {
        if (!gpu.depth_clamp) k.no_clip = 0;
        if (!gpu.dynamic_blend) return k;
        const bool second = dual && by_second_output(k);
        k.blend = k.src = k.dst = k.src_alpha = k.dst_alpha = k.op = k.op_alpha = 0;
        k.write_mask = 0xF;
        if (second) k.src = VK_BLEND_FACTOR_SRC1_ALPHA;
        if (!gpu.logic_op || gpu.dynamic_logic) k.logic = 0;
        return k;
    }
    // Set a draw's blend state on the command buffer (dynamic blend only).
    void set_dynamic_blend(VkCommandBuffer cmd, const gx::PipelineKey& k) {
        int logic;
        const VkPipelineColorBlendAttachmentState b = blend_for(k, logic);
        const VkBool32 enable = b.blendEnable;
        vkCmdSetColorBlendEnableEXT(cmd, 0, 1, &enable);
        const VkColorBlendEquationEXT eq{b.srcColorBlendFactor, b.dstColorBlendFactor, b.colorBlendOp,
                                         b.srcAlphaBlendFactor, b.dstAlphaBlendFactor, b.alphaBlendOp};
        vkCmdSetColorBlendEquationEXT(cmd, 0, 1, &eq);
        const VkColorComponentFlags mask = b.colorWriteMask;
        vkCmdSetColorWriteMaskEXT(cmd, 0, 1, &mask);
        if (gpu.dynamic_logic) {
            vkCmdSetLogicOpEnableEXT(cmd, logic >= 0);
            if (logic >= 0) vkCmdSetLogicOpEXT(cmd, VkLogicOp(logic));
        }
    }

    // A GX pipeline: the ubershader's, or specialised to `shape`, drawing `n` samples a pixel (thread-safe).
    VkPipeline build_gx(const gx::PipelineKey& k, const gx::ShapeWords* shape, uint32_t n, uint8_t output = 0) {
        int logic;
        VkPipelineColorBlendAttachmentState b = blend_for(k, logic);
        if (gpu.dynamic_blend && gpu.dynamic_logic) logic = 0;  // logic op enable and op are dynamic: any value
        static constexpr VkPrimitiveTopology kTopology[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                              VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
        // Specialisation: constants 1-70 are the shape's words (constant 0, the
        // switch, is fixed on in the specialised modules; an entry for it is ignored),
        // 73 the samples (the cover modules'), 74 what is known of the output, 75 whether the shader
        // adds the LOD bias, the samplers having none.
        constexpr uint32_t kMost = gx::kShapeWords + 4;
        uint32_t values[kMost], given = 0;
        VkSpecializationMapEntry entries[kMost];
        const auto give = [&](uint32_t id, uint32_t value) {
            values[given] = value;
            entries[given] = {id, uint32_t(given * sizeof(uint32_t)), sizeof(uint32_t)};
            ++given;
        };
        if (shape) {
            give(0, 1);
            for (uint32_t i = 0; i < gx::kShapeWords; ++i) give(1 + i, (*shape)[i]);
            give(74, output);
        }
        // Multisampled, a draw whose alpha test can fail (by its shape; the ubershader's, any) makes
        // the test for each sample (gx.frag's COVERAGE): a cut-out's edges smoothed as a polygon's,
        // the TEV still run once a pixel. Z-texture depth writers (rare) keep the plain test.
        const auto test_passes = [](uint32_t f3) {  // BP 0xF3 bits 16-23 (recorder.cpp's alpha_test_passes)
            const uint32_t a = f3 & 7, c = (f3 >> 3) & 7;  // 7 always, 0 never
            switch ((f3 >> 6) & 3) {
                case 0: return a == 7 && c == 7;
                case 1: return a == 7 || c == 7;
                case 2: return (a == 7 && c == 0) || (a == 0 && c == 7);
                default: return (a == 7 && c == 7) || (a == 0 && c == 0);
            }
        };
        static constexpr VkSpecializationMapEntry kVertexEntries[2] = {{80, 0, sizeof(uint32_t)}, {81, sizeof(uint32_t), sizeof(uint32_t)}};
        const std::array<uint32_t, 2> needs = shape ? vertex_needs(*shape) : std::array<uint32_t, 2>{8, 2};
        const VkSpecializationInfo vertex_info{2, kVertexEntries, sizeof needs, needs.data()};
        const bool early = k.depth_out == 2;
        const bool cover = n > 1 && k.depth_out != 1 && (!early || early_cover()) && (!shape || !test_passes((*shape)[gx::kShapeWords - 1]));
        if (cover) give(73, n);
        if (!gpu.sampler_lod_bias) give(75, 1);
        const VkSpecializationInfo info{given, entries, given * sizeof(uint32_t), values};
        const unsigned stages = shape ? (((*shape)[0] >> 10) & 15) : 0;  // (less one)
        const unsigned which = cover ? shape && stages < kCoverStages ? kTevCoverStages + stages : unsigned(kTevCover)
                               : shape ? kTevStages + stages : k.depth_out == 1 ? unsigned(kTevDepth) : unsigned(kTev);
        VkPipeline made = VK_NULL_HANDLE;
        if (Renderer::refuse_pipelines_for_test.load(std::memory_order_relaxed) & (shape ? 2u : 1u)) {
            compile_result = VK_ERROR_UNKNOWN;
        } else {
            const VkShaderModule fs = tev_module(which, early, n > 1, dual && by_second_output(k));
            made = make_pipeline(gx_vert, fs, gx_layout, true, kTopology[k.topology], b, true, true, logic,
                                 k.topology == 1 && gpu.wide_lines, given ? &info : nullptr, k.small_vertices, gpu.dynamic_blend,
                                 k.no_clip != 0, n, kColor, shape ? &vertex_info : nullptr, false);
        }
        if (!made && compile_result != VK_ERROR_DEVICE_LOST) say_refused(shape ? "a shape's own shader" : "the general shader", k, shape ? (*shape)[0] : 0, which, n);
        return made;
    }
    // What a shape's pixels take from the vertices, as gx.vert's constants 80 and 81: the texture
    // coordinates, up to the last one read, and the colours.
    static std::array<uint32_t, 2> vertex_needs(const gx::ShapeWords& w) {
        const uint32_t stages = ((w[0] >> 10) & 15u) + 1, looks = (w[0] >> 16) & 7u;
        uint32_t coordinates = 0, colors = 0;
        bool indirect = false;  // (a stage's coordinate can then serve the next, whether or not it has a texture)
        for (uint32_t n = 0; n < stages; ++n) indirect |= w[1 + n] != 0;
        for (uint32_t n = 0; n < stages; ++n) {
            const uint32_t order = w[20 + n / 2] >> (n & 1 ? 12 : 0), color = w[28 + 2 * n], alpha = w[29 + 2 * n], channel = (order >> 7) & 7u;
            if ((order & 0x40u) || indirect) coordinates = std::max(coordinates, ((order >> 3) & 7u) + 1);
            bool reads = false;
            for (uint32_t k = 0; k < 4; ++k) reads |= ((color >> (4 * k)) & 14u) == 10u || ((alpha >> (4 + 3 * k)) & 7u) == 5u;
            if (reads && channel < 2) colors = std::max(colors, channel + 1);
        }
        for (uint32_t n = 0; n < std::min(looks, 4u) && indirect; ++n) coordinates = std::max(coordinates, ((w[19] >> (6 * n + 3)) & 7u) + 1);
        return {coordinates, colors};
    }

    // pipelines.keys records: a kind byte (0 the ubershader's, 1 specialised),
    // the key, and for 1 the shape's words.
    static constexpr char kKeysMagic[8] = {'P', 'O', 'P', 'K', 'E', 'Y', 'S', '1'};
    static constexpr size_t kKeysHeader = sizeof kKeysMagic + 8;
    void remember(bool uber, const gx::PipelineKey& k, uint32_t shape) {
        if (keys_path.empty()) return;
        std::lock_guard lock(spec_lock);
        keys_waiting.store(true, std::memory_order_relaxed);
        keys_new.push_back(uber ? 0 : 1);
        const auto* kb = reinterpret_cast<const uint8_t*>(&k);
        keys_new.insert(keys_new.end(), kb, kb + sizeof k);
        if (!uber) {
            const gx::ShapeWords w = gx::shape_words(shape);
            const auto* wb = reinterpret_cast<const uint8_t*>(w.data());
            keys_new.insert(keys_new.end(), wb, wb + sizeof w);
        }
    }
    // Queue the valid prefix and return how much of the journal was complete.
    size_t queue_remembered(const uint8_t* p, size_t n, std::deque<Job>& uber, std::deque<Job>& spec) {
        const size_t total = n;
        const size_t one = 1 + sizeof(gx::PipelineKey);
        while (n >= one) {
            const uint8_t kind = p[0];
            gx::PipelineKey k;
            std::memcpy(&k, p + 1, sizeof k);
            // A record cut short (the program stopped, or the disk full, mid-append) puts every one
            // appended after it out of step: its fields would index the tables here (kTopology,
            // kLogicBlend, the vertex layouts) and reach Vulkan as invalid enums. Stop there.
            const auto known = [](uint8_t f) { return f <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; };
            if (k.topology >= 3 || k.blend > 1 || !known(k.src) || !known(k.dst) || !known(k.src_alpha) || !known(k.dst_alpha) ||
                k.op > VK_BLEND_OP_MAX || k.op_alpha > VK_BLEND_OP_MAX || k.write_mask > 15 || k.logic > 16 || k.depth_out > 2 ||
                k.small_vertices > gx::kLayoutTiny || k.no_clip > 1)
                break;
            k = base_key(k);
            const auto src1 = [](uint8_t factor) { return factor >= VK_BLEND_FACTOR_SRC1_COLOR && factor <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; };
            if (!dual && (src1(k.src) || src1(k.dst))) k.src = k.dst = VK_BLEND_FACTOR_ONE;  // (remembered on a GPU with dual-source blending: not buildable here)
            if (kind == 0) {
                if (uber_requested.insert({k, samples}).second) uber.push_back({true, {k, 0, samples}});
                p += one, n -= one;
            } else if (kind == 1 && n >= one + sizeof(gx::ShapeWords)) {
                gx::ShapeWords w;
                std::memcpy(w.data(), p + one, sizeof w);
                const SpecKey key{k, gx::intern_shape(w), samples};
                if (k.depth_out != 1 && requested.insert(key).second) spec.push_back({false, key});
                p += one + sizeof w, n -= one + sizeof w;
            } else {
                break;
            }
        }
        return total - n;
    }
    static bool keys_header_ok(const uint8_t* p, size_t n) {
        uint32_t key_size, words;
        if (n < kKeysHeader || std::memcmp(p, kKeysMagic, sizeof kKeysMagic) != 0) return false;
        std::memcpy(&key_size, p + 8, 4);
        std::memcpy(&words, p + 12, 4);
        return key_size == sizeof(gx::PipelineKey) && words == gx::kShapeWords;
    }

    // Start-up: the workers, then everything remembered queued for them (the
    // ubershader's pipelines first: draws need them; then the shapes).
    void start_warmup() {
        if (specialize == Specialize::kOff) return;
        keys_path = host::user_folder() / "pipelines.keys";
        std::deque<Job> uber, spec;
        static const bool seeded = [] { const char* e = std::getenv("MKDD_PIPELINE_SEED"); return !e || *e != '0'; }();  // (0: a test's; every pipeline is new to it)
        if (seeded && keys_header_ok(kPipelineSeed, sizeof kPipelineSeed))
            queue_remembered(kPipelineSeed + kKeysHeader, sizeof kPipelineSeed - kKeysHeader, uber, spec);
        std::string file;
        std::error_code ec;
        const auto status = std::filesystem::symlink_status(keys_path, ec);
        const bool missing = ec == std::errc::no_such_file_or_directory ||
                             (!ec && status.type() == std::filesystem::file_type::not_found);
        const bool read = !ec && rt::read_file(keys_path, file);
        const auto* data = reinterpret_cast<const uint8_t*>(file.data());
        if (read && keys_header_ok(data, file.size())) {
            const size_t valid = kKeysHeader + queue_remembered(data + kKeysHeader, file.size() - kKeysHeader, uber, spec);
            if (valid != file.size() && !host::cache_file::write(keys_path, std::string_view(file).substr(0, valid))) {
                rt::log("pipelines: cannot remove a damaged shader journal tail; new keys will not be saved");
                keys_path.clear();
            }
        } else if (missing || read) {
            std::string header(kKeysMagic, sizeof kKeysMagic);
            const uint32_t key_size = sizeof(gx::PipelineKey), words = gx::kShapeWords;
            header.append(reinterpret_cast<const char*>(&key_size), sizeof key_size);
            header.append(reinterpret_cast<const char*>(&words), sizeof words);
            if (missing) {
                std::lock_guard lock(spec_lock);
                keys_waiting.store(true, std::memory_order_relaxed);
                keys_new.assign(header.begin(), header.end());
            } else if (!host::cache_file::write(keys_path, header)) {
                rt::log("pipelines: cannot replace an incompatible shader journal; new keys will not be saved");
                keys_path.clear();
            }
        } else {
            rt::log("pipelines: cannot read the shader journal; new keys will not be saved");
            keys_path.clear();
        }
        if (seeded) {
            // The one the game's very first frame draws with, a texture into the depth: no shape has it (such draws
            // keep the ubershader), so it came last below, and the drawing thread compiled it, 180 ms, while the
            // screen was black.
            gx::PipelineKey first{};
            first.src = first.src_alpha = VK_BLEND_FACTOR_ONE;
            first.write_mask = 7, first.depth_out = 1, first.small_vertices = gx::kLayoutTiny;
            first = base_key(first);
            if (uber_requested.insert({first, samples}).second) uber.push_back({true, {first, 0, samples}});
        }
        if (gpu.plain && !uber.empty()) {
            // A start after one that came to nothing, or a driver that stopped twice: none made ahead but the first
            // picture's, and what the game draws is made as it comes.
            rt::log("pipelines: drawn with care: those remembered aren't made ahead");
            uber.erase(uber.begin(), uber.end() - (seeded ? 1 : 0)), spec.clear();
        }
        size_t now = uber.size();
        if (gpu.dynamic_blend && seeded) {
            // Blend states are set per draw: a few pipelines are left (each topology, depth-writing or not,
            // each vertex layout, clipped or not). Those the remembered draws have, a fifth or so, are built
            // now; the others, which this game may never ask for, by the workers after the rest.
            for (const Job& j : spec)
                if (uber_requested.insert({j.key.k, samples}).second) uber.push_back({true, {j.key.k, 0, samples}});
            now = uber.size();
            for (uint8_t topology = 0; topology < 3; ++topology)
                for (uint8_t depth_out = 0; depth_out < 3; ++depth_out)
                    for (uint8_t small = 0; small < 3; ++small)
                        for (uint8_t no_clip = 0; no_clip < 2; ++no_clip) {
                            gx::PipelineKey k{};
                            k.topology = topology, k.depth_out = depth_out, k.small_vertices = small, k.no_clip = no_clip;
                            k = base_key(k);
                            if (uber_requested.insert({k, samples}).second) uber.push_back({true, {k, 0, samples}});
                        }
        }
        rt::log("pipelines: %llu of the ubershader's and %llu specialised remembered, compiling as the game starts",
                static_cast<unsigned long long>(uber.size()), static_cast<unsigned long long>(spec.size()));
        if (specialize == Specialize::kSync) {  // MKDD_SPECIALIZE_SYNC (the tests): each when first drawn, as before
            uber_requested.clear();
            requested.clear();
            return;
        }
        // The ubershader's now, before the first frame (a draw can't do without
        // one): a dozen or so, milliseconds each from the driver's cache after
        // the first run. The specialised ones go to the workers.
        // Several at once: on a phone's first run they are made from nothing, each the whole of the
        // TEV, and the screen is black until the last one is done.
        // And of those only what the first pictures draw with is waited for, where blend states are no part of them:
        // the first frame's, and flat drawing's, which is all there is up to the title. The rest, a race's, are
        // done long before one.
        const auto t0 = std::chrono::steady_clock::now();
        for (; uber.size() > now; uber.pop_back()) spec.push_back(uber.back());
        const auto at_once = [this](const Job& j) {
            const gx::PipelineKey& k = j.key.k;
            return !gpu.dynamic_blend || k.depth_out == 1 || (k.topology == 0 && k.depth_out == 0 && k.small_vertices == gx::kLayoutTiny && !k.no_clip);
        };
        const size_t waited = size_t(std::stable_partition(uber.begin(), uber.end(), at_once) - uber.begin());
        first_jobs.assign(uber.begin(), uber.end());
        // And the clears of the colour without the alpha, or of that alone (clear_now), which come up in the menus.
        first_clears = {7u, 8u};
        for (const Job& j : first_jobs) first_making.insert({j.key.k, j.key.samples});
        for (const unsigned mask : first_clears) first_clears_making.insert(mask | samples << 8);
        making_first = true;
        const size_t most = std::min<size_t>(first_jobs.size() + 1, std::min(4u, std::max(1u, std::thread::hardware_concurrency())));
        try {
            for (size_t i = 0; i < most; ++i) first_makers.push_back(rt::start_thread([this] { make_first(); }));
        } catch (const std::system_error&) {}
        if (first_makers.empty()) make_first();
        // (Six seconds at most, a phone whose every blend state is a pipeline of its own having dozens: the rest go on beside
        // the game, and a draw that needs one of them waits for that one.)
        size_t there = 0;
        for (; there < waited && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(6); ++there)
            await_first({first_jobs[there].key.k, first_jobs[there].key.samples});
        if (!first_jobs.empty())
            rt::log("pipelines: the ubershader's first %llu built in %.0f ms before the first frame, %llu more beside the game", static_cast<unsigned long long>(there),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(),
                    static_cast<unsigned long long>(first_jobs.size() - there));
        {
            std::lock_guard lock(spec_lock);
            spec_queue.insert(spec_queue.end(), spec.begin(), spec.end());
        }
        spec_wake.notify_all();
    }

    // One of the start's makers: the next of first_jobs, then the clears.
    void make_first() {
        const bool worker = std::exchange(compile_worker, true);  // (what it can't make, the drawing thread tries, and says why not)
        for (size_t i; (i = next_first.fetch_add(1, std::memory_order_relaxed)) < first_jobs.size() + first_clears.size();) {
            const bool draws = i < first_jobs.size();
            const PipelineKey key = draws ? PipelineKey{first_jobs[i].key.k, first_jobs[i].key.samples} : PipelineKey{};
            const unsigned mask = draws ? 0 : first_clears[i - first_jobs.size()];
            const VkPipeline p = compile_worker_lost ? VK_NULL_HANDLE : draws ? build_gx(key.k, nullptr, key.samples) : make_clear(mask);
            {
                std::lock_guard lock(spec_lock);
                if (draws) first_making.erase(key);
                else first_clears_making.erase(mask | samples << 8);
                if (p && draws) uber_done.push_back({key, p});
                else if (p) clears_done.push_back({mask | samples << 8, p});
                pipeline_results.store(true, std::memory_order_release);
            }
            first_made.notify_all();
        }
        compile_worker = worker;
    }
    // Main thread: until that one is there, if it is one of the start's.
    template <class Missing>
    void await_makers(const Missing& missing) {
        if (!making_first) return;
        static constexpr rt::flight::Stage kAwait{"waiting for a pipeline of the start's", rt::flight::Kind::wait};
        const rt::flight::Scope waiting(kAwait);
        {
            std::unique_lock lock(spec_lock);
            first_made.wait(lock, [&] { return !missing(); });
            making_first = !first_making.empty() || !first_clears_making.empty();
        }
        take_done();
    }
    void await_first(const PipelineKey& key) {
        await_makers([&] { return first_making.contains(key); });
    }

    // The pipeline for a draw: specialised if ready, else the ubershader's
    // while a worker compiles it.
    // Reuse recent pipeline choices while the maps are unchanged. Adjacent
    // draws and draws that revisit a material skip the ordered-map lookups.
    struct PipelineChoice {
        gx::PipelineKey raw{};
        uint32_t shape = ~0u;
        uint64_t version = ~0ull;
        VkPipeline p = VK_NULL_HANDLE;
        bool specialized = false;
        bool prefer_specialization = false;
        uint8_t output = 0;
    };
    std::array<PipelineChoice, 256> pipeline_choices;  // (by a hash; a frame has some sixty to a hundred, and 64 places by a sum of them kept few)
    bool chosen_specialized = false;  // whether gx_pipeline's last has its draw's shape as constants
    uint64_t pipelines_version = 0;  // bumped whenever a pipeline is added to either map

    // What happens to the draw's pixels after the TEV, for gx.frag's OUTPUT (`flags`: draw_blend's): with eight bits a
    // channel and no help for a logic op, the fog's kind, one or two in a course. Else 0: asked for each pixel.
    static uint8_t known_output(uint32_t flags) {
        const uint32_t word = flags >> 16;
        return (flags & 0x30u) || (!(flags & 0x100u) && (word & 0x20u)) ? uint8_t{0} : uint8_t(0x80u | (word & 0x1Fu));
    }

    VkPipeline gx_pipeline(const gx::PipelineKey& raw, uint32_t shape, uint8_t output) {
        uint64_t low;
        uint32_t high;
        static_assert(sizeof raw == 13);
        std::memcpy(&low, &raw, 8), std::memcpy(&high, reinterpret_cast<const char*>(&raw) + 9, 4);
        const uint64_t hash = (low ^ uint64_t{raw.write_mask} << 40 ^ (uint64_t{shape} << 32 | uint64_t{output} << 56 | high)) * 0x9E3779B97F4A7C15ull;
        PipelineChoice& choice = pipeline_choices[(hash >> 32 ^ hash >> 56) % pipeline_choices.size()];
        if (choice.version == pipelines_version && choice.shape == shape && choice.output == output && choice.prefer_specialization == specialize_on && alike(choice.raw, raw)) {
            ++draws_total;
            if (choice.specialized) ++draws_specialized;
            chosen_specialized = choice.specialized;
            return choice.p;
        }
        const uint64_t specialized_before = draws_specialized;
        VkPipeline p = gx_pipeline_lookup(raw, shape, output);
        // (None: asked for anew at the next draw.)
        choice = {raw, shape, p ? pipelines_version : ~0ull, p, draws_specialized != specialized_before, specialize_on, output};
        chosen_specialized = choice.specialized;
        return p;
    }

    // Neither the ubershader's pipeline nor the shape's is there, and the draw waits: the shape's is made here, a few
    // stages written out, not the ubershader's, which is all of the TEV to compile and several times slower to draw
    // with. The workers make that. (Nothing where a worker is at this one already.)
    VkPipeline first_of_blend(const gx::PipelineKey& raw, const gx::PipelineKey& k, uint32_t shape) {
        const SpecKey key{k, shape, samples};
        {
            std::lock_guard lock(spec_lock);
            if (!spec_started.insert(key).second) return VK_NULL_HANDLE;
        }
        if (requested.insert(key).second) remember(false, raw, shape);
        if (uber_promoted.insert({k, samples}).second) {  // (perhaps queued already, but behind everything)
            uber_requested.insert({k, samples});
            remember(true, raw, 0);  // (one remembered was built at the start)
            std::lock_guard lock(spec_lock);
            spec_queue.push_front({true, {k, 0, samples}});
            spec_wake.notify_all();
        }
        const auto t0 = std::chrono::steady_clock::now();
        const gx::ShapeWords w = gx::shape_words(shape);
        const VkPipeline made = specialized[key] = build_gx(k, &w, samples);
        ++pipelines_version;
        if (made) ++draws_specialized;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ++stalls, stall_ms += ms;
        if (stalls <= 64) rt::log("pipelines: a new blend state's first shape compiled on the drawing thread in %.0f ms", ms);
        return made;
    }

    // The pipeline for the draw's output too, once there is one: until then its shape's does. Asked for when that
    // one is ready and the GPU has much to do (a fast one gains nothing by it that is worth the compiling: some
    // hundred and seventy more in three races), behind whatever else is waiting.
    VkPipeline output_pipeline(SpecKey key, uint8_t output) {
        key.output = output;
        if (const auto it = specialized.find(key); it != specialized.end()) return it->second;
        if (specialize == Specialize::kSync) {
            const gx::ShapeWords w = gx::shape_words(key.shape);
            requested.insert(key);
            ++pipelines_version;
            return specialized[key] = build_gx(key.k, &w, key.samples, output);
        }
        if (gpu_busy.busy() && requested.insert(key).second) {
            std::lock_guard lock(spec_lock);
            spec_later.push_back({false, key});
            spec_wake.notify_all();  // (one that takes only urgent ones may be the one woken)
        }
        return VK_NULL_HANDLE;
    }

    VkPipeline gx_pipeline_lookup(const gx::PipelineKey& raw, uint32_t shape, uint8_t output) {
        ++draws_total;
        const gx::PipelineKey k = base_key(raw);
        if (specialize != Specialize::kOff && specialize_on && k.depth_out != 1) {  // depth-writing draws (rare) keep the ubershader
            const SpecKey key{k, shape, samples};
            const auto general = [&] {
                const auto it = pipelines.find({k, samples});
                return it != pipelines.end() && it->second;
            };
            auto found = specialized.find(key);
            if (found == specialized.end() && specialize == Specialize::kSync) {
                const gx::ShapeWords w = gx::shape_words(shape);
                if (requested.insert(key).second) remember(false, raw, shape);
                ++pipelines_version;
                if (const VkPipeline made = specialized[key] = build_gx(k, &w, samples)) return ++draws_specialized, made;
                found = specialized.find(key);
            }
            if (found == specialized.end() && !general()) {
                take_done();  // (a worker may have just finished either)
                found = specialized.find(key);
                if (found == specialized.end()) {
                    if (!general()) await_first({k, samples});
                    if (!general())
                        if (const VkPipeline made = first_of_blend(raw, k, shape)) return made;
                    found = specialized.find(key);
                }
            }
            if (found != specialized.end() && found->second) {
                ++draws_specialized;
                if (output)
                    if (const VkPipeline p = output_pipeline(key, output)) return p;
                return found->second;
            }
            if (requested.insert(key).second) {
                remember(false, raw, shape);
                std::lock_guard lock(spec_lock);
                spec_urgent.push_back(key);  // new and on screen now: ahead of the queue
                promoted.insert(key);
                spec_wake.notify_one();
            } else if (promoted.insert(key).second) {  // queued (remembered), not ready yet: needed now
                std::lock_guard lock(spec_lock);
                spec_urgent.push_back(key);
                spec_wake.notify_one();
            }
        }
        auto& p = pipelines[{k, samples}];
        if (!p) {
            take_done();  // a worker may have just finished it
            if (!p) await_first({k, samples});
            if (!p && !still_refused(uber_refused, PipelineKey{k, samples})) {     // new to every run so far (or not reached yet): compile it here
                const auto t0 = std::chrono::steady_clock::now();
                p = build_gx(k, nullptr, samples);
                if (!p) uber_refused[{k, samples}] = ask_again();
                ++pipelines_version;
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                ++stalls, stall_ms += ms;
                if (stalls <= 64)
                    rt::log("pipelines: the ubershader's pipeline for a new blend state compiled on the drawing thread in %.0f ms", ms);
                const bool asked = !uber_requested.insert({k, samples}).second;
                if (uber_promoted.insert({k, samples}).second || !asked) remember(true, raw, 0);
            }
        }
        return p;
    }

    // A worker: compiles queued pipelines, in order.
    // `urgent_only`: a worker that leaves the remembered ones to the others. With a phone's two
    // workers and hundreds of them on a first run, a second or so each on its slow cores, a shape on
    // screen waited for both to finish one before its own was begun, drawn by the ubershader meanwhile
    // (several times a specialised pipeline's work for the GPU).
    static inline thread_local bool compile_worker = false, compile_worker_lost = false;  // (make_pipeline)
    void compile_specialized(bool urgent_only) {
        compile_worker = true;
        rt::set_thread_role("a pipeline compiler");
        static constexpr rt::flight::Stage kNone{"nothing to compile", rt::flight::Kind::idle};
        rt::flight::begin(kNone);
        set_this_thread_priority(Priority::background);  // the ubershaders cover it meanwhile
        keep_off_fastest_cores();                         // (a phone's slower cores only)
        for (;;) {
            Job job;
            {
                std::unique_lock lock(spec_lock);
                bool found = false;
                while (!found) {
                    spec_wake.wait(lock, [&] { return spec_quit || (!urgent_only && (!spec_queue.empty() || (!spec_later.empty() && !spec_working))) || !spec_urgent.empty(); });
                    if (spec_quit) return;
                    if (!spec_urgent.empty()) {
                        job = {false, spec_urgent.front()};
                        spec_urgent.pop_front();
                    } else {
                        std::deque<Job>& from = spec_queue.empty() ? spec_later : spec_queue;
                        job = from.front();
                        from.pop_front();
                    }
                    found = job.uber || spec_started.insert(job.key).second;  // the other copy of a promoted one: skip
                }
                ++spec_working;
            }
            const auto t0 = std::chrono::steady_clock::now();
            VkPipeline p;
            if (job.uber) {
                p = build_gx(job.key.k, nullptr, job.key.samples);
            } else {
                const gx::ShapeWords w = gx::shape_words(job.key.shape);
                p = build_gx(job.key.k, &w, job.key.samples, job.key.output);
            }
            if (compile_worker_lost) return;  // nothing more to make with the device
            {
                std::lock_guard lock(spec_lock);
                if (!--spec_working && !spec_later.empty()) spec_wake.notify_all();
            }
            if (!p) continue;  // (said: say_refused)
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::lock_guard lock(spec_lock);
            if (job.uber) {
                uber_done.push_back({{job.key.k, job.key.samples}, p});
            } else {
                spec_done.push_back({job.key, p});
                spec_ms += ms;
                ++spec_count;
            }
            pipeline_results.store(true, std::memory_order_release);
        }
    }

    // Main thread: take what the workers finished. The map updates and Vulkan
    // calls run after releasing the lock that the compiler threads also take.
    void take_done() {
        if (!pipeline_results.load(std::memory_order_acquire)) return;
        {
            std::lock_guard lock(spec_lock);
            spec_taken.swap(spec_done);
            uber_taken.swap(uber_done);
            taken_spec_ms = spec_ms;
            taken_spec_count = spec_count;
            pipeline_results.store(false, std::memory_order_relaxed);
            for (auto& [mask, p] : clears_done) {
                VkPipeline& mine = clear_pipelines[mask];
                if (mine) vkDestroyPipeline(gpu.device, p, nullptr);
                else mine = p;
            }
            clears_done.clear();
        }
        if (!spec_taken.empty() || !uber_taken.empty()) ++pipelines_version;
        for (auto& [k, p] : spec_taken) specialized[k] = p;
        spec_taken.clear();
        for (auto& [k, p] : uber_taken) {
            VkPipeline& mine = pipelines[k];
            if (mine) vkDestroyPipeline(gpu.device, p, nullptr);  // the drawing thread got there first
            else mine = p;
        }
        uber_taken.clear();
    }

    // Main thread, each frame: take what the workers finished; now and then
    // have the cache and the new keys written, so the next run starts with
    // them compiled.
    void collect_specialized() {
        take_done();
        if (gpu_busy.add(frames_gpu_ns + between_gpu_ns, gx::now_ns())) {
            ++pipelines_version;  // (the choices kept were made without asking for them)
            rt::log("pipelines: the GPU has much to do: shorter shaders for it are compiled as well");
        }
        const size_t have = specialized.size() + pipelines.size();
        const auto now = std::chrono::steady_clock::now();
        if (cache_path.empty() || saves_off.load(std::memory_order_relaxed)) return report_pipelines();
        const bool new_keys = keys_waiting.load(std::memory_order_relaxed);
        const bool cache_due = (have > cache_saved_at || save_retry.load(std::memory_order_relaxed)) && now - last_save > save_every &&
                               (!racing || now - last_save > kLongestRace);
        if (cache_due || (new_keys && now - last_keys > std::chrono::seconds(20))) {
            last_keys = now;
            if (cache_due) {
                last_save = now;
                save_every = std::min(save_every * 2, std::chrono::seconds(320));
                cache_saved_at = have;
            }
            std::lock_guard lock(spec_lock);
            save_cache_too |= cache_due;
            keys_to_write.insert(keys_to_write.end(), keys_new.begin(), keys_new.end());
            keys_new.clear();
            keys_waiting.store(false, std::memory_order_relaxed);
            save_wanted = true;
            save_wake.notify_all();
        }
        report_pipelines();
    }
    // The app goes to the background, where the system may end it without a word: what a race has put off is saved now.
    void save_soon() {
        if (cache_path.empty() || saves_off.load(std::memory_order_relaxed)) return;
        take_done();
        const size_t have = specialized.size() + pipelines.size();
        if (have <= cache_saved_at && !keys_waiting.load(std::memory_order_relaxed)) return;
        last_save = last_keys = std::chrono::steady_clock::now();
        cache_saved_at = have;
        std::lock_guard lock(spec_lock);
        keys_to_write.insert(keys_to_write.end(), keys_new.begin(), keys_new.end());
        keys_new.clear();
        keys_waiting.store(false, std::memory_order_relaxed);
        save_wanted = save_cache_too = true;
        save_wake.notify_all();
    }
    void report_pipelines() {
        if (frames % 600 == 0 && draws_total)
            rt::log("pipelines: %llu specialised (%.0f ms each to compile), %llu compiling; %.0f%% of draws specialised (last 600 frames); "
                    "%llu compiled on the drawing thread (%.0f ms in all)",
                    static_cast<unsigned long long>(specialized.size()), taken_spec_count ? taken_spec_ms / double(taken_spec_count) : 0.0,
                    static_cast<unsigned long long>(requested.size() - specialized.size()),
                    100.0 * double(draws_specialized) / double(draws_total), static_cast<unsigned long long>(stalls), stall_ms);
        if (frames % 600 == 0) {
            draws_specialized = draws_total = 0;
            const host::ImageMemory images = host::image_memory(gpu);
            VkDeviceSize geometry = 0, states = 0, staging = 0;
            for (const Slot& s : slots) geometry += s.rows[0].size + s.rows[1].size + s.vertices.size + s.indices.size, states += s.states.size, staging += s.staging.size + s.large.size;
            staging += large_spare.size;
            const auto mb = [](VkDeviceSize bytes) { return double(bytes) / 1048576.0; };
            rt::log("render: graphics memory: images (%zu frame buffers) %.1f MB alone and %.1f MB in shared blocks (%.1f taken); vertices and indices %.1f MB, "
                    "states %.1f MB, staging %.1f MB",
                    xfbs.size(), mb(images.alone), mb(images.blocks), mb(images.taken), mb(geometry), mb(states), mb(staging));
        }
    }

    // The saver thread: the cache (vkGetPipelineCacheData needs no lock
    // against the workers' vkCreateGraphicsPipelines) and the new keys.
    void save_loop() {
        set_this_thread_priority(Priority::background);  // never ahead of a frame
        keep_off_fastest_cores();
        rt::set_thread_role("the pipeline cache's saver");
        static constexpr rt::flight::Stage kSaving{"saving the pipelines", rt::flight::Kind::background}, kNone{"nothing to save", rt::flight::Kind::idle};
        if (!cache_path.empty()) host::cache_file::clear_abandoned(cache_path);  // (what stopped runs left: 45 to 230 MB each)
        for (;;) {
            {
                rt::flight::begin(kNone);
                std::unique_lock lock(spec_lock);
                save_wake.wait(lock, [&] { return save_wanted || save_quit; });
            }
            rt::flight::begin(kSaving);
            // The keys are taken and written under save_io, as Renderer::save_now does at the end:
            // pipelines.keys is rewritten whole with the records added, so two writers at once lost
            // one's batch, or put the header after records (a file the next start throws away).
            const std::lock_guard io(save_io);
            std::vector<uint8_t> keys;
            bool quit, cache_too;
            {
                std::lock_guard lock(spec_lock);
                quit = save_quit;
                cache_too = std::exchange(save_cache_too, false) || quit;
                keys.swap(keys_to_write);
                save_wanted = false;
                save_retry.store(false, std::memory_order_relaxed);
            }
            if (!saves_off.load(std::memory_order_relaxed)) {
                const auto [keys_written, cache_written] = save_now(keys, cache_too, quit);
                std::lock_guard lock(spec_lock);
                if (save_failures.record(keys_written && cache_written)) {
                    saves_off.store(true, std::memory_order_relaxed);
                    rt::log("render: the pipelines can't be saved in %s (a read-only or full folder?): not tried again this session",
                            qilin::utf8_path(cache_path.parent_path()).c_str());
                } else if (!keys_written || !cache_written) {
                    if (!keys_written) keys_to_write.insert(keys_to_write.begin(), keys.begin(), keys.end());
                    save_retry.store(true, std::memory_order_relaxed);
                }
            }
            if (quit) return;
        }
    }
    std::pair<bool, bool> save_now(const std::vector<uint8_t>& keys, bool cache_too = true, bool last = true) {  // (under save_io)
        const bool keys_written = keys.empty() || keys_path.empty() ||
            host::cache_file::append(keys_path, {reinterpret_cast<const char*>(keys.data()), keys.size()});
        if (cache_path.empty() || !cache_too) return {keys_written, true};
        const auto t0 = std::chrono::steady_clock::now();
        size_t size = 0;
        if (vkGetPipelineCacheData(gpu.device, pipeline_cache, &size, nullptr) != VK_SUCCESS || size == 0)
            return {keys_written, false};
        // As large as the file's: nothing is new (a driver never drops what it was given), and the tens of megabytes
        // needn't be fetched, hashed and compared with the file's.
        const size_t whole = size;
        if (whole == cache_file_bytes) return {keys_written, true};
        // The run's last save keeps the player waiting for the program to end, up to a second. For a few pipelines
        // it isn't worth that: the keys written above have the next start compile them in the background, and the
        // cache is saved with them then.
        if (last && keys_written && !keys_path.empty() && whole > cache_file_bytes && whole - cache_file_bytes <= std::min(kFewPipelines, cache_file_bytes / 16)) {
            rt::log("pipelines: %zu KB of new ones left to the next start", (whole - cache_file_bytes) >> 10);
            return {true, true};
        }
        std::vector<char> data;
        try {
            data.reserve(size + sizeof(uint64_t));  // (the stamp's too: a hundred megabytes aren't moved for it)
            data.resize(size);
        } catch (const std::bad_alloc&) {
            return {keys_written, false};  // (tried again at the next save)
        }
        const VkResult result = vkGetPipelineCacheData(gpu.device, pipeline_cache, &size, data.data());
        if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || size == 0 || size > data.size())
            return {keys_written, false};
        data.resize(size);
        const uint64_t stamp = shaders_hash();
        data.insert(data.end(), reinterpret_cast<const char*>(&stamp), reinterpret_cast<const char*>(&stamp) + sizeof stamp);
        const bool written = host::cache_file::write_sealed(cache_path, {data.data(), data.size()});
        if (written) {
            cache_file_bytes = whole;
            rt::log("pipelines: the cache saved, %zu KB, in %.0f ms", data.size() >> 10,
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        return {keys_written, written};
    }
    // The shaders this program has, at the end of its saved pipelines: a driver never drops what it was given,
    // so the pipelines of each version before stayed in the file, read at every start and written again at
    // every save (230 MB on one player's disk, where this version's are 4).
    static uint64_t shaders_hash() {
        static const uint64_t hash = [] {
            uint64_t h = 1469598103934665603ull;  // FNV-1a over the words
            const auto add = [&](const uint32_t* code, size_t bytes) { for (size_t i = 0; i < bytes / 4; ++i) h = (h ^ code[i]) * 1099511628211ull; };
            for (const auto& c : kTevCode) add(c.code, c.bytes);
            add(kGxVert, sizeof kGxVert), add(kFullscreenVert, sizeof kFullscreenVert);
            add(kClearFrag, sizeof kClearFrag), add(kCopyFrag, sizeof kCopyFrag);
            return h;
        }();
        return hash;
    }

    // The pipeline cache, from disk if there (the driver checks it's its own
    // and ignores it otherwise), the workers and the saver.
    void start_specialization() {
        if (const char* u = std::getenv("MKDD_UBERSHADER"); u && *u && *u != '0') specialize = Specialize::kOff;
        if (const char* s = std::getenv("MKDD_SPECIALIZE_SYNC"); s && *s && *s != '0') specialize = Specialize::kSync;
        host::cache_file::Contents data;  // (its hash looked at: a driver given damaged data may crash, at every start)
        if (specialize != Specialize::kOff) {
            cache_path = host::user_folder() / "pipelines.bin";
            if (!gpu.plain) data = host::cache_file::read_sealed(cache_path);  // (a plain device's: made anew, and saved over them)
            // Another card's: it stays for that one, and this one has a file of its own (a laptop's two,
            // a card chosen in the menu: each change threw the other's away, and the stutter of the first
            // start came back). Another driver's of the same card is written over.
            uint32_t header[4] = {};
            if (data.bytes.size() >= 32) std::memcpy(header, data.bytes.data(), sizeof header);
            if (header[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
                (header[2] != gpu.properties.vendorID || header[3] != gpu.properties.deviceID)) {
                char own[48];
                std::snprintf(own, sizeof own, "pipelines-%04x-%04x.bin", gpu.properties.vendorID, gpu.properties.deviceID);
                cache_path = host::user_folder() / own;
                data = host::cache_file::read_sealed(cache_path);
            }
        }
        std::string_view saved = data.bytes;
        if (data.size != 0 && !gpu.pipeline_cache_fits(saved.data(), saved.size())) {
            rt::log("render: the saved pipelines are another GPU's or driver's, or damaged: starting without them");
            saved = {};
        }
        if (const uint64_t stamp = shaders_hash(); saved.size() > sizeof stamp) {
            if (std::memcmp(saved.data() + saved.size() - sizeof stamp, &stamp, sizeof stamp) == 0) {
                saved.remove_suffix(sizeof stamp);
            } else {
                rt::log("render: the saved pipelines (%zu MB) are of another version's shaders: starting without them", saved.size() >> 20);
                saved = {};
            }
        }
        // However it came to be so large: it is read whole at each start, and kept in memory.
        constexpr size_t kMostSaved = size_t{128} << 20;
        if (saved.size() > kMostSaved) {
            rt::log("render: the saved pipelines are %zu MB: starting them again", saved.size() >> 20);
            saved = {};
        }
        VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        ci.initialDataSize = saved.size();
        ci.pInitialData = saved.empty() ? nullptr : saved.data();
        if (vkCreatePipelineCache(gpu.device, &ci, nullptr, &pipeline_cache) != VK_SUCCESS) {
            ci.initialDataSize = 0;  // a damaged file: start empty
            ci.pInitialData = nullptr;
            check(vkCreatePipelineCache(gpu.device, &ci, nullptr, &pipeline_cache), "vkCreatePipelineCache");
        }
        cache_file_bytes = ci.initialDataSize;
        if (specialize == Specialize::kAsync) {
            // priority.hpp's count: a core each left for the game and the drawing thread, fewer on a phone.
            const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
            const unsigned n = std::max(1u, background_workers(cores));
            rt::log("render: %u pipeline compile thread%s", n, n == 1 ? "" : "s");
            try {
                for (unsigned i = 0; i < n; ++i) spec_workers.push_back(rt::start_thread([this, first = i == 0 && n == 2] { compile_specialized(first); }));
            } catch (const std::system_error&) {
                rt::log("render: the system has threads for %zu of them", spec_workers.size());  // (none: the general shader draws)
            }
        }
        if (specialize != Specialize::kOff) try {
                saver = rt::start_thread([this] { save_loop(); });
            } catch (const std::system_error&) {
                rt::log("render: the system has no thread to save the shader cache with: it isn't saved this time");
            }
    }
    // Short of memory: the remembered shapes still waiting to be made ahead aren't (each pipeline is some memory of the
    // driver's, and there are a thousand). A draw that needs one has it made then.
    void drop_remembered() {
        size_t dropped = 0;
        {
            std::lock_guard lock(spec_lock);
            dropped = std::erase_if(spec_queue, [](const Job& j) { return !j.uber; }) + spec_later.size();
            for (const Job& j : spec_later) requested.erase(j.key);
            spec_later.clear();
        }
        if (dropped) rt::log("pipelines: the system is short of memory: %zu remembered ones aren't made ahead", dropped);
    }
    void stop_specialization() {
        next_first.store(first_jobs.size() + first_clears.size(), std::memory_order_relaxed);
        for (std::thread& t : first_makers) t.join();
        first_makers.clear();
        {
            std::lock_guard lock(spec_lock);
            spec_quit = true;
            spec_queue.clear(), spec_later.clear(), spec_urgent.clear();
            keys_to_write.insert(keys_to_write.end(), keys_new.begin(), keys_new.end());
            keys_new.clear();
            keys_waiting.store(false, std::memory_order_relaxed);
        }
        spec_wake.notify_all();
        for (std::thread& t : spec_workers) t.join();
        take_done();
        {
            std::lock_guard lock(spec_lock);
            save_quit = true;  // final snapshot follows the compile workers
        }
        save_wake.notify_all();
        if (saver.joinable()) saver.join();  // writes the cache and the keys a last time
        for (auto& [k, p] : specialized) vkDestroyPipeline(gpu.device, p, nullptr);
        vkDestroyPipelineCache(gpu.device, pipeline_cache, nullptr);
    }
    VkPipeline clear_pipeline(unsigned mask) {  // (into the EFB: its samples; whether the depth too is dynamic)
        auto& p = clear_pipelines[mask | samples << 8];
        if (!p) await_makers([&] { return first_clears_making.contains(mask | samples << 8); });
        if (!p && !still_refused(clear_refused, mask | samples << 8)) {
            p = make_clear(mask);
            if (!p) clear_refused[mask | samples << 8] = ask_again();
        }
        return p;
    }
    VkPipeline make_clear(unsigned mask) {  // (any thread)
        VkPipelineColorBlendAttachmentState b{};
        b.colorWriteMask = mask;
        VkPipeline made = VK_NULL_HANDLE;
        if (Renderer::refuse_pipelines_for_test.load(std::memory_order_relaxed) & 4u) compile_result = VK_ERROR_UNKNOWN;
        else made = make_pipeline(fs_vert, clear_frag, clear_layout, false, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, b, true, true, -1, false, nullptr,
                                  gx::kLayoutFull, false, false, samples, kColor, nullptr, false);
        if (!made && compile_result != VK_ERROR_DEVICE_LOST) say_refused("a clear's shader", gx::PipelineKey{}, 0, mask, samples);
        return made;
    }

    // The player's bias in quarters, 8 more, as state.glsl has it in a draw's flags: for a device whose samplers have none.
    uint32_t shader_lod_bias() const { return uint32_t(std::lround(lod_bias * 4.0f) + 8) << 11; }
    VkSampler sampler(const gx::Sampler& raw) {
        const unsigned index = raw.wrap_s * 5u ^ raw.wrap_t * 11u ^ raw.mip * 3u ^ uint8_t(raw.lod_bias) ^ raw.max_lod;
        SamplerChoice& recent = sampler_choices[index % sampler_choices.size()];
        if (recent.handle && recent.raw == raw) return recent.handle;

        gx::Sampler s = raw;
        s.mip = std::min<uint8_t>(s.mip, 2);
        s.wrap_s = std::min<uint8_t>(s.wrap_s, 2);
        s.wrap_t = std::min<uint8_t>(s.wrap_t, 2);
        if (!s.mip) s.min_lod = s.max_lod = 0, s.lod_bias = 0;
        else s.min_lod = std::min(s.min_lod, s.max_lod);
        if (gpu.max_anisotropy <= 1.0f || float(1u << s.max_aniso) <= anisotropy) s.max_aniso = 0;
        auto& v = samplers[{s}];
        if (v) {
            recent = {raw, v};
            return v;
        }
        static constexpr VkSamplerAddressMode kWrap[3] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                          VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = s.mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sci.minFilter = s.min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sci.mipmapMode = s.mip >= 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = kWrap[std::min<unsigned>(s.wrap_s, 2)];
        sci.addressModeV = kWrap[std::min<unsigned>(s.wrap_t, 2)];
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        // The LOD as the hardware's (and Dolphin's) rules: with mipmaps, the
        // game's bias (1/32 steps) and range, a minimum above the maximum
        // taking the maximum; without, level 0 only.
        sci.maxLod = s.mip ? float(s.max_lod) / 16.0f : 0.0f;
        sci.minLod = s.mip ? float(std::min(s.min_lod, s.max_lod)) / 16.0f : 0.0f;
        // The player's bias (set_lod_bias) on top of the game's, within what the device takes.
        const float most = gpu.properties.limits.maxSamplerLodBias;
        sci.mipLodBias = s.mip && gpu.sampler_lod_bias ? std::clamp(float(s.lod_bias) / 32.0f + lod_bias, -most, most) : 0.0f;
        // Anisotropic filtering: the game's own (GX filters up to 4x, a floor
        // at a grazing angle relies on it), or more as an enhancement. Linear
        // filtering throughout while it's on, as Dolphin has it.
        const float wanted = std::max(float(1u << s.max_aniso), anisotropy);
        if (wanted > 1.0f && gpu.max_anisotropy > 1.0f) {
            sci.anisotropyEnable = VK_TRUE;
            sci.maxAnisotropy = std::min(wanted, gpu.max_anisotropy);
            sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
            if (s.mip) sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        }
        check(vkCreateSampler(gpu.device, &sci, nullptr, &v), "vkCreateSampler");
        recent = {raw, v};
        return v;
    }

    // A buffer the CPU writes in the graphics card's own memory, where it has some the CPU can write to: vertices and
    // indices, mostly kept from frame to frame, then don't cross the bus each time the GPU reads them. (Never read back: that is very slow.) Empty
    // where there is none left: often the CPU sees only a window of it (256 MB), of which one buffer takes an eighth
    // at most. (Exactly these properties: AMD's further kinds need a feature.)
    Buffer card_buffer(VkDeviceSize size, VkBufferUsageFlags usage) const {
        constexpr VkMemoryPropertyFlags kCard = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        Buffer b;
        b.size = size;
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = usage;
        if (vkCreateBuffer(gpu.device, &bci, nullptr, &b.buffer) != VK_SUCCESS) return {};
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(gpu.device, b.buffer, &req);
        for (uint32_t i = 0; i < gpu.memory.memoryTypeCount && !b.memory; ++i) {
            const VkMemoryType& t = gpu.memory.memoryTypes[i];
            if (!(req.memoryTypeBits & (1u << i)) || t.propertyFlags != kCard || req.size > gpu.memory.memoryHeaps[t.heapIndex].size / 8) continue;
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = i;
            if (vkAllocateMemory(gpu.device, &mai, nullptr, &b.memory) != VK_SUCCESS) b.memory = VK_NULL_HANDLE;
        }
        if (b.memory && vkBindBufferMemory(gpu.device, b.buffer, b.memory, 0) == VK_SUCCESS &&
            vkMapMemory(gpu.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped) == VK_SUCCESS)
            return b;
        b.destroy(gpu);
        return {};
    }
    // `spare`: room beyond `size`, half as much again unless said.
    // One the keeper made ahead is taken where there is one: it makes a larger one once a buffer is nearly full, and
    // for the other slot once this one's was outgrown (its next frame needs as much). True: another buffer now.
    static constexpr VkBufferUsageFlags kGeometryUsage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    static constexpr VkDeviceSize kLeastStates = VkDeviceSize{3} << 20;  // a slot's states from the start: a race's
    bool ensure(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage, VkDeviceSize spare = ~VkDeviceSize{0}) {
        const bool fits = b.size >= size, nearly_full = size > b.size - b.size / 8;
        if (fits && !nearly_full && frames - grown_at > 8) return false;
        const VkDeviceSize room = std::max<VkDeviceSize>(size + (spare == ~VkDeviceSize{0} ? size / 2 : spare), 65536);
        if (const Buffer ahead = keeper.take(&b, std::max(size, b.size + 1)); ahead.buffer) {
            keeper.give_back(b);
            b = ahead;
            return true;
        }
        if (fits) {
            if (nearly_full && room >= b.size + b.size / 8) keeper.prepare(&b, room, usage), grown_at = frames;
            return false;
        }
        const rt::flight::Scope making(kBufferStage);
        keeper.making();
        keeper.give_back(b);
        // (Not the states: all new each frame, they cost the drawing thread more to write there than the GPU gained.)
        if (usage & kGeometryUsage) b = card_buffer(room, usage);
        if (!b.buffer) b = Buffer::host_visible(gpu, room, usage);
        if (Buffer* const other = other_slots(b); other && other->size < size) keeper.prepare(other, room, usage);
        grown_at = frames;
        return true;
    }
    // The same buffer of the slot's twin, if `b` is a slot's.
    Buffer* other_slots(Buffer& b) {
        const auto at = reinterpret_cast<uintptr_t>(&b);
        for (Slot* const pair : {&slots[0], &between[0]}) {
            const auto first = reinterpret_cast<uintptr_t>(pair), second = reinterpret_cast<uintptr_t>(pair + 1);
            if (at >= first && at < second) return reinterpret_cast<Buffer*>(at - first + second);
            if (at >= second && at < second + sizeof(Slot)) return reinterpret_cast<Buffer*>(at - second + first);
        }
        return nullptr;
    }

    void bind_vertices(VkCommandBuffer cmd, const Slot& s, uint8_t layout) const {
        const VkBuffer buffers[2] = {layout == gx::kLayoutTiny ? s.rows[0].buffer : layout == gx::kLayoutSmall ? s.rows[1].buffer : s.vertices.buffer, s.vertices.buffer};
        const VkDeviceSize offsets[2] = {0, zeros_at};
        vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
    }

    // ---- the draws' states (StateParts)

    // Whether a state uses its dual texture matrices (XF 0x1012: gx.vert's `dual`). This game never does.
    static constexpr size_t kDualBlock = (offsetof(gx::State, xf) + 5 * sizeof(uint32_t)) / gx::States::kBlock;  // where that is
    static bool dual_matrices(const gx::States& states, size_t i) {
        uint32_t on;
        std::memcpy(&on, states.at(i, offsetof(gx::State, xf) + 5 * sizeof(uint32_t)), sizeof on);
        return (on & 1) != 0;
    }
    // A frame's states into `to`, each part once while states in a row share its blocks (a race's draws mostly
    // change a matrix: two fifths fewer bytes than whole states, in a race); all but the matrices also where any
    // state before had the same (a material in each player's view: a fifth fewer again).
    // (One look at each state's mask of new blocks says what it has of its own: comparing the places of the
    // blocks of both states, and asking each for its dual matrices, was half of the time this took.)
    void pack_states(const gx::States& states, Buffer& to, std::vector<StateParts>& at) {
        const size_t n = states.size();
        at.resize(n);
        constexpr auto mask = [](unsigned k) { return ((1u << kPart[k].blocks) - 1) << kPart[k].first; };
        size_t most = 0;
        for (size_t i = 0; i < n; ++i)
            for (unsigned k = 0; k < kPartRegisters; ++k) most += states.changed(i) & mask(k) ? kPart[k].bytes() : 0;
        most += n * kPart[kPartRegisters].bytes();  // (which the ubershader draws isn't known yet)
        ensure(to, std::max(most, sizeof(gx::State)), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        auto* const out = static_cast<uint8_t*>(to.mapped);
        uint32_t end = 0;
        // The states that wrote each part but the matrices, by what blocks it is of.
        static thread_local std::array<uint32_t, 1024> placed;
        placed.fill(UINT32_MAX);
        StateParts p{};
        p.at[kPartRegisters] = kNotPlaced;
        bool dual_now = false, dual_written = false;  // this state's; the last dual matrices written are still the state's
        for (size_t i = 0; i < n; ++i) {
            const uint32_t own = states.changed(i);
            const auto write = [&](unsigned k) {
                for (size_t b = 0; b < kPart[k].blocks; ++b) copy_block<gx::States::kBlock>(out + end + b * gx::States::kBlock, states.block(i, kPart[k].first + b));
                p.at[k] = std::exchange(end, end + kPart[k].bytes());
            };
            if (own & 1u << kDualBlock) dual_now = dual_matrices(states, i);
            if (own & mask(kPartDual)) dual_written = false;
            if (own & mask(kPartMatrices)) write(kPartMatrices);
            if (dual_now && !dual_written) write(kPartDual), dual_written = true;  // (where they aren't used any place will do)
            for (const unsigned k : {kPartTransform, kPartNormals, kPartLights, kPartPixel}) {
                if (!(own & mask(k))) continue;
                uint32_t h = k;
                for (size_t b = 0; b < kPart[k].blocks; ++b) h = (std::rotl(h, 5) ^ states.block_number(i, kPart[k].first + b)) * 0x9E3779B1u;
                uint32_t& before = placed[h >> 22];
                // (The comparison tells a state noted for another part from one with this one.)
                if (before < i && states.same(i, before, kPart[k].first, kPart[k].blocks)) p.at[k] = at[before].at[k];
                else write(k), before = uint32_t(i);
            }
            at[i] = p;
        }
        registers_end = end, registers_last = SIZE_MAX;
    }
    // The BP registers of state i, for the ubershader: after what pack_states wrote, or where the last such draw's
    // are if they are the same.
    uint32_t registers_end = 0;
    size_t registers_last = SIZE_MAX;
    // Whether the draw gx_pipeline was last asked for reads them: the ubershader's, and any whose shader adds the LOD bias.
    bool needs_registers() const { return !chosen_specialized || !gpu.sampler_lod_bias; }
    void place_registers(const gx::States& states, Buffer& to, std::vector<StateParts>& at, size_t i) {
        constexpr auto part = kPart[kPartRegisters];
        if (registers_last != SIZE_MAX && states.same(i, registers_last, part.first, part.blocks)) {
            at[i].at[kPartRegisters] = at[registers_last].at[kPartRegisters];
            return;
        }
        auto* const out = static_cast<uint8_t*>(to.mapped) + registers_end;
        for (size_t b = 0; b < part.blocks; ++b) copy_block<gx::States::kBlock>(out + b * gx::States::kBlock, states.block(i, part.first + b));
        at[i].at[kPartRegisters] = std::exchange(registers_end, registers_end + part.bytes());
        registers_last = i;
    }
    // The same of `blended` (interp's: the frame's states with matrices, lights and projections of its own).
    // Only what the vertex shader reads: the pixel's part, never blended, is the frame's own (states_descriptors).
    std::vector<gx::State> blended;
    void pack_blended(const gx::States& states, Buffer& to, std::vector<StateParts>& at) {
        const size_t n = blended.size();
        at.resize(n);
        ensure(to, std::max<size_t>(1, n) * (kPart[kPartMatrices].bytes() + kPart[kPartTransform].bytes() + kPart[kPartNormals].bytes() +
                                             kPart[kPartDual].bytes() + kPart[kPartLights].bytes()),
               VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        auto* const out = static_cast<uint8_t*>(to.mapped);
        uint32_t end = 0;
        for (size_t i = 0; i < n; ++i) {
            StateParts p = i ? at[i - 1] : StateParts{};
            for (unsigned k = 0; k < kPartPixel; ++k) {
                if (k == kPartDual && !dual_matrices(states, i)) continue;
                const auto from = [&](size_t j) { return reinterpret_cast<const uint8_t*>(&blended[j]) + kPart[k].first * gx::States::kBlock; };
                if (i && std::memcmp(from(i), from(i - 1), kPart[k].bytes()) == 0 && (k != kPartDual || dual_matrices(states, i - 1))) continue;
                std::memcpy(out + end, from(i), kPart[k].bytes());
                p.at[k] = std::exchange(end, end + kPart[k].bytes());
            }
            at[i] = p;
        }
    }
    // Where the held frame's parts go for its pictures between, each once: two states share one where they do
    // in every picture (interp::Blender::repeats; a frame that isn't blended: where the frame's do).
    void lay_out(const gx::States& states, Slot& to) {
        const size_t n = states.size();
        to.parts_at.resize(n);
        uint32_t end = 0;
        const auto place = [&](const Stretch& what) { return std::exchange(end, end + what.bytes()); };
        const auto again = [&](size_t i, unsigned k) {
            if (i == 0) return false;
            if (can_blend && k != kPartDual) return (blender.repeats(i) & (k == kPartMatrices ? interp::Blender::kMatrices : interp::Blender::kLights)) != 0;
            const Stretch what = k == kPartMatrices ? kMatricesStretch : k == kPartLights ? kLightsStretch : kPart[k];
            return states.repeats(i, what.first, what.blocks);
        };
        moved_at[0].resize(n), moved_at[1].resize(n);
        bool dual_before = false;
        for (size_t i = 0; i < n; ++i) {
            StateParts p = i ? to.parts_at[i - 1] : StateParts{};
            // (The blender writes the normals' matrices right behind the others, the projection right behind the
            // lights: each of the two is one stretch of a state here, with two parts in it.)
            if (!again(i, kPartMatrices)) p.at[kPartMatrices] = place(kMatricesStretch), p.at[kPartNormals] = p.at[kPartMatrices] + stretch_offset(kPartNormals, kMatricesStretch);
            if (!again(i, kPartLights)) p.at[kPartLights] = place(kLightsStretch), p.at[kPartTransform] = p.at[kPartLights] + stretch_offset(kPartTransform, kLightsStretch);
            const bool dual_now = states.repeats(i, kDualBlock, 1) ? dual_before : dual_matrices(states, i);
            if (dual_now && !(dual_before && again(i, kPartDual))) p.at[kPartDual] = place(kPart[kPartDual]);
            dual_before = dual_now;
            to.parts_at[i] = p;
            moved_at[0][i] = p.at[kPartMatrices], moved_at[1][i] = p.at[kPartLights];
        }
        drawing_bytes = std::max<uint32_t>(end, uint32_t(sizeof(gx::State)));
    }
    std::vector<uint32_t> moved_at[2];  // the held frame's matrices, and its lights and projections, by state (Blender::parts)
    // The frame's own states, laid out like that.
    void write_parts(const gx::States& states, const std::vector<StateParts>& at, uint8_t* out) {
        uint32_t written = 0;  // (each kind's places go up: one at or past its last is new)
        std::array<uint32_t, kParts> last;
        last.fill(UINT32_MAX);
        for (size_t i = 0; i < at.size(); ++i)
            for (const auto& [k, what] : {std::pair{unsigned{kPartMatrices}, kMatricesStretch}, std::pair{unsigned{kPartLights}, kLightsStretch},
                                          std::pair{unsigned{kPartDual}, kPart[kPartDual]}}) {
                if (at[i].at[k] == last[k] || at[i].at[k] < written) continue;
                for (size_t b = 0; b < what.blocks; ++b) copy_block<gx::States::kBlock>(out + at[i].at[k] + b * gx::States::kBlock, states.block(i, what.first + b));
                last[k] = at[i].at[k], written = at[i].at[k] + what.bytes();
            }
    }
    // The descriptors of packed states: the vertex shader's parts in `vertex`, the pixel shader's in `pixel`.
    VkDescriptorSet states_descriptors(Slot& s, VkBuffer vertex, VkBuffer pixel) {
        const VkDescriptorSet set = allocate(s, states_layout);
        VkDescriptorBufferInfo infos[kParts];
        for (unsigned k = 0; k < kParts; ++k) infos[k] = {k >= kPartPixel ? pixel : vertex, 0, kPart[k].bytes()};
        VkWriteDescriptorSet wr[2];  // (one write goes on into the next bindings only where their stages are the same)
        for (VkWriteDescriptorSet& w : wr) {
            w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = set;
            w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        }
        wr[0].descriptorCount = kPartPixel, wr[0].pBufferInfo = infos;
        wr[1].dstBinding = kPartPixel, wr[1].descriptorCount = kParts - kPartPixel, wr[1].pBufferInfo = infos + kPartPixel;
        vkUpdateDescriptorSets(gpu.device, 2, wr, 0, nullptr);
        return set;
    }
    // Those of the motion pass, of packed states in `states`.
    VkDescriptorSet motion_descriptors(Slot& s, VkBuffer states) {
        const VkDescriptorSet set = allocate(s, motion_states_layout);
        VkDescriptorBufferInfo infos[kMotionParts];
        for (unsigned k = 0; k < kMotionParts; ++k) infos[k] = {states, 0, kPart[k].bytes()};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        w.descriptorCount = kMotionParts, w.pBufferInfo = infos;
        vkUpdateDescriptorSets(gpu.device, 1, &w, 0, nullptr);
        return set;
    }
    // BP register `reg` of state i, from the frame's own memory (the GPU's is slow to read back).
    static uint32_t bp(const gx::States& states, size_t i, unsigned reg) {
        uint32_t v;
        std::memcpy(&v, states.at(i, offsetof(gx::State, bp) + reg * sizeof v), sizeof v);
        return v;
    }

    // ---- what a frame costs a GPU, in numbers that don't change with its clock (QILIN_COUNTERS=1)
    //
    // Each draw's vertices, the pixels its shader ran for and those that were kept, counted by the GPU, times
    // the instructions the driver says its shaders have. (Render_test's --costs prints them.)
    struct Counted {
        VkPipeline pipeline;
        uint32_t packet, shape, stages, textures;
        bool blended, writes_depth;
    };
    VkQueryPool counts_shaded = VK_NULL_HANDLE, counts_kept = VK_NULL_HANDLE;
    std::vector<Counted> counted;
    bool counting = false;  // this frame (count_next)
    static constexpr uint32_t kMostCounted = 4096;
    struct Figures {
        double vertex = 0, pixel = 0;  // instructions
    };
    Figures figures_of(VkPipeline p) const {
        Figures f;
        const VkPipelineInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, nullptr, p};
        uint32_t n = 0;
        if (vkGetPipelineExecutablePropertiesKHR(gpu.device, &info, &n, nullptr) != VK_SUCCESS) return f;
        std::vector<VkPipelineExecutablePropertiesKHR> parts(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR, nullptr, 0, {}, {}, 0});
        if (vkGetPipelineExecutablePropertiesKHR(gpu.device, &info, &n, parts.data()) != VK_SUCCESS) return f;
        for (uint32_t i = 0; i < n; ++i) {
            const VkPipelineExecutableInfoKHR each{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, nullptr, p, i};
            uint32_t count = 0;
            if (vkGetPipelineExecutableStatisticsKHR(gpu.device, &each, &count, nullptr) != VK_SUCCESS) continue;
            std::vector<VkPipelineExecutableStatisticKHR> stats(count, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR, nullptr, {}, {}, {}, {}});
            if (vkGetPipelineExecutableStatisticsKHR(gpu.device, &each, &count, stats.data()) != VK_SUCCESS) continue;
            static const bool all = std::getenv("MKDD_COUNTERS_ALL") != nullptr;  // (each figure the driver has)
            double instructions = 0, bytes = 0;
            for (const auto& st : stats) {
                const std::string_view name = st.name;
                const double v = st.format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR ? st.value.f64 : double(st.value.u64);
                if (all) rt::log("pipeline %s: %s %.0f (%s)", parts[i].name, st.name, v, st.description);
                if (name == "Instruction Count" || name == "Number of Instructions" || name == "Instructions" || name == "Shader Instructions") instructions = v;
                else if (name == "Binary Size" || name == "Code size" || name == "Code Size") bytes = v;
            }
            // (NVIDIA's driver only gives the size: eight bytes an instruction, and every fourth word is scheduling.)
            (parts[i].stages & VK_SHADER_STAGE_FRAGMENT_BIT ? f.pixel : f.vertex) += instructions > 0 ? instructions : bytes / 8 * 0.75;
        }
        return f;
    }
    void start_counting(VkCommandBuffer cmd) {
        counted.clear();
        if (!counts_shaded) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
            qi.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT | VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
            qi.queryCount = kMostCounted;
            check(vkCreateQueryPool(gpu.device, &qi, nullptr, &counts_shaded), "vkCreateQueryPool");
            qi.queryType = VK_QUERY_TYPE_OCCLUSION, qi.pipelineStatistics = 0;
            check(vkCreateQueryPool(gpu.device, &qi, nullptr, &counts_kept), "vkCreateQueryPool");
        }
        vkCmdResetQueryPool(cmd, counts_shaded, 0, kMostCounted);
        vkCmdResetQueryPool(cmd, counts_kept, 0, kMostCounted);
    }
    bool begin_count(VkCommandBuffer cmd, const gx::Draw& d, VkPipeline p, uint32_t packet) {
        if (!counting || counted.size() == kMostCounted) return false;
        const gx::ShapeWords w = gx::shape_words(d.shape);
        const uint32_t stages = ((w[0] >> 10) & 15) + 1;
        uint32_t fetches = (w[0] >> 16) & 7;  // the indirect ones, and each stage's
        for (uint32_t n = 0; n < stages; ++n) fetches += (w[20 + n / 2] >> (n & 1 ? 18 : 6)) & 1;
        const uint32_t q = uint32_t(counted.size());
        counted.push_back({p, packet, d.shape, stages, fetches, d.pipeline.blend != 0, d.depth_write != 0});
        vkCmdBeginQuery(cmd, counts_shaded, q, 0);
        vkCmdBeginQuery(cmd, counts_kept, q, VK_QUERY_CONTROL_PRECISE_BIT);
        return true;
    }
    void end_count(VkCommandBuffer cmd) {
        vkCmdEndQuery(cmd, counts_kept, uint32_t(counted.size() - 1));
        vkCmdEndQuery(cmd, counts_shaded, uint32_t(counted.size() - 1));
    }
    std::vector<DrawCost> take_costs() {
        vkDeviceWaitIdle(gpu.device);
        std::vector<DrawCost> all;
        std::map<VkPipeline, Figures> known;
        for (uint32_t i = 0; i < counted.size(); ++i) {
            uint64_t ran[2]{}, kept = 0;
            check(vkGetQueryPoolResults(gpu.device, counts_shaded, i, 1, sizeof ran, ran, sizeof ran, VK_QUERY_RESULT_64_BIT), "vkGetQueryPoolResults");
            check(vkGetQueryPoolResults(gpu.device, counts_kept, i, 1, sizeof kept, &kept, sizeof kept, VK_QUERY_RESULT_64_BIT), "vkGetQueryPoolResults");
            const Counted& c = counted[i];
            if (!known.contains(c.pipeline)) known[c.pipeline] = figures_of(c.pipeline);
            const Figures& f = known[c.pipeline];
            all.push_back({c.packet, c.shape, c.stages, c.textures, c.blended, c.writes_depth, ran[0], ran[1], kept, f.vertex, f.pixel});
        }
        return all;
    }

    // ---- a frame

    static constexpr VkRect2D joined(const VkRect2D& a, const VkRect2D& b) {
        if (!a.extent.width || !a.extent.height) return b;
        if (!b.extent.width || !b.extent.height) return a;
        const int32_t x0 = std::min(a.offset.x, b.offset.x), y0 = std::min(a.offset.y, b.offset.y);
        const int32_t x1 = std::max(a.offset.x + int32_t(a.extent.width), b.offset.x + int32_t(b.extent.width));
        const int32_t y1 = std::max(a.offset.y + int32_t(a.extent.height), b.offset.y + int32_t(b.extent.height));
        return {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    }
    static constexpr bool covers(const VkRect2D& outer, const VkRect2D& inner) {
        const VkRect2D both = joined(outer, inner);
        return both.offset.x == outer.offset.x && both.offset.y == outer.offset.y && both.extent.width == outer.extent.width &&
               both.extent.height == outer.extent.height;
    }
    static constexpr VkRect2D overlap(const VkRect2D& a, const VkRect2D& b) {  // (no pixels in common: an empty one)
        const int32_t x0 = std::max(a.offset.x, b.offset.x), y0 = std::max(a.offset.y, b.offset.y);
        const int32_t x1 = std::min(a.offset.x + int32_t(a.extent.width), b.offset.x + int32_t(b.extent.width));
        const int32_t y1 = std::min(a.offset.y + int32_t(a.extent.height), b.offset.y + int32_t(b.extent.height));
        if (x1 <= x0 || y1 <= y0) return {};
        return {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    }

    // ---- a held frame's own picture, left for later
    // With pictures between frames the frame itself is hardly ever shown: what is shown are its draws again
    // (draw_picture), so its own picture, the largest pass of the frame, was drawn for nobody. When it is
    // kept for pictures between, and its last copy clears what it copies, only what its other copies read
    // is drawn: each draw where a later copy (a texture, the depths the game asks for) reads the EFB, and
    // not at all where none does. Its own picture is made when somebody asks for it (picture_at).
    bool leave_own = false;              // render_held to render: this frame's may be left
    bool leaving = false;                // it is being left
    bool own_left = false;               // the held frame's hasn't been made
    std::vector<VkRect2D> left_rects;    // a draw each: where it is drawn
    std::vector<uint8_t> left_color;     // ... and whether anybody reads its colour (else its depth alone is written)
    struct Read {
        VkRect2D at;
        bool color;
    };
    std::vector<Read> left_reads;        // what the copies read, in order
    size_t left_color_until = 0;         // the first packet from which on nobody reads the EFB's colour
    std::vector<uint32_t> xfbs_left;     // frame buffers whose newest picture was left out
    uint32_t own_made = 0;               // the frame buffer whose left picture was made last
    static bool can_leave(const gx::Frame& f) {
        static const bool on = [] { const char* e = std::getenv("MKDD_LEAVE_OWN"); return !e || *e != '0'; }();
        if (!on || f.captured || f.packets.empty() || f.packets.back().kind != gx::Packet::kCopy || f.packets.back().index + 1 != f.copies.size()) return false;
        const gx::Copy& last = f.copies.back();
        if (!last.to_xfb || !last.clear || !last.clear_color || !last.clear_alpha || !last.clear_depth) return false;
        return std::none_of(f.copies.begin(), f.copies.end() - 1, [](const gx::Copy& c) { return c.to_xfb; });
    }
    void plan_left(const gx::Frame& f) {
        left_rects.assign(f.draws.size(), {});
        left_color.assign(f.draws.size(), 0);
        left_reads.clear();
        left_color_until = 0;
        for (const gx::Packet& pk : f.packets) {
            if (pk.kind != gx::Packet::kCopy || f.copies[pk.index].to_xfb) continue;
            const int32_t* s = f.copies[pk.index].src;
            const int32_t around[4] = {s[0] - 2, s[1] - 2, s[2] + 4, s[3] + 4};  // (its filters read the lines beside it)
            left_reads.push_back({efb_rect(around), !f.copies[pk.index].from_depth});
        }
        const VkRect2D cleared = efb_rect(f.copies.back().src);
        size_t passed = 0;
        const int32_t* same = nullptr;
        VkRect2D r{};
        bool color = false;
        for (size_t n = 0; n < f.packets.size(); ++n) {
            const gx::Packet& pk = f.packets[n];
            if (pk.kind == gx::Packet::kCopy) {
                if (passed < left_reads.size() && left_reads[passed].color) left_color_until = n + 1;
                ++passed, same = nullptr;
                continue;
            }
            const gx::Draw& d = f.draws[pk.index];
            if (!same || std::memcmp(d.scissor, same, sizeof d.scissor) != 0) {
                same = d.scissor;
                const VkRect2D whole = d.scissor[2] > 0 && d.scissor[3] > 0 ? efb_rect(d.scissor) : VkRect2D{};
                if (covers(cleared, whole)) {
                    r = {}, color = false;
                    for (size_t i = passed; i < left_reads.size(); ++i) {
                        const VkRect2D read = overlap(whole, left_reads[i].at);
                        if (read.extent.width) r = joined(r, read), color |= left_reads[i].color;
                    }
                } else {
                    r = whole, color = true;  // (outside what the last copy clears a frame to come may still read it)
                }
            }
            if (color && !covers(cleared, r)) left_color_until = n + 1;
            if (!color && !(d.depth_test && d.depth_write)) continue;  // (it changes nothing anybody reads: not drawn)
            left_rects[pk.index] = r, left_color[pk.index] = color;
        }
    }
    // The held frame's own picture, now: its draws again at phase 1, the frame as it was recorded.
    void make_own() {
        if (!std::exchange(own_left, false) || !held || !can_replay) return;
        const uint32_t dest = held->copies.back().dest & 0x1FFFFFFFu;
        if (draw_picture(1.0f, xfbs[dest])) own_made = dest, std::erase(xfbs_left, dest);
    }
    const Image* picture_at(uint32_t address) {
        address &= 0x1FFFFFFFu;
        if (std::find(xfbs_left.begin(), xfbs_left.end(), address) != xfbs_left.end()) {
            make_own();
            // (An older frame's, never made: the newest that was, rather than what that frame buffer showed before.)
            if (std::find(xfbs_left.begin(), xfbs_left.end(), address) != xfbs_left.end()) address = own_made;
        }
        const auto it = xfbs.find(address);
        return it == xfbs.end() || !it->second.image ? nullptr : &it->second;
    }

    // A pass into the EFB over `area`. The clears: that attachment starts as the value, not from memory;
    // the keeps: it is written back. With multisampling, into the samples, and what efb_resolve
    // says is resolved at the end.
    // `blind`: the colour there was is of no use to anybody.
    // `depth_used`: whether any draw of the pass may test the depth or write it.
    void begin_pass(VkCommandBuffer cmd, const VkRect2D& area, const gx::Copy* clear_color, const gx::Copy* clear_depth, bool keep_color,
                    bool keep_depth, DepthUse depth_used = {}, bool blind = false) {
        // Depth nothing writes is kept by leaving memory as it is; what nothing tests or keeps needn't be read.
        const bool depth_same = keep_depth && !clear_depth && !depth_used.written;
        const bool depth_unread = !keep_depth && !clear_depth && !depth_used.tested && !(efb_resolve & kResolveDepth);
        const bool ms = samples > 1;
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = ms ? efb_ms.view : efb.view;
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = blind ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : clear_color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        color.storeOp = keep_color ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        if (clear_color)
            for (int i = 0; i < 4; ++i) color.clearValue.color.float32[i] = float(clear_color->clear_rgba[i]) / 255.0f;
        VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depth.imageView = ms ? (stencil ? efb_depth_ms_rt : efb_depth_ms.view) : stencil ? efb_depth_rt : efb_depth.view;
        depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        depth.loadOp = clear_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : depth_unread ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = depth_same ? VK_ATTACHMENT_STORE_OP_NONE : keep_depth ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        if (clear_depth) depth.clearValue.depthStencil.depth = float(clear_depth->clear_z) / 16777216.0f;
        if (ms && (efb_resolve & kResolveColor)) {
            color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            color.resolveImageView = efb.view;
            color.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        if (ms && (efb_resolve & kResolveDepth)) {  // (SAMPLE_ZERO, which every device allows for the stencil too)
            depth.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
            depth.resolveImageView = stencil ? efb_depth_rt : efb_depth.view;
            depth.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        // The stencil's marks (begin_mark) are for one draw each: none outlives its pass.
        // Its samples resolved but not stored made an Apple M1's copies and peeks of the depth read old values,
        // so it isn't resolved (nothing reads it), or where the depth can't be resolved alone, it is stored as
        // the depth is.
        VkRenderingAttachmentInfo marks = depth;
        if (depth_resolves_alone) marks.resolveMode = VK_RESOLVE_MODE_NONE, marks.resolveImageView = VK_NULL_HANDLE;
        marks.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        if (marks.resolveMode == VK_RESOLVE_MODE_NONE) marks.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        marks.clearValue.depthStencil.stencil = 0;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = area;
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        ri.pDepthAttachment = &depth;
        if (stencil) ri.pStencilAttachment = &marks;
        // Metal's passes know no area (MoltenVK 1.4.2): one over a part of the EFB loads and stores all of it, clears
        // that part inside, and resolves all of it. So wherever the resolved EFB isn't behind the samples it has to
        // be what they give. MKDD_EFB_PASSES=metal does the same on any GPU, to test that.
        static const bool as_metal = [] { const char* e = std::getenv("MKDD_EFB_PASSES"); return e && std::strcmp(e, "metal") == 0; }();
        const VkRect2D all{{0, 0}, {efb.width, efb.height}};
        std::array<VkClearAttachment, 2> clears_inside;
        uint32_t inside = 0;
        if (as_metal && !covers(area, all)) {
            ri.renderArea = all;
            if (clear_color) clears_inside[inside++] = {VK_IMAGE_ASPECT_COLOR_BIT, 0, color.clearValue};
            if (clear_depth) clears_inside[inside++] = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, depth.clearValue};
            color.loadOp = depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            color.storeOp = depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        }
        vkCmdBeginRendering(cmd, &ri);
        if (inside) {
            const VkClearRect part{area, 0, 1};
            vkCmdClearAttachments(cmd, inside, clears_inside.data(), 1, &part);
        }
        stencil_valid = false;
        stencil_ref = 0;
        pass_area = area;
        in_pass = true;
        if (ms) {
            const auto drawn = [&](VkRect2D& behind, bool resolved) {
                if (!resolved) behind = joined(behind, area);
                else if (covers(area, behind)) behind = {};
            };
            drawn(color_behind, efb_resolve & kResolveColor);
            if (!depth_same || (efb_resolve & kResolveDepth)) drawn(depth_behind, efb_resolve & kResolveDepth);
        }
        const uint64_t bytes = uint64_t{area.extent.width} * area.extent.height * 4 * samples;  // (colour or depth)
        ++pass_count, ++passes_begun;
        pass_read += bytes * ((clear_color || blind ? 0u : 1u) + (clear_depth || depth_unread ? 0u : 1u));
        pass_written += bytes * ((keep_color ? 1u : 0u) + (keep_depth && !depth_same ? 1u : 0u));
    }
    void begin_efb(VkCommandBuffer cmd) { begin_pass(cmd, {{0, 0}, {efb.width, efb.height}}, nullptr, nullptr, true, true); }
    void end_efb(VkCommandBuffer cmd) {
        if (in_pass) vkCmdEndRendering(cmd);
        in_pass = false;
    }
    // The pass for the draws from packet `at` of `f` to the next copy or conversion (none: only
    // for what is owed), over their scissors and what is owed. (Its state is all still to be set.)
    void begin_planned(VkCommandBuffer cmd, const gx::Frame* f, size_t at) {
        const VkRect2D cleared = owed ? efb_rect(owed->src) : VkRect2D{};
        VkRect2D area = joined(cleared, behind());
        const gx::Copy* next = nullptr;  // the copy that ends it
        DepthUse use{false, false};
        for (size_t i = at; f && i < f->packets.size(); ++i) {
            const gx::Packet& pk = f->packets[i];
            if (pk.kind == gx::Packet::kDraw) {
                const gx::Draw& d = f->draws[pk.index];
                if (d.scissor[2] > 0 && d.scissor[3] > 0) area = joined(area, leaving ? left_rects[pk.index] : efb_rect(d.scissor));
                use.tested |= d.depth_test != 0, use.written |= d.depth_test && d.depth_write;
                continue;
            }
            if (pk.kind == gx::Packet::kCopy) next = &f->copies[pk.index];
            break;
        }
        if (!area.extent.width || !area.extent.height) area = {{0, 0}, {1, 1}};  // (draws of no pixels: a pass takes one at least)
        const bool whole = owed && covers(cleared, area);
        const gx::Copy* const color = whole && owed->clear_color && owed->clear_alpha ? &*owed : nullptr;
        const gx::Copy* const depth = whole && owed->clear_depth ? &*owed : nullptr;
        if (owed && owed->clear_depth && !depth) use = {};  // (cleared in part, inside the pass)
        // What the next copy clears before anything else reads it needn't be written back, but
        // for what the copy itself reads (with multisampling it reads what is resolved, not the samples).
        const bool ends = next && next->clear && covers(efb_rect(next->src), area), depth_copy = next && next->from_depth && !next->to_xfb;
        const bool reads_depth = depth_copy && samples == 1, reads_color = !depth_copy && samples == 1;
        // (A frame whose own picture is left, past the last look at its colours: neither loaded nor stored.)
        const bool blind = leaving && f && at >= left_color_until && covers(efb_rect(f->copies.back().src), area);
        begin_pass(cmd, area, color, depth, !blind && !(ends && next->clear_color && next->clear_alpha && !reads_color),
                   !(ends && next->clear_depth && !reads_depth), use, blind);
        if (!owed) return;
        gx::Copy rest = *owed;  // what the pass couldn't begin with
        if (color) rest.clear_color = rest.clear_alpha = false;
        if (depth) rest.clear_depth = false;
        owed.reset();
        clear_now(cmd, rest);
    }
    // Where what efb_resolve says to resolve is behind the samples (planned passes only: others are whole).
    // One rectangle around it all is enough, though a pass may have left its samples unwritten (begin_planned),
    // which mustn't be resolved again before their clear: a pass that resolves takes in all of this, so
    // nothing of what it resolves is behind after it, and that clear is owed to the very next pass (or, in a
    // frame whose own picture is left out, comes with the last copy, before anything reads there).
    VkRect2D behind() const {
        if (samples == 1 || !lazy) return {};
        return joined(efb_resolve & kResolveColor ? color_behind : VkRect2D{}, efb_resolve & kResolveDepth ? depth_behind : VkRect2D{});
    }
    // The clear owed, done, and the samples resolved where they aren't: before something other than
    // a planned pass reads the EFB. `reads`: what of it that something reads (kResolve...; efb_resolve is
    // the next pass's already, and to resolve that here would take a pass more).
    void settle(VkCommandBuffer cmd, unsigned reads) {
        const unsigned next = efb_resolve;
        if (samples > 1 && next != kResolveAll) efb_resolve = reads;
        if (owed || behind().extent.width) {
            end_efb(cmd);
            begin_planned(cmd, nullptr, 0);
            end_efb(cmd);
            pixel_barrier(cmd);
        }
        efb_resolve = next;
    }
    // The stencil's state for the draws that follow (GX pipelines and clears, where the EFB has
    // a stencil): off, or a draw marking the pixels it writes with `ref`, or the second pass
    // writing where they are marked.
    enum class Stencil { kOff, kMark, kMarked };
    void set_stencil(VkCommandBuffer cmd, Stencil how, uint32_t ref) {
        if (!stencil) return;
        vkCmdSetStencilTestEnable(cmd, how != Stencil::kOff);
        const VkStencilFaceFlags both = VK_STENCIL_FACE_FRONT_AND_BACK;
        if (how == Stencil::kMarked) vkCmdSetStencilOp(cmd, both, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_EQUAL);
        else vkCmdSetStencilOp(cmd, both, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS);
        vkCmdSetStencilReference(cmd, both, ref);
        vkCmdSetStencilCompareMask(cmd, both, 0xFF);
        vkCmdSetStencilWriteMask(cmd, both, how == Stencil::kMark ? 0xFFu : 0u);
        stencil_valid = how == Stencil::kOff;
    }
    // A draw with GX's constant destination alpha and a blend by source alpha, without dual-source
    // blending: it was drawn marking its pixels with the next mark (begin_mark, before it); now
    // its constant alpha goes into exactly those, over the alpha the blend left. Rounded as the
    // shader rounds it. (Inside the EFB's rendering; the state after is for set_stencil.)
    uint32_t begin_mark(VkCommandBuffer cmd) {
        if (stencil_ref == 255) {  // the pass's marks have run out: start again (it began with none)
            VkClearAttachment a{VK_IMAGE_ASPECT_STENCIL_BIT, 0, {}};
            a.clearValue.depthStencil = {0.0f, 0};
            const VkClearRect r{pass_area, 0, 1};
            vkCmdClearAttachments(cmd, 1, &a, 1, &r);
            stencil_ref = 0;
        }
        set_stencil(cmd, Stencil::kMark, ++stencil_ref);
        return stencil_ref;
    }
    void constant_alpha_pass(VkCommandBuffer cmd, const gx::States& states, const gx::Draw& d, const VkRect2D& scissor) {
        const VkPipeline alone = clear_pipeline(8u);  // (alpha alone, no blending)
        if (!alone) return;  // (refused: the pixels keep their own alpha)
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, alone);
        set_stencil(cmd, Stencil::kMarked, stencil_ref);
        vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
        vkCmdSetDepthTestEnable(cmd, VK_FALSE);
        vkCmdSetDepthWriteEnable(cmd, VK_FALSE);
        vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_ALWAYS);
        vkCmdSetPrimitiveTopology(cmd, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
        const VkViewport vp{0, 0, float(efb.width), float(efb.height), 0, 1};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        const uint32_t a = bp(states, d.state, 0x42) & 0xFF;
        const bool rgba6 = (bp(states, d.state, 0x43) & 7) == 1 && !true_color;
        FullscreenPush q{};
        q.color[3] = rgba6 ? float(a >> 2) / 63.0f : float(a) / 255.0f;
        vkCmdPushConstants(cmd, clear_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof q, &q);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    // How a draw blends, as drawn here: its pipeline key (with dual-source blending, factors of
    // the second output where GX's constant alpha meets a blend by source alpha), the shader's
    // flags, and whether its constant alpha needs the second pass.
    // What becomes of a draw's pixels after the TEV, for gx.frag's OUT_ bits: whether there is fog, its projection
    // and curve and its range adjustment, the EFB's six bits, their dither, the constant alpha. Worked out once
    // here, not from five registers for each pixel.
    static uint32_t output_word(const gx::States& states, size_t state) {
        const uint32_t fog = bp(states, state, 0xF1);
        uint32_t word = 0;
        if (fog & 0xE00000u) word = ((fog >> 20) & 0xFu) | (((bp(states, state, 0xE8) >> 10) & 1u) << 4);
        if ((bp(states, state, 0x43) & 7u) == 1u) word |= 0x20u | (((bp(states, state, 0x41) >> 2) & 1u) << 6);
        const uint32_t alpha = bp(states, state, 0x42);
        return word | (((alpha >> 8) & 1u) << 7) | (alpha & 0xFFu) << 8;  // (and that alpha itself)
    }
    struct DrawBlend {
        gx::PipelineKey key;
        uint32_t flags;
        bool second_pass;
    };
    DrawBlend draw_blend(const gx::States& states, const gx::Draw& d) const {
        DrawBlend b{d.pipeline, output_word(states, d.state) << 16, false};
        const auto reads_src_alpha = [](uint8_t factor) { return factor == VK_BLEND_FACTOR_SRC_ALPHA || factor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; };
        if (d.pipeline.blend && (reads_src_alpha(d.pipeline.src) || reads_src_alpha(d.pipeline.dst))) {
            b.flags |= 1u;
            const bool constant = ((bp(states, d.state, 0x42) >> 8) & 1) && (d.pipeline.write_mask & 8);
            if (constant && dual) {
                const auto second = [](uint8_t& factor) {
                    if (factor == VK_BLEND_FACTOR_SRC_ALPHA) factor = VK_BLEND_FACTOR_SRC1_ALPHA;
                    else if (factor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA) factor = VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
                };
                second(b.key.src), second(b.key.dst);
                b.flags |= 0x200u;
            } else if (constant && stencil && d.pipeline.depth_out != 2) {
                b.second_pass = true;
            } else if (constant) {
                static bool said = false;
                approximated(said, d.pipeline.depth_out == 2 ? "a constant alpha with blending by source alpha and Z before texturing isn't written: this GPU has no dual-source blending"
                                                             : "a constant alpha with blending by source alpha isn't written: this GPU has neither dual-source blending nor a stencil format");
            }
        }
        if (d.pipeline.logic && !gpu.logic_op) b.flags |= kLogicBlend[d.pipeline.logic - 1u].help << 4;
        if (true_color) b.flags |= 0x100u;
        if (!gpu.sampler_lod_bias) b.flags |= shader_lod_bias();
        return b;
    }

    // Whether a draw gives every pixel of its scissor one colour and one depth, whatever they were: then `c`
    // clears them the same. The game empties the EFB like that each frame (JFWDisplay::clearEfb: a picture-wide
    // quad with a constant colour and a depth from a texture of one texel, over and over), which as a draw had
    // the costliest pixel shader of a race run for the whole picture, writing the depth from the shader.
    // To the last bit what the shader (gx.frag) and the vertices (state.glsl's clip_position) make of it, and
    // only where nothing is left open: anything out of the ordinary is drawn.
    bool clears(const gx::Frame& f, const gx::Draw& d, const VkViewport& vp, gx::Copy& c) const {
        const gx::PipelineKey& k = d.pipeline;
        if (k.topology != 0 || k.blend || k.logic || k.write_mask != 0xF || k.depth_out != 1 || !d.depth_test || !d.depth_write ||
            d.depth_func != VK_COMPARE_OP_ALWAYS || d.index_count != 6 || d.direct > 1)
            return false;
        const auto reg = [&](unsigned n) { return bp(f.states, d.state, n); };
        // One stage giving C0, no fog, an alpha test that lets everything pass, a Z texture in the depth's place.
        const uint32_t test = reg(0xF3) >> 16, z_mode = reg(0xF5), order = reg(0x28);
        if (((reg(0x00) >> 10) & 0xFu) != 0 || (reg(0xC0) & 0xFFFFFFu) != 0x08FFF2u || (reg(0xC1) & 0xFFFFFFu) != 0x08FF90u || (reg(0xF1) & 0xE00000u) != 0 ||
            (test & 0x3Fu) != 0x3Fu || ((test >> 6) & 3u) > 1 || ((z_mode >> 2) & 3u) != 2 || (z_mode & 3u) == 3 || !(order & 0x40u))
            return false;
        const int32_t id = d.textures[order & 7u];
        const auto it = id >= 0 ? textures.find(id) : textures.end();
        if (it == textures.end() || it->second.only < 0) return false;
        const uint32_t texel = uint32_t(it->second.only), red = texel & 0xFFu, green = (texel >> 8) & 0xFFu, blue = (texel >> 16) & 0xFFu, a = texel >> 24;
        const uint32_t format = z_mode & 3u;
        const uint32_t z = ((format == 0 ? a : format == 1 ? red | a << 8 : red << 16 | green << 8 | blue) + (reg(0xF4) & 0xFFFFFFu)) & 0xFFFFFFu;
        const float depth = float(z) / 16777216.0f;
        if (k.no_clip && (depth < vp.minDepth || depth > vp.maxDepth)) return false;  // (held in the range there)

        // Its two triangles: the halves of an upright rectangle over the whole scissor.
        std::array<std::array<float, 2>, 6> at;
        float projection[4][4], centre[4];
        f.states.read(d.state, offsetof(gx::State, projection), sizeof projection, projection);
        f.states.read(d.state, offsetof(gx::State, pixel_center), sizeof centre, centre);
        for (uint32_t i = 0; i < 6; ++i) {
            uint32_t v = d.first_index + i;
            if (!d.direct) {
                if (v < f.kept_indices || v - f.kept_indices >= f.indices.size()) return false;
                v = f.indices.data()[v - f.kept_indices];
            }
            float p[3];
            uint32_t row;
            const auto take = [&](const auto& vertices, uint32_t kept) {
                if (v < kept || v - kept >= vertices.size()) return false;
                std::memcpy(p, vertices.data()[v - kept].pos, sizeof p);
                row = vertices.data()[v - kept].matrices[0] & 0xFFu;
                return true;
            };
            if (!(k.small_vertices == gx::kLayoutTiny ? take(f.tiny, f.kept_tiny) : k.small_vertices == gx::kLayoutSmall ? take(f.small, f.kept_small) : take(f.vertices, 0)))
                return false;
            const auto by = [](const float* m, const float* q) { return m[0] * q[0] + m[1] * q[1] + m[2] * q[2] + m[3]; };
            float eye[3], out[4];
            for (uint32_t n = 0; n < 3; ++n) {
                float m[4];
                f.states.read(d.state, offsetof(gx::State, posmtx) + ((row + n) & 63u) * sizeof m, sizeof m, m);
                eye[n] = by(m, p);
            }
            for (uint32_t n = 0; n < 4; ++n) out[n] = by(projection[n], eye);
            const float w = out[3], deep = w * centre[3] - out[2] * centre[2];
            if (!(w > 0.0f) || !(deep >= 0.0f && deep <= w)) return false;  // (cut at a plane, or nearly)
            const float x = (centre[0] < 0.0f ? -out[0] : out[0]) / w - std::abs(centre[0]), y = (centre[1] < 0.0f ? -out[1] : out[1]) / w - std::abs(centre[1]);
            at[i] = {vp.x + (x + 1.0f) * 0.5f * vp.width, vp.y + (y + 1.0f) * 0.5f * vp.height};
            if (!std::isfinite(at[i][0]) || !std::isfinite(at[i][1])) return false;
        }
        float low[2] = {at[0][0], at[0][1]}, high[2] = {at[0][0], at[0][1]};
        for (const auto& q : at)
            for (size_t n = 0; n < 2; ++n) low[n] = std::min(low[n], q[n]), high[n] = std::max(high[n], q[n]);
        unsigned missing[2] = {6, 6};  // (of the corners 0 to 3, the one each triangle hasn't)
        for (size_t t = 0; t < 2; ++t) {
            unsigned seen = 0;
            for (size_t i = 0; i < 3; ++i) {
                const auto& q = at[3 * t + i];
                if ((q[0] != low[0] && q[0] != high[0]) || (q[1] != low[1] && q[1] != high[1])) return false;
                const unsigned corner = (q[0] == high[0] ? 1u : 0u) | (q[1] == high[1] ? 2u : 0u);
                if (seen & (1u << corner)) return false;
                seen |= 1u << corner, missing[t] -= corner;
            }
            const auto &q0 = at[3 * t], &q1 = at[3 * t + 1], &q2 = at[3 * t + 2];
            const float turn = (q1[0] - q0[0]) * (q2[1] - q0[1]) - (q2[0] - q0[0]) * (q1[1] - q0[1]);
            if (d.cull & (turn > 0.0f ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT)) return false;  // (clockwise is the front)
        }
        if ((missing[0] ^ missing[1]) != 3) return false;
        const VkRect2D r = efb_rect(d.scissor);
        const float inside = samples > 1 ? 0.03f : 0.4f;  // (a pixel's middle is half a one from its edge, a sample a sixteenth)
        const float x0 = float(r.offset.x), y0 = float(r.offset.y), x1 = x0 + float(r.extent.width), y1 = y0 + float(r.extent.height);
        if (std::max(low[0], vp.x) > x0 + inside || std::max(low[1], vp.y) > y0 + inside || std::min(high[0], vp.x + vp.width) < x1 - inside ||
            std::min(high[1], vp.y + vp.height) < y1 - inside)
            return false;

        // The colour as the EFB keeps it, by gx.frag's last lines.
        const uint32_t word = output_word(f.states, d.state), alpha = reg(0x42);
        int32_t c0[4];
        f.states.read(d.state, offsetof(gx::State, tev_regs) + sizeof c0, sizeof c0, c0);
        const bool six = !true_color && (word & 0x20u);
        c = {};
        for (size_t n = 0; n < 4; ++n) {
            int32_t v = std::clamp(c0[n], 0, 255);
            if (n == 3) v = (alpha & 0x100u) ? int32_t(alpha & 0xFFu) : v == 1 ? 0 : v;
            if (six) {
                if (n < 3 && (word & 0x40u) && ((v + 3 - (v >> 6)) >> 2) != v >> 2) return false;  // (dithered: not one colour)
                v = ((v >> 2) * 255 + 31) / 63;
            }
            c.clear_rgba[n] = uint8_t(v);
        }
        std::copy(std::begin(d.scissor), std::end(d.scissor), std::begin(c.src));
        c.clear = c.clear_color = c.clear_alpha = c.clear_depth = true;
        c.clear_z = z;
        return true;
    }

    // Everything before, before everything after, with any layout updates needed at the same boundary.
    static void barrier(VkCommandBuffer cmd, std::span<const VkImageMemoryBarrier2> images = {}) {
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.memoryBarrierCount = 1;
        d.pMemoryBarriers = &mb;
        d.imageMemoryBarrierCount = static_cast<uint32_t>(images.size());
        d.pImageMemoryBarriers = images.data();
        vkCmdPipelineBarrier2(cmd, &d);
    }
    // The same between passes, where only pixels wait for pixels: nothing a vertex shader reads is
    // written by the GPU. A tiled GPU works on a pass's vertices while it still draws the pixels of
    // the ones before; a barrier that also holds back the vertices (ALL_COMMANDS) makes it stop for
    // each, and leaves it idle between them. `also_from`, `also_to`: other stages on either side.
    static constexpr VkPipelineStageFlags2 kPixels = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                                     VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    static constexpr VkPipelineStageFlags2 kCopies = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    static VkImageMemoryBarrier2 between_stages(VkImageMemoryBarrier2 b, VkPipelineStageFlags2 from, VkPipelineStageFlags2 to) {
        b.srcStageMask = from, b.dstStageMask = to;
        return b;
    }
    static void pixel_barrier(VkCommandBuffer cmd, std::span<const VkImageMemoryBarrier2> images = {}, VkPipelineStageFlags2 also_from = 0,
                              VkPipelineStageFlags2 also_to = 0) {
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mb.srcStageMask = kPixels | also_from;
        mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        mb.dstStageMask = kPixels | also_to;
        mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.memoryBarrierCount = 1;
        d.pMemoryBarriers = &mb;
        d.imageMemoryBarrierCount = static_cast<uint32_t>(images.size());
        d.pImageMemoryBarriers = images.data();
        vkCmdPipelineBarrier2(cmd, &d);
    }

    // What all texels of a small texture are, or -1 (Spare::only).
    static int64_t only_texel(std::span<const uint8_t> pixels) {
        if (pixels.size() < 4 || pixels.size() > 4096) return -1;
        uint32_t first;
        std::memcpy(&first, pixels.data(), 4);
        for (size_t i = 4; i + 4 <= pixels.size(); i += 4)
            if (std::memcmp(pixels.data() + i, &first, 4) != 0) return -1;
        return int64_t{pixels[0]} | int64_t{pixels[1]} << 8 | int64_t{pixels[2]} << 16 | int64_t{pixels[3]} << 24;
    }
    // A texture's bytes in the staging buffer, to a multiple of four (a copy's alignment).
    static VkDeviceSize room_for(const gx::Texture& t, Texels texels) { return (t.pixels().size() / 4 * kTexelBytes[size_t(texels)] + 3) & ~VkDeviceSize{3}; }
    static constexpr VkDeviceSize kSmallStaging = VkDeviceSize{4} << 20;
    std::span<const VkImageMemoryBarrier2> upload(VkCommandBuffer cmd, Slot& s, const std::vector<gx::Texture>& list) {
        if (list.empty()) return {};
        VkDeviceSize total = 0;
        upload_texels.clear();
        for (const auto& t : list) {
            upload_texels.push_back(texels_of(t.pixels()));
            total += room_for(t, upload_texels.back());
        }
        if (!total) return {};
        // (Four megabytes for most frames; what a course's load brings at once goes into one large buffer, lent to
        // the slot for this frame. Growing the slot's own took one buffer freed and another made and mapped in the
        // middle of the frame.)
        const rt::flight::Scope uploading(kTexturesStage);
        Buffer& staging = total > kSmallStaging ? s.large : s.staging;
        if (total > kSmallStaging) {
            if (!large_spare.buffer) large_spare = keeper.take(&large_spare, 1);
            s.large = std::exchange(large_spare, {});
            large_used = frames;
            if (s.large.size < total) {
                const rt::flight::Scope making(kBufferStage);
                keeper.give_back(s.large);
                s.large = Buffer::host_visible(gpu, total + total / 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            }
        } else {
            ensure(s.staging, kSmallStaging, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0);
        }
        upload_barriers.clear();
        upload_barriers.reserve(list.size());
        VkDeviceSize at = 0;
        upload_short.assign(list.size(), false);
        for (size_t i = 0; i < list.size(); ++i) {
            const gx::Texture& t = list[i];
            put_texels(static_cast<uint8_t*>(staging.mapped) + at, t.pixels(), upload_texels[i]);
            at += room_for(t, upload_texels[i]);
            Image im = obtain(t.width, t.height, t.levels, kUploaded, true, upload_texels[i], true);
            if (!im.image) {
                // The game goes on with one colour in the texture's place: it ended here. (Until it is sent again.)
                static bool said = false;
                if (!std::exchange(said, true)) rt::log("render: no graphics memory for a texture of %ux%u: one colour in its place (said once)", t.width, t.height);
                upload_short[i] = true;
                im = obtain(1, 1, 1, kUploaded, true, upload_texels[i]);
            }
            upload_barriers.push_back(between_stages(host::image_barrier(im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL),
                                                     kPixels | kCopies, kCopies));
            const Spare fresh{im, kUploaded, 0, t.lod_shift, only_texel(t.pixels())};
            const auto [it, inserted] = textures.try_emplace(t.id, fresh);
            if (!inserted) {
                s.garbage.push_back(it->second);
                it->second = fresh;
            }
        }
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = static_cast<uint32_t>(upload_barriers.size());
        dep.pImageMemoryBarriers = upload_barriers.data();
        vkCmdPipelineBarrier2(cmd, &dep);

        // The mip chain has at most one level per bit in the dimensions.
        std::array<VkBufferImageCopy, sizeof(uint32_t) * 8> regions;
        at = 0;
        for (size_t i = 0; i < list.size(); ++i) {
            const auto& t = list[i];
            VkImageMemoryBarrier2& b = upload_barriers[i];
            VkDeviceSize off = at;
            const uint32_t levels = upload_short[i] ? 1u : t.levels;
            for (uint32_t l = 0, w = upload_short[i] ? 1u : t.width, h = upload_short[i] ? 1u : t.height; l < levels; ++l, w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
                VkBufferImageCopy& r = regions[l];
                r = {};
                r.bufferOffset = off;
                r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
                r.imageExtent = {w, h, 1};
                off += VkDeviceSize(w) * h * kTexelBytes[size_t(upload_texels[i])];
            }
            vkCmdCopyBufferToImage(cmd, staging.buffer, b.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, levels, regions.data());
            b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            b = between_stages(b, kCopies, kPixels);
            at += room_for(t, upload_texels[i]);
        }
        keeper.reserve_images();
        return upload_barriers;
    }

    // (A slot's: the states' sets and those the copies read by.)
    VkDescriptorPool descriptor_pool(uint32_t sets = 260, uint32_t images = 256, uint32_t state_sets = 4) const {
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, images},
                                              {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, state_sets * kParts}};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = sets;
        dpi.poolSizeCount = state_sets ? 2 : 1;
        dpi.pPoolSizes = sizes;
        VkDescriptorPool pool;
        check(vkCreateDescriptorPool(gpu.device, &dpi, nullptr, &pool), "vkCreateDescriptorPool");
        return pool;
    }
    void reset_descriptors(Slot& s) {
        check(vkResetDescriptorPool(gpu.device, s.descriptors, 0), "vkResetDescriptorPool");
        for (size_t i = 0; i < s.more_used; ++i) check(vkResetDescriptorPool(gpu.device, s.more_descriptors[i], 0), "vkResetDescriptorPool");
        s.more_used = 0;
        s.copies_bound = 0;
    }

    VkDescriptorSet allocate(Slot& s, VkDescriptorSetLayout layout) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = s.more_used ? s.more_descriptors[s.more_used - 1] : s.descriptors;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        VkDescriptorSet set;
        // A pool used up (a frame with more than 256 copies): the next one. (Another
        // answer isn't the pool's doing: a driver out of memory was asked again with 15 more pools, and
        // "out of descriptor sets" was what the player was told.)
        for (VkResult r; (r = vkAllocateDescriptorSets(gpu.device, &ai, &set)) != VK_SUCCESS;) {
            if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) check(r, "vkAllocateDescriptorSets");
            if (s.more_used == s.more_descriptors.size()) {
                s.more_descriptors.push_back(descriptor_pool());  // (as many as the frame asks for: 4,096 copies ended the game)
                if (std::has_single_bit(s.more_descriptors.size())) rt::log("render: a frame needs more descriptor sets: %zu pools of them", s.more_descriptors.size() + 1);
            }
            ai.descriptorPool = s.more_descriptors[s.more_used++];
        }
        return set;
    }

    // The EFB's picture read as the other pixel format (gx::Packet::kConvert): drawn from
    // the EFB into its twin by the copy shader, pixel for pixel, and the twin is the EFB from
    // then on. (In the middle of the EFB's rendering, like a copy.) With multisampling, from
    // the resolved EFB into every sample of efb_ms (each pixel's converted average).
    void convert(VkCommandBuffer cmd, Slot& s, uint32_t kind) {
        settle(cmd, kResolveColor);
        end_efb(cmd);
        pixel_barrier(cmd);
        const bool ms = samples > 1;
        other_used = frames;
        if (!ms && !efb_other.image) {
            efb_other = Image::try_create(gpu, efb.width, efb.height, kColor, kEfbUsage);
            if (!efb_other.image) {  // (no memory: the picture is read as it was written, its colours a little off for this frame)
                rt::log("render: no graphics memory for a change of the frame buffer's format: left out");
                return;
            }
            host::transition(cmd, efb_other.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        }
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = ms ? efb_ms.view : efb_other.view;
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {efb.width, efb.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        bind_copy(cmd, s, VkDescriptorImageInfo{efb_sampler, efb.view, VK_IMAGE_LAYOUT_GENERAL}, samples);
        const VkViewport vp{0, 0, float(efb.width), float(efb.height), 0, 1};
        const VkRect2D sc{{0, 0}, {efb.width, efb.height}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        FullscreenPush p{};
        p.src[2] = p.src[3] = 1.0f;
        p.format = kind == 0 ? 0xFFFEu : 0xFFFDu;
        vkCmdPushConstants(cmd, copy_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        if (!ms) std::swap(efb, efb_other);
        else color_behind = {{0, 0}, {efb.width, efb.height}};  // (the next pass that resolves makes efb anew)
        pixel_barrier(cmd);
        if (!lazy) begin_efb(cmd);
    }

    // The copy shader bound to read `ii` (inside the copy's rendering, into `n` samples a pixel).
    void bind_copy(VkCommandBuffer cmd, Slot& s, const VkDescriptorImageInfo& ii, uint32_t n = 1) {
        VkPipeline& copy_pipeline = copy_pipelines[n];
        if (!copy_pipeline) {
            VkPipelineColorBlendAttachmentState b{};
            b.colorWriteMask = 0xF;
            copy_pipeline = make_pipeline(fs_vert, copy_frag, copy_layout, false, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, b, false, false, -1, false,
                                          nullptr, gx::kLayoutFull, false, false, n);
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_pipeline);
        VkDescriptorSet set = VK_NULL_HANDLE;
        for (size_t i = 0; i < std::min(s.copies_bound, s.copy_descriptors.size()); ++i) {
            const auto& cached = s.copy_descriptors[i];
            if (cached.image.imageView == ii.imageView && cached.image.sampler == ii.sampler &&
                cached.image.imageLayout == ii.imageLayout) {
                set = cached.set;
                break;
            }
        }
        if (!set) {
            set = allocate(s, copy_set_layout);
            VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            wr.dstSet = set;
            wr.descriptorCount = 1;
            wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            wr.pImageInfo = &ii;
            vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);
            s.copy_descriptors[s.copies_bound++ % s.copy_descriptors.size()] = {ii, set};
        }
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_layout, 0, 1, &set, 0, nullptr);
    }

    // `picture`: for a picture between frames (render_between): a texture copy only
    // clears, and the copy to the frame buffer goes to that picture.
    // `from`: FSR 3's frame generation: the frame made, in the EFB's place (nothing cleared after).
    void copy(VkCommandBuffer cmd, Slot& s, const gx::Copy& c, Image* picture = nullptr, VkImageView from = VK_NULL_HANDLE) {
        if (picture && !c.to_xfb) return clear_after(cmd, c);
        settle(cmd, c.from_depth && !c.to_xfb ? kResolveDepth : kResolveColor);
        end_efb(cmd);
        const uint32_t w = std::max(1u, c.dest_width * xscale), h = std::max(1u, c.dest_height * scale);
        Image* target;
        if (c.to_xfb) {
            if (!picture) watch_xfb(c), std::erase(xfbs_left, c.dest & 0x1FFFFFFFu);
            if (!picture && !from && c.clear) note_clear(c);  // (a foretold copy clears nothing itself)
            Image& x = picture ? *picture : xfbs[c.dest & 0x1FFFFFFFu];
            if (x.width != w || x.height != h) {
                if (x.image) s.garbage.push_back({x, kXfb, 0});
                x = obtain(w, h, 1, kXfb);
            }
            target = &x;
        } else {
            const Spare fresh{obtain(w, h, 1, kCopied), kCopied, 0};  // (drawn into: memory of its own, see host::Image::make)
            copied_to[c.dest] = c.texture;
            auto it = textures.find(c.texture);
            if (it != textures.end()) {
                s.garbage.push_back(it->second);
                it->second = fresh;
            } else {
                texture_nodes.put(textures, c.texture, fresh);
                it = textures.find(c.texture);
            }
            target = &it->second.image;
        }
        const VkImageMemoryBarrier2 prepare_target = between_stages(
            host::image_barrier(target->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL), kPixels | kCopies, kPixels);
        pixel_barrier(cmd, {&prepare_target, 1}, kCopies);  // the copy also samples the EFB just drawn
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = target->view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {w, h}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        bind_copy(cmd, s, c.from_depth && !c.to_xfb ? VkDescriptorImageInfo{efb_depth_sampler, efb_depth.view, VK_IMAGE_LAYOUT_GENERAL}
                                                    : VkDescriptorImageInfo{efb_sampler, from ? from : efb.view, VK_IMAGE_LAYOUT_GENERAL});
        const VkViewport vp{0, 0, float(w), float(h), 0, 1};
        const VkRect2D sc{{0, 0}, {w, h}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        FullscreenPush p{};
        p.src[0] = float(c.src[0]) / kEfbWidth;
        p.src[1] = float(c.src[1]) / kEfbHeight;
        p.src[2] = float(c.src[2]) / kEfbWidth;
        p.src[3] = float(c.src[3]) / kEfbHeight;
        p.format = c.to_xfb ? 0xFFFFu : c.format;
        p.flags = (c.half_scale ? 1u : 0u) | (c.from_depth && !c.to_xfb ? 2u : 0u) | (c.efb_alpha ? 4u : 0u) | (true_color ? 8u : 0u);
        p.gamma = c.gamma;
        for (int i = 0; i < 3; ++i) p.filter[i] = c.filter[i];
        // The copy to the frame buffer's vertical (deflicker) filter weighs the console's lines, so at a
        // render resolution above 1x it blurs across several rows of the sharper picture: there it
        // keeps only the line itself. Copies with other weights (effects) and texture copies keep
        // theirs. (From Wii Sports QilinRecomp.)
        if (c.to_xfb && scale > 1 && c.filter[0] + c.filter[1] + c.filter[2] == 64) p.filter[0] = p.filter[2] = 0, p.filter[1] = 64;
        // Without the clamp bits the hardware reads past the rectangle, into the EFB around it.
        p.line = 1.0f / float(kEfbHeight);
        p.clamp_top = (float(c.clamp_top ? c.src[1] : 0) + 0.5f) / float(kEfbHeight);
        p.clamp_bottom = (float(c.clamp_bottom ? c.src[1] + c.src[3] : int(kEfbHeight)) - 0.5f) / float(kEfbHeight);
        if (scene.drawing) {  // FSR 3's scene: the EFB's pixels are where it is drawn, smaller
            p.src[0] *= scene.kx, p.src[2] *= scene.kx, p.src[1] *= scene.ky, p.src[3] *= scene.ky;
            p.line *= scene.ky, p.clamp_top *= scene.ky, p.clamp_bottom *= scene.ky;
        }
        vkCmdPushConstants(cmd, copy_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        const VkImageLayout final_layout = c.to_xfb ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        const bool dump_copy = copy_dumps && !c.to_xfb;
        const bool cpu_read = c.to_memory && !c.to_xfb;
        // (A picture's next reader is the display: a pixel shader, or a compute pass or a copy.)
        constexpr VkPipelineStageFlags2 kReaders = kCopies | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        const VkImageMemoryBarrier2 finish_target = between_stages(
            host::image_barrier(target->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, final_layout), kPixels, kPixels | kReaders);
        pixel_barrier(cmd, {&finish_target, 1}, 0, kReaders);
        if (dump_copy) {  // MKDD_PROBE: this copy's texture, as the draws after it sample it
            CopyDump dmp{Buffer::readback(gpu, VkDeviceSize(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT), w, h, c.format};
            host::transition(cmd, target->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy r{};
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageExtent = {w, h, 1};
            vkCmdCopyImageToBuffer(cmd, target->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dmp.buf.buffer, 1, &r);
            host::transition(cmd, target->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            copy_dumps->push_back(std::move(dmp));
        }
        if (cpu_read) read_back(cmd, s, c, *target);
        if (dump_copy || cpu_read) pixel_barrier(cmd, {}, kCopies);
        if (picture && efb_done) return;  // (a picture between frames: nothing reads its EFB after its last copy)
        if (!lazy) begin_efb(cmd);
        if (!from) clear_after(cmd, c);
    }
    // What a copy clears of the EFB once it is made: now, inside the EFB's rendering, or else owed
    // to the next pass.
    void clear_after(VkCommandBuffer cmd, const gx::Copy& c) {
        if (in_pass) return clear_now(cmd, c);
        const VkRect2D r = efb_rect(c.src);
        if (c.clear && (c.clear_color || c.clear_alpha || c.clear_depth) && r.extent.width && r.extent.height) owed = c;
    }
    void clear_now(VkCommandBuffer cmd, const gx::Copy& c) {
        if (c.clear && (c.clear_color || c.clear_alpha || c.clear_depth)) {
            const unsigned mask = (c.clear_color ? 7u : 0u) | (c.clear_alpha ? 8u : 0u);
            const VkPipeline masked = mask == 15u || mask == 0u ? VK_NULL_HANDLE : clear_pipeline(mask);
            // (Refused by the driver: the colour with its alpha, and alpha alone not at all.)
            if (!masked) {
                // All of the colour, or none, and the depth: the GPU's own clear (no
                // pixel shader; a GPU can clear a whole surface without writing it
                // pixel by pixel). Exactly the values the clear pipeline writes.
                VkRect2D cs = efb_rect(c.src);
                if (cs.extent.width && cs.extent.height) {
                    VkClearAttachment a[2];
                    uint32_t n = 0;
                    if (mask & 7u) {
                        a[n] = {VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
                        for (int i = 0; i < 4; ++i) a[n].clearValue.color.float32[i] = float(c.clear_rgba[i]) / 255.0f;
                        ++n;
                    }
                    if (c.clear_depth) {
                        a[n] = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, {}};
                        a[n].clearValue.depthStencil = {float(c.clear_z) / 16777216.0f, 0};
                        ++n;
                    }
                    const VkClearRect r{cs, 0, 1};
                    if (n) vkCmdClearAttachments(cmd, n, a, 1, &r);
                }
                return;
            }
            VkRect2D cs = efb_rect(c.src);
            if (!cs.extent.width || !cs.extent.height) return;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, masked);
            set_stencil(cmd, Stencil::kOff, 0);
            vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
            vkCmdSetDepthTestEnable(cmd, c.clear_depth);
            vkCmdSetDepthWriteEnable(cmd, c.clear_depth);
            vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_ALWAYS);
            // (The topology is dynamic in the clear pipeline too: left alone it was the last draw's,
            // lines or points, or never set in a frame that starts with a clear: VUID-vkCmdDraw-None-07842.)
            vkCmdSetPrimitiveTopology(cmd, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
            // (The viewport is the clamped rectangle too: the same pixels, as the clear is one value, but
            // the raw one widened can pass the device's largest viewport, VUID-VkViewport-width-01771.)
            const VkViewport cv{float(cs.offset.x), float(cs.offset.y), float(cs.extent.width), float(cs.extent.height), 0, 1};
            vkCmdSetViewport(cmd, 0, 1, &cv);
            vkCmdSetScissor(cmd, 0, 1, &cs);
            FullscreenPush q{};
            for (int i = 0; i < 4; ++i) q.color[i] = float(c.clear_rgba[i]) / 255.0f;
            q.depth = float(c.clear_z) / 16777216.0f;
            vkCmdPushConstants(cmd, clear_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof q, &q);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
    }

    // A small copy for the CPU: one texel of each of its pixels (the middle
    // one, above the console's resolution) into the slot's buffer.
    static constexpr VkDeviceSize kRoom = 4096;  // 64 copies a frame, 16 pixels of 4 bytes each
    void read_back(VkCommandBuffer cmd, Slot& s, const gx::Copy& c, const Image& target) {
        if (c.dest_width == 0 || c.dest_height == 0) {  // (half scale of a line or a column: no pixel)
            gx::cpu_copy_submitted(c.dest, 0, nullptr, 0, 0);
            gx::cpu_copies_reached(0);
            return;
        }
        if (!s.readback.buffer) s.readback = Buffer::readback(gpu, kRoom, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        const VkDeviceSize at = s.readbacks.empty() ? 0 : s.readbacks.back().at + 64;
        if (at + 64 > kRoom) {
            static bool said = false;
            approximated(said, "more than 64 EFB copies for the CPU in a frame: the rest aren't written to memory");
            gx::cpu_copy_submitted(c.dest, 0, nullptr, 0, 0);  // (not waited for)
            gx::cpu_copies_reached(0);
            return;
        }
        VkBufferImageCopy regions[16];
        uint32_t n = 0;
        if (xscale == 1 && scale == 1) {
            VkBufferImageCopy& r = regions[n++] = {};
            r.bufferOffset = at;
            r.bufferRowLength = 4;
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageExtent = {c.dest_width, c.dest_height, 1};
        } else {
            for (uint32_t y = 0; y < c.dest_height; ++y)
                for (uint32_t x = 0; x < c.dest_width; ++x) {
                    VkBufferImageCopy& r = regions[n++] = {};
                    r.bufferOffset = at + 4 * (y * 4 + x);
                    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    r.imageOffset = {int32_t(x * xscale + xscale / 2), int32_t(y * scale + scale / 2), 0};
                    r.imageExtent = {1, 1, 1};
                }
        }
        const VkImageMemoryBarrier2 to_copy = between_stages(
            host::image_barrier(target.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL), kPixels | kCopies, kCopies);
        pixel_barrier(cmd, {&to_copy, 1}, 0, kCopies);
        vkCmdCopyImageToBuffer(cmd, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.readback.buffer, n, regions);
        const VkImageMemoryBarrier2 to_sample = between_stages(
            host::image_barrier(target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL), kCopies, kPixels);
        pixel_barrier(cmd, {&to_sample, 1}, kCopies);
        s.readbacks.push_back({at, c.dest & 0x1FFFFFFFu, c.dest_width, c.dest_height, gx::CpuPixels::rgba});
    }
    // The depth copies for the CPU (a race asks for 2x2 pixels at each mark over a kart and across the
    // sun: 11 a view), read straight from the depth buffer, a run of them in one command between one
    // pair of barriers; each made as a texture was a pass, an image and four barriers of its own.
    // Which: Z24X8 with nothing done to the numbers and nothing cleared, all inside the EFB.
    bool plain_depth(const gx::Copy& c) const {
        return c.to_memory && !c.to_xfb && c.from_depth && !c.half_scale && c.format == 6 && c.gamma == 1.0f && c.filter[0] == 0 && c.filter[1] == 64 &&
               c.filter[2] == 0 && !(c.clear && (c.clear_color || c.clear_alpha || c.clear_depth)) && c.dest_width - 1u < 4u && c.dest_height - 1u < 4u &&
               c.src[2] == int32_t(c.dest_width) && c.src[3] == int32_t(c.dest_height) && c.src[0] >= 0 && c.src[1] >= 0 &&
               c.src[0] + c.src[2] <= int32_t(kEfbWidth) && c.src[1] + c.src[3] <= int32_t(kEfbHeight);
    }
    // What such a copy would be as a texture, for a draw that samples it after all (none in this game's
    // race): where its depths are, and themselves once the slot's buffer is to be used again.
    struct DepthCopy {
        uint32_t width, height;
        const Slot* slot;  // null: in `depths`
        VkDeviceSize at;
        std::array<uint8_t, 64> depths;
    };
    std::unordered_map<int32_t, DepthCopy> depth_copies;
    KeptNodes<std::unordered_map<int32_t, DepthCopy>> depth_nodes;
    bool depth_direct = false;            // this frame's plain depth copies are read straight
    std::vector<int32_t> sampled_copies;  // ... but those its draws sample
    void keep_depths(const Slot& s) {     // (its GPU work done: the buffer is about to be used again)
        for (auto& [id, d] : depth_copies)
            if (d.slot == &s) std::memcpy(d.depths.data(), static_cast<const uint8_t*>(s.readback.mapped) + d.at, d.depths.size()), d.slot = nullptr;
    }
    // Before a frame is drawn: which of its plain depth copies its own draws sample, and those of frames
    // before that they do, made into textures of it.
    void plan_depth_copies(gx::Frame& f, bool direct) {
        depth_direct = direct;
        sampled_copies.clear();
        std::vector<int32_t>& ids = depth_ids;
        ids.clear();
        for (const auto& [id, d] : depth_copies) ids.push_back(id);
        for (const gx::Copy& c : f.copies)
            if (plain_depth(c)) ids.push_back(c.texture);
        if (ids.empty()) return;
        std::sort(ids.begin(), ids.end());
        const int32_t lowest = ids.front(), highest = ids.back();
        for (const gx::Draw& d : f.draws)
            for (const int32_t t : d.textures) {
                if (t < lowest || t > highest || !std::binary_search(ids.begin(), ids.end(), t)) continue;
                const auto it = depth_copies.find(t);
                if (it == depth_copies.end()) {
                    sampled_copies.push_back(t);
                    continue;
                }
                const DepthCopy& c = it->second;
                if (c.slot) host::wait_fence(gpu.device, c.slot->fence, "a copy of the depth");
                const uint8_t* from = c.slot ? static_cast<const uint8_t*>(c.slot->readback.mapped) + c.at : c.depths.data();
                gx::Texture& made = f.textures.emplace_back();
                made.id = t, made.width = c.width, made.height = c.height, made.levels = 1;
                made.rgba.resize(size_t{4} * c.width * c.height);
                for (uint32_t y = 0; y < c.height; ++y)
                    for (uint32_t x = 0; x < c.width; ++x) gx::depth_copy_bytes(from + 4 * (4 * y + x), depth_pixels(), made.rgba.data() + size_t{4} * (y * c.width + x));
                depth_nodes.take(depth_copies, it);
            }
    }
    std::vector<int32_t> depth_ids;
    gx::CpuPixels depth_pixels() const {
        return depth_format == VK_FORMAT_D32_SFLOAT || depth_format == VK_FORMAT_D32_SFLOAT_S8_UINT ? gx::CpuPixels::depth_float : gx::CpuPixels::depth_24;
    }
    bool reads_depth(const gx::Copy& c) const {
        return depth_direct && !scene.drawing && plain_depth(c) && std::find(sampled_copies.begin(), sampled_copies.end(), c.texture) == sampled_copies.end();
    }
    // The run of such copies from packet `at` on: the last of them (`at` less one: none).
    size_t read_depths(VkCommandBuffer cmd, Slot& s, const gx::Frame& f, size_t at) {
        const VkDeviceSize first = s.readbacks.empty() ? 0 : s.readbacks.back().at + 64;
        VkDeviceSize to = first;
        depth_regions.clear();
        size_t i = at;
        for (; i < f.packets.size() && f.packets[i].kind == gx::Packet::kCopy && to + 64 <= kRoom; ++i, to += 64) {
            const gx::Copy& c = f.copies[f.packets[i].index];
            if (!reads_depth(c)) break;
            if (textures.contains(c.texture)) break;  // (a frame drawn a second time)
            const auto region = [&](uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
                VkBufferImageCopy& r = depth_regions.emplace_back();
                r = {};
                r.bufferOffset = to + 4 * (y * 4 + x);
                r.bufferRowLength = w > 1 || h > 1 ? 4 : 0;
                r.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
                r.imageOffset = {int32_t((uint32_t(c.src[0]) + x) * xscale + xscale / 2), int32_t((uint32_t(c.src[1]) + y) * scale + scale / 2), 0};
                r.imageExtent = {w, h, 1};
            };
            if (xscale == 1 && scale == 1) {
                region(0, 0, c.dest_width, c.dest_height);
            } else {
                for (uint32_t y = 0; y < c.dest_height; ++y)
                    for (uint32_t x = 0; x < c.dest_width; ++x) region(x, y, 1, 1);  // (the middle texel of each pixel)
            }
            s.readbacks.push_back({to, c.dest & 0x1FFFFFFFu, c.dest_width, c.dest_height, depth_pixels()});
            depth_nodes.put(depth_copies, c.texture, {c.dest_width, c.dest_height, &s, to, {}});
        }
        if (to == first) return at - 1;
        if (!s.readback.buffer) s.readback = Buffer::readback(gpu, kRoom, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        settle(cmd, kResolveDepth);
        end_efb(cmd);
        pixel_barrier(cmd, {}, 0, kCopies);
        vkCmdCopyImageToBuffer(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, s.readback.buffer, uint32_t(depth_regions.size()), depth_regions.data());
        pixel_barrier(cmd, {}, kCopies);
        return i - 1;
    }
    std::vector<VkBufferImageCopy> depth_regions;
    // The copies for the CPU recorded since the last of them were handed over go to the GPU
    // now, in a submission of their own that signals the next ticket (`cpu_timeline`): the
    // game's thread waits for that to read them (texture.hpp), not for the rest of the frame,
    // which the next command buffer of the slot records. Inside the EFB's rendering; returns
    // the command buffer to go on with.
    VkCommandBuffer submit_cpu_copies(VkCommandBuffer cmd, Slot& s) {
        end_efb(cmd);
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};  // the read-back buffer, for the host
        mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.memoryBarrierCount = 1;
        d.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cmd, &d);
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        submit(cmd, VK_NULL_HANDLE, ++cpu_ticket);
        hand_readbacks(s);
        const VkCommandBuffer next = another(s);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(next, &bi), "vkBeginCommandBuffer");  // (the pool resets it)
        pixel_barrier(next, {}, kCopies);
        if (!lazy) begin_efb(next);
        return next;
    }
    // One more command buffer of the slot's for what is being drawn (Slot::parts).
    VkCommandBuffer another(Slot& s) {
        if (s.parts_used == s.parts.size()) {
            VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            cai.commandPool = s.pool;
            cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cai.commandBufferCount = 1;
            VkCommandBuffer more;
            check(vkAllocateCommandBuffers(gpu.device, &cai, &more), "vkAllocateCommandBuffers");
            s.parts.push_back(more);
        }
        return s.parts[s.parts_used++];
    }
    // The slot's copies for the CPU not yet handed over: ready at the current ticket.
    void hand_readbacks(Slot& s) {
        for (; s.readbacks_handed < s.readbacks.size(); ++s.readbacks_handed) {
            const Slot::Readback& r = s.readbacks[s.readbacks_handed];
            gx::cpu_copy_submitted(r.dest, cpu_ticket, static_cast<const uint8_t*>(s.readback.mapped) + r.at, r.width, r.height, r.pixels);
        }
    }
    // Copies for the CPU the GPU has passed, without waiting for it: to guest memory (where the
    // game's thread hasn't put them already).
    void poll_readbacks() {
        uint64_t value = 0;
        if (cpu_timeline && vkGetSemaphoreCounterValue(gpu.device, cpu_timeline, &value) == VK_SUCCESS) gx::cpu_copies_reached(value);
    }
    static bool wait_ticket(void* context, uint64_t ticket, uint64_t timeout_ns) {
        const Impl& r = *static_cast<const Impl*>(context);
        VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wi.semaphoreCount = 1;
        wi.pSemaphores = &r.cpu_timeline;
        wi.pValues = &ticket;
        return vkWaitSemaphores(r.gpu.device, &wi, timeout_ns) == VK_SUCCESS;
    }

    // A draw's viewport at the internal scale (sx across, sy down); false where it's empty or one the
    // device can't take (VUIDs 01771-01777: wider or taller than maxViewportDimensions, past
    // viewportBoundsRange, or not a number, from XF registers left wild): that draw is skipped.
    bool draw_viewport(const gx::Draw& d, float sx, float sy, VkViewport& vp) const {
        vp = {d.viewport[0] * sx, d.viewport[1] * sy, d.viewport[2] * sx, d.viewport[3] * sy,
              std::clamp(d.viewport[4], 0.0f, 1.0f), std::clamp(d.viewport[5], 0.0f, 1.0f)};
        const VkPhysicalDeviceLimits& l = gpu.properties.limits;
        const float lo = l.viewportBoundsRange[0], hi = l.viewportBoundsRange[1];
        return vp.width > 0.0f && vp.height > 0.0f && vp.width <= float(l.maxViewportDimensions[0]) &&
               vp.height <= float(l.maxViewportDimensions[1]) && vp.x >= lo && vp.y >= lo && vp.x + vp.width <= hi &&
               vp.y + vp.height <= hi && vp.minDepth == vp.minDepth && vp.maxDepth == vp.maxDepth;  // (NaN fails each)
    }

    // A rectangle of the console's EFB pixels (x, y, width, height) in the EFB, clamped to it: in
    // FSR 3's scene, where the scene is drawn (its top left, smaller when upscaling).
    VkRect2D efb_rect(const int32_t* r) const {
        int64_t x0 = int64_t(r[0]) * xscale, y0 = int64_t(r[1]) * scale, x1 = x0 + int64_t(r[2]) * xscale, y1 = y0 + int64_t(r[3]) * scale;
        if (scene.drawing) {
            x0 = std::llround(double(x0) * scene.kx), x1 = std::llround(double(x1) * scene.kx);
            y0 = std::llround(double(y0) * scene.ky), y1 = std::llround(double(y1) * scene.ky);
        }
        const auto at = [](int64_t v) { return int32_t(std::clamp<int64_t>(v, INT32_MIN / 2, INT32_MAX / 2)); };
        VkRect2D out{{at(x0), at(y0)}, {uint32_t(std::max<int64_t>(0, at(x1) - at(x0))), uint32_t(std::max<int64_t>(0, at(y1) - at(y0)))}};
        clamp_rect(out);
        return out;
    }
    void clamp_rect(VkRect2D& r) const {
        const int32_t W = int32_t(efb.width), H = int32_t(efb.height);
        int32_t x0 = std::clamp(r.offset.x, 0, W), y0 = std::clamp(r.offset.y, 0, H);
        int32_t x1 = std::clamp(r.offset.x + int32_t(r.extent.width), 0, W), y1 = std::clamp(r.offset.y + int32_t(r.extent.height), 0, H);
        r = {{x0, y0}, {uint32_t(std::max(0, x1 - x0)), uint32_t(std::max(0, y1 - y0))}};
    }

    // MKDD_PROBE's log: every packet that changed the pixel (slot i+1 is
    // after packet i), with the draw's blend, depth, TEV and texture state.
    void report_probe(const gx::Frame& f, const uint8_t* data, size_t count) {
        const auto at = [&](size_t i) { return data + i * 8; };
        const auto depth = [&](const uint8_t* sample) {
            uint32_t bits;
            std::memcpy(&bits, sample + 4, sizeof bits);
            // A buffer copy of the depth aspect of D24S8 has the same layout as X8_D24.
            if (depth_format == VK_FORMAT_X8_D24_UNORM_PACK32 || depth_format == VK_FORMAT_D24_UNORM_S8_UINT)
                return float(bits & 0xFFFFFFu) / 16777215.0f;
            return std::bit_cast<float>(bits);
        };
        for (size_t i = 0; i < f.copies.size(); ++i) {
            const gx::Copy& c = f.copies[i];
            rt::log("copy %llu: %s src %d,%d %dx%d -> %ux%u format %X%s gamma %.1f filter %u/%u/%u%s%s%s%s texture %d at %08X", static_cast<unsigned long long>(i),
                    c.to_xfb ? "XFB" : "texture", c.src[0], c.src[1], c.src[2], c.src[3], c.dest_width, c.dest_height, c.format,
                    c.half_scale ? " half" : "", c.gamma, c.filter[0], c.filter[1], c.filter[2], c.from_depth ? " depth" : "",
                    c.efb_alpha ? " alpha" : "", c.clamp_top ? " clamp-top" : "", c.clamp_bottom ? " clamp-bottom" : "", c.texture, c.dest);
        }
        for (size_t i = 0; i + 1 <= count && i < f.packets.size(); ++i) {
            const uint8_t *a = at(i), *b = at(i + 1);
            const float za = depth(a), zb = depth(b);
            if (std::memcmp(a, b, 4) == 0 && za == zb) continue;
            const gx::Packet& pk = f.packets[i];
            if (pk.kind == gx::Packet::kConvert) {
                rt::log("probe #%llu the pixel format, %s: rgba %u,%u,%u,%u -> %u,%u,%u,%u", static_cast<unsigned long long>(i),
                        pk.index == 0 ? "RGB8 to RGBA6" : "RGBA6 to RGB8", a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
                continue;
            }
            if (pk.kind == gx::Packet::kCopy) {
                const gx::Copy& c = f.copies[pk.index];
                rt::log("probe #%llu copy%s: rgba %u,%u,%u,%u -> %u,%u,%u,%u  z %.7f -> %.7f", static_cast<unsigned long long>(i), c.clear ? " (clears)" : "",
                        a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3], za, zb);
                continue;
            }
            const gx::Draw& d = f.draws[pk.index];
            const gx::State st = f.states[d.state];  // (a copy: the frame keeps its states as blocks)
            const auto& bp = st.bp;
            const auto reg = [&](unsigned r) { return bp[r / 4][r % 4]; };
            const unsigned stages = ((reg(0x00) >> 10) & 15) + 1;
            rt::log("probe #%llu draw %u (primitive %u): rgba %u,%u,%u,%u -> %u,%u,%u,%u  z %.7f -> %.7f", static_cast<unsigned long long>(i), pk.index, d.primitive, a[0], a[1], a[2], a[3], b[0], b[1],
                    b[2], b[3], za, zb);
            rt::log("    blend %u src %u dst %u op %u mask %X logic %u | z test %u write %u func %u | %u vertices, cull %u, has %X",
                    d.pipeline.blend, d.pipeline.src, d.pipeline.dst, d.pipeline.op, d.pipeline.write_mask, d.pipeline.logic,
                    d.depth_test, d.depth_write, d.depth_func, d.index_count, d.cull, d.has);
            rt::log("    genmode %06X zmode(40) %06X blend(41) %06X dstalpha(42) %06X pe(43) %06X alphacmp(F3) %06X fog(EE-F2) %06X %06X",
                    reg(0x00), reg(0x40), reg(0x41), reg(0x42), reg(0x43), reg(0xF3), reg(0xEE), reg(0xF2));
            for (int k = 0; k < 4; ++k)
                rt::log("    konst %d: %d,%d,%d,%d  reg %d: %d,%d,%d,%d", k, st.konst[k][0], st.konst[k][1], st.konst[k][2],
                        st.konst[k][3], k, st.tev_regs[k][0], st.tev_regs[k][1], st.tev_regs[k][2], st.tev_regs[k][3]);
            rt::log("    channels %u: color0 %06X alpha0 %06X color1 %06X alpha1 %06X  amb0 %d,%d,%d,%d mat0 %d,%d,%d,%d",
                    st.xf[0][0], st.xf[0][1], st.xf[0][3], st.xf[0][2], st.xf[1][0], st.materials[0][0], st.materials[0][1],
                    st.materials[0][2], st.materials[0][3], st.materials[2][0], st.materials[2][1], st.materials[2][2], st.materials[2][3]);
            for (int l = 0; l < 8; ++l) {
                const auto& L = st.lights[l];
                rt::log("    light %d: color %g,%g,%g,%g cosatt %g,%g,%g distatt %g,%g,%g pos %g,%g,%g dir %g,%g,%g", l, L.color[0],
                        L.color[1], L.color[2], L.color[3], L.cosatt[0], L.cosatt[1], L.cosatt[2], L.distatt[0], L.distatt[1],
                        L.distatt[2], L.pos[0], L.pos[1], L.pos[2], L.dir[0], L.dir[1], L.dir[2]);
            }
            for (unsigned t = 0; t < stages; ++t)
                rt::log("    stage %u: order %06X color %06X alpha %06X ind %06X ksel %06X", t,
                        (reg(0x28 + t / 2) >> (t % 2 ? 12 : 0)) & 0xFFF, reg(0xC0 + 2 * t), reg(0xC1 + 2 * t), reg(0x10 + t),
                        reg(0xF6 + t / 2));
            for (int m = 0; m < 8; ++m)
                if (d.textures[m] >= 0)
                    rt::log("    texmap %d: id %d, image0 %06X mode0 %06X mode1 %06X at %08X", m, d.textures[m], reg((m < 4 ? 0x88 : 0xA8) + m % 4),
                            reg((m < 4 ? 0x80 : 0xA0) + m % 4), reg((m < 4 ? 0x84 : 0xA4) + m % 4), (reg((m < 4 ? 0x94 : 0xB4) + m % 4) & 0xFFFFFF) << 5);
        }
    }

    // A size of EFB the graphics memory had no room for: not tried again until another is asked for.
    struct Size {
        unsigned scale = 0, xscale = 0, samples = 0;
        bool operator==(const Size&) const = default;
    };
    Size refused{};
    void refuse(unsigned to, unsigned to_x, unsigned n) {
        refused = {to, to_x, n};
        const auto name = [](unsigned s, unsigned m) { return std::to_string(s) + "x" + (m > 1 ? " with " + std::to_string(m) + "x MSAA" : std::string()); };
        notice = "The graphics memory has no room for the render resolution " + name(to, n) + ": the picture stays at " + name(scale, samples) +
                 ". Another program may be using it.";
        rt::log("render: %s", notice.c_str());
    }
    // Renderer::request_scale and set_msaa, at a frame's start: nothing of ours is on the GPU once
    // it is idle, so the EFB (and its twin, made again when next needed) can be replaced. The colour
    // is carried over, filtered (from the samples resolved, into every new sample); the depth is
    // cleared to the far plane.
    void apply_scale() {
        const unsigned to = fitting(wanted_scale ? wanted_scale : asked_scale ? asked_scale : scale);
        wanted_scale = 0;
        // Across: enough whole columns for the widened picture (16:9 on the game's 4:3 is 1.33 times: 2 at 1x, 3 at 2x).
        const unsigned to_x = columns(to);
        if (to == scale && to_x == xscale && wanted_samples == samples) {
            refused = {};  // (asked for something else since)
            return;
        }
        if (refused == Size{to, to_x, wanted_samples}) return;  // (no memory for it: said already)
        if (owed) one_time([&](VkCommandBuffer cmd) { settle(cmd, 0); });  // (the picture goes on into the new EFB)
        foretold_picture = 0;
        vkDeviceWaitIdle(gpu.device);
        std::erase_if(spares, [this](Spare& sp) {  // (the copies kept are of the old size)
            if (sp.usage != kCopied || sp.image.image == shown) return false;
            keeper.give_back(sp.image);
            return texture_sets_stale = true;
        });
        stock_at = frames + 60;
        keeper.finish();
        keeper.take_pictures([this](Image im) { im.destroy(gpu); });  // (and those just made)
        poll_readbacks();  // (made at the old scale: finished with it)
        // The EFB for pictures between frames is made again at the new size when next needed; the
        // frame held was drawn at the old one (and its pipelines with the old samples), so it has no
        // more pictures between, nor is it drawn again (take_real_copy).
        if (efb_between.image) efb_between.destroy(gpu), destroy_depth(efb_depth_between, efb_depth_between_rt);
        destroy_samples(efb_ms_between, efb_depth_ms_between, efb_depth_ms_between_rt);
        can_blend = can_replay = false;
        Image old = efb, old_depth = efb_depth, old_ms = efb_ms, old_depth_ms = efb_depth_ms;
        VkImageView old_depth_rt = efb_depth_rt, old_depth_ms_rt = efb_depth_ms_rt;
        const bool new_samples = wanted_samples != samples;
        const Size was{scale, xscale, samples};
        if (new_samples) await_makers([&] { return !first_making.empty() || !first_clears_making.empty(); });  // (they make them for the samples there are)
        scale = to, xscale = to_x, samples = wanted_samples;
        if (!make_efb()) {  // no memory for the new one beside the old: the old one goes on
            scale = was.scale, xscale = was.xscale, samples = was.samples;
            efb = old, efb_depth = old_depth, efb_ms = old_ms, efb_depth_ms = old_depth_ms;
            efb_depth_rt = old_depth_rt, efb_depth_ms_rt = old_depth_ms_rt;
            refuse(to, to_x, wanted_samples);
            return;
        }
        refused = {};
        if (new_samples) rt::log("render: multisampling %ux (was %ux)", samples, was.samples);
        one_time([&](VkCommandBuffer cmd) {
            if (old_ms.image) {  // (a frame's last pass resolves nothing: the picture is in the samples)
                const VkImageResolve whole{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {old.width, old.height, 1}};
                vkCmdResolveImage(cmd, old_ms.image, VK_IMAGE_LAYOUT_GENERAL, old.image, VK_IMAGE_LAYOUT_GENERAL, 1, &whole);
                barrier(cmd);
            }
            host::transition(cmd, efb.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            host::transition(cmd, efb_depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, depth_aspects());
            VkImageBlit whole{};
            whole.srcSubresource = whole.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            whole.srcOffsets[1] = {int32_t(old.width), int32_t(old.height), 1};
            whole.dstOffsets[1] = {int32_t(efb.width), int32_t(efb.height), 1};
            vkCmdBlitImage(cmd, old.image, VK_IMAGE_LAYOUT_GENERAL, efb.image, VK_IMAGE_LAYOUT_GENERAL, 1, &whole, VK_FILTER_LINEAR);
            const VkClearDepthStencilValue far{1.0f, 0};
            const VkImageSubresourceRange d{depth_aspects(), 0, 1, 0, 1};
            vkCmdClearDepthStencilImage(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, &far, 1, &d);
            clear_samples(cmd, efb_ms, efb_depth_ms, nullptr);
            fill_samples(cmd, slots[0]);
            color_behind = depth_behind = {};
        });
        vkDeviceWaitIdle(gpu.device);  // the old images were read by that
        old.destroy(gpu);
        destroy_depth(old_depth, old_depth_rt);
        destroy_samples(old_ms, old_depth_ms, old_depth_ms_rt);
        if (efb_other.image) efb_other.destroy(gpu);
        if (new_samples) {
            requeue_pipelines();
        }
    }
    // The pipelines for a new number of samples (apply_scale, the GPU idle): every one asked for so far
    // made again as at start-up, the ubershader's now and the specialised ones by the workers. Those
    // for the old number stay (a change back costs nothing).
    void requeue_pipelines() {
        ++pipelines_version;
        if (specialize != Specialize::kAsync) return;  // (made as draws need them)
        take_done();
        std::vector<gx::PipelineKey> uber;
        for (const PipelineKey& k : uber_requested)
            if (k.samples != samples) uber.push_back(k.k);
        std::vector<SpecKey> spec;
        for (const SpecKey& k : requested)
            if (k.samples != samples) spec.push_back({k.k, k.shape, samples, k.output});
        const auto t0 = std::chrono::steady_clock::now();
        unsigned built = 0;
        for (const gx::PipelineKey& k : uber)
            if (uber_requested.insert({k, samples}).second) {
                VkPipeline& p = pipelines[{k, samples}];
                if (!p) p = build_gx(k, nullptr, samples), ++built;
            }
        std::erase_if(spec, [this](const SpecKey& k) { return !requested.insert(k).second; });
        rt::log("pipelines: %u of the ubershader's built again for %ux multisampling in %.0f ms, %zu specialised queued", built, samples,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), spec.size());
        {
            std::lock_guard lock(spec_lock);
            for (const SpecKey& k : spec) (k.output ? spec_later : spec_queue).push_back({false, k});
        }
        spec_wake.notify_all();
    }

    // ---- pictures left out (Renderer::leave_out)
    std::vector<gx::Texture> late_textures;              // made by frames that weren't drawn: uploaded with the next that is
    std::unordered_set<int32_t> never_made;              // copies such a frame asked for that weren't made: their release is no fault
    std::unordered_map<uint32_t, int32_t> copied_to;     // the texture of the last copy to each address
    uint64_t left_serial = 0;                            // the last frame left out (Frame::serial), until its real copy has come
    bool clears_whole = false;                           // the last real copy to a frame buffer cleared colour and depth
    void note_clear(const gx::Copy& c) { clears_whole = c.clear && c.clear_color && c.clear_depth; }

    void release_texture(int32_t id, Slot& s) {
        if (never_made.erase(id)) return;
        if (!late_textures.empty() && std::erase_if(late_textures, [id](const gx::Texture& t) { return t.id == id; })) return;
        auto it = textures.find(id);
        if (it == textures.end()) {
            if (const auto depth = depth_copies.find(id); depth != depth_copies.end()) {
                depth_nodes.take(depth_copies, depth);
                return;
            }
            if (after_loss) return;  // (the renderer before had it)
            rt::fatal(nullptr, "render: texture %d released but never made", id);
        }
        s.garbage.push_back(it->second);
        texture_nodes.take(textures, it);
    }
    // What a copy clears, outside any pass: owed to the next one, after what is owed already if it isn't covered.
    void owe(const gx::Copy& c) {
        if (owed && !(c.clear && c.clear_color && c.clear_depth && covers(efb_rect(c.src), efb_rect(owed->src))))
            one_time([&](VkCommandBuffer cmd) { settle(cmd, 0); });
        clear_after(VK_NULL_HANDLE, c);
    }
    bool leave_out(gx::Frame& f) {
        if (held || keep_replay || f.captured || f.confirming || in_pass || fsr3_ratio > 0 || !frames || f.packets.empty()) return false;
        if (wanted_scale || wanted_samples != samples || columns(scale) != xscale) return false;  // (a change due: made by render)
        const gx::Packet& end = f.packets.back();
        if (end.kind != gx::Packet::kCopy || !f.copies[end.index].to_xfb) return false;
        const gx::Copy& last = f.copies[end.index];
        // (The next frame starts from what this one's end cleared: nothing of this one may show in it.)
        if (!(f.foretold ? clears_whole : last.clear && last.clear_color && last.clear_depth)) return false;
        // What later frames may sample of it: each copy to an address copied to before at the same size is that one
        // again, under its new name.
        std::vector<uint32_t> here;
        for (const gx::Packet& pk : f.packets) {
            if (pk.kind != gx::Packet::kCopy) continue;
            const gx::Copy& c = f.copies[pk.index];
            if (c.to_xfb) {
                if (&c != &last) return false;
                continue;
            }
            if (c.to_memory || std::find(here.begin(), here.end(), c.dest) != here.end()) continue;
            const auto before = copied_to.find(c.dest);
            const auto it = before == copied_to.end() ? textures.end() : textures.find(before->second);
            if (it == textures.end() || it->second.usage != kCopied || it->second.image.width != std::max(1u, c.dest_width * xscale) ||
                it->second.image.height != std::max(1u, c.dest_height * scale))
                return false;
            here.push_back(c.dest);
        }
        for (const gx::Packet& pk : f.packets) {
            if (pk.kind != gx::Packet::kCopy || f.copies[pk.index].to_xfb) continue;
            const gx::Copy& c = f.copies[pk.index];
            if (c.to_memory) {  // (the game's read finds the last one's answer)
                never_made.insert(c.texture);
                continue;
            }
            int32_t& id = copied_to[c.dest];
            if (id == c.texture) continue;
            const auto it = textures.find(id);
            const Spare image = it->second;
            texture_nodes.take(textures, it);
            never_made.insert(id);
            texture_nodes.put(textures, c.texture, image);
            id = c.texture;
        }
        gx::frame_dropped(f);
        for (gx::Texture& t : f.textures) late_textures.push_back(std::move(t));
        f.textures.clear();
        for (const int32_t id : f.released) release_texture(id, slots[slot]);
        f.released.clear();
        watch_xfb(last);
        foretold_picture = 0;
        left_serial = f.foretold ? f.serial : 0;
        if (!f.foretold) owe(last);
        return true;
    }

    void render(gx::Frame& f) {
        if (!keep_replay) discard_held();  // returning to real frames ends the old interpolation history
        apply_scale();
        if (confirmed(f)) return;
        if (!late_textures.empty()) {  // (the first of them may be what this frame's replace)
            for (gx::Texture& t : f.textures) late_textures.push_back(std::move(t));
            f.textures = std::exchange(late_textures, {});
        }
        collect_specialized();
        poll_readbacks();  // the last frame's, if the GPU is done with it
        // Pictures between frames read the slots' buffers, sets and images: none may be left drawing.
        if (held) {
            for (const Slot& b : between) host::wait_fence(gpu.device, b.fence, "a picture between two frames");
        }
        give_back_unused();
        if (keep_replay) replay.assign(f.draws.size(), Replay{}), replay_clears.clear();
        slot = (slot + 1) % 2;
        Slot& s = slots[slot];
        const uint64_t w0 = gx::now_ns();  // the GPU finishing the frame before last
        host::wait_fence(gpu.device, s.fence, "a frame of the game");
        poll_readbacks();  // (the slot's are all passed: its buffer is free again)
        if (!depth_copies.empty()) keep_depths(s);
        s.readbacks.clear(), s.readbacks_handed = 0, s.parts_used = 0;
        gx::recorder_stats().gpu_wait_ns.fetch_add(gx::now_ns() - w0, std::memory_order_relaxed);
        if (timed[slot]) {  // the frame this slot drew last: done (its fence passed)
            uint64_t t[2];
            if (vkGetQueryPoolResults(gpu.device, timestamps, slot * 2, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) ==
                VK_SUCCESS) {
                // From its start, or from the end of the frame before where the GPU was still on that one.
                uint64_t ticks = (t[1] - t[0]) & tick_mask;
                if (last_end_known) ticks = std::min(ticks, (t[1] - last_end) & tick_mask);
                last_end = t[1], last_end_known = true;
                const auto ns = static_cast<uint64_t>(double(ticks) * ns_per_tick);
                frames_gpu_ns += ns;
                gx::recorder_stats().gpu_ns.fetch_add(ns, std::memory_order_relaxed);
                gx::recorder_stats().gpu_timed.fetch_add(1, std::memory_order_relaxed);
            }
            timed[slot] = false;
        }
        recycle(s);
        if (frames >= stock_at) stock_copies();
        // The large upload buffer back (its frame is done); one beyond the usual size only while it is of use.
        if (s.large.buffer && s.large.size > large_spare.size) std::swap(s.large, large_spare);
        keeper.give_back(s.large);
        if (large_spare.size > kLargeStaging && frames - large_used > kUnusedFrames) {
            keeper.give_back(large_spare);
            keeper.prepare(&large_spare, kLargeStaging, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        }
        rt::flight::begin(kGeometryStage);
        if (efb_other.image && frames - other_used > kUnusedFrames) s.garbage.push_back({std::exchange(efb_other, {}), kEfbUsage, 0});
        reset_descriptors(s);
        // The vertices, a buffer a layout: in one, a layout that needed more room moved the others, and all the
        // geometry kept for all frames (kept_geometry.hpp) was copied to the GPU again, in the middle of a race.
        const size_t full_bytes = f.vertices.size() * sizeof(gx::Vertex), small_bytes = f.small.size() * sizeof(gx::SmallVertex),
                     tiny_bytes = f.tiny.size() * sizeof(gx::TinyVertex);
        const size_t kept_tiny = f.kept_tiny * sizeof(gx::TinyVertex), kept_small = f.kept_small * sizeof(gx::SmallVertex),
                     kept_indices = f.kept_indices * sizeof(uint32_t);
        zeros_at = full_bytes;
        // (Half a megabyte and one more than the first frames need: a race's, without a new buffer as it begins.)
        ensure(s.vertices, zeros_at + 64, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, std::max<size_t>(zeros_at / 2, 512u << 10));
        // (Room to spare for the frame's own alone, which changes from frame to frame: the kept rows grow by doubling
        // already, and half as much again of them was held for nothing in each slot.)
        const auto room = [&](Buffer& b, size_t kept, size_t own, VkBufferUsageFlags usage, unsigned row) {
            if (ensure(b, std::max<size_t>(4, kept + own), usage, std::max<size_t>(own / 2, 1u << 20))) s.kept.room[row] = 0;  // (a new buffer: this row's again)
        };
        room(s.rows[0], kept_tiny, tiny_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, gx::KeptGeometry::kTiny);
        room(s.rows[1], kept_small, small_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, gx::KeptGeometry::kSmall);
        room(s.indices, kept_indices, f.indices.size() * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, gx::KeptGeometry::kIndices);
        // (An empty vector's data() may be null, which memcpy mustn't be given even for no bytes.)
        const auto put = [](void* to, const void* from, size_t bytes) { if (bytes) std::memcpy(to, from, bytes); };
        auto* const tiny = static_cast<uint8_t*>(s.rows[0].mapped);
        auto* const small = static_cast<uint8_t*>(s.rows[1].mapped);
        auto* const indices = static_cast<uint8_t*>(s.indices.mapped);
        gx::kept_geometry().copy(f, s.kept, {tiny, small, indices});
        put(tiny + kept_tiny, f.tiny.data(), tiny_bytes);
        put(small + kept_small, f.small.data(), small_bytes);
        put(s.vertices.mapped, f.vertices.data(), full_bytes);
        std::memset(static_cast<uint8_t*>(s.vertices.mapped) + zeros_at, 0, 64);
        put(indices + kept_indices, f.indices.data(), f.indices.size() * 4);
        pack_states(f.states, s.states, s.parts_at);
        plan_scene(f, s);

        check(vkResetFences(gpu.device, 1, &s.fence), "vkResetFences");
        check(vkResetCommandBuffer(s.cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkCommandBuffer cmd = s.cmd;
        check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        if (timestamps) {
            vkCmdResetQueryPool(cmd, timestamps, slot * 2, 2);
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, timestamps, slot * 2);
        }
        if (counting) start_counting(cmd);
        plan_depth_copies(f, !scene.on && !f.captured);
        {
            const auto uploaded = upload(cmd, s, f.textures);
            if (scene.on) barrier(cmd, uploaded);  // (FSR 3's compute passes)
            else pixel_barrier(cmd, uploaded, kCopies, kCopies);
        }

        rt::flight::begin(kRecordStage);
        const VkDescriptorSet states_set = states_descriptors(s, s.states.buffer, s.states.buffer);

        // MKDD_PROBE (below) reads the EFB after every packet: then every pass resolves both.
        static const int probe_x = [] { const char* e = std::getenv("MKDD_PROBE"); return e ? std::atoi(e) : -1; }();
        static const int probe_y = [] { const char* e = std::getenv("MKDD_PROBE"); const char* c = e ? std::strchr(e, ',') : nullptr; return c ? std::atoi(c + 1) : -1; }();
        const bool probing = f.captured && probe_x >= 0 && probe_y >= 0;
        // With multisampling, what each EFB pass resolves at its end: what reads the EFB next. An
        // EFB pass ends at each copy (its colour, or its depth) and conversion (colour), and at the
        // frame's end (nothing; a pass split for the CPU's copies resolves as the pass it continues).
        // resolve_need[i]: the pass that ends at packet i or after; resolve_need[n]: nothing.
        // MKDD_MSAA_RESOLVE_ALL=1: every pass resolves both (to check these against).
        static const bool resolve_all = [] { const char* e = std::getenv("MKDD_MSAA_RESOLVE_ALL"); return e && *e && *e != '0'; }();
        const size_t n_packets = f.packets.size();
        if (samples > 1) {
            resolve_need.resize(n_packets + 1);
            uint8_t next = 0;
            resolve_need[n_packets] = next;
            for (size_t i = n_packets; i-- > 0;) {
                const gx::Packet& pk = f.packets[i];
                if (pk.kind == gx::Packet::kCopy) {
                    const gx::Copy& c = f.copies[pk.index];
                    next = c.from_depth && !c.to_xfb ? kResolveDepth : kResolveColor;
                } else if (pk.kind == gx::Packet::kConvert) {
                    next = kResolveColor;
                }
                resolve_need[i] = next;
            }
        }
        const auto resolve_from = [&](size_t i) {
            if (samples == 1) return;
            efb_resolve = probing || resolve_all ? kResolveAll : resolve_need[std::min(i, n_packets)];
        };
        static const bool whole_passes = [] { const char* e = std::getenv("MKDD_EFB_PASSES"); return e && std::strcmp(e, "whole") == 0; }();
        lazy = !scene.drawing && !probing && !whole_passes;
        leaving = std::exchange(leave_own, false) && lazy && !scene.on && efb_between.image;  // (apply_scale may have taken that one)
        if (leaving) plan_left(f);
        resolve_from(0);
        if (!lazy) {
            const bool drawing = std::exchange(scene.drawing, false);  // (what is owed is the last frame's, at the EFB's own size)
            settle(cmd, 0);
            scene.drawing = drawing;
            begin_efb(cmd);
        }
        VkPipeline bound = VK_NULL_HANDLE;
        gx::PipelineKey blend_key{};  // the blend state last set (dynamic blend)
        bool blend_set = false;
        const VkSampler unused_sampler = sampler(gx::Sampler{});
        VkDescriptorSet bound_textures = VK_NULL_HANDLE;
        // What the last draw set, so a draw that changes nothing records
        // nothing (most draws share their neighbours' textures and state).
        // Copies bind pipelines of their own: everything is set again after one.
        bool same_valid = false;
        int32_t last_textures[8];
        gx::Sampler last_samplers[8];
        VkDescriptorSet last_set = VK_NULL_HANDLE;  // ... for those textures and samplers, if any
        VkViewport last_viewport{};
        VkRect2D last_scissor{};
        Push last_push{};
        uint8_t last_cull = 0, last_depth_test = 0, last_depth_write = 0, last_depth_func = 0;
        // The topology, dynamic within its class: strips and lists share pipelines.
        VkPrimitiveTopology last_topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        bool topology_valid = false;
        bool need_bind = true;
        uint32_t state_bound = UINT32_MAX;
        StateParts parts_bound{};
        uint8_t bound_small = 0;
        // MKDD_PROBE=x,y (EFB pixels, at 1x): for the frame MKDD_DFF
        // captured, read that pixel's colour and depth after every packet and
        // log the packets that change it, with their state. For finding which
        // draw makes a pixel differ from a reference render.
        // MKDD_PROBE_SOLO=<draw>: that draw of the captured frame unblended,
        // writing RGBA, so the probe shows what its pixel shader gives.
        static const int solo = [] { const char* e = std::getenv("MKDD_PROBE_SOLO"); return e ? std::atoi(e) : -1; }();
        if (probing && solo >= 0 && size_t(solo) < f.draws.size()) {
            f.draws[size_t(solo)].pipeline.blend = 0;
            f.draws[size_t(solo)].pipeline.write_mask = 0xF;
            f.draws[size_t(solo)].pipeline.logic = 0;
            // MKDD_PROBE_SOLO_MODE: z = depth test ALWAYS (the last triangle on the pixel wins);
            // c adds culling off.
            if (const char* m = std::getenv("MKDD_PROBE_SOLO_MODE")) {
                if (std::strchr(m, 'z')) f.draws[size_t(solo)].depth_func = VK_COMPARE_OP_ALWAYS;
                if (std::strchr(m, 'c')) f.draws[size_t(solo)].cull = VK_CULL_MODE_NONE;
            }
        }
        Buffer probe_buf;
        if (probing) probe_buf = Buffer::readback(gpu, VkDeviceSize(f.packets.size() + 1) * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        size_t probe_i = 0;
        const auto probe = [&](size_t at_slot) {
            end_efb(cmd);
            barrier(cmd);
            VkBufferImageCopy r{};
            r.bufferOffset = VkDeviceSize(at_slot) * 8;
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageOffset = {probe_x * int32_t(xscale), probe_y * int32_t(scale), 0};
            r.imageExtent = {1, 1, 1};
            vkCmdCopyImageToBuffer(cmd, efb.image, VK_IMAGE_LAYOUT_GENERAL, probe_buf.buffer, 1, &r);
            r.bufferOffset += 4;
            r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            vkCmdCopyImageToBuffer(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, probe_buf.buffer, 1, &r);
            barrier(cmd);
            begin_efb(cmd);
        };
        std::vector<CopyDump> dumps;
        if (probing) probe(probe_i), copy_dumps = &dumps;
        const auto forget = [&] {  // after a copy, a conversion or FSR 3: everything is set again
            bound = VK_NULL_HANDLE;
            blend_set = false;
            same_valid = false;
            topology_valid = false;
            bound_textures = VK_NULL_HANDLE, last_set = VK_NULL_HANDLE;
            need_bind = true;
        };
        // The draw's textures, as a descriptor set (shared by draws with the
        // same ones). Unused slots get the white texture and one sampler, so
        // they don't split sets.
        // (The textures found last, by their ids' low bits: each draw that changed one looked all eight up in the table of
        // some hundred. A texture stays where it is in that while the frame is recorded; its view is read anew.)
        struct { int32_t id = -1; const Spare* texture = nullptr; } found[64];
        const auto texture_at = [&](int32_t id) -> const Spare* {
            auto& last = found[uint32_t(id) % 64];
            if (last.id == id) return last.texture;
            const auto it = textures.find(id);
            if (it == textures.end()) return nullptr;
            return last.id = id, last.texture = &it->second;
        };
        const auto textures_of = [&](const gx::Draw& d) {
            if (last_set && alike(d.textures, last_textures) && alike(d.samplers, last_samplers))
                return last_set;
            TextureSetKey key;
            for (int m = 0; m < 8; ++m) {
                VkImageView view = white.view;
                VkSampler smp = unused_sampler;
                if (d.textures[m] >= 0) {
                    int shift = 0;
                    if (const Spare* const t = texture_at(d.textures[m])) view = t->image.view, shift = t->lod_shift;
                    gx::Sampler sm = d.samplers[m];
                    if (shift && sm.mip) [[unlikely]]  // (a replacement larger or smaller by 2^shift: the same distances, the same detail)
                        sm.min_lod = uint8_t(std::clamp(sm.min_lod + 16 * shift, 0, 255)), sm.max_lod = uint8_t(std::clamp(sm.max_lod + 16 * shift, 0, 255));
                    smp = sampler(sm);
                }
                key.bindings[m] = {view, smp};
            }
            std::memcpy(last_textures, d.textures, sizeof last_textures);
            std::memcpy(last_samplers, d.samplers, sizeof last_samplers);
            return last_set = texture_set(key);
        };
        for (size_t pi = 0; pi < f.packets.size(); ++pi) {
            const gx::Packet& pk = f.packets[pi];
            if (scene.drawing && pi > scene.end) finish_scene(cmd, s, f), forget();
            if (probing && probe_i > 0) probe(probe_i);
            if (probing) ++probe_i;
            if (leaving && pk.kind == gx::Packet::kCopy && f.copies[pk.index].to_xfb) {  // (the last packet: can_leave)
                const gx::Copy& c = f.copies[pk.index];
                if (owed && !covers(efb_rect(c.src), efb_rect(owed->src))) settle(cmd, 0);  // (a clear this one's doesn't cover)
                end_efb(cmd);
                watch_xfb(c);
                clear_after(cmd, c);
                const uint32_t dest = c.dest & 0x1FFFFFFFu;
                if (std::find(xfbs_left.begin(), xfbs_left.end(), dest) == xfbs_left.end()) xfbs_left.push_back(dest);
                continue;
            }
            if (pk.kind != gx::Packet::kDraw) {
                resolve_from(pi + 1);  // (for the pass the copy or conversion begins)
                if (pk.kind == gx::Packet::kCopy) {
                    if (fg_due && f.copies[pk.index].to_xfb) make_frame_between(cmd, s, f.copies[pk.index]);
                    const size_t last = read_depths(cmd, s, f, pi);
                    if (last + 1 == pi) copy(cmd, s, f.copies[pk.index]);
                    else pi = last, resolve_from(pi + 1);
                    // The last of a run of copies the CPU reads: the work so far goes to the GPU now.
                    const auto for_cpu = [&](size_t i) {
                        return i < f.packets.size() && f.packets[i].kind == gx::Packet::kCopy && f.copies[f.packets[i].index].to_memory &&
                               !f.copies[f.packets[i].index].to_xfb;
                    };
                    if (for_cpu(pi) && !for_cpu(pi + 1) && s.readbacks_handed < s.readbacks.size()) cmd = submit_cpu_copies(cmd, s);
                    else if (!lazy && !in_pass) begin_efb(cmd);
                } else {
                    convert(cmd, s, pk.index);
                }
                forget();
                continue;
            }
            const gx::Draw& d = f.draws[pk.index];
            VkViewport vp;
            if (!scene_viewport(d, vp) || d.scissor[2] <= 0 || d.scissor[3] <= 0) continue;
            const VkRect2D r = leaving ? left_rects[pk.index] : efb_rect(d.scissor);
            if (gx::Copy c; d.pipeline.depth_out == 1 && !probing && !scene.drawing && clears(f, d, vp, c)) {
                if (keep_replay) replay[pk.index].clear = int32_t(replay_clears.size()), replay_clears.push_back(c);
                if (r.extent.width == 0 || r.extent.height == 0) continue;
                if (in_pass) {
                    clear_now(cmd, c);
                    continue;
                }
                if (lazy && (!owed || covers(efb_rect(c.src), efb_rect(owed->src)))) {  // (the next pass begins with it)
                    owed = c;
                    continue;
                }
            }
            if (leaving && (r.extent.width == 0 || r.extent.height == 0)) {  // for its pictures between alone
                if (replay[pk.index].clear >= 0) continue;
                const DrawBlend db = draw_blend(f.states, d);
                replay[pk.index] = {gx_pipeline(db.key, d.shape, known_output(db.flags)), textures_of(d)};
                if (needs_registers() && s.parts_at[d.state].at[kPartRegisters] == kNotPlaced) {
                    place_registers(f.states, s.states, s.parts_at, d.state);
                    if (d.state == state_bound) state_bound = UINT32_MAX;  // (bound without them: a draw after this one needs them)
                }
                continue;
            }
            if (!in_pass) begin_planned(cmd, &f, pi);  // (the first draw since a copy, or of the frame)
            DrawBlend db = draw_blend(f.states, d);
            VkPipeline p = gx_pipeline(db.key, d.shape, known_output(db.flags));
            if (!p) [[unlikely]] {  // (refused, or still being made where the general shader is refused; not in `replay` either)
                if (!draws_undrawn++) rt::log("render: a draw is left out: the driver has made no pipeline for it");
                continue;
            }
            if (leaving && gpu.dynamic_blend && !left_color[pk.index]) {  // (with no colour to write, most need no pixel shader)
                db.key.blend = 0, db.key.write_mask = 0, db.key.logic = 0;
                db.second_pass = false;
            }
            if (p != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
                bound = p;
            }
            if (gpu.dynamic_blend && (!blend_set || !alike(db.key, blend_key))) {
                set_dynamic_blend(cmd, db.key);  // kept across GX pipelines; copies and clears reset it below
                blend_key = db.key, blend_set = true;
            }
            if (need_bind || d.pipeline.small_vertices != bound_small) {
                bind_vertices(cmd, s, d.pipeline.small_vertices);
                bound_small = d.pipeline.small_vertices;
            }
            if (need_bind) {
                vkCmdBindIndexBuffer(cmd, s.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                state_bound = UINT32_MAX;
                need_bind = false;
            }
            const bool whole = needs_registers() && s.parts_at[d.state].at[kPartRegisters] == kNotPlaced;
            if (whole) place_registers(f.states, s.states, s.parts_at, d.state);
            if (whole || d.state != state_bound) {
                StateParts at = s.parts_at[d.state];
                if (at.at[kPartRegisters] == kNotPlaced) at.at[kPartRegisters] = state_bound == UINT32_MAX ? 0 : parts_bound.at[kPartRegisters];  // (not read)
                if (state_bound == UINT32_MAX || at != parts_bound)
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 0, 1, &states_set, kParts, at.at.data());
                state_bound = d.state, parts_bound = at;
            }
            if (const VkDescriptorSet set = textures_of(d); set != bound_textures) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 1, 1, &set, 0, nullptr);
                bound_textures = set;
            }
            if (keep_replay) replay[pk.index].pipeline = p, replay[pk.index].textures = bound_textures;
            const float sc = float(scale);
            if (r.extent.width == 0 || r.extent.height == 0) continue;
            if (!same_valid || !alike(vp, last_viewport)) vkCmdSetViewport(cmd, 0, 1, &vp), last_viewport = vp;
            if (!same_valid || !alike(r, last_scissor)) vkCmdSetScissor(cmd, 0, 1, &r), last_scissor = r;
            if (!same_valid || d.cull != last_cull) vkCmdSetCullMode(cmd, VkCullModeFlags(d.cull)), last_cull = d.cull;
            if (!same_valid || d.depth_test != last_depth_test) vkCmdSetDepthTestEnable(cmd, d.depth_test), last_depth_test = d.depth_test;
            if (!same_valid || d.depth_write != last_depth_write) vkCmdSetDepthWriteEnable(cmd, d.depth_write), last_depth_write = d.depth_write;
            if (!same_valid || d.depth_func != last_depth_func)
                vkCmdSetDepthCompareOp(cmd, VkCompareOp(d.depth_func)), last_depth_func = d.depth_func;
            // Lines and points: GX's widths are in sixths of an EFB pixel.
            float point = 1.0f;
            if (d.pipeline.topology == 1) {
                const float width = float(d.line_width) / 6.0f * sc;
                if (gpu.wide_lines) {
                    // Always: only line pipelines have it dynamic, so another
                    // pipeline in between forgets it (lines are rare).
                    vkCmdSetLineWidth(cmd, std::clamp(width, 1.0f, gpu.max_line_width));
                } else if (d.line_width != 6) {
                    static bool said = false;
                    approximated(said, "lines are one pixel wide: this GPU has no wide lines");
                }
            } else if (d.pipeline.topology == 2) {
                point = std::clamp(float(d.point_size) / 6.0f * sc, 1.0f, gpu.max_point_size);
                if (!gpu.large_points && d.point_size != 6) {
                    static bool said = false;
                    approximated(said, "points are one pixel: this GPU has no large points");
                }
            }
            if (d.pipeline.no_clip && !gpu.depth_clamp) {
                static bool said = false;
                approximated(said, "draws with clipping off are cut at the near and far planes: this GPU has no depth clamp");
            }
            // (In FSR 3's scene the EFB's pixels are smaller: the dither's grid and the fog's range go by them.)
            const Push push{d.has, db.flags, scene.drawing ? sc * scene.ky : sc, point, float(xscale) * (scene.drawing ? scene.kx : 1.0f)};
            if (!same_valid || !alike(push, last_push)) {
                vkCmdPushConstants(cmd, gx_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
                last_push = push;
            }
            if (db.second_pass) begin_mark(cmd);
            else if (!stencil_valid) set_stencil(cmd, Stencil::kOff, 0);
            const bool counted_draw = begin_count(cmd, d, p, uint32_t(pi));
            if (d.direct) {
                // Lists and strips need no indices: the topology says which.
                static constexpr VkPrimitiveTopology kList[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                                 VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
                static constexpr VkPrimitiveTopology kStrip[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                                                                  VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
                const VkPrimitiveTopology t = (d.direct == 2 ? kStrip : kList)[d.pipeline.topology];
                if (!topology_valid || t != last_topology) vkCmdSetPrimitiveTopology(cmd, t), last_topology = t, topology_valid = true;
                vkCmdDraw(cmd, d.index_count, 1, d.first_index, 0);
            } else {
                const VkPrimitiveTopology t = kTopologyLists[d.pipeline.topology];
                if (!topology_valid || t != last_topology) vkCmdSetPrimitiveTopology(cmd, t), last_topology = t, topology_valid = true;
                vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
            }
            if (counted_draw) end_count(cmd);
            same_valid = true;
            if (db.second_pass) {  // (its own pipeline and state: everything is set again for the next draw)
                constant_alpha_pass(cmd, f.states, d, r);
                bound = VK_NULL_HANDLE, bound_textures = VK_NULL_HANDLE;
                blend_set = same_valid = topology_valid = false;
                need_bind = true;
            }
        }
        if (scene.drawing) finish_scene(cmd, s, f);
        if (probing) probe(probe_i);
        end_efb(cmd);
        efb_resolve = 0;
        if (timestamps) {
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, timestamps, slot * 2 + 1);
            timed[slot] = true;
        }
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        submit(cmd, s.fence, s.readbacks_handed < s.readbacks.size() ? ++cpu_ticket : 0);
        hand_readbacks(s);
        if (probing) {
            vkDeviceWaitIdle(gpu.device);
            report_probe(f, static_cast<const uint8_t*>(probe_buf.mapped), probe_i);
            probe_buf.destroy(gpu);
            copy_dumps = nullptr;
            // The texture copies as PAM files (RGBA), numbered in order as Dolphin's DumpEFBTarget numbers its.
            const char* dir = std::getenv("MKDD_PROBE_DIR");
            for (size_t i = 0; i < dumps.size(); ++i) {
                CopyDump& dmp = dumps[i];
                if (dir) {
                    char name[512];
                    std::snprintf(name, sizeof name, "%s/copy_n%06u_%ux%u_%u.pam", dir, unsigned(i), dmp.w, dmp.h, dmp.format & 0xFF);
                    if (FILE* fp = std::fopen(name, "wb")) {
                        std::fprintf(fp, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", dmp.w, dmp.h);
                        std::fwrite(dmp.buf.mapped, 1, size_t(dmp.w) * dmp.h * 4, fp);
                        std::fclose(fp);
                    }
                }
                dmp.buf.destroy(gpu);
            }
            rt::log("probe: %llu texture copies in the frame%s", static_cast<unsigned long long>(dumps.size()), dir ? " (saved)" : "");
        }
        // What the frame released, after drawing it: a texture can be made and
        // released in the same frame (two copies to one address), and draws
        // before the release still use it. Spare once this frame's fence passes.
        for (const int32_t id : f.released) release_texture(id, s);
        gx::recorder_stats().gpu_textures.store(textures.size(), std::memory_order_relaxed);
        gx::recorder_stats().gpu_spares.store(spares.size(), std::memory_order_relaxed);
        // Copies of a new size: a scene draws them anew each frame, and the first frames' are still in use in the
        // next two, so two more of each are made meanwhile.
        if (!copies_missing.empty()) {
            VkDeviceSize bytes = 0;
            for (size_t i = 0, n = copies_missing.size(); i < n; ++i) {
                bytes += VkDeviceSize{copies_missing[i].width} * copies_missing[i].height * 8;
                copies_missing.push_back(MemoryKeeper::Picture(copies_missing[i]));
            }
            if (bytes <= kMostCopiesAhead) {
                keeper.prepare(copies_missing);
                copies_due = true, copies_asked = frames;
            }
            copies_missing.clear();
        }
        ++frames;
        const gx::Copy* const told = f.foretold && !f.copies.empty() ? &f.copies.back() : nullptr;
        foretold_picture = told && told->to_xfb ? f.serial : 0;
        if (++pass_frames == 1200) {
            const double n = double(pass_frames);
            rt::log("render: the EFB's passes (last 1200 frames): %.1f a frame, %.1f MB read from memory to begin them and %.1f MB written back; "
                    "%llu copies to the screen already made by the early frame end", double(pass_count) / n, double(pass_read) / n / 1048576.0,
                    double(pass_written) / n / 1048576.0, static_cast<unsigned long long>(confirmed_frames));
            pass_count = pass_read = pass_written = pass_frames = confirmed_frames = 0;
        }
    }
    // The real copy of the frame before, when it came out as the early frame end foretold (recorder.hpp):
    // its picture is made already, from the same EFB. Only what it clears is left to do. (At the
    // game's own frame rate that is every frame: made again, it was a second copy of the whole
    // picture, and two passes over the whole EFB to begin and end with.)
    uint64_t foretold_picture = 0;  // the frame drawn last, if its last copy was foretold (Frame::serial)
    uint64_t confirmed_frames = 0;
    bool confirmed(gx::Frame& f) {
        const uint64_t before = std::exchange(foretold_picture, 0);
        if (const uint64_t left = std::exchange(left_serial, 0); f.confirming && left && f.serial == left + 1 && !f.copies.empty()) {
            // The copy of a picture left out: there is nothing in the EFB to copy, only the clearing is due.
            for (gx::Texture& t : f.textures) late_textures.push_back(std::move(t));
            f.textures.clear();
            for (const int32_t id : f.released) release_texture(id, slots[slot]);
            f.released.clear();
            watch_xfb(f.copies.back()), note_clear(f.copies.back()), owe(f.copies.back());
            gx::recorder_stats().confirmed.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        if (!f.confirming || !f.as_foretold || !before || f.serial != before + 1 || samples > 1 || f.captured || keep_replay) return false;
        if (f.packets.size() != 1 || f.copies.size() != 1 || !f.textures.empty() || !f.released.empty()) return false;
        const gx::Copy& c = f.copies[0];
        if (!c.to_xfb || !xfbs.contains(c.dest & 0x1FFFFFFFu)) return false;
        watch_xfb(c), note_clear(c);
        clear_after(VK_NULL_HANDLE, c);  // (outside a pass: owed)
        ++confirmed_frames;
        gx::recorder_stats().confirmed.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // ---- pictures between frames (interp.hpp)

    void discard_held() {
        // Replay commands read the held frame's slot buffers and descriptors.
        // Finish them before an ordinary frame can reuse either slot.
        make_own();  // (nobody could later)
        if (held) {
            for (const Slot& b : between) host::wait_fence(gpu.device, b.fence, "a picture between two frames");
        }
        if (held_prev) gx::recycle_frame(std::move(held_prev));
        if (held) gx::recycle_frame(std::move(held));
        replay.clear();
        can_blend = can_replay = false;
        blender = {};
        why_not = -1;
    }

    // The frame just drawn is kept, with the one before it, for render_between.
    void render_held(std::unique_ptr<gx::Frame> f) {
        // MKDD_INTERP_LOG: what the pictures between cost, every 600 frames (with interp.cpp's lines in its file).
        static const bool costs = [] { const char* e = std::getenv("MKDD_INTERP_LOG"); return e && *e; }();
        if (costs && ++cost_frames >= 600) {
            rt::log("render: pictures between frames, the last 600 frames: %llu pictures, %.3f ms each on this thread, %.3f ms on the GPU (%u views, %llu draws in the newest frame)",
                    static_cast<unsigned long long>(cost_pictures), cost_pictures ? double(cost_cpu_ns) / 1e6 / double(cost_pictures) : 0.0,
                    cost_gpu_timed ? double(cost_gpu_ns) / 1e6 / double(cost_gpu_timed) : 0.0, blender.counts().views,
                    static_cast<unsigned long long>(held ? held->draws.size() : 0));
            cost_frames = cost_pictures = cost_cpu_ns = cost_gpu_ns = cost_gpu_timed = 0;
        }
        // A foretold copy already known to be wrong: the frame is drawn with the real one.
        if (const gx::RealCopy r = gx::real_copy(); f->foretold && !f->copies.empty() && r.serial == f->serial)
            take_copy(f->copies.back(), r.copy), real_taken = r.serial;
        // (Paired before it is drawn: whether there will be pictures between says how much of it is.)
        const bool follows = held && !held->copies.empty() && !f->copies.empty() && held->copies.back().to_xfb && held->copies.back().clear &&
                             held->copies.back().clear_color && held->copies.back().clear_depth && f->copies.back().to_xfb &&
                             std::none_of(f->packets.begin(), f->packets.end(), [](const gx::Packet& pk) { return pk.kind == gx::Packet::kConvert; });
        const bool pairs = follows && blender.pair(*held, *f);
        // (Not before the EFB for pictures between is there: if there is no memory for it, the frame's own is all there is.)
        leave_own = pairs && efb_between.image && can_leave(*f);
        keep_replay = true;
        render(*f);
        keep_replay = false;
        if (held_prev) gx::recycle_frame(std::move(held_prev));
        held_prev = std::move(held);
        held = std::move(f);
        ++held_number, drawing_recorded = false;
        can_blend = can_replay = false;
        own_left = std::exchange(leaving, false);
        // Why a frame has no pictures between, said when the reason changes.
        const auto because = [this](int why, const char* text) {
            if (why != why_not) rt::log("render: pictures between frames: %s", text);
            why_not = why;
        };
        if (!held_prev || held_prev->copies.empty() || held->copies.empty()) return;
        // A picture between starts from what the frame started from. That is known
        // without keeping a copy of the EFB when the frame before ended by clearing
        // it (this game's always do); otherwise, and where the picture changes its
        // pixel format in mid-frame, there are no pictures between for this frame.
        const gx::Copy& last = held_prev->copies.back();
        if (!last.to_xfb || !last.clear || !last.clear_color || !last.clear_depth || !held->copies.back().to_xfb) {
            char text[160];
            std::snprintf(text, sizeof text, "none, the frame before didn't end by clearing the EFB (to the frame buffer %d, clear %d, colour %d, depth %d)",
                          last.to_xfb, last.clear, last.clear_color, last.clear_depth);
            return because(1 + last.to_xfb + 2 * last.clear + 4 * last.clear_color + 8 * last.clear_depth, text);
        }
        if (!follows) return because(20, "none, the frame changes the EFB's pixel format part way");
        between_clear = last;
        can_replay = true;
        can_blend = pairs;
        // (Nothing moved since the frame before: the frame is shown again, not drawn again. Not said: a
        // scene can stand still every other frame.)
        if (!can_blend && blender.counts().still) return;
        because(can_blend ? 0 : 21, can_blend ? "drawn" : "none, nothing pairs with the frame before (a change of scene)");
    }

    // The held frame's picture at `phase` between the frame before (0) and itself
    // (1): its draws again, into an EFB of their own, with the blended states.
    // Texture copies aren't made again (the frame's own, made when it was drawn,
    // are what its draws sample, and what the next frame finds): only what they
    // clear is cleared. Null when this frame can't be blended; the caller then
    // shows the frame's own picture.
    const Image* render_between(float phase) {
        take_real_copy();
        if (!held || !can_blend) return nullptr;
        between_next = (between_next + 1) % 3;
        return draw_picture(phase, between_xfb[between_next]);
    }
    // A wrong foretold copy (a movie's start or end: the copy filter or the EFB's format changed
    // after the frame ended) whose real copy has come since the held frame was drawn: the frame's
    // copy is the real one from now on, for the pictures between and for its own picture, which
    // is drawn again (at phase 1, the frame as it was drawn) with it. Nothing waits for it.
    static void take_copy(gx::Copy& to, const gx::Copy& real) {
        std::memcpy(to.src, real.src, sizeof to.src);
        to.dest = real.dest, to.dest_width = real.dest_width, to.dest_height = real.dest_height;
        to.half_scale = real.half_scale, to.efb_alpha = real.efb_alpha, to.gamma = real.gamma;
        std::memcpy(to.filter, real.filter, sizeof to.filter);
        to.clamp_top = real.clamp_top, to.clamp_bottom = real.clamp_bottom;
        // (Not what it clears: the EFB was cleared as foretold, and the next frame starts from that.)
    }
    bool after_loss = false;  // (after_device_loss)
    bool take_real_copy() {  // true: the held frame's own picture was drawn again
        if (!held || !held->foretold || held->copies.empty()) return false;
        const gx::RealCopy r = gx::real_copy();
        if (r.serial != held->serial || r.serial == real_taken) return false;
        real_taken = r.serial;
        take_copy(held->copies.back(), r.copy);
        if (own_left) {  // (not made yet: with the real one, when it is)
            if (const uint32_t dest = r.copy.dest & 0x1FFFFFFFu; std::find(xfbs_left.begin(), xfbs_left.end(), dest) == xfbs_left.end()) xfbs_left.push_back(dest);
        }
        if (!can_replay || own_left) return false;
        return draw_picture(1.0f, xfbs[held->copies.back().dest & 0x1FFFFFFFu]) != nullptr;
    }
    void swap_between() {  // the EFB's images and those for pictures between frames
        std::swap(efb, efb_between), std::swap(efb_depth, efb_depth_between), std::swap(efb_depth_rt, efb_depth_between_rt);
        std::swap(efb_ms, efb_ms_between), std::swap(efb_depth_ms, efb_depth_ms_between), std::swap(efb_depth_ms_rt, efb_depth_ms_between_rt);
    }
    const Image* draw_picture(float phase, Image& picture) {
        const uint64_t cost0 = gx::now_ns();
        ++cost_pictures;
        const gx::Frame& f = *held;
        between_slot ^= 1u;
        Slot& s = between[between_slot];
        host::wait_fence(gpu.device, s.fence, "a picture between two frames");
        const uint64_t fence_ns = gx::now_ns() - cost0;
        recycle(s);  // (a picture made again at a new size left its old image here)
        const unsigned q = 4 + 2 * between_slot;
        if (between_timed[between_slot]) {
            uint64_t t[2];
            if (vkGetQueryPoolResults(gpu.device, timestamps, q, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                between_gpu_ns += uint64_t(double((t[1] - t[0]) & tick_mask) * ns_per_tick), ++between_gpu_timed,
                    cost_gpu_ns += uint64_t(double((t[1] - t[0]) & tick_mask) * ns_per_tick), ++cost_gpu_timed;
            between_timed[between_slot] = false;
        }
        drawing_used[0][between_slot] = drawing_used[1][between_slot] = false;
        reset_descriptors(s);
        s.parts_used = 0;
        if (drawing_of != held_number) {
            kept_drawing ^= 1u, drawing_of = held_number, drawing_recorded = false;
            for (unsigned k = 0; k < 2; ++k)  // (the last held frame's pictures have come since: this never waits)
                if (std::exchange(drawing_used[kept_drawing][k], false)) host::wait_fence(gpu.device, between[k].fence, "a picture between two frames");
            Slot& to = drawings[kept_drawing];
            reset_descriptors(to);
            lay_out(f.states, to);
            if (to.states.size < drawing_bytes) {
                keeper.give_back(to.states);
                to.states = Buffer::on_device(gpu, std::max<VkDeviceSize>(drawing_bytes + drawing_bytes / 2, kLeastStates),
                                              VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            }
        }
        Slot& drew = drawings[kept_drawing];
        if (ensure(s.states, drawing_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                   std::max<VkDeviceSize>(drawing_bytes + drawing_bytes / 2, kLeastStates) - drawing_bytes)) between_holds[between_slot] = 0;
        // What stays is written once a held frame into each of the two; what moves over it each time.
        // (At the end, phase 1, nothing is moved: over a picture before it, all of it again.)
        auto* const states_out = static_cast<uint8_t*>(s.states.mapped);
        if (between_holds[between_slot] != held_number || phase >= 1.0f) write_parts(f.states, drew.parts_at, states_out), between_holds[between_slot] = held_number;
        if (can_blend) blender.parts(f, phase, states_out, moved_at[0], moved_at[1]);
        if (!efb_between.image) {
            efb_between = Image::try_create(gpu, efb.width, efb.height, kColor, kEfbUsage);
            // (Its depth is for its pass alone; with multisampling the samples', and nothing resolves it.)
            const bool made = efb_between.image && (samples > 1 ? make_samples(efb_ms_between, efb_depth_ms_between, efb_depth_ms_between_rt, true)
                                                                : (efb_depth_between = make_depth(efb.width, efb.height, efb_depth_between_rt, 1, true)).image != VK_NULL_HANDLE);
            if (!made) {
                if (efb_between.image) efb_between.destroy(gpu);
                can_blend = false;  // (this frame's; the next one tries again)
                if (!between_refused) {
                    notice = "The graphics memory has no room for pictures between the game's frames at this render resolution: the game's own frame rate is shown.";
                    rt::log("render: %s", notice.c_str());
                }
                between_refused = true;
                return nullptr;
            }
            between_refused = false;
            one_time([&](VkCommandBuffer c) {
                host::transition(c, efb_between.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
                // (Every picture's first pass clears the rest.)
                if (efb_ms_between.image) host::transition(c, efb_ms_between.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
                host::transition(c, samples > 1 ? efb_depth_ms_between.image : efb_depth_between.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, depth_aspects());
            });
        }
        check(vkResetFences(gpu.device, 1, &s.fence), "vkResetFences");
        check(vkResetCommandBuffer(s.cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkCommandBuffer cmd = s.cmd;
        check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        if (timestamps) {
            vkCmdResetQueryPool(cmd, timestamps, q, 2);
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, timestamps, q);
        }
        {
            const auto states_barrier = [&](VkPipelineStageFlags2 from, VkAccessFlags2 wrote, VkPipelineStageFlags2 to, VkAccessFlags2 reads) {
                VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, from, wrote, to, reads};
                VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                d.memoryBarrierCount = 1, d.pMemoryBarriers = &mb;
                vkCmdPipelineBarrier2(cmd, &d);
            };
            // (The picture before may still read what is copied over.)
            states_barrier(VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            const VkBufferCopy all{0, 0, drawing_bytes};
            vkCmdCopyBuffer(cmd, s.states.buffer, drew.states.buffer, 1, &all);
            states_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, VK_ACCESS_2_UNIFORM_READ_BIT);
        }
        // Its draws can be run again where only its last copy, its last packet, shows them: that copy is each
        // picture's own.
        size_t xfb_left = 0;
        for (const gx::Packet& pk : f.packets) xfb_left += pk.kind == gx::Packet::kCopy && f.copies[pk.index].to_xfb;
        static const bool kept_on = [] { const char* e = std::getenv("MKDD_KEEP_DRAWING"); return !e || *e != '0'; }();
        const bool keeps = kept_on && xfb_left == 1 && f.packets.back().kind == gx::Packet::kCopy && f.copies[f.packets.back().index].to_xfb;
        const bool again = keeps && drawing_recorded && drawing_true_color == true_color;
        const VkCommandBuffer first = cmd;
        if (keeps) {
            check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
            cmd = drew.cmd;
            if (!again) {
                // (Recorded again only for another kind of picture of the same frame, which may be running it.)
                for (unsigned k = 0; k < 2; ++k)
                    if (std::exchange(drawing_used[kept_drawing][k], false)) host::wait_fence(gpu.device, between[k].fence, "a picture between two frames");
                check(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer");
                bi.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
                check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
                reset_descriptors(drew);
            }
        }
        // The frame's vertices, indices and pixel registers are where its own drawing left them.
        const Slot& drawn = slots[slot];
        const VkDescriptorSet states_set = again ? VK_NULL_HANDLE : states_descriptors(keeps ? drew : s, drew.states.buffer, drawn.states.buffer);
        swap_between();  // (copies and clears go by these)
        const std::optional<gx::Copy> frames_own = std::exchange(owed, std::nullopt);  // (what the frame's own EFB is owed)
        const VkRect2D own_color_behind = color_behind, own_depth_behind = depth_behind;
        lazy = false;
        if (!again) {
            pixel_barrier(cmd, {}, kCopies);
            // With multisampling, only the copies to the frame buffer read the EFB: each pass before one
            // resolves its colour.
            efb_resolve = xfb_left ? kResolveColor : 0;
            efb_done = false;
            // (Its depth is read by nothing after the pass, unless a copy to the frame buffer splits it; nor are its samples.)
            begin_pass(cmd, {{0, 0}, {efb.width, efb.height}}, &between_clear, &between_clear, samples == 1 || xfb_left > 1, xfb_left > 1);
            VkPipeline bound = VK_NULL_HANDLE;
            VkDescriptorSet bound_textures = VK_NULL_HANDLE;
            bool fresh = true;  // nothing set since the pass began or a copy
            gx::PipelineKey blend_key{};
            uint8_t bound_small = 0;
            uint32_t state_bound = UINT32_MAX;
            std::array<uint32_t, kParts> bound_at{};
            const float sx = float(xscale), sc = float(scale);
            VkViewport last_viewport{};
            VkRect2D last_scissor{};
            Push last_push{};
            uint8_t last_cull = 0, last_depth_test = 0, last_depth_write = 0, last_depth_func = 0;
            VkPrimitiveTopology last_topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            for (const gx::Packet& pk : f.packets) {
                if (pk.kind == gx::Packet::kCopy) {
                    if (keeps && f.copies[pk.index].to_xfb) break;  // (below)
                    if (f.copies[pk.index].to_xfb) efb_resolve = --xfb_left ? kResolveColor : 0, efb_done = !xfb_left;  // (for the pass the copy begins)
                    copy(cmd, s, f.copies[pk.index], &picture);
                    if (efb_done) break;  // (what follows its last copy isn't in the picture)
                    bound = VK_NULL_HANDLE, bound_textures = VK_NULL_HANDLE, fresh = true;
                    continue;
                }
                const Replay& rp = replay[pk.index];
                if (rp.clear >= 0) {
                    clear_now(cmd, replay_clears[size_t(rp.clear)]);
                    continue;
                }
                if (!rp.pipeline) continue;  // not drawn in the frame either (an empty viewport or scissor)
                const gx::Draw& d = f.draws[pk.index];
                VkRect2D r{{d.scissor[0] * int(xscale), d.scissor[1] * int(scale)}, {uint32_t(d.scissor[2]) * xscale, uint32_t(d.scissor[3]) * scale}};
                clamp_rect(r);
                if (r.extent.width == 0 || r.extent.height == 0) continue;
                const DrawBlend db = draw_blend(f.states, d);
                if (rp.pipeline != bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, rp.pipeline), bound = rp.pipeline;
                if (gpu.dynamic_blend && (fresh || !alike(db.key, blend_key)))
                    set_dynamic_blend(cmd, db.key), blend_key = db.key;
                if (fresh || d.pipeline.small_vertices != bound_small) {
                    bind_vertices(cmd, drawn, d.pipeline.small_vertices);
                    bound_small = d.pipeline.small_vertices;
                }
                if (fresh) {
                    vkCmdBindIndexBuffer(cmd, drawn.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                }
                if (fresh || d.state != state_bound) {
                    std::array<uint32_t, kParts> at = drew.parts_at[d.state].at;
                    at[kPartPixel] = drawn.parts_at[d.state].at[kPartPixel];
                    at[kPartRegisters] = drawn.parts_at[d.state].at[kPartRegisters];
                    if (at[kPartRegisters] == kNotPlaced) at[kPartRegisters] = 0;  // (its pipeline doesn't read them)
                    if (fresh || at != bound_at) vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 0, 1, &states_set, kParts, at.data());
                    state_bound = d.state, bound_at = at;
                }
                if (rp.textures != bound_textures)
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 1, 1, &rp.textures, 0, nullptr), bound_textures = rp.textures;
                const VkViewport vp{d.viewport[0] * sx, d.viewport[1] * sc, d.viewport[2] * sx, d.viewport[3] * sc,
                                    std::clamp(d.viewport[4], 0.0f, 1.0f), std::clamp(d.viewport[5], 0.0f, 1.0f)};
                if (fresh || !alike(vp, last_viewport)) vkCmdSetViewport(cmd, 0, 1, &vp), last_viewport = vp;
                if (fresh || !alike(r, last_scissor)) vkCmdSetScissor(cmd, 0, 1, &r), last_scissor = r;
                if (fresh || d.cull != last_cull) vkCmdSetCullMode(cmd, VkCullModeFlags(d.cull)), last_cull = d.cull;
                if (fresh || d.depth_test != last_depth_test) vkCmdSetDepthTestEnable(cmd, d.depth_test), last_depth_test = d.depth_test;
                if (fresh || d.depth_write != last_depth_write) vkCmdSetDepthWriteEnable(cmd, d.depth_write), last_depth_write = d.depth_write;
                if (fresh || d.depth_func != last_depth_func) vkCmdSetDepthCompareOp(cmd, VkCompareOp(d.depth_func)), last_depth_func = d.depth_func;
                float point = 1.0f;
                if (d.pipeline.topology == 1 && gpu.wide_lines) vkCmdSetLineWidth(cmd, std::clamp(float(d.line_width) / 6.0f * sc, 1.0f, gpu.max_line_width));
                else if (d.pipeline.topology == 2) point = std::clamp(float(d.point_size) / 6.0f * sc, 1.0f, gpu.max_point_size);
                const Push push{d.has, db.flags, sc, point, sx};
                if (fresh || !alike(push, last_push)) {
                    vkCmdPushConstants(cmd, gx_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
                    last_push = push;
                }
                if (db.second_pass) begin_mark(cmd);
                else if (!stencil_valid) set_stencil(cmd, Stencil::kOff, 0);
                static constexpr VkPrimitiveTopology kStrip[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                                                                  VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
                const VkPrimitiveTopology t = d.direct == 2 ? kStrip[d.pipeline.topology] : kTopologyLists[d.pipeline.topology];
                if (fresh || t != last_topology) vkCmdSetPrimitiveTopology(cmd, t), last_topology = t;
                if (d.direct) vkCmdDraw(cmd, d.index_count, 1, d.first_index, 0);
                else vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
                fresh = false;
                if (db.second_pass) constant_alpha_pass(cmd, f.states, d, r), bound = VK_NULL_HANDLE, bound_textures = VK_NULL_HANDLE, fresh = true;
            }
            end_efb(cmd);
        }
        if (keeps) {
            if (!again) check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer"), drawing_recorded = true, drawing_true_color = true_color;
            cmd = another(s);
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
            efb_resolve = 0, efb_done = true;
            copy(cmd, s, f.copies[f.packets.back().index], &picture);
        }
        efb_resolve = 0;
        efb_done = false;
        owed = frames_own;
        color_behind = own_color_behind, depth_behind = own_depth_behind;
        swap_between();
        if (timestamps) {
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, timestamps, q + 1);
            between_timed[between_slot] = true;
        }
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        const VkCommandBuffer all[3] = {first, drew.cmd, cmd};
        submit(keeps ? std::span<const VkCommandBuffer>(all) : std::span<const VkCommandBuffer>(&first, 1), s.fence);
        drawing_used[kept_drawing][between_slot] = true;
        cost_cpu_ns += gx::now_ns() - cost0;
        between_draw_ns += gx::now_ns() - cost0 - fence_ns, ++between_drawn;
        return picture.image ? &picture : nullptr;
    }

    void destroy() {
        vkDeviceWaitIdle(gpu.device);
        poll_readbacks();
        gx::set_ticket_wait(nullptr, nullptr);
        keeper.stop();
        large_spare.destroy(gpu);
        vkDestroySemaphore(gpu.device, cpu_timeline, nullptr);
        for (Slot* each : {&slots[0], &slots[1], &between[0], &between[1], &drawings[0], &drawings[1]}) {
            Slot& s = *each;
            for (Spare& g : s.garbage) g.image.destroy(gpu);
            for (Buffer& row : s.rows) row.destroy(gpu);
            s.vertices.destroy(gpu);
            s.indices.destroy(gpu);
            s.states.destroy(gpu);
            s.staging.destroy(gpu);
            s.large.destroy(gpu);
            s.before.destroy(gpu);
            s.readback.destroy(gpu);
            vkDestroyDescriptorPool(gpu.device, s.descriptors, nullptr);
            for (VkDescriptorPool more : s.more_descriptors) vkDestroyDescriptorPool(gpu.device, more, nullptr);
            vkDestroyFence(gpu.device, s.fence, nullptr);
            vkDestroyCommandPool(gpu.device, s.pool, nullptr);
        }
        for (auto& [k, t] : textures) t.image.destroy(gpu);
        if (efb_depth_sampler) vkDestroySampler(gpu.device, efb_depth_sampler, nullptr);
        if (texture_pool) vkDestroyDescriptorPool(gpu.device, texture_pool, nullptr);
        for (auto& [p, last] : texture_pools_old) vkDestroyDescriptorPool(gpu.device, p, nullptr);
        for (Spare& sp : spares) sp.image.destroy(gpu);
        for (auto& [k, x] : xfbs) x.destroy(gpu);
        stop_specialization();
        for (auto& [k, p] : pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, p] : clear_pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, p] : copy_pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, v] : samplers) vkDestroySampler(gpu.device, v, nullptr);
        vkDestroySampler(gpu.device, efb_sampler, nullptr);
        for (VkPipelineLayout l : {gx_layout, clear_layout, copy_layout}) vkDestroyPipelineLayout(gpu.device, l, nullptr);
        for (VkDescriptorSetLayout l : {states_layout, motion_states_layout, textures_layout, copy_set_layout}) vkDestroyDescriptorSetLayout(gpu.device, l, nullptr);
        for (VkShaderModule m : {gx_vert, fs_vert, clear_frag, copy_frag}) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (auto& kinds : tev_modules)
            for (auto& early : kinds)
                for (auto& centroid : early)
                    for (VkShaderModule m : centroid) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkQueryPool pool : {timestamps, counts_shaded, counts_kept})
            if (pool) vkDestroyQueryPool(gpu.device, pool, nullptr);
        efb.destroy(gpu);
        if (efb_between.image) efb_between.destroy(gpu), destroy_depth(efb_depth_between, efb_depth_between_rt);
        destroy_samples(efb_ms, efb_depth_ms, efb_depth_ms_rt);
        destroy_samples(efb_ms_between, efb_depth_ms_between, efb_depth_ms_between_rt);
        for (Image& x : between_xfb)
            if (x.image) x.destroy(gpu);
        if (efb_other.image) efb_other.destroy(gpu);
        destroy_depth(efb_depth, efb_depth_rt);
        white.destroy(gpu);
        fsr3_join();
        fsr3_inputs.destroy();
        qilin::gfx::fsr3_upscale_shutdown();
        qilin::gfx::fsr3_fg_shutdown();
        for (VkPipeline p : motion_pipelines)
            if (p) vkDestroyPipeline(gpu.device, p, nullptr);
        if (motion_layout) vkDestroyPipelineLayout(gpu.device, motion_layout, nullptr);
        for (VkShaderModule m : {motion_vs, motion_fs})
            if (m) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (Image* im : {&scene_depth, &fg_hudless, &fg_with_hud, &fg_out, &made_picture})
            if (im->image) im->destroy(gpu);
    }
};

void Renderer::after_device_loss() { impl_->after_loss = true; }
void Renderer::set_specialization(bool on) { impl_->specialize_on = on; }
Renderer::Renderer(host::Gpu& gpu, unsigned scale, unsigned anisotropy, unsigned msaa) : impl_(std::make_unique<Impl>(gpu, scale)) {
    impl_->wanted_samples = msaa;  // (create keeps what the device has of it)
    try {
        impl_->create();
    } catch (const host::DeviceLost&) {  // (its threads and all it made: the caller tries again on another device)
        impl_->destroy();
        throw;
    }
    impl_->set_texture_filtering(float(anisotropy), 0.0f);
}
void Renderer::set_anisotropy(unsigned level) { set_texture_filtering(level, impl_->lod_bias); }
void Renderer::set_field_rate(double hz) { impl_->field_hz = float(hz); }
void Renderer::set_lod_bias(float bias) { impl_->set_texture_filtering(impl_->anisotropy, bias); }
void Renderer::set_texture_filtering(unsigned level, float bias) { impl_->set_texture_filtering(float(level), bias); }
void Renderer::set_shown(const host::Image* image) { impl_->shown = image ? image->image : VK_NULL_HANDLE; }
void Renderer::request_scale(unsigned scale) { impl_->wanted_scale = std::clamp(scale, 1u, 8u); }
std::string Renderer::take_notice() { return std::exchange(impl_->notice, {}); }
unsigned Renderer::scale() const { return impl_->scale; }
VkPipelineCache Renderer::pipeline_cache() const { return impl_->pipeline_cache; }
unsigned Renderer::requested_scale() const { return impl_->wanted_scale ? impl_->wanted_scale : impl_->asked_scale ? impl_->asked_scale : impl_->scale; }
void Renderer::request_widening(float times) { impl_->widening = std::clamp(times, 1.0f, 3.0f); }
unsigned Renderer::width_scale() const { return impl_->xscale; }
void Renderer::set_true_color(bool on) { impl_->true_color = on; }
void Renderer::set_msaa(unsigned samples) { impl_->wanted_samples = impl_->supported_samples(samples); }
bool Renderer::early_cover() {
#if defined(__APPLE__)
    return false;
#else
    static const bool on = [] { const char* e = std::getenv("MKDD_EARLY_COVER"); return !e || std::strcmp(e, "0") != 0; }();
    return on;
#endif
}
unsigned Renderer::msaa() const { return impl_->wanted_samples; }
uint64_t Renderer::efb_passes() const { return impl_->passes_begun; }
unsigned Renderer::max_msaa() const { return impl_->max_samples; }
void Renderer::set_racing(bool on) { impl_->racing = on; }
void Renderer::save_soon() { impl_->save_soon(); }
void Renderer::give_back_memory() {
    impl_->give_back_spares("the system is short of memory"), impl_->give_back_unused(0);
    impl_->drop_remembered();
}
std::atomic<unsigned> Renderer::refuse_pipelines_for_test{0};
uint64_t Renderer::draws_undrawn() const { return impl_->draws_undrawn; }
void Renderer::save_now() {
    if (impl_->saves_off.load(std::memory_order_relaxed)) return;
    // The records the saver hasn't taken, and those the drawing thread hasn't handed it yet (the
    // pipelines first met since the last save: they were lost when the game ended itself, and were
    // compiled again at the next start). Under save_io: a periodic save under way finishes first.
    const std::lock_guard io(impl_->save_io);
    std::vector<uint8_t> keys;
    {
        std::lock_guard lock(impl_->spec_lock);
        keys.swap(impl_->keys_to_write);
        keys.insert(keys.end(), impl_->keys_new.begin(), impl_->keys_new.end());
        impl_->keys_new.clear();
        impl_->keys_waiting.store(false, std::memory_order_relaxed);
    }
    impl_->save_now(keys);
}
Renderer::~Renderer() { impl_->destroy(); }
void Renderer::render_held(std::unique_ptr<gx::Frame> frame) {
    const uint64_t t0 = gx::now_ns(), c0 = thread_cpu_ticks();
    const gx::CpuCopiesDrawing drawing;
    impl_->render_held(std::move(frame));
    gx::RecorderStats& st = gx::recorder_stats();
    st.render_ns.fetch_add(gx::now_ns() - t0, std::memory_order_relaxed);
    st.render_ticks.fetch_add(thread_cpu_ticks() - c0, std::memory_order_relaxed);
    st.rendered.fetch_add(1, std::memory_order_relaxed);
}
const host::Image* Renderer::render_between(float phase) { return impl_->render_between(phase); }
bool Renderer::take_real_copy() { return impl_->take_real_copy(); }
const host::Image* Renderer::before_held() const {
    const auto dest = [](const std::unique_ptr<gx::Frame>& f) {
        return f && !f->copies.empty() && f->copies.back().to_xfb ? f->copies.back().dest & 0x1FFFFFFFu : 0;
    };
    const uint32_t before = dest(impl_->held_prev);
    // (Left out and never made, as those are that nobody asked for: the caller has it drawn, at phase 0.)
    if (!impl_->can_blend || !before || before == dest(impl_->held) || std::ranges::find(impl_->xfbs_left, before) != impl_->xfbs_left.end()) return nullptr;
    const auto it = impl_->xfbs.find(before);
    return it == impl_->xfbs.end() || !it->second.image ? nullptr : &it->second;
}
const gx::Frame* Renderer::held() const { return impl_->held.get(); }
void Renderer::discard_held() { impl_->discard_held(); }
const interp::Blender::Counts& Renderer::pairing() const { return impl_->blender.counts(); }
std::vector<DrawCost> Renderer::draw_costs(gx::Frame& frame) {
    if (!impl_->gpu.counters) return {};
    impl_->counting = true;
    render(frame);
    impl_->counting = false;
    return impl_->take_costs();
}
double Renderer::between_gpu_ms() const {
    return impl_->between_gpu_timed ? double(impl_->between_gpu_ns) / 1e6 / double(impl_->between_gpu_timed) : 0.0;
}
uint64_t Renderer::between_timed() const { return impl_->between_gpu_timed; }
uint64_t Renderer::between_gpu_ns() const { return impl_->between_gpu_ns; }
uint64_t Renderer::between_draw_ns() const { return impl_->between_draw_ns; }
uint64_t Renderer::between_drawn() const { return impl_->between_drawn; }
void Renderer::finish_copies() {
    vkDeviceWaitIdle(impl_->gpu.device);
    impl_->poll_readbacks();
}
bool Renderer::leaves_out() const { return impl_->fsr3_ratio <= 0; }
bool Renderer::leave_out(gx::Frame& frame) {
    if (!impl_->leave_out(frame)) return false;
    gx::recorder_stats().left_out.fetch_add(1, std::memory_order_relaxed);
    return true;
}
void Renderer::render(gx::Frame& frame) {
    const uint64_t t0 = gx::now_ns(), c0 = thread_cpu_ticks();
    const gx::CpuCopiesDrawing drawing;
    impl_->render(frame);
    gx::RecorderStats& st = gx::recorder_stats();
    st.render_ns.fetch_add(gx::now_ns() - t0, std::memory_order_relaxed);
    st.render_ticks.fetch_add(thread_cpu_ticks() - c0, std::memory_order_relaxed);
    st.rendered.fetch_add(1, std::memory_order_relaxed);
}
bool Renderer::cpu_wrote_xfb(uint32_t address) { return impl_->cpu_wrote_xfb(address); }
void Renderer::set_fsr3(float ratio, bool frame_generation, float sharpness) {
    impl_->fsr3_ratio = ratio > 0.0f ? std::clamp(ratio, 1.0f, 3.0f) : 0.0f;
    impl_->fsr3_frame_generation = ratio > 0.0f && frame_generation;
    impl_->fsr3_sharpness = sharpness;
    if (!impl_->fsr3_frame_generation) impl_->made_for = 0;
}
bool Renderer::fsr3_refused() const { return impl_->fsr3_ready == 0; }
bool Renderer::fsr3_frames_refused() const { return impl_->fg_ready == 0; }
void Renderer::lose_fsr3_for_test() { impl_->fsr3_lost(); }
void Renderer::keep_for_motion(std::unique_ptr<gx::Frame> frame) { impl_->keep_for_motion(std::move(frame)); }
const host::Image* Renderer::take_made(uint32_t address) {
    if (!impl_->made_for || impl_->made_for != (address & 0x1FFFFFFFu) || !impl_->made_picture.image) return nullptr;
    impl_->made_for = 0;
    return &impl_->made_picture;
}
const host::Image* Renderer::xfb(uint32_t address) { return impl_->picture_at(address); }

}  // namespace mkdd


