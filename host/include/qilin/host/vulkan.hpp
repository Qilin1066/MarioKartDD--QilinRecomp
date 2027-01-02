// Vulkan 1.3: the instance, the one device we draw with, and small helpers.
//
// The baseline (docs/roadmap-and-design-targets.md, "Vulkan baseline"): 1.3
// core, and of its optional features only what Mesa's v3dv driver gives a
// Raspberry Pi 4. Anything required is checked when the device is created, and
// a missing piece stops the program with its name: there are no fallbacks.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <volk.h>
#if defined(__APPLE__)
#include <vulkan/vulkan_beta.h>  // VK_KHR_portability_subset
#endif

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace qilin::host {

[[noreturn]] void die(const char* format, ...);
void check(VkResult r, const char* what);  // dies with the call's name and the error, by name
// The graphics device is gone (the driver stopped or reset the GPU, or was updated). check() throws it on a thread that
// asked for it (throw_lost), and dies as ever on the others: the thread that draws makes everything again on a new
// device (Display::renew_device; mkdd/src/device_loss.hpp).
struct DeviceLost {
    const char* call;  // the Vulkan call that said so
};
bool throw_lost(bool on);  // for the calling thread; what it was before
// (Tests.) The queue_submit `after` others answers as a driver that lost the device does, without submitting.
void lose_submit_for_test(unsigned after = 0);
const char* result_name(VkResult r);       // "VK_ERROR_DEVICE_LOST", or "an unknown result"
// Where die's message goes instead of only stderr: the program's own fatal
// path (its log), which doesn't return. Unset, die writes to stderr and exits.
void set_fatal_handler(void (*handler)(const char* message));
// A line for the log, and where it goes (unset: stderr).
void note(const char* format, ...);
void set_note_handler(void (*handler)(const char* message));
// Waits for a frame's fence. A GPU that doesn't finish is said in the log after 5 s and ends the program
// after 30, with what to do: it waited for ever, a frozen window with nothing said. (`step_ns`: a
// second; shorter in a test.)
// (A software renderer that is only slow isn't given up on: said, not ended.)
void wait_fence(VkDevice device, VkFence fence, const char* what, uint64_t step_ns = 1'000'000'000);

namespace detail {
// A driver's list can grow between counting and filling it. Discard partial
// results and give persistently changing lists a bounded failure path.
template <typename T, typename Query>
VkResult enumerate(std::vector<T>& entries, Query query) {
    std::vector<T> pending;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        uint32_t count = 0;
        const auto counted = query(&count, nullptr);
        if (counted != VK_SUCCESS) return counted;
        pending.resize(count);
        if (count != 0) {
            const auto result = query(&count, pending.data());
            if (result == VK_INCOMPLETE) continue;
            if (result != VK_SUCCESS) return result;
            if (count > pending.size()) return VK_ERROR_INITIALIZATION_FAILED;
            pending.resize(count);
        }
        entries.swap(pending);
        return VK_SUCCESS;
    }
    return VK_INCOMPLETE;
}
}  // namespace detail

struct Gpu {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;  // graphics, compute, transfer and (with a surface) present
    uint32_t family = 0;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memory{};
    std::string name;
    // Optional features, enabled where the device has them (the renderer
    // approximates without them, and says so once): GX's logic ops, its line
    // widths and its point sizes; depth clamping, for GX's clipping turned off
    // (XF 0x1005: nothing is cut at the near and far planes).
    bool logic_op = false, wide_lines = false, large_points = false, depth_clamp = false;
    // Dual-source blending: a second colour output for the blend factors (GX's constant
    // destination alpha beside blending by the pixel's own alpha; not on a Pi 4).
    bool dual_src_blend = false;
    // Storage images read and written without a format in the shader (FSR 3's passes need both).
    bool storage_without_format = false;
    // 16-bit floats and integers in shaders (FSR 1's lighter versions). Only with QILIN_HALF=1 until they
    // have been seen on a GPU that has them.
    bool half_floats = false;
    // Only with QILIN_COUNTERS=1, for measuring: queries that count pixels, and the drivers' figures of a pipeline
    // (VK_KHR_pipeline_executable_properties).
    bool counters = false;
    float max_line_width = 1.0f, max_point_size = 1.0f;
    // VK_KHR_present_id + VK_KHR_present_wait: the display can wait until a
    // frame is on screen, to keep at most one queued behind it (latency).
    bool present_wait = false;
    // VK_GOOGLE_display_timing (Android's drivers, MoltenVK): when each picture reached the screen, asked for
    // afterwards without waiting. QILIN_NO_DISPLAY_TIMING=1: off.
    bool display_timing = false;
    // VK_KHR_swapchain_maintenance1 (or the EXT one it came from): a fence for each present, signalled
    // once the presentation engine is done with what it waits on (the display destroys those only
    // then), and another present mode without another swapchain.
    bool present_fences = false;
    // VK_EXT_device_fault: what the driver says of a lost device, for the log (check() asks). QILIN_NO_DEVICE_FAULT=1: off.
    bool device_fault = false;
    // VK_EXT_extended_dynamic_state3's blend enable, equation and write mask:
    // one pipeline serves every blend state, set per draw instead of compiled
    // in (no pipeline to build when the game uses a new one). dynamic_logic:
    // the logic op too (with VK_EXT_extended_dynamic_state2's). QILIN_NO_DYNAMIC_BLEND=1: off.
    bool dynamic_blend = false, dynamic_logic = false;
    // Made without any optional extension (set_plain, or its driver refused the device with them): for a driver that
    // fails with one of them. The renderer then leaves out the saved pipelines and those made ahead too.
    bool plain = false;
    std::vector<std::string> extensions;  // the device's, as it was made
    // Anisotropic texture filtering: the most the device allows, or 1 without it.
    float max_anisotropy = 1.0f;
    // Whether a sampler's LOD bias has an effect. Metal's samplers have none (VK_KHR_portability_subset's
    // samplerMipLodBias): the shader adds it there.
    bool sampler_lod_bias = true;
    // Every device here that could draw (the settings menu offers them).
    std::vector<std::string> usable;
    // Why the one asked for (prefer) isn't the one in use, for the settings menu; empty when it is.
    std::string not_preferred;
    size_t others = 0;  // the devices left to try, had this one's driver not started
    // For the start-up log: the driver ("NVIDIA 566.36, Vulkan 1.3.289, loader 1.4.304") and every Vulkan layer the
    // loader offers, "<name> (<what it says it is>)". Another program's implicit layer (an overlay, a recorder, a
    // shader cache: Steam's, OBS's, RivaTuner's...) is loaded into the game without being asked for.
    std::string driver;
    std::vector<std::string> layers;

    // `instance_extensions`: what the window system needs (none when headless).
    // `surface`: if given, the queue must be able to present to it.
    static Gpu create(std::span<const char* const> instance_extensions, bool want_swapchain,
                      VkSurfaceKHR (*make_surface)(VkInstance, void*) = nullptr, void* surface_arg = nullptr,
                      VkSurfaceKHR* surface_out = nullptr);
    void destroy();
    // The part of a windowed create that needs no window, begun on a thread of its own: finding the driver, reading
    // it in and making the instance, which takes a good part of a second and can go on while the window
    // system and the controllers are started. After leave_out_overlays; create waits for it.
    static void start_early();
    // Whether the loader and a driver with Vulkan 1.3 answer, asked every fifth of a second for up to `wait_ms`: after
    // a lost device the driver itself may still be starting again. (Nothing of ours may be in use meanwhile.)
    // QILIN_TEST_NO_CARD=<n> (tests): the first n answers are no.
    static bool wait_for_driver(unsigned wait_ms);

    // The device to use when it's there (by its name, or its label where two have the same; empty: the best one).
    // Set before create.
    static void prefer(const std::string& name);
    // The next devices made are plain ones (see plain).
    static void set_plain(bool on);
    static bool plain_wanted();
    static std::atomic<int> refuse_devices_for_test;  // how many vkCreateDevices from now on are refused
    // For the log: the limits a phone's driver may have lower than others, its memory, and what the device was made with.
    std::vector<std::string> described() const;
    // Other programs' overlay and capture layers (Steam's overlay and Fossilize, OBS, RivaTuner, Overwolf, Bandicam,
    // ReShade, Epic's overlay, MangoHud) left out of the game, through the loader's own switches, for when one stops
    // the game starting. Set before create (it sets the loader's environment variables for this process).
    static void leave_out_overlays();
    static bool overlays_left_out();
    // Whether a layer's name is one of those (any case).
    static bool overlay_layer(const std::string& name);
    // How a kind of device ranks when none is asked for: a software renderer (the CPU) last.
    static int score(VkPhysicalDeviceType type);

    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) const;
    // Whether saved pipeline cache data (vkGetPipelineCacheData's) is this device's and driver's, by its
    // header: Vulkan takes only such data, and some drivers fail badly on another's or a damaged one.
    bool pipeline_cache_fits(const void* data, size_t size) const;
};

