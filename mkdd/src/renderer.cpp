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
// doesn't write back what is cleared before anything reads it. With multisampling it resolves only
// what it covers, joined with what the next copy reads that isn't resolved yet (`stale`).
//
// Two frames are in flight at most: each has its own command buffer, fence,
// buffers and descriptor pool, and frees what the guest released once its
// fence says the GPU is done with it.
//
// Runtime code: no std::format (macOS 10.15).
#include "renderer.hpp"
#include "qilin/host/cache_file.hpp"
#include "interp.hpp"
#include "recorder.hpp"
#include "priority.hpp"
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
#include <optional>
#include <set>
#include <span>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "qilin/host/paths.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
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

struct Push {
    uint32_t state, has, flags;
    float scale;
    float point_size;
    float scale_x;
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
struct Spare {
    Image image;
    VkImageUsageFlags usage = 0;
    uint64_t since = 0;  // the frame it became spare
    int8_t lod_shift = 0;  // a texture pack's replacement: its draws' LOD range moves by this (gx::Texture::lod_shift)
};
constexpr VkImageUsageFlags kUploaded = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kCopied = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;  // read back by MKDD_PROBE
constexpr VkImageUsageFlags kEfbUsage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kXfb = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;  // sampled: the window draws it through a look
constexpr uint64_t kSpareFrames = 120;  // spares unused for two seconds are destroyed
constexpr size_t kMaxSpares = 64;

struct Slot {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    Buffer vertices, indices, states, staging;
    Buffer before;  // FSR 3: the states with last frame's matrices (the scene's motion)
    // Copies the CPU reads (gx::Copy::to_memory): four bytes a pixel in
    // `readback`, the work up to them submitted at once (submit_cpu_copies), and written to
    // guest memory when the GPU has passed them (texture.hpp).
    struct Readback {
        VkDeviceSize at;
        uint32_t dest, width, height;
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
    // The EFB's passes (begin_planned). `lazy`: this frame's are planned; if not (FSR 3's scenes,
    // MKDD_PROBE, MKDD_EFB_PASSES=whole) each takes in the whole EFB, begun as soon as the
    // last one ends. `owed`: what a copy clears, not done yet: the next pass begins with it, in the
    // next frame if this one has none left. settle() does it without waiting for one.
    bool lazy = false, in_pass = false, efb_done = false;
    std::optional<gx::Copy> owed;
    // With multisampling, where the samples may have been drawn since they were last resolved: a pass over
    // part of the EFB resolves only that part, so what is read has to be looked up here (need_resolved).
    // Exact, as rectangles that may overlap: a pass may leave the samples it has resolved unwritten, and
    // those must never be resolved again.
    struct Region {
        std::vector<VkRect2D> parts;
        void add(const VkRect2D& r) {
            if (!r.extent.width || !r.extent.height) return;
            std::erase_if(parts, [&](const VkRect2D& p) { return covers(r, p); });
            for (const VkRect2D& p : parts)
                if (covers(p, r)) return;
            parts.push_back(r);
            if (parts.size() > 32) parts = {within({{0, 0}, {INT32_MAX, INT32_MAX}})};  // (all of these have their samples)
        }
        void remove(const VkRect2D& r) {
            std::vector<VkRect2D> left;
            for (const VkRect2D& p : parts) {
                const VkRect2D both = shared_part(p, r);
                if (!both.extent.width) {
                    left.push_back(p);
                    continue;
                }
                const uint32_t above = uint32_t(both.offset.y - p.offset.y), before = uint32_t(both.offset.x - p.offset.x);
                const uint32_t below = p.extent.height - above - both.extent.height, after = p.extent.width - before - both.extent.width;
                if (above) left.push_back({p.offset, {p.extent.width, above}});
                if (below) left.push_back({{p.offset.x, both.offset.y + int32_t(both.extent.height)}, {p.extent.width, below}});
                if (before) left.push_back({{p.offset.x, both.offset.y}, {before, both.extent.height}});
                if (after) left.push_back({{both.offset.x + int32_t(both.extent.width), both.offset.y}, {after, both.extent.height}});
            }
            parts = std::move(left);
        }
        // The least rectangle around what of it is in `r`.
        VkRect2D within(const VkRect2D& r) const {
            VkRect2D all{};
            for (const VkRect2D& p : parts) all = joined(all, shared_part(p, r));
            return all;
        }
    };
    struct Stale {
        Region color, depth;
    };
    Stale stale, stale_between;  // (the second: the EFB's for pictures between frames)
    VkRect2D pass_area{};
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
    bool make_samples(Image& color, Image& depth, VkImageView& depth_rt) {
        if (samples == 1) return true;
        color = Image::try_create(gpu, efb.width, efb.height, kColor,
                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 1,
                              VkSampleCountFlagBits(samples));
        if (color.image) depth = make_depth(efb.width, efb.height, depth_rt, samples);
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
    };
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
    // Its pipelines being made (plan_scene), and what came of frame generation's.
    std::future<void> fsr3_warm;
    int fg_warm = -1;
    std::string fg_warm_why;
    void fsr3_join() {
        if (!fsr3_warm.valid()) return;
        fsr3_warm.get();
        if (fg_warm >= 0 && fg_ready < 0) {
            fg_ready = fg_warm;
            if (!fg_ready) rt::log("render: FSR 3 frame generation is off: %s", fg_warm_why.c_str());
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

    static constexpr float kTickMs = 1000.0f / 59.94f;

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
        ensure(s.before, std::max<size_t>(1, f.states.size()) * sizeof(gx::State), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        if (scene.paired) motion_blender.states(f, 0.0f, static_cast<gx::State*>(s.before.mapped));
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
        const VkDescriptorSetLayout sets[] = {states_layout, states_layout};
        VkPushConstantRange pr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push) + 8};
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
                                                     false, nullptr, layout, false, false, 1, VK_FORMAT_R16G16_SFLOAT);
        return true;
    }

