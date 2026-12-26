// What is done to the picture before it's shown through its look
// (display.cpp): SMAA 1x anti-aliasing at the picture's own size, then AMD
// FSR 1 up to the size it's shown at (EASU scales, RCAS sharpens). Both are
// off unless the settings ask; nothing is made until one is first used.
//
// The shaders are shaders/post/smaa.glsl and shaders/post/fsr.comp over the authors'
// own sources (shaders/post/third_party.txt), compiled into post_shaders.inc.
#pragma once

#include <cstdint>
#include <functional>
#include <span>

#include "qilin/host/picture.hpp"
#include "qilin/host/vulkan.hpp"

namespace qilin::host {

// The GPU's clock after each pass of one picture (Display::measure_passes).
class PassStamps {
public:
    void create(const Gpu& gpu);  // (left off where the queue has no such clock)
    void destroy(const Gpu& gpu);
    bool on() const { return pool_ != VK_NULL_HANDLE; }
    void begin(VkCommandBuffer cmd);
    void at(VkCommandBuffer cmd, const char* what);  // `what` has been done
    void read(const Gpu& gpu, const std::function<void(const char*, double)>& each) const;  // (once its fence says so)

private:
    static constexpr uint32_t kMost = 12;
    VkQueryPool pool_ = VK_NULL_HANDLE;
    const char* what_[kMost] = {};
    uint32_t count_ = 0;
    uint64_t mask_ = 0;
};

// The pixel shaders' constant GRADED (shaders/post/grade.glsl), for a pipeline's stage.
struct Graded {
    explicit Graded(bool on) : value(on) {}
    Graded(const Graded&) = delete;
    Graded& operator=(const Graded&) = delete;
    VkBool32 value;
    VkSpecializationMapEntry entry{0, 0, sizeof(VkBool32)};
    VkSpecializationInfo info{1, &entry, sizeof(VkBool32), &value};
};

class Post {
public:
    void create(const Gpu& gpu);
    void destroy();
    // FSR's passes are compute shaders: not on a device whose queue has none.
    bool fsr_available() const { return compute_; }
    bool fsr_upscales(uint32_t w, uint32_t h, uint32_t out_w, uint32_t out_h) const;

    struct Result {
        VkImageView view;
        uint32_t width, height;
        bool draws = false;  // the last pass draws the picture itself: draw(), no look
    };
    // What the driver compiled of these passes in an earlier run (the renderer's cache, saved with its own), or null.
    void set_stamps(PassStamps* s) { stamps_ = s; }
    void set_pipeline_cache(VkPipelineCache cache) { cache_ = cache; }
    // With nothing of ours in flight on the GPU: what the next record() will
    // do to `source` (a view of a `w` x `h` picture), and the view and size
    // the look then samples. `fsr`: up to `out_w` x `out_h`.
    // `still`: the picture is the one of the last call, untouched: what the passes made of it is kept in their
    // images and shown again without a pass (a paused game under its menu).
    // `target`: the format of the image the picture ends in, where nothing is to be done to it after
    // these passes: the last of them then draws straight into that image (Result::draws), without an
    // image of its own and a copy. UNDEFINED: every pass into an image, for a look to sample.
    Result prepare(VkImageView source, uint32_t w, uint32_t h, bool smaa, bool fsr, uint32_t out_w, uint32_t out_h, float sharpness,
                   VkFormat target = VK_FORMAT_UNDEFINED, bool still = false, const Colours& colours = {});
    // `colours`: the player's (picture.hpp), for a last pass that draws; the look has them otherwise.
    // The stage that reads the source first: the caller's layout change of it, gathered in
    // `barriers`, need only hold that one back.
    VkPipelineStageFlags2 reads_at() const {
        return smaa_ || !fsr_ ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    }
    // The passes, into `cmd`: the source must be in SHADER_READ_ONLY_OPTIMAL
    // layout, by the changes in `barriers` if not before; the last result's change to
    // that layout is left gathered there, to be made with the caller's next ones.
    void record(VkCommandBuffer cmd, ImageBarriers& barriers);
    // Result::draws: the last pass, inside the caller's rendering, over `place` of the image drawn into.
    void draw(VkCommandBuffer cmd, VkRect2D place);

private:
    VkPipeline graphics_pipeline(std::span<const uint32_t> vert, std::span<const uint32_t> frag, VkFormat format, VkPipelineLayout layout, bool graded = false) const;
    VkPipeline compute_pipeline(std::span<const uint32_t> code) const;
    VkPipeline final_pipeline(bool fsr, VkFormat format);
    void drop_unused(bool smaa, bool fsr);
    void make_shared();
    void make_smaa();
    void make_fsr();

    const Gpu* gpu_ = nullptr;
    bool compute_ = false;
    VkPipelineCache cache_ = VK_NULL_HANDLE;
    VkSampler linear_ = VK_NULL_HANDLE, nearest_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    // SMAA: edges, blending weights, the result.
    VkDescriptorSetLayout smaa_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout smaa_layout_ = VK_NULL_HANDLE;
    VkPipeline smaa_pipelines_[3] = {};
    VkDescriptorSet smaa_sets_[3] = {};
    Image smaa_images_[3];
    // No graphics memory for their images: said once, and asked for again only kAskAgain pictures later (each
    // refusal costs the driver a try at making room, at every picture).
    static constexpr uint32_t kAskAgain = 600;
    uint32_t smaa_refused_ = 0, fsr_refused_ = 0;  // the pictures left until then
    bool smaa_refusal_said_ = false, fsr_refusal_said_ = false;
    // Pictures since each was last wanted: its images are given back after kKeep.
    static constexpr uint32_t kKeep = 120;
    uint32_t smaa_idle_ = 0, fsr_idle_ = 0;
    Image area_, search_;  // its lookup tables
    Buffer tables_;        // until they're uploaded (the first record)
    bool tables_uploaded_ = false;
    // FSR: EASU's output, RCAS's.
    VkDescriptorSetLayout fsr_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout fsr_layout_ = VK_NULL_HANDLE;
    VkPipeline fsr_pipelines_[2] = {};
    VkDescriptorSet fsr_sets_[2] = {};
    Image fsr_images_[2];
    uint32_t fsr_push_[2][20]{};
    uint32_t fsr_source_w_ = 0, fsr_source_h_ = 0;
    float fsr_sharpness_ = -1.0f;
    // The last pass for the window's format and for a capture's: the one the target has, made at first use.
    struct Final {
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkPipeline pipelines[4] = {};  // SMAA's blending, RCAS; the two with the player's colours
    } finals_[2];
    uint32_t next_final_ = 0;
    Colours colours_;
    PassStamps* stamps_ = nullptr;
    // What the images hold the outcome of (prepare's `still`).
    struct Made {
        VkImageView source = VK_NULL_HANDLE;
        uint32_t w = 0, h = 0, out_w = 0, out_h = 0;
        bool smaa = false, fsr = false;
        float sharpness = 0;
        bool operator==(const Made&) const = default;
    } made_;
    Result made_result_{};
    // The next record().
    bool smaa_ = false, fsr_ = false;
    VkPipeline draw_ = VK_NULL_HANDLE;  // the last pass's, where draw() makes it
    uint32_t w_ = 0, h_ = 0;
};

}  // namespace qilin::host