// One submission. On Windows it is where a card another program has filled says that what it draws with
// doesn't all fit: nothing of it has run then, and it may go through once the frames before are done, or in
// a moment. Tried again for three seconds, after `give_back` (what the caller can do without), before the
// program ends.
void queue_submit(const Gpu& gpu, const VkSubmitInfo2& info, VkFence fence, const std::function<void()>& give_back = {});

// Saving the pipeline cache and its keys: a save that fails is tried again later, but once
// kTries in a row have failed (a read-only or full folder) not again this session.
struct SaveFailures {
    static constexpr int kTries = 3;
    int in_a_row = 0;
    bool given_up() const { return in_a_row >= kTries; }
    // Counts a save; true for the failure that gives up (to be told once).
    bool record(bool saved) {
        if (given_up()) return false;
        in_a_row = saved ? 0 : in_a_row + 1;
        return given_up();
    }
};

// A buffer with its own memory; an image with its own or a range of a shared block.
struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
    static Buffer host_visible(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage);
    // The same for what the CPU reads back: from cached memory where the device has it.
    static Buffer readback(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage);
    // In the GPU's own memory (not mapped: written by copies), or where there is none left, as host_visible.
    static Buffer on_device(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage);
    // Either, or nothing (`buffer` null) where there is no memory for it, for what the game goes on without.
    static Buffer try_make(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage, bool read);
    void destroy(const Gpu& gpu);