    // The scene's motion: each of its draws that writes depth drawn again into the motion image
    // (which holds none elsewhere), tested less-or-equal against the depth it left (the same
    // position, rounded alike: fsr3_object_motion.vert), nothing written to the depth.
    void draw_motion(VkCommandBuffer cmd, Slot& s, const gx::Frame& f, VkDescriptorSet states_set) {
        if (!motion_layout && !make_motion()) {
            rt::log("render: FSR 3: no motion vectors (their pipeline layout couldn't be made)");
            motion_off = true;
            return;
        }
        VkDescriptorSet before_set = allocate(s, states_layout);
        VkDescriptorBufferInfo bufi{s.before.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = before_set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr.pBufferInfo = &bufi;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = fsr3_inputs.motion_view();
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingAttachmentInfo depth = color;
        depth.imageView = stencil ? efb_depth_rt : efb_depth.view;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {scene.width, scene.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        ri.pDepthAttachment = &depth;
        if (stencil) ri.pStencilAttachment = &depth;
        vkCmdBeginRendering(cmd, &ri);
        const VkDescriptorSet sets[2] = {states_set, before_set};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, motion_layout, 0, 2, sets, 0, nullptr);
        vkCmdBindIndexBuffer(cmd, s.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdSetDepthTestEnable(cmd, VK_TRUE);
        vkCmdSetDepthWriteEnable(cmd, VK_FALSE);
        vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_LESS_OR_EQUAL);
        set_stencil(cmd, Stencil::kOff, 0);
        int bound = -1;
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
                const VkBuffer buffers[2] = {s.vertices.buffer, s.vertices.buffer};
                const VkDeviceSize offsets[2] = {vertices_at(layout), zeros_at};
                vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
                bound = layout;
            }
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &r);
            vkCmdSetCullMode(cmd, VkCullModeFlags(d.cull));
            struct {
                Push p;
                float half[2];
            } push{{d.state, d.has, 0, float(scale) * scene.ky, 1.0f, float(xscale) * scene.kx}, {vp.width * 0.5f, vp.height * 0.5f}};
            vkCmdPushConstants(cmd, motion_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
            if (d.direct) {
                vkCmdSetPrimitiveTopology(cmd, d.direct == 2 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
                vkCmdDraw(cmd, d.index_count, 1, d.first_index, 0);
            } else {
                vkCmdSetPrimitiveTopology(cmd, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
                vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
            }
            ++scene.motion_draws;
        }
        vkCmdEndRendering(cmd);
        barrier(cmd);
    }

    // The end of FSR 3's scene (inside the EFB's rendering, which goes on after): its depth kept,
    // the motion vectors, the upscaler into the whole EFB, and upscaling, the depth scaled up.
    void finish_scene(VkCommandBuffer cmd, Slot& s, const gx::Frame& f, VkDescriptorSet states_set) {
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
                fsr3_ready = 0;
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
        if (scene.paired && !motion_off) draw_motion(cmd, s, f, states_set);
        scene.drawing = false;
        qilin::gfx::Fsr3UpscaleInput in{};
        in.color = efb.view, in.depth = scene_depth.view, in.motion = fsr3_inputs.motion_view(), in.output = fsr3_inputs.output_view();
        in.render_w = w, in.render_h = h, in.out_w = efb.width, in.out_h = efb.height;
        in.jitter_x = scene.jitter_x, in.jitter_y = scene.jitter_y;
        in.dt_ms = kTickMs;  // (the game's tick: it steps by retraces, not by the clock)
        in.near_z = scene.near_z, in.far_z = scene.far_z, in.fov_y = scene.fov_y;
        in.reset = scene.reset;
        in.hdr = false;
        in.sharpness = fsr3_sharpness;
        scene.resets += scene.reset;
        if (!qilin::gfx::fsr3_upscale_record(cmd, in)) {
            rt::log("render: FSR 3 is off: the upscaler failed");  // (from the next frame: this one's scene stays as drawn)
            fsr3_ready = 0;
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
            if (!fg_ready) rt::log("render: FSR 3 frame generation is off: %s", why.c_str());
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
            fg_ready = 0;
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
    Image efb_between, efb_depth_between, between_xfb[3];
    bool between_timed[2] = {};
    uint64_t between_gpu_ns = 0, between_gpu_timed = 0;
    uint64_t cost_frames = 0, cost_pictures = 0, cost_cpu_ns = 0, cost_gpu_ns = 0, cost_gpu_timed = 0;  // MKDD_INTERP_LOG
    // GPU time per frame: two timestamps a slot, where the queue has them.
    VkQueryPool timestamps = VK_NULL_HANDLE;
    double ns_per_tick = 0;
    uint64_t tick_mask = 0;
    bool timed[2] = {};
    uint64_t last_end = 0;  // the timestamp the last frame timed ended at
    bool last_end_known = false;
    uint64_t frames = 0;

    VkShaderModule gx_vert, gx_frag, gx_frag_depth, fs_vert, clear_frag, copy_frag;
    VkShaderModule gx_frag_stages[16];  // specialised, by TEV stage count
    VkShaderModule gx_frag_early, gx_frag_stages_early[16];  // the same with early tests (PipelineKey::depth_out 2)
    // The alpha test for each sample (build_gx), early tests or not: the ubershader's, and specialised
    // to 1-4 TEV stages (more: the ubershader's, specialised by its constants).
    static constexpr unsigned kCoverStages = 4;
    VkShaderModule gx_frag_cover{}, gx_frag_cover_early{}, gx_frag_cover_stages[kCoverStages]{}, gx_frag_cover_stages_early[kCoverStages]{};
    // The plain modules with centroid inputs (with_centroid), for multisampled draws: the same four kinds.
    VkShaderModule gx_frag_ms{}, gx_frag_depth_ms{}, gx_frag_stages_ms[16]{}, gx_frag_early_ms{}, gx_frag_stages_early_ms[16]{};
    VkDescriptorSetLayout states_layout, textures_layout, copy_set_layout;
    VkPipelineLayout gx_layout, clear_layout, copy_layout;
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
        bool operator<(const SpecKey& o) const {
            const int c = std::memcmp(&k, &o.k, sizeof k);
            return c != 0 ? c < 0 : shape != o.shape ? shape < o.shape : samples < o.samples;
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
    // Shapes a draw is waiting for (drawn by the ubershader meanwhile): the
    // workers take these before the rest of the queue, so what's on screen now
    // (a new effect, the first time) is specialised first, not after the
    // remembered ones queued at start. A job taken from either is done once.
    std::deque<SpecKey> spec_urgent;
    std::set<SpecKey> spec_started;                                 // taken by a worker (under spec_lock)
    std::set<SpecKey> promoted;                                     // already sent to spec_urgent (main thread)
    std::vector<std::pair<SpecKey, VkPipeline>> spec_done;          // compiled, not yet taken
    std::vector<std::pair<PipelineKey, VkPipeline>> uber_done;      // the same, the ubershader's
    decltype(spec_done) spec_taken;
    decltype(uber_done) uber_taken;
    std::atomic<bool> pipeline_results{false};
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
    // Writing the cache and the keys: a thread of its own, at most every 20 s
    // (and at the end), never the drawing thread.
    std::thread saver;
    std::condition_variable save_wake;
    bool save_wanted = false, save_quit = false;
    std::atomic<bool> save_retry{false};
    host::SaveFailures save_failures;    // under spec_lock
    std::atomic<bool> saves_off{false};  // (save_failures gave up: nothing is written again)
    std::vector<uint8_t> keys_to_write;  // under spec_lock
    std::chrono::steady_clock::time_point last_save{};
    uint64_t stalls = 0;      // pipelines compiled on the drawing thread
    double stall_ms = 0;
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
    std::filesystem::path cache_path;
    size_t cache_saved_at = 0;  // pipelines (both kinds) when the cache was last written
    uint64_t draws_specialized = 0, draws_total = 0;
    VkDeviceSize small_at = 0, tiny_at = 0, zeros_at = 0;  // this frame's compact vertices of each kind and zeros, in the vertex buffer
    VkDeviceSize vertices_at(uint8_t layout) const { return layout == gx::kLayoutTiny ? tiny_at : layout == gx::kLayoutSmall ? small_at : 0; }
    double spec_ms = 0;      // time the worker spent compiling (under spec_lock)
    uint64_t spec_count = 0;
    double taken_spec_ms = 0;
    uint64_t taken_spec_count = 0;
    std::map<unsigned, VkPipeline> clear_pipelines;  // colour mask | depth write << 4 | samples << 8
    std::map<uint32_t, VkPipeline> copy_pipelines;   // by the samples a pixel they draw into
    std::map<SamplerKey, VkSampler> samplers;
    struct SamplerChoice { gx::Sampler raw{}; VkSampler handle = VK_NULL_HANDLE; };
    std::array<SamplerChoice, 32> sampler_choices;
    struct TextureDescriptor { VkDescriptorSet set = VK_NULL_HANDLE; uint64_t frame = 0; };
    std::unordered_map<TextureSetKey, TextureDescriptor, TextureSetHash> texture_sets;
    uint64_t texture_set_frame = 0;
    VkSampler efb_sampler = VK_NULL_HANDLE, efb_depth_sampler = VK_NULL_HANDLE;  // linear for colour, nearest for depth

    std::unordered_map<int32_t, Spare> textures;  // by id, with the usage they were made for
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
    void give_back_spares() {
        rt::log("render: the graphics memory is full: %zu spare images given back", spares.size());
        std::erase_if(spares, [this](Spare& sp) {
            if (sp.image.image == shown) return false;
            sp.image.destroy(gpu);
            return true;
        });
    }

    // An image of this size and use: a spare one if there is one.
    // `shared`: its memory may be part of a block shared with others (textures, EFB copies:
    // Image::create); a spare that is never goes to an image that may not (a picture shown).
    Image obtain(uint32_t w, uint32_t h, uint32_t levels, VkImageUsageFlags usage, bool shared = false) {
        for (size_t i = 0; i < spares.size(); ++i) {
            const Image& im = spares[i].image;
            if (spares[i].usage == usage && im.width == w && im.height == h && im.levels == levels && im.image != shown &&
                (shared || !im.pool_block)) {
                Image found = im;
                spares[i] = spares.back();
                spares.pop_back();
                return found;
            }
        }
        gx::recorder_stats().images_made.fetch_add(1, std::memory_order_relaxed);
        if (const Image im = Image::try_create(gpu, w, h, kColor, usage, levels, VK_SAMPLE_COUNT_1_BIT, shared); im.image) return im;
        give_back_spares();
        return Image::create(gpu, w, h, kColor, usage, levels, VK_SAMPLE_COUNT_1_BIT, shared);
    }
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
        if (frames >= next_spare_expiry) {
            next_spare_expiry = UINT64_MAX;
            std::erase_if(spares, [this](Spare& sp) {
                const uint64_t expiry = sp.since + kSpareFrames + 1;
                if (frames < expiry || sp.image.image == shown) {
                    next_spare_expiry = std::min(next_spare_expiry, std::max(expiry, frames + 1));
                    return false;
                }
                sp.image.destroy(gpu);
                return true;
            });
        }
        if (spares.size() > cap) {
            const auto age = [this](const Spare& sp) { return sp.image.image == shown ? UINT64_MAX : sp.since; };
            const auto keep = spares.end() - static_cast<std::ptrdiff_t>(cap);
            std::nth_element(spares.begin(), keep, spares.end(), [&](const Spare& a, const Spare& b) { return age(a) < age(b); });
            for (auto it = spares.begin(); it != keep; ++it) it->image.destroy(gpu);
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
        }
        anisotropy = a;
        lod_bias = b;
    }

    // ---- setup

    // An EFB depth image, and with a stencil its view of both aspects for drawing into (the
    // image's own view, of the depth alone, is the one copies sample).
    // `n` samples: a multisampled one's (drawn into, cleared; never sampled). Either is cleared
    // whole with vkCmdClearDepthStencilImage. FSR 3 and the probe also copy from the resolved image.
    Image make_depth(uint32_t w, uint32_t h, VkImageView& both, uint32_t n = 1) {
        constexpr VkImageUsageFlags attachment = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        const VkImageUsageFlags usage = n > 1 ? attachment : attachment | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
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
    } kStages[16] = {{kGxFragStages1, sizeof kGxFragStages1}, {kGxFragStages2, sizeof kGxFragStages2}, {kGxFragStages3, sizeof kGxFragStages3}, {kGxFragStages4, sizeof kGxFragStages4}, {kGxFragStages5, sizeof kGxFragStages5}, {kGxFragStages6, sizeof kGxFragStages6}, {kGxFragStages7, sizeof kGxFragStages7}, {kGxFragStages8, sizeof kGxFragStages8}, {kGxFragStages9, sizeof kGxFragStages9}, {kGxFragStages10, sizeof kGxFragStages10}, {kGxFragStages11, sizeof kGxFragStages11}, {kGxFragStages12, sizeof kGxFragStages12}, {kGxFragStages13, sizeof kGxFragStages13}, {kGxFragStages14, sizeof kGxFragStages14}, {kGxFragStages15, sizeof kGxFragStages15}, {kGxFragStages16, sizeof kGxFragStages16}};

    // The embedded SPIR-V is already in the form needed by the plain shader.
    VkShaderModule tev_module(const uint32_t* code, size_t bytes, bool early_tests, bool centroid = false) {
        if (!early_tests && !dual && !centroid) return module(gpu.device, code, bytes);
        std::vector<uint32_t> spv = early_tests ? with_early_tests(code, bytes) : std::vector<uint32_t>(code, code + bytes / 4);
        if (dual) spv = with_second_output(std::move(spv));
        if (centroid) spv = with_centroid(std::move(spv));
        return module(gpu.device, spv.data(), spv.size() * sizeof(uint32_t));
    }

    void make_msaa_modules() {
        if (gx_frag_ms) return;
        gx_frag_ms = tev_module(kGxFrag, sizeof kGxFrag, false, true);
        gx_frag_depth_ms = tev_module(kGxFragDepth, sizeof kGxFragDepth, false, true);
        gx_frag_early_ms = tev_module(kGxFrag, sizeof kGxFrag, true, true);
        for (unsigned i = 0; i < 16; ++i) {
            gx_frag_stages_ms[i] = tev_module(kStages[i].code, kStages[i].bytes, false, true);
            gx_frag_stages_early_ms[i] = tev_module(kStages[i].code, kStages[i].bytes, true, true);
        }
        gx_frag_cover = tev_module(kGxFragCoverage, sizeof kGxFragCoverage, false, true);
        gx_frag_cover_early = tev_module(kGxFragCoverage, sizeof kGxFragCoverage, true, true);
        static constexpr struct {
            const uint32_t* code;
            size_t bytes;
        } kCover[kCoverStages] = {{kGxFragCoverStages1, sizeof kGxFragCoverStages1}, {kGxFragCoverStages2, sizeof kGxFragCoverStages2},
                                  {kGxFragCoverStages3, sizeof kGxFragCoverStages3}, {kGxFragCoverStages4, sizeof kGxFragCoverStages4}};
        for (unsigned i = 0; i < kCoverStages; ++i) {
            gx_frag_cover_stages[i] = tev_module(kCover[i].code, kCover[i].bytes, false, true);
            gx_frag_cover_stages_early[i] = tev_module(kCover[i].code, kCover[i].bytes, true, true);
        }
    }

    void create() {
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
        for (Slot* each : {&slots[0], &slots[1], &between[0], &between[1]}) {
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
        gx_frag = tev_module(kGxFrag, sizeof kGxFrag, false);
        gx_frag_depth = tev_module(kGxFragDepth, sizeof kGxFragDepth, false);
        gx_frag_early = tev_module(kGxFrag, sizeof kGxFrag, true);
        for (unsigned i = 0; i < 16; ++i) {
            gx_frag_stages[i] = tev_module(kStages[i].code, kStages[i].bytes, false);
            gx_frag_stages_early[i] = tev_module(kStages[i].code, kStages[i].bytes, true);
        }
        if (samples > 1) make_msaa_modules();
        fs_vert = module(gpu.device, kFullscreenVert, sizeof kFullscreenVert);
        clear_frag = module(gpu.device, kClearFrag, sizeof kClearFrag);
        copy_frag = module(gpu.device, kCopyFrag, sizeof kCopyFrag);
        // Layouts.
        VkDescriptorSetLayoutBinding b0{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 1;
        li.pBindings = &b0;
        check(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &states_layout), "vkCreateDescriptorSetLayout");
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

    bool lose_device = false;  // (Renderer::lose_device)
    void submit(Slot& s) { submit(s.cmd, s.fence); }
    // `ticket`: the value cpu_timeline takes when the GPU has done this (and all before it); 0: none.
    void submit(VkCommandBuffer cmd, VkFence fence, uint64_t ticket = 0) {
        VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cbi.commandBuffer = cmd;
        VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        signal.semaphore = cpu_timeline;
        signal.value = ticket;
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        si.commandBufferInfoCount = 1;
        si.pCommandBufferInfos = &cbi;
        if (ticket) si.signalSemaphoreInfoCount = 1, si.pSignalSemaphoreInfos = &signal;
        if (lose_device) [[unlikely]] lose_device = false, check(VK_ERROR_DEVICE_LOST, "vkQueueSubmit2");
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
                             uint32_t samples_here = 1, VkFormat color_format = kColor) {
        const VkPipelineShaderStageCreateInfo stages[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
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
        VkPipeline p;
        check(vkCreateGraphicsPipelines(gpu.device, pipeline_cache, 1, &pci, nullptr, &p), "vkCreateGraphicsPipelines");
        return p;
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
    gx::PipelineKey base_key(gx::PipelineKey k) const {
        if (!gpu.depth_clamp) k.no_clip = 0;
        if (!gpu.dynamic_blend) return k;
        k.blend = k.src = k.dst = k.src_alpha = k.dst_alpha = k.op = k.op_alpha = 0;
        k.write_mask = 0xF;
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
    VkPipeline build_gx(const gx::PipelineKey& k, const gx::ShapeWords* shape, uint32_t n) {
        int logic;
        VkPipelineColorBlendAttachmentState b = blend_for(k, logic);
        if (gpu.dynamic_blend && gpu.dynamic_logic) logic = 0;  // logic op enable and op are dynamic: any value
        static constexpr VkPrimitiveTopology kTopology[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                              VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
        // Specialisation: constants 1-70 are the shape's words (constant 0, the
        // switch, is fixed on in the specialised modules; an entry for it is ignored),
        // 73 the samples (the cover modules').
        constexpr uint32_t kCount = 1 + gx::kShapeWords;
        uint32_t values[kCount + 1];
        VkSpecializationMapEntry entries[kCount + 1];
        VkSpecializationInfo info{};
        if (shape) {
            values[0] = 1;
            for (uint32_t i = 0; i < gx::kShapeWords; ++i) values[1 + i] = (*shape)[i];
            for (uint32_t i = 0; i < kCount; ++i) entries[i] = {i, uint32_t(i * sizeof(uint32_t)), sizeof(uint32_t)};
            info = {kCount, entries, sizeof values, values};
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
        const bool early = k.depth_out == 2;
        const bool cover = n > 1 && k.depth_out != 1 && (k.depth_out == 0 || early_cover()) && (!shape || !test_passes((*shape)[gx::kShapeWords - 1]));
        if (cover) {
            values[kCount] = n;
            entries[kCount] = {73, uint32_t(kCount * sizeof(uint32_t)), sizeof(uint32_t)};
            info = shape ? VkSpecializationInfo{kCount + 1, entries, sizeof values, values} : VkSpecializationInfo{1, entries + kCount, sizeof values, values};
        }
        const unsigned stages = shape ? (((*shape)[0] >> 10) & 15) : 0;  // (less one)
        const VkShaderModule fs = cover ? shape && stages < kCoverStages ? (early ? gx_frag_cover_stages_early : gx_frag_cover_stages)[stages]
                                                                         : early ? gx_frag_cover_early : gx_frag_cover
                                  : n > 1 ? shape ? (early ? gx_frag_stages_early_ms : gx_frag_stages_ms)[stages]
                                            : k.depth_out == 1 ? gx_frag_depth_ms : early ? gx_frag_early_ms : gx_frag_ms
                                  : shape ? (early ? gx_frag_stages_early : gx_frag_stages)[stages]
                                  : k.depth_out == 1 ? gx_frag_depth : early ? gx_frag_early : gx_frag;
        return make_pipeline(gx_vert, fs, gx_layout, true, kTopology[k.topology], b, true, true, logic,
                             k.topology == 1 && gpu.wide_lines, shape || cover ? &info : nullptr, k.small_vertices, gpu.dynamic_blend,
                             k.no_clip != 0, n);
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
        if (keys_header_ok(kPipelineSeed, sizeof kPipelineSeed))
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
        if (gpu.dynamic_blend) {
            // Blend states are set per draw: the few pipelines left (each
            // topology, depth-writing or not, either vertex layout) are all
            // built now, so no draw ever waits for one.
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
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<VkPipeline> built(uber.size(), VK_NULL_HANDLE);
        std::atomic<size_t> next_uber{0};
        const auto build_some = [&] {
            for (size_t i; (i = next_uber.fetch_add(1, std::memory_order_relaxed)) < uber.size();)
                built[i] = build_gx(uber[i].key.k, nullptr, uber[i].key.samples);
        };
        {
            std::vector<std::thread> helpers;
            const size_t most = std::min<size_t>(uber.size(), std::min(4u, std::max(1u, std::thread::hardware_concurrency())));
            for (size_t i = 1; i < most; ++i) helpers.emplace_back(build_some);
            build_some();
            for (std::thread& t : helpers) t.join();
        }
        for (size_t i = 0; i < uber.size(); ++i) pipelines[{uber[i].key.k, uber[i].key.samples}] = built[i];
        if (!uber.empty())
            rt::log("pipelines: the ubershader's %llu built in %.0f ms before the first frame", static_cast<unsigned long long>(uber.size()),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        {
            std::lock_guard lock(spec_lock);
            spec_queue.insert(spec_queue.end(), spec.begin(), spec.end());
        }
        spec_wake.notify_all();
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
    };
    std::array<PipelineChoice, 64> pipeline_choices;
    uint64_t pipelines_version = 0;  // bumped whenever a pipeline is added to either map

    VkPipeline gx_pipeline(const gx::PipelineKey& raw, uint32_t shape) {
        const uint32_t index = shape ^ (uint32_t(raw.src) << 2) ^ raw.dst ^ (uint32_t(raw.write_mask) << 3) ^ raw.depth_out;
        PipelineChoice& choice = pipeline_choices[index % pipeline_choices.size()];
        if (choice.version == pipelines_version && choice.shape == shape && choice.prefer_specialization == specialize_on &&
            std::memcmp(&choice.raw, &raw, sizeof raw) == 0) {
            ++draws_total;
            if (choice.specialized) ++draws_specialized;
            return choice.p;
        }
        const uint64_t specialized_before = draws_specialized;
        VkPipeline p = gx_pipeline_lookup(raw, shape);
        choice = {raw, shape, pipelines_version, p, draws_specialized != specialized_before, specialize_on};
        return p;
    }

    VkPipeline gx_pipeline_lookup(const gx::PipelineKey& raw, uint32_t shape) {
        ++draws_total;
        const gx::PipelineKey k = base_key(raw);
        if (specialize != Specialize::kOff && specialize_on && k.depth_out != 1) {  // depth-writing draws (rare) keep the ubershader
            const SpecKey key{k, shape, samples};
            if (auto it = specialized.find(key); it != specialized.end()) {
                ++draws_specialized;
                return it->second;
            }
            if (specialize == Specialize::kSync) {
                const gx::ShapeWords w = gx::shape_words(shape);
                ++draws_specialized;
                if (requested.insert(key).second) remember(false, raw, shape);
                ++pipelines_version;
                return specialized[key] = build_gx(k, &w, samples);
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
            if (!p) {     // new to every run so far (or not reached yet): compile it here
                const auto t0 = std::chrono::steady_clock::now();
                p = build_gx(k, nullptr, samples);
                ++pipelines_version;
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                ++stalls, stall_ms += ms;
                if (stalls <= 64)
                    rt::log("pipelines: the ubershader's pipeline for a new blend state compiled on the drawing thread in %.0f ms", ms);
                if (uber_requested.insert({k, samples}).second) remember(true, raw, 0);
            }
        }
        return p;
    }

    // A worker: compiles queued pipelines, in order.
    // `urgent_only`: a worker that leaves the remembered ones to the others. With a phone's two
    // workers and hundreds of them on a first run, a second or so each on its slow cores, a shape on
    // screen waited for both to finish one before its own was begun, drawn by the ubershader meanwhile
    // (several times a specialised pipeline's work for the GPU).
    void compile_specialized(bool urgent_only) {
        set_this_thread_priority(Priority::background);  // the ubershaders cover it meanwhile
        host::throw_lost(true);
        try {
            compile_queued(urgent_only);
        } catch (const host::DeviceLost&) {  // (the drawing thread says it, at its next call)
        }
    }
    void compile_queued(bool urgent_only) {
        keep_off_fastest_cores();                         // (a phone's slower cores only)
        for (;;) {
            Job job;
            {
                std::unique_lock lock(spec_lock);
                bool found = false;
                while (!found) {
                    spec_wake.wait(lock, [&] { return spec_quit || (!urgent_only && !spec_queue.empty()) || !spec_urgent.empty(); });
                    if (spec_quit) return;
                    if (!spec_urgent.empty()) {
                        job = {false, spec_urgent.front()};
                        spec_urgent.pop_front();
                    } else {
                        job = spec_queue.front();
                        spec_queue.pop_front();
                    }
                    found = job.uber || spec_started.insert(job.key).second;  // the other copy of a promoted one: skip
                }
            }
            const auto t0 = std::chrono::steady_clock::now();
            VkPipeline p;
            if (job.uber) {
                p = build_gx(job.key.k, nullptr, job.key.samples);
            } else {
                const gx::ShapeWords w = gx::shape_words(job.key.shape);
                p = build_gx(job.key.k, &w, job.key.samples);
            }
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
        const size_t have = specialized.size() + pipelines.size();
        const auto now = std::chrono::steady_clock::now();
        if (!cache_path.empty() && !saves_off.load(std::memory_order_relaxed) && (have > cache_saved_at || keys_waiting.load(std::memory_order_relaxed) || save_retry.load(std::memory_order_relaxed)) && now - last_save > std::chrono::seconds(20)) {
            last_save = now;
            cache_saved_at = have;
            std::lock_guard lock(spec_lock);
            keys_to_write.insert(keys_to_write.end(), keys_new.begin(), keys_new.end());
            keys_new.clear();
            keys_waiting.store(false, std::memory_order_relaxed);
            save_wanted = true;
            save_wake.notify_all();
        }
        if (frames % 600 == 0 && draws_total)
            rt::log("pipelines: %llu specialised (%.0f ms each to compile), %llu compiling; %.0f%% of draws specialised (last 600 frames); "
                    "%llu compiled on the drawing thread (%.0f ms in all)",
                    static_cast<unsigned long long>(specialized.size()), taken_spec_count ? taken_spec_ms / double(taken_spec_count) : 0.0,
                    static_cast<unsigned long long>(requested.size() - specialized.size()),
                    100.0 * double(draws_specialized) / double(draws_total), static_cast<unsigned long long>(stalls), stall_ms);
        if (frames % 600 == 0) draws_specialized = draws_total = 0;
    }

    // The saver thread: the cache (vkGetPipelineCacheData needs no lock
    // against the workers' vkCreateGraphicsPipelines) and the new keys.
    void save_loop() {
        set_this_thread_priority(Priority::background);  // never ahead of a frame
        keep_off_fastest_cores();
        for (;;) {
            {
                std::unique_lock lock(spec_lock);
                save_wake.wait(lock, [&] { return save_wanted || save_quit; });
            }
            // The keys are taken and written under save_io, as Renderer::save_now does at the end:
            // pipelines.keys is rewritten whole with the records added, so two writers at once lost
            // one's batch, or put the header after records (a file the next start throws away).
            const std::lock_guard io(save_io);
            std::vector<uint8_t> keys;
            bool quit;
            {
                std::lock_guard lock(spec_lock);
                quit = save_quit;
                keys.swap(keys_to_write);
                save_wanted = false;
                save_retry.store(false, std::memory_order_relaxed);
            }
            if (!saves_off.load(std::memory_order_relaxed)) {
                const auto [keys_written, cache_written] = save_now(keys);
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
    std::pair<bool, bool> save_now(const std::vector<uint8_t>& keys) {  // (under save_io)
        const bool keys_written = keys.empty() || keys_path.empty() ||
            host::cache_file::append(keys_path, {reinterpret_cast<const char*>(keys.data()), keys.size()});
        if (cache_path.empty()) return {keys_written, true};
        size_t size = 0;
        if (vkGetPipelineCacheData(gpu.device, pipeline_cache, &size, nullptr) != VK_SUCCESS || size == 0)
            return {keys_written, false};
        std::vector<char> data(size);
        const VkResult result = vkGetPipelineCacheData(gpu.device, pipeline_cache, &size, data.data());
        if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || size == 0 || size > data.size())
            return {keys_written, false};
        return {keys_written, host::cache_file::write_sealed(cache_path, {data.data(), size})};
    }

    // The pipeline cache, from disk if there (the driver checks it's its own
    // and ignores it otherwise), the workers and the saver.
    void start_specialization() {
        if (const char* u = std::getenv("MKDD_UBERSHADER"); u && *u && *u != '0') specialize = Specialize::kOff;
        if (const char* s = std::getenv("MKDD_SPECIALIZE_SYNC"); s && *s && *s != '0') specialize = Specialize::kSync;
        std::vector<char> data;
        if (specialize != Specialize::kOff) {
            const auto read = [&] {
                data.clear();
                if (FILE* f = rt::open_file(cache_path, "rb")) {
                    char buf[65536];
                    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) data.insert(data.end(), buf, buf + n);
                    std::fclose(f);
                }
            };
            cache_path = host::user_folder() / "pipelines.bin";
            read();
            // Another card's: it stays for that one, and this one has a file of its own (a laptop's two,
            // a card chosen in the menu: each change threw the other's away, and the stutter of the first
            // start came back). Another driver's of the same card is written over.
            uint32_t header[4] = {};
            const std::string_view there = host::cache_file::unsealed({data.data(), data.size()}).value_or(std::string_view{});
            if (there.size() >= 32) std::memcpy(header, there.data(), sizeof header);
            if (header[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
                (header[2] != gpu.properties.vendorID || header[3] != gpu.properties.deviceID)) {
                char own[48];
                std::snprintf(own, sizeof own, "pipelines-%04x-%04x.bin", gpu.properties.vendorID, gpu.properties.deviceID);
                cache_path = host::user_folder() / own;
                read();
            }
        }
        // (Its hash first: a driver looks at the header alone, and one given damaged data may crash, at every start.)
        std::string_view saved = host::cache_file::unsealed({data.data(), data.size()}).value_or(std::string_view{});
        if (!data.empty() && !gpu.pipeline_cache_fits(saved.data(), saved.size())) {
            rt::log("render: the saved pipelines are another GPU's or driver's, or damaged: starting without them");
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
    void stop_specialization() {
        {
            std::lock_guard lock(spec_lock);
            spec_quit = true;
            spec_queue.clear(), spec_urgent.clear();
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
    VkPipeline clear_pipeline(unsigned mask, bool depth) {  // (into the EFB: its samples)
        auto& p = clear_pipelines[mask | (depth ? 16u : 0u) | samples << 8];
        if (p) return p;
        VkPipelineColorBlendAttachmentState b{};
        b.colorWriteMask = mask;
        p = make_pipeline(fs_vert, clear_frag, clear_layout, false, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, b, true, true, -1, false, nullptr,
                          gx::kLayoutFull, false, false, samples);
        return p;
    }

    // state.glsl's FLAG_LOD_BIAS and the player's bias in quarters, 8 more: for a device whose samplers have none.
    uint32_t shader_lod_bias() const { return (1u | uint32_t(std::lround(lod_bias * 4.0f) + 8) << 1) << 10; }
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

    void ensure(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage) {
        if (b.size >= size) return;
        b.destroy(gpu);
        b = Buffer::host_visible(gpu, std::max<VkDeviceSize>(size + size / 2, 65536), usage);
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
    static constexpr VkRect2D shared_part(const VkRect2D& a, const VkRect2D& b) {
        const int32_t x0 = std::max(a.offset.x, b.offset.x), y0 = std::max(a.offset.y, b.offset.y);
        const int32_t x1 = std::min(a.offset.x + int32_t(a.extent.width), b.offset.x + int32_t(b.extent.width));
        const int32_t y1 = std::min(a.offset.y + int32_t(a.extent.height), b.offset.y + int32_t(b.extent.height));
        if (x1 <= x0 || y1 <= y0) return {};
        return {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    }
    // What a copy may read of the EFB: its rectangle, and without the clamp bits lines above and below it.
    VkRect2D read_by(const gx::Copy& c) const {
        VkRect2D r = efb_rect(c.src);
        const int32_t above = c.clamp_top ? 0 : 4 * int32_t(scale), below = c.clamp_bottom ? 0 : 4 * int32_t(scale);
        r.offset.y -= above, r.extent.height += uint32_t(above + below);
        return shared_part(r, {{0, 0}, {efb.width, efb.height}});
    }
    // What a copy reads of the EFB, as efb_resolve has it.
    static unsigned reads_of(const gx::Copy& c) { return c.from_depth && !c.to_xfb ? kResolveDepth : kResolveColor; }
    // The part of the EFB a pass has to cover, besides what it draws, for `reads` (kResolve...) of `where` to
    // be resolved at its end.
    VkRect2D need_resolved(unsigned reads, const VkRect2D& where) const {
        if (samples == 1) return {};
        return joined(reads & kResolveColor ? stale.color.within(where) : VkRect2D{}, reads & kResolveDepth ? stale.depth.within(where) : VkRect2D{});
    }

    // A pass into the EFB over `area`. The clears: that attachment starts as the value, not from memory;
    // the keeps: it is written back. With multisampling, into the samples, and what efb_resolve
    // says is resolved at the end.
    void begin_pass(VkCommandBuffer cmd, const VkRect2D& area, const gx::Copy* clear_color, const gx::Copy* clear_depth, bool keep_color,
                    bool keep_depth) {
        const bool ms = samples > 1;
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = ms ? efb_ms.view : efb.view;
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = clear_color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        color.storeOp = keep_color ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        if (clear_color)
            for (int i = 0; i < 4; ++i) color.clearValue.color.float32[i] = float(clear_color->clear_rgba[i]) / 255.0f;
        VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depth.imageView = ms ? (stencil ? efb_depth_ms_rt : efb_depth_ms.view) : stencil ? efb_depth_rt : efb_depth.view;
        depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        depth.loadOp = clear_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = keep_depth ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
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
        vkCmdBeginRendering(cmd, &ri);
        stencil_valid = false;
        stencil_ref = 0;
        pass_area = area;
        in_pass = true;
        const uint64_t bytes = uint64_t{area.extent.width} * area.extent.height * 4 * samples;  // (colour or depth)
        ++pass_count;
        pass_read += bytes * ((clear_color ? 0u : 1u) + (clear_depth ? 0u : 1u));
        pass_written += bytes * ((keep_color ? 1u : 0u) + (keep_depth ? 1u : 0u));
        if (!ms) return;
        // (A pixel is resolved whole: a quarter of 4x's bytes, half of 2x's.)
        const auto resolved = [&](unsigned which, Region& old) {
            if (efb_resolve & which) old.remove(area), pass_written += bytes / samples;
            else old.add(area);
        };
        resolved(kResolveColor, stale.color), resolved(kResolveDepth, stale.depth);
    }
    void begin_efb(VkCommandBuffer cmd) { begin_pass(cmd, {{0, 0}, {efb.width, efb.height}}, nullptr, nullptr, true, true); }
    void end_efb(VkCommandBuffer cmd) {
        if (in_pass) vkCmdEndRendering(cmd);
        in_pass = false;
    }
    // The pass for the draws from packet `at` of `f` to the next copy or conversion (none: only
    // for what is owed, and for `also`), over their scissors and what is owed. (Its state is all still to
    // be set.)
    void begin_planned(VkCommandBuffer cmd, const gx::Frame* f, size_t at, const VkRect2D& also = {}) {
        const VkRect2D cleared = owed ? efb_rect(owed->src) : VkRect2D{};
        VkRect2D area = joined(cleared, also);
        const gx::Copy* next = nullptr;  // the copy that ends it
        VkRect2D read{};  // (what ends it reads and isn't resolved yet)
        for (size_t i = at; f && i < f->packets.size(); ++i) {
            const gx::Packet& pk = f->packets[i];
            if (pk.kind == gx::Packet::kDraw) {
                const gx::Draw& d = f->draws[pk.index];
                if (d.scissor[2] > 0 && d.scissor[3] > 0) area = joined(area, efb_rect(d.scissor));
                continue;
            }
            if (pk.kind == gx::Packet::kCopy) next = &f->copies[pk.index];
            for (; i < f->packets.size() && f->packets[i].kind == gx::Packet::kCopy; ++i) {  // (what ends it reads: see resolve_need)
                const gx::Copy& c = f->copies[f->packets[i].index];
                read = joined(read, need_resolved(efb_resolve & reads_of(c), read_by(c)));
                if (c.clear) break;
            }
            break;
        }
        if (f) area = joined(area, next ? read : need_resolved(efb_resolve, {{0, 0}, {efb.width, efb.height}}));
        if (!area.extent.width || !area.extent.height) area = {{0, 0}, {1, 1}};  // (draws of no pixels: a pass takes one at least)
        const bool whole = owed && covers(cleared, area);
        const gx::Copy* const color = whole && owed->clear_color && owed->clear_alpha ? &*owed : nullptr;
        const gx::Copy* const depth = whole && owed->clear_depth ? &*owed : nullptr;
        // What the next copy clears before anything else reads it needn't be written back, but
        // for what the copy itself reads (with multisampling, resolved in the pass: never the samples).
        const bool ends = next && next->clear && covers(efb_rect(next->src), area), reads_depth = next && next->from_depth && !next->to_xfb;
        begin_pass(cmd, area, color, depth, !(ends && next->clear_color && next->clear_alpha && (reads_depth || (efb_resolve & kResolveColor))),
                   !(ends && next->clear_depth && (!reads_depth || (efb_resolve & kResolveDepth))));
        if (!owed) return;
        gx::Copy rest = *owed;  // what the pass couldn't begin with
        if (color) rest.clear_color = rest.clear_alpha = false;
        if (depth) rest.clear_depth = false;
        owed.reset();
        clear_now(cmd, rest);
    }
    // The clear owed, done: before something other than a planned pass reads the EFB. With multisampling,
    // `reads` (kResolve...) of `where` is resolved too, if it isn't yet.
    void settle(VkCommandBuffer cmd, unsigned reads = 0, const VkRect2D& where = {}) {
        const VkRect2D old = need_resolved(reads, where);
        if (!owed && !old.extent.width) return;
        end_efb(cmd);
        const unsigned next_resolve = std::exchange(efb_resolve, samples > 1 ? reads : 0u);
        begin_planned(cmd, nullptr, 0, old);
        efb_resolve = next_resolve;
        end_efb(cmd);
        pixel_barrier(cmd);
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
    void constant_alpha_pass(VkCommandBuffer cmd, const gx::State* states, const gx::Draw& d, const VkRect2D& scissor) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, clear_pipeline(8u, false));  // (alpha alone, no blending)
        set_stencil(cmd, Stencil::kMarked, stencil_ref);
        vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
        vkCmdSetDepthTestEnable(cmd, VK_FALSE);
        vkCmdSetDepthWriteEnable(cmd, VK_FALSE);
        vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_ALWAYS);
        vkCmdSetPrimitiveTopology(cmd, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
        const VkViewport vp{0, 0, float(efb.width), float(efb.height), 0, 1};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        const auto& bp = states[d.state].bp;
        const uint32_t a = bp[0x42 / 4][0x42 % 4] & 0xFF;
        const bool rgba6 = (bp[0x43 / 4][0x43 % 4] & 7) == 1 && !true_color;
        FullscreenPush q{};
        q.color[3] = rgba6 ? float(a >> 2) / 63.0f : float(a) / 255.0f;
        vkCmdPushConstants(cmd, clear_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof q, &q);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    // How a draw blends, as drawn here: its pipeline key (with dual-source blending, factors of
    // the second output where GX's constant alpha meets a blend by source alpha), the shader's
    // flags, and whether its constant alpha needs the second pass.
    struct DrawBlend {
        gx::PipelineKey key;
        uint32_t flags;
        bool second_pass;
    };
    // (states: the frame's, as in the GPU's buffer.)
    DrawBlend draw_blend(const gx::State* states, const gx::Draw& d) const {
        DrawBlend b{d.pipeline, 0u, false};
        const auto reads_src_alpha = [](uint8_t factor) { return factor == VK_BLEND_FACTOR_SRC_ALPHA || factor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; };
        if (d.pipeline.blend && (reads_src_alpha(d.pipeline.src) || reads_src_alpha(d.pipeline.dst))) {
            b.flags |= 1u;
            const bool constant = ((states[d.state].bp[0x42 / 4][0x42 % 4] >> 8) & 1) && (d.pipeline.write_mask & 8);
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

    std::span<const VkImageMemoryBarrier2> upload(VkCommandBuffer cmd, Slot& s, const std::vector<gx::Texture>& list) {
        VkDeviceSize total = 0;
        for (const auto& t : list) total += t.rgba.size();
        if (!total) return {};
        ensure(s.staging, total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        upload_barriers.clear();
        upload_barriers.reserve(list.size());
        VkDeviceSize at = 0;
        for (const auto& t : list) {
            std::memcpy(static_cast<uint8_t*>(s.staging.mapped) + at, t.rgba.data(), t.rgba.size());
            at += t.rgba.size();
            const Image im = obtain(t.width, t.height, t.levels, kUploaded, true);
            upload_barriers.push_back(between_stages(host::image_barrier(im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL),
                                                     kPixels | kCopies, kCopies));
            const Spare fresh{im, kUploaded, 0, t.lod_shift};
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
            for (uint32_t l = 0, w = t.width, h = t.height; l < t.levels; ++l, w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
                VkBufferImageCopy& r = regions[l];
                r = {};
                r.bufferOffset = off;
                r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
                r.imageExtent = {w, h, 1};
                off += VkDeviceSize(w) * h * 4;
            }
            vkCmdCopyBufferToImage(cmd, s.staging.buffer, b.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, t.levels, regions.data());
            b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            b = between_stages(b, kCopies, kPixels);
            at += t.rgba.size();
        }
        return upload_barriers;
    }

    VkDescriptorPool descriptor_pool() const {
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4},
                                              {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8 * 4096 + 256}};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 4096 + 260;
        dpi.poolSizeCount = 2;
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
        // A pool used up (a frame with more than 4096 textures and samplers): the next one. (Another
        // answer isn't the pool's doing: a driver out of memory was asked again with 15 more pools, and
        // "out of descriptor sets" was what the player was told.)
        for (VkResult r; (r = vkAllocateDescriptorSets(gpu.device, &ai, &set)) != VK_SUCCESS;) {
            if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) check(r, "vkAllocateDescriptorSets");
            if (s.more_used == s.more_descriptors.size()) {
                if (s.more_descriptors.size() == 15) rt::fatal(nullptr, "render: out of descriptor sets in a frame");
                s.more_descriptors.push_back(descriptor_pool());
                rt::log("render: a frame needs more descriptor sets: %zu pools of them", s.more_descriptors.size() + 1);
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
        settle(cmd, kResolveColor, {{0, 0}, {efb.width, efb.height}});
        end_efb(cmd);
        pixel_barrier(cmd);
        const bool ms = samples > 1;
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
        if (!ms) std::swap(efb, efb_other);  // (with: the next pass that resolves makes efb anew)
        else stale.color.add({{0, 0}, {efb.width, efb.height}});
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
        settle(cmd, c.from_depth && !c.to_xfb ? kResolveDepth : kResolveColor, read_by(c));
        end_efb(cmd);
        const uint32_t w = std::max(1u, c.dest_width * xscale), h = std::max(1u, c.dest_height * scale);
        Image* target;
        if (c.to_xfb) {
            if (!picture) watch_xfb(c);
            Image& x = picture ? *picture : xfbs[c.dest & 0x1FFFFFFFu];
            if (x.width != w || x.height != h) {
                if (x.image) s.garbage.push_back({x, kXfb, 0});
                x = obtain(w, h, 1, kXfb);
            }
            target = &x;
        } else {
            const Spare fresh{obtain(w, h, 1, kCopied, true), kCopied, 0};
            const auto [it, inserted] = textures.try_emplace(c.texture, fresh);
            if (!inserted) {
                s.garbage.push_back(it->second);
                it->second = fresh;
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
            if (mask == 15u || mask == 0u) {
                // All of the colour, or none, and the depth: the GPU's own clear (no
                // pixel shader; a GPU can clear a whole surface without writing it
                // pixel by pixel). Exactly the values the clear pipeline writes.
                VkRect2D cs = efb_rect(c.src);
                if (cs.extent.width && cs.extent.height) {
                    VkClearAttachment a[2];
                    uint32_t n = 0;
                    if (mask == 15u) {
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
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, clear_pipeline(mask, c.clear_depth));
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
    void read_back(VkCommandBuffer cmd, Slot& s, const gx::Copy& c, const Image& target) {
        constexpr VkDeviceSize kRoom = 4096;  // 64 copies a frame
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
        s.readbacks.push_back({at, c.dest & 0x1FFFFFFFu, c.dest_width, c.dest_height});
    }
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
        if (s.parts_used == s.parts.size()) {
            VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            cai.commandPool = s.pool;
            cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cai.commandBufferCount = 1;
            VkCommandBuffer more;
            check(vkAllocateCommandBuffers(gpu.device, &cai, &more), "vkAllocateCommandBuffers");
            s.parts.push_back(more);
        }
        VkCommandBuffer next = s.parts[s.parts_used++];
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(next, &bi), "vkBeginCommandBuffer");  // (the pool resets it)
        pixel_barrier(next, {}, kCopies);
        if (!lazy) begin_efb(next);
        return next;
    }
    // The slot's copies for the CPU not yet handed over: ready at the current ticket.
    void hand_readbacks(Slot& s) {
        for (; s.readbacks_handed < s.readbacks.size(); ++s.readbacks_handed) {
            const Slot::Readback& r = s.readbacks[s.readbacks_handed];
            gx::cpu_copy_submitted(r.dest, cpu_ticket, static_cast<const uint8_t*>(s.readback.mapped) + r.at, r.width, r.height);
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
        if (owed) one_time([&](VkCommandBuffer cmd) { settle(cmd); });  // (the picture goes on into the new EFB)
        foretold_picture = 0;
        vkDeviceWaitIdle(gpu.device);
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
        });
        stale = {};  // (the same in both)
        vkDeviceWaitIdle(gpu.device);  // the old images were read by that
        old.destroy(gpu);
        destroy_depth(old_depth, old_depth_rt);
        destroy_samples(old_ms, old_depth_ms, old_depth_ms_rt);
        if (efb_other.image) efb_other.destroy(gpu);
        if (new_samples) {
            if (samples > 1) make_msaa_modules();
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
            if (k.samples != samples) spec.push_back({k.k, k.shape, samples});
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
            for (const SpecKey& k : spec) spec_queue.push_back({false, k});
        }
        spec_wake.notify_all();
    }

    void render(gx::Frame& f) {
        if (!keep_replay) discard_held();  // returning to real frames ends the old interpolation history
        apply_scale();
        if (confirmed(f)) return;
        collect_specialized();
        poll_readbacks();  // the last frame's, if the GPU is done with it
        // Pictures between frames read the slots' buffers, sets and images: none may be left drawing.
        if (held) {
            for (const Slot& b : between) host::wait_fence(gpu.device, b.fence, "a picture between two frames");
        }
        if (keep_replay) replay.assign(f.draws.size(), Replay{});
        slot = (slot + 1) % 2;
        Slot& s = slots[slot];
        const uint64_t w0 = gx::now_ns();  // the GPU finishing the frame before last
        host::wait_fence(gpu.device, s.fence, "a frame of the game");
        poll_readbacks();  // (the slot's are all passed: its buffer is free again)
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
                gx::recorder_stats().gpu_ns.fetch_add(static_cast<uint64_t>(double(ticks) * ns_per_tick), std::memory_order_relaxed);
                gx::recorder_stats().gpu_timed.fetch_add(1, std::memory_order_relaxed);
            }
            timed[slot] = false;
        }
        recycle(s);
        reset_descriptors(s);
        // One buffer: the full vertices, the compact ones of each kind, then zeros for the
        // attributes the compact layout lacks.
        const size_t full_bytes = f.vertices.size() * sizeof(gx::Vertex), small_bytes = f.small.size() * sizeof(gx::SmallVertex),
                     tiny_bytes = f.tiny.size() * sizeof(gx::TinyVertex);
        small_at = full_bytes;
        tiny_at = full_bytes + small_bytes;
        zeros_at = tiny_at + tiny_bytes;
        ensure(s.vertices, zeros_at + 64, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        ensure(s.indices, std::max<size_t>(1, f.indices.size()) * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        ensure(s.states, std::max<size_t>(1, f.states.size()) * sizeof(gx::State), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        // (An empty vector's data() may be null, which memcpy mustn't be given even for no bytes.)
        const auto put = [](void* to, const void* from, size_t bytes) { if (bytes) std::memcpy(to, from, bytes); };
        put(s.vertices.mapped, f.vertices.data(), full_bytes);
        put(static_cast<uint8_t*>(s.vertices.mapped) + small_at, f.small.data(), small_bytes);
        put(static_cast<uint8_t*>(s.vertices.mapped) + tiny_at, f.tiny.data(), tiny_bytes);
        std::memset(static_cast<uint8_t*>(s.vertices.mapped) + zeros_at, 0, 64);
        put(s.indices.mapped, f.indices.data(), f.indices.size() * 4);
        f.states.resolve_all(static_cast<gx::State*>(s.states.mapped));  // (in order, from the frame's shared blocks)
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
        {
            const auto uploaded = upload(cmd, s, f.textures);
            if (scene.on) barrier(cmd, uploaded);  // (FSR 3's compute passes)
            else pixel_barrier(cmd, uploaded, kCopies, kCopies);
        }

        VkDescriptorSet states_set = allocate(s, states_layout);
        VkDescriptorBufferInfo bufi{s.states.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = states_set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr.pBufferInfo = &bufi;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);

        // MKDD_PROBE (below) reads the EFB after every packet: then every pass resolves both.
        static const int probe_x = [] { const char* e = std::getenv("MKDD_PROBE"); return e ? std::atoi(e) : -1; }();
        static const int probe_y = [] { const char* e = std::getenv("MKDD_PROBE"); const char* c = e ? std::strchr(e, ',') : nullptr; return c ? std::atoi(c + 1) : -1; }();
        const bool probing = f.captured && probe_x >= 0 && probe_y >= 0;
        // With multisampling, what each EFB pass resolves at its end: what reads the EFB next. An
        // EFB pass ends at each copy (its colour, or its depth) and conversion (colour), and at the
        // frame's end (nothing; a pass split for the CPU's copies resolves as the pass it continues).
        // resolve_need[i]: the pass that ends at packet i or after; resolve_need[n]: nothing.
        // A copy (or conversion) right after another, with nothing drawn or cleared between them, has what it
        // reads resolved by the same pass, not by one of its own that draws nothing: an Apple M1 read old
        // depth after such a pass where the stencil had to be resolved with it (MKDD_STENCIL_RESOLVE=1).
        // MKDD_MSAA_RESOLVE_ALL=1: every pass resolves both (to check these against).
        static const bool resolve_all = [] { const char* e = std::getenv("MKDD_MSAA_RESOLVE_ALL"); return e && *e && *e != '0'; }();
        const size_t n_packets = f.packets.size();
        if (samples > 1) {
            resolve_need.resize(n_packets + 1);
            uint8_t next = 0, after = 0;  // (`after`: what is read after packet i before anything is drawn or cleared)
            resolve_need[n_packets] = next;
            for (size_t i = n_packets; i-- > 0;) {
                const gx::Packet& pk = f.packets[i];
                if (pk.kind == gx::Packet::kCopy) {
                    const gx::Copy& c = f.copies[pk.index];
                    next = after = uint8_t(reads_of(c) | (c.clear ? 0u : after));
                } else if (pk.kind == gx::Packet::kConvert) {  // (it makes the colour anew)
                    next = after = uint8_t(kResolveColor | (after & kResolveDepth));
                } else {
                    after = 0;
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
        resolve_from(0);
        if (!lazy) {
            const bool drawing = std::exchange(scene.drawing, false);  // (what is owed is the last frame's, at the EFB's own size)
            settle(cmd);
            scene.drawing = drawing;
            begin_efb(cmd);
        }
        VkPipeline bound = VK_NULL_HANDLE;
        gx::PipelineKey blend_key{};  // the blend state last set (dynamic blend)
        bool blend_set = false;
        const VkSampler unused_sampler = sampler(gx::Sampler{});
        // Reuse nodes for common bindings. Descriptor handles are always from
        // this frame's pool, and old bindings are discarded when the map grows.
        if (++texture_set_frame == 0) {
            texture_sets.clear();
            texture_set_frame = 1;
        } else if (texture_sets.size() > 2048) {
            texture_sets.clear();
        }
        VkDescriptorSet bound_textures = VK_NULL_HANDLE;
        // What the last draw set, so a draw that changes nothing records
        // nothing (most draws share their neighbours' textures and state).
        // Copies bind pipelines of their own: everything is set again after one.
        bool same_valid = false;
        int32_t last_textures[8];
        gx::Sampler last_samplers[8];
        VkViewport last_viewport{};
        VkRect2D last_scissor{};
        uint8_t last_cull = 0, last_depth_test = 0, last_depth_write = 0, last_depth_func = 0;
        // The topology, dynamic within its class: strips and lists share pipelines.
        VkPrimitiveTopology last_topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        bool topology_valid = false;
        bool need_bind = true;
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
            bound_textures = VK_NULL_HANDLE;
            need_bind = true;
        };
        for (size_t pi = 0; pi < f.packets.size(); ++pi) {
            const gx::Packet& pk = f.packets[pi];
            if (scene.drawing && pi > scene.end) finish_scene(cmd, s, f, states_set), forget();
            if (probing && probe_i > 0) probe(probe_i);
            if (probing) ++probe_i;
            if (pk.kind != gx::Packet::kDraw) {
                resolve_from(pi + 1);  // (for the pass the copy or conversion begins)
                if (pk.kind == gx::Packet::kCopy) {
                    if (fg_due && f.copies[pk.index].to_xfb) make_frame_between(cmd, s, f.copies[pk.index]);
                    copy(cmd, s, f.copies[pk.index]);
                    // The last of a run of copies the CPU reads: the work so far goes to the GPU now.
                    const auto for_cpu = [&](size_t i) {
                        return i < f.packets.size() && f.packets[i].kind == gx::Packet::kCopy && f.copies[f.packets[i].index].to_memory &&
                               !f.copies[f.packets[i].index].to_xfb;
                    };
                    if (for_cpu(pi) && !for_cpu(pi + 1) && s.readbacks_handed < s.readbacks.size()) cmd = submit_cpu_copies(cmd, s);
                } else {
                    convert(cmd, s, pk.index);
                }
                forget();
                continue;
            }
            const gx::Draw& d = f.draws[pk.index];
            VkViewport vp;
            if (!scene_viewport(d, vp) || d.scissor[2] <= 0 || d.scissor[3] <= 0) continue;
            if (!in_pass) begin_planned(cmd, &f, pi);  // (the first draw since a copy, or of the frame)
            const DrawBlend db = draw_blend(static_cast<const gx::State*>(s.states.mapped), d);
            VkPipeline p = gx_pipeline(db.key, d.shape);
            if (p != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
                bound = p;
            }
            if (gpu.dynamic_blend && (!blend_set || std::memcmp(&db.key, &blend_key, sizeof blend_key) != 0)) {
                set_dynamic_blend(cmd, db.key);  // kept across GX pipelines; copies and clears reset it below
                blend_key = db.key, blend_set = true;
            }
            if (need_bind || d.pipeline.small_vertices != bound_small) {
                const VkBuffer buffers[2] = {s.vertices.buffer, s.vertices.buffer};
                const VkDeviceSize offsets[2] = {vertices_at(d.pipeline.small_vertices), zeros_at};
                vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
                bound_small = d.pipeline.small_vertices;
            }
            if (need_bind) {
                vkCmdBindIndexBuffer(cmd, s.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 0, 1, &states_set, 0, nullptr);
                need_bind = false;
            }
            // The draw's textures, as a descriptor set (shared by draws with the
            // same ones). Unused slots get the white texture and one sampler, so
            // they don't split sets.
            if (!same_valid || std::memcmp(d.textures, last_textures, sizeof last_textures) != 0 ||
                std::memcmp(d.samplers, last_samplers, sizeof last_samplers) != 0) {
                TextureSetKey key;
                for (int m = 0; m < 8; ++m) {
                    VkImageView view = white.view;
                    VkSampler smp = unused_sampler;
                    if (d.textures[m] >= 0) {
                        int shift = 0;
                        if (auto it = textures.find(d.textures[m]); it != textures.end()) view = it->second.image.view, shift = it->second.lod_shift;
                        gx::Sampler sm = d.samplers[m];
                        if (shift && sm.mip) [[unlikely]]  // (a replacement larger or smaller by 2^shift: the same distances, the same detail)
                            sm.min_lod = uint8_t(std::clamp(sm.min_lod + 16 * shift, 0, 255)), sm.max_lod = uint8_t(std::clamp(sm.max_lod + 16 * shift, 0, 255));
                        smp = sampler(sm);
                    }
                    key.bindings[m] = {view, smp};
                }
                TextureDescriptor& binding = texture_sets[key];
                if (binding.frame != texture_set_frame) {
                    binding = {allocate(s, textures_layout), texture_set_frame};
                    VkDescriptorImageInfo infos[8];
                    for (size_t m = 0; m < key.bindings.size(); ++m)
                        infos[m] = {key.bindings[m].sampler, key.bindings[m].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                    w.dstSet = binding.set;
                    w.descriptorCount = 8;
                    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    w.pImageInfo = infos;
                    vkUpdateDescriptorSets(gpu.device, 1, &w, 0, nullptr);
                }
                if (binding.set != bound_textures) {
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 1, 1, &binding.set, 0, nullptr);
                    bound_textures = binding.set;
                }
                std::memcpy(last_textures, d.textures, sizeof last_textures);
                std::memcpy(last_samplers, d.samplers, sizeof last_samplers);
            }
            if (keep_replay) replay[pk.index] = {p, bound_textures};
            const float sc = float(scale);
            const VkRect2D r = efb_rect(d.scissor);
            if (r.extent.width == 0 || r.extent.height == 0) continue;
            if (!same_valid || std::memcmp(&vp, &last_viewport, sizeof vp) != 0) vkCmdSetViewport(cmd, 0, 1, &vp), last_viewport = vp;
            if (!same_valid || std::memcmp(&r, &last_scissor, sizeof r) != 0) vkCmdSetScissor(cmd, 0, 1, &r), last_scissor = r;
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
            const Push push{d.state, d.has, db.flags, scene.drawing ? sc * scene.ky : sc, point, float(xscale) * (scene.drawing ? scene.kx : 1.0f)};
            vkCmdPushConstants(cmd, gx_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
            if (db.second_pass) begin_mark(cmd);
            else if (!stencil_valid) set_stencil(cmd, Stencil::kOff, 0);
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
            same_valid = true;
            if (db.second_pass) {  // (its own pipeline and state: everything is set again for the next draw)
                constant_alpha_pass(cmd, static_cast<const gx::State*>(s.states.mapped), d, r);
                bound = VK_NULL_HANDLE, bound_textures = VK_NULL_HANDLE;
                blend_set = same_valid = topology_valid = false;
                need_bind = true;
            }
        }
        if (scene.drawing) finish_scene(cmd, s, f, states_set);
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
        for (int32_t id : f.released) {
            auto it = textures.find(id);
            if (it == textures.end()) rt::fatal(nullptr, "render: texture %d released but never made", id);
            s.garbage.push_back(it->second);
            textures.erase(it);
        }
        gx::recorder_stats().gpu_textures.store(textures.size(), std::memory_order_relaxed);
        gx::recorder_stats().gpu_spares.store(spares.size(), std::memory_order_relaxed);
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
    bool confirmed(const gx::Frame& f) {
        const uint64_t before = std::exchange(foretold_picture, 0);
        if (!f.confirming || !f.as_foretold || !before || f.serial != before + 1 || samples > 1 || f.captured || keep_replay) return false;
        if (f.packets.size() != 1 || f.copies.size() != 1 || !f.textures.empty() || !f.released.empty()) return false;
        const gx::Copy& c = f.copies[0];
        if (!c.to_xfb || !xfbs.contains(c.dest & 0x1FFFFFFFu)) return false;
        watch_xfb(c);
        clear_after(VK_NULL_HANDLE, c);  // (outside a pass: owed)
        ++confirmed_frames;
        gx::recorder_stats().confirmed.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // ---- pictures between frames (interp.hpp)

    void discard_held() {
        // Replay commands read the held frame's slot buffers and descriptors.
        // Finish them before an ordinary frame can reuse either slot.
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
        keep_replay = true;
        render(*f);
        keep_replay = false;
        if (held_prev) gx::recycle_frame(std::move(held_prev));
        held_prev = std::move(held);
        held = std::move(f);
        can_blend = can_replay = false;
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
        for (const gx::Packet& pk : held->packets)
            if (pk.kind == gx::Packet::kConvert) return because(20, "none, the frame changes the EFB's pixel format part way");
        between_clear = last;
        can_replay = true;
        can_blend = blender.pair(*held_prev, *held);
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
    void take_real_copy() {
        if (!held || !held->foretold || held->copies.empty()) return;
        const gx::RealCopy r = gx::real_copy();
        if (r.serial != held->serial || r.serial == real_taken) return;
        real_taken = r.serial;
        take_copy(held->copies.back(), r.copy);
        if (can_replay) draw_picture(1.0f, xfbs[held->copies.back().dest & 0x1FFFFFFFu]);
    }
    void swap_between() {  // the EFB's images and those for pictures between frames
        std::swap(efb, efb_between), std::swap(efb_depth, efb_depth_between), std::swap(efb_depth_rt, efb_depth_between_rt);
        std::swap(efb_ms, efb_ms_between), std::swap(efb_depth_ms, efb_depth_ms_between), std::swap(efb_depth_ms_rt, efb_depth_ms_between_rt);
        std::swap(stale, stale_between);
    }
    const Image* draw_picture(float phase, Image& picture) {
        const uint64_t cost0 = gx::now_ns();
        ++cost_pictures;
        const gx::Frame& f = *held;
        between_slot ^= 1u;
        Slot& s = between[between_slot];
        host::wait_fence(gpu.device, s.fence, "a picture between two frames");
        recycle(s);  // (a picture made again at a new size left its old image here)
        const unsigned q = 4 + 2 * between_slot;
        if (between_timed[between_slot]) {
            uint64_t t[2];
            if (vkGetQueryPoolResults(gpu.device, timestamps, q, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                between_gpu_ns += uint64_t(double((t[1] - t[0]) & tick_mask) * ns_per_tick), ++between_gpu_timed,
                    cost_gpu_ns += uint64_t(double((t[1] - t[0]) & tick_mask) * ns_per_tick), ++cost_gpu_timed;
            between_timed[between_slot] = false;
        }
        reset_descriptors(s);
        ensure(s.states, std::max<size_t>(1, f.states.size()) * sizeof(gx::State), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        blender.states(f, phase, static_cast<gx::State*>(s.states.mapped));
        if (!efb_between.image) {
            efb_between = Image::try_create(gpu, efb.width, efb.height, kColor, kEfbUsage);
            if (efb_between.image) efb_depth_between = make_depth(efb.width, efb.height, efb_depth_between_rt);
            if (!efb_depth_between.image || !make_samples(efb_ms_between, efb_depth_ms_between, efb_depth_ms_between_rt)) {
                if (efb_depth_between.image) destroy_depth(efb_depth_between, efb_depth_between_rt);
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
                host::transition(c, efb_depth_between.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, depth_aspects());
                clear_samples(c, efb_ms_between, efb_depth_ms_between, nullptr);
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
        VkDescriptorSet states_set = allocate(s, states_layout);
        VkDescriptorBufferInfo bufi{s.states.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = states_set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr.pBufferInfo = &bufi;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);
        // The frame's vertices and indices are where its own drawing left them.
        const Slot& drawn = slots[slot];
        swap_between();  // (copies and clears go by these)
        const std::optional<gx::Copy> frames_own = std::exchange(owed, std::nullopt);  // (what the frame's own EFB is owed)
        lazy = false;
        pixel_barrier(cmd, {}, kCopies);
        // With multisampling, only the copies to the frame buffer read the EFB: each pass before one
        // resolves its colour.
        size_t xfb_left = 0;
        for (const gx::Packet& pk : f.packets) xfb_left += pk.kind == gx::Packet::kCopy && f.copies[pk.index].to_xfb;
        efb_resolve = xfb_left ? kResolveColor : 0;
        efb_done = false;
        // (Its depth is read by nothing after the pass, unless a copy to the frame buffer splits it.)
        begin_pass(cmd, {{0, 0}, {efb.width, efb.height}}, &between_clear, &between_clear, true, xfb_left > 1);
        VkPipeline bound = VK_NULL_HANDLE;
        VkDescriptorSet bound_textures = VK_NULL_HANDLE;
        bool fresh = true;  // nothing set since the pass began or a copy
        gx::PipelineKey blend_key{};
        uint8_t bound_small = 0;
        const float sc = float(scale);
        for (const gx::Packet& pk : f.packets) {
            if (pk.kind == gx::Packet::kCopy) {
                if (f.copies[pk.index].to_xfb) efb_resolve = --xfb_left ? kResolveColor : 0, efb_done = !xfb_left;  // (for the pass the copy begins)
                copy(cmd, s, f.copies[pk.index], &picture);
                if (efb_done) break;  // (what follows its last copy isn't in the picture)
                bound = VK_NULL_HANDLE, bound_textures = VK_NULL_HANDLE, fresh = true;
                continue;
            }
            const Replay& rp = replay[pk.index];
            if (!rp.pipeline) continue;  // not drawn in the frame either (an empty viewport or scissor)
            const gx::Draw& d = f.draws[pk.index];
            VkRect2D r{{d.scissor[0] * int(xscale), d.scissor[1] * int(scale)}, {uint32_t(d.scissor[2]) * xscale, uint32_t(d.scissor[3]) * scale}};
            clamp_rect(r);
            if (r.extent.width == 0 || r.extent.height == 0) continue;
            const DrawBlend db = draw_blend(static_cast<const gx::State*>(s.states.mapped), d);
            if (rp.pipeline != bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, rp.pipeline), bound = rp.pipeline;
            if (gpu.dynamic_blend && (fresh || std::memcmp(&db.key, &blend_key, sizeof blend_key) != 0))
                set_dynamic_blend(cmd, db.key), blend_key = db.key;
            if (fresh || d.pipeline.small_vertices != bound_small) {
                const VkBuffer buffers[2] = {drawn.vertices.buffer, drawn.vertices.buffer};
                const VkDeviceSize offsets[2] = {vertices_at(d.pipeline.small_vertices), zeros_at};
                vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
                bound_small = d.pipeline.small_vertices;
            }
            if (fresh) {
                vkCmdBindIndexBuffer(cmd, drawn.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 0, 1, &states_set, 0, nullptr);
            }
            if (rp.textures != bound_textures)
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 1, 1, &rp.textures, 0, nullptr), bound_textures = rp.textures;
            // (The dynamic state is set for every draw here: a few hundred a picture once primitives are joined.)
            const float sx = float(xscale);
            const VkViewport vp{d.viewport[0] * sx, d.viewport[1] * sc, d.viewport[2] * sx, d.viewport[3] * sc,
                                std::clamp(d.viewport[4], 0.0f, 1.0f), std::clamp(d.viewport[5], 0.0f, 1.0f)};
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &r);
            vkCmdSetCullMode(cmd, VkCullModeFlags(d.cull));
            vkCmdSetDepthTestEnable(cmd, d.depth_test);
            vkCmdSetDepthWriteEnable(cmd, d.depth_write);
            vkCmdSetDepthCompareOp(cmd, VkCompareOp(d.depth_func));
            float point = 1.0f;
            if (d.pipeline.topology == 1 && gpu.wide_lines) vkCmdSetLineWidth(cmd, std::clamp(float(d.line_width) / 6.0f * sc, 1.0f, gpu.max_line_width));
            else if (d.pipeline.topology == 2) point = std::clamp(float(d.point_size) / 6.0f * sc, 1.0f, gpu.max_point_size);
            const Push push{d.state, d.has, db.flags, sc, point, float(xscale)};
            vkCmdPushConstants(cmd, gx_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
            if (db.second_pass) begin_mark(cmd);
            else if (!stencil_valid) set_stencil(cmd, Stencil::kOff, 0);
            static constexpr VkPrimitiveTopology kStrip[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                                                              VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
            vkCmdSetPrimitiveTopology(cmd, d.direct == 2 ? kStrip[d.pipeline.topology] : kTopologyLists[d.pipeline.topology]);
            if (d.direct) vkCmdDraw(cmd, d.index_count, 1, d.first_index, 0);
            else vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
            fresh = false;
            if (db.second_pass) constant_alpha_pass(cmd, static_cast<const gx::State*>(s.states.mapped), d, r), bound = VK_NULL_HANDLE, bound_textures = VK_NULL_HANDLE, fresh = true;
        }
        end_efb(cmd);
        efb_resolve = 0;
        efb_done = false;
        owed = frames_own;
        swap_between();
        if (timestamps) {
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, timestamps, q + 1);
            between_timed[between_slot] = true;
        }
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        submit(s);
        cost_cpu_ns += gx::now_ns() - cost0;
        return picture.image ? &picture : nullptr;
    }

    void destroy() {
        vkDeviceWaitIdle(gpu.device);
        poll_readbacks();
        gx::set_ticket_wait(nullptr, nullptr);
        vkDestroySemaphore(gpu.device, cpu_timeline, nullptr);
        for (Slot* each : {&slots[0], &slots[1], &between[0], &between[1]}) {
            Slot& s = *each;
            for (Spare& g : s.garbage) g.image.destroy(gpu);
            s.vertices.destroy(gpu);
            s.indices.destroy(gpu);
            s.states.destroy(gpu);
            s.staging.destroy(gpu);
            s.before.destroy(gpu);
            s.readback.destroy(gpu);
            vkDestroyDescriptorPool(gpu.device, s.descriptors, nullptr);
            for (VkDescriptorPool more : s.more_descriptors) vkDestroyDescriptorPool(gpu.device, more, nullptr);
            vkDestroyFence(gpu.device, s.fence, nullptr);
            vkDestroyCommandPool(gpu.device, s.pool, nullptr);
        }
        for (auto& [k, t] : textures) t.image.destroy(gpu);
        if (efb_depth_sampler) vkDestroySampler(gpu.device, efb_depth_sampler, nullptr);
        for (Spare& sp : spares) sp.image.destroy(gpu);
        for (auto& [k, x] : xfbs) x.destroy(gpu);
        stop_specialization();
        for (auto& [k, p] : pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, p] : clear_pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, p] : copy_pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, v] : samplers) vkDestroySampler(gpu.device, v, nullptr);
        vkDestroySampler(gpu.device, efb_sampler, nullptr);
        for (VkPipelineLayout l : {gx_layout, clear_layout, copy_layout}) vkDestroyPipelineLayout(gpu.device, l, nullptr);
        for (VkDescriptorSetLayout l : {states_layout, textures_layout, copy_set_layout}) vkDestroyDescriptorSetLayout(gpu.device, l, nullptr);
        for (VkShaderModule m : {gx_vert, gx_frag, gx_frag_depth, fs_vert, clear_frag, copy_frag}) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : gx_frag_stages) vkDestroyShaderModule(gpu.device, m, nullptr);
        vkDestroyShaderModule(gpu.device, gx_frag_early, nullptr);
        vkDestroyShaderModule(gpu.device, gx_frag_cover, nullptr);
        vkDestroyShaderModule(gpu.device, gx_frag_cover_early, nullptr);
        for (VkShaderModule m : gx_frag_cover_stages) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : gx_frag_cover_stages_early) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : {gx_frag_ms, gx_frag_depth_ms, gx_frag_early_ms}) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : gx_frag_stages_ms) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : gx_frag_stages_early_ms) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : gx_frag_stages_early) vkDestroyShaderModule(gpu.device, m, nullptr);
        if (timestamps) vkDestroyQueryPool(gpu.device, timestamps, nullptr);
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

void Renderer::set_specialization(bool on) { impl_->specialize_on = on; }
Renderer::Renderer(host::Gpu& gpu, unsigned scale, unsigned anisotropy, unsigned msaa) : impl_(std::make_unique<Impl>(gpu, scale)) {
    impl_->wanted_samples = msaa;  // (create keeps what the device has of it)
    impl_->create();
    impl_->set_texture_filtering(float(anisotropy), 0.0f);
}
void Renderer::set_anisotropy(unsigned level) { set_texture_filtering(level, impl_->lod_bias); }
void Renderer::set_lod_bias(float bias) { impl_->set_texture_filtering(impl_->anisotropy, bias); }
void Renderer::set_texture_filtering(unsigned level, float bias) { impl_->set_texture_filtering(float(level), bias); }
void Renderer::set_shown(const host::Image* image) { impl_->shown = image ? image->image : VK_NULL_HANDLE; }
void Renderer::request_scale(unsigned scale) { impl_->wanted_scale = std::clamp(scale, 1u, 8u); }
std::string Renderer::take_notice() { return std::exchange(impl_->notice, {}); }
unsigned Renderer::scale() const { return impl_->scale; }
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
unsigned Renderer::max_msaa() const { return impl_->max_samples; }
void Renderer::save_now() {
    if (impl_->saves_off.load(std::memory_order_relaxed)) return;
    // The records the saver hasn't taken, and those the drawing thread hasn't handed it yet (the
    // pipelines first met in the last 20 s: they were lost when the game ended itself, and were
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
void Renderer::lose_device() { impl_->lose_device = true; }
void Renderer::render_held(std::unique_ptr<gx::Frame> frame) {
    const uint64_t t0 = gx::now_ns();
    impl_->render_held(std::move(frame));
    gx::RecorderStats& st = gx::recorder_stats();
    st.render_ns.fetch_add(gx::now_ns() - t0, std::memory_order_relaxed);
    st.rendered.fetch_add(1, std::memory_order_relaxed);
}
const host::Image* Renderer::render_between(float phase) { return impl_->render_between(phase); }
void Renderer::take_real_copy() { impl_->take_real_copy(); }
const gx::Frame* Renderer::held() const { return impl_->held.get(); }
void Renderer::discard_held() { impl_->discard_held(); }
const interp::Blender::Counts& Renderer::pairing() const { return impl_->blender.counts(); }
double Renderer::between_gpu_ms() const {
    return impl_->between_gpu_timed ? double(impl_->between_gpu_ns) / 1e6 / double(impl_->between_gpu_timed) : 0.0;
}
uint64_t Renderer::between_gpu_ns() const { return impl_->between_gpu_ns; }
void Renderer::finish_copies() {
    vkDeviceWaitIdle(impl_->gpu.device);
    impl_->poll_readbacks();
}
void Renderer::render(gx::Frame& frame) {
    const uint64_t t0 = gx::now_ns();
    impl_->render(frame);
    gx::RecorderStats& st = gx::recorder_stats();
    st.render_ns.fetch_add(gx::now_ns() - t0, std::memory_order_relaxed);
    st.rendered.fetch_add(1, std::memory_order_relaxed);
}
bool Renderer::cpu_wrote_xfb(uint32_t address) { return impl_->cpu_wrote_xfb(address); }
void Renderer::set_fsr3(float ratio, bool frame_generation, float sharpness) {
    impl_->fsr3_ratio = ratio > 0.0f ? std::clamp(ratio, 1.0f, 3.0f) : 0.0f;
    impl_->fsr3_frame_generation = ratio > 0.0f && frame_generation;
    impl_->fsr3_sharpness = sharpness;
    if (!impl_->fsr3_frame_generation) impl_->made_for = 0;
}
void Renderer::keep_for_motion(std::unique_ptr<gx::Frame> frame) { impl_->keep_for_motion(std::move(frame)); }
const host::Image* Renderer::take_made(uint32_t address) {
    if (!impl_->made_for || impl_->made_for != (address & 0x1FFFFFFFu) || !impl_->made_picture.image) return nullptr;
    impl_->made_for = 0;
    return &impl_->made_picture;
}
const host::Image* Renderer::xfb(uint32_t address) const {
    const auto it = impl_->xfbs.find(address & 0x1FFFFFFFu);
    return it == impl_->xfbs.end() ? nullptr : &it->second;
}

}  // namespace mkdd