private:
    static Buffer make(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage, bool read, VkResult& result);
};
// What images hold of the device's memory: in blocks they share (and how much of those is taken), and alone.
struct ImageMemory {
    VkDeviceSize blocks = 0, taken = 0, alone = 0;
};
ImageMemory image_memory(const Gpu& gpu);
// Another block for them where those there are have less room left than a scene may need (10 MB), so that no picture waits for the
// driver to give it. For a thread that has time: it can take milliseconds.
void reserve_image_memory(const Gpu& gpu);
// (tests) What this thread makes is made ahead, for nobody yet: Image::refuse_for_test isn't meant for it.
void making_ahead_on_this_thread();
struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0, height = 0, levels = 1;
    // Where its memory is part of a shared block (vulkan.cpp's image pool): the block, and the range in
    // it; `memory` is then the block's, not to be freed with the image.
    void* pool_block = nullptr;
    VkDeviceSize pool_offset = 0, pool_size = 0;
    void* together = nullptr;  // the memory it shares with those made with it (create_together): freed with the last of them
    // Depth formats get a depth view; others a colour view of every level. `samples`: a
    // multisampled image's, for drawing into (one level).
    // `shared`: its memory may be a range of a block shared with other images (a texture, an EFB
    // copy's); otherwise, and for an image the driver wants alone, memory of its own.
    static Image create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                        uint32_t levels = 1, VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT, bool shared = false);
    // The same, but empty (no `image`) where the device has no memory left for it, rather than the end
    // of the program: for what the game can do without, or at a smaller size.
    static Image try_create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                            uint32_t levels = 1, VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT, bool shared = false);
    // `count` images alike, to be drawn into, in one allocation: all are bound before any is used and its memory goes to no
    // other image after. Empty where the device hasn't the memory, or wants each image alone.
    static std::vector<Image> create_together(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, uint32_t count);
    static std::atomic<int> refuse_for_test;  // tests: how many try_creates (and try_makes) from now on are refused
    void destroy(const Gpu& gpu);

private:
    static Image make(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, uint32_t levels,
                      VkSampleCountFlagBits samples, bool shared, VkResult& result);
};

// Make the same synchronization2 barrier for either a single transition or a batch.
VkImageMemoryBarrier2 image_barrier(VkImage image, VkImageLayout from, VkImageLayout to,
                                    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT);
// One layout transition with synchronization2, for everything the image needs
// (and an execution and memory dependency on all earlier work on the queue).
void transition(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT);
// Layout changes gathered and made in one command. Each barrier command is a stop of its own for the
// GPU, and `transition` waits for all earlier work and holds back all later work; here each image names
// the stages that touched it last (NONE: nothing in flight does) and those that use it next.
class ImageBarriers {
public:
    void add(VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 after, VkPipelineStageFlags2 before);
    void flush(VkCommandBuffer cmd);  // (nothing gathered: no command)

private:
    std::array<VkImageMemoryBarrier2, 6> barriers_;
    uint32_t count_ = 0;
};
bool is_depth(VkFormat format);

}  // namespace qilin::host
