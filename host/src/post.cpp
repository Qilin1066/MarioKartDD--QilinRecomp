// SMAA and FSR 1 before the picture is shown (post.hpp).
//
// One present is in flight at a time and prepare() runs between two, so the
// descriptor sets are rewritten and the images remade in place.
#include "post.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <span>
#include <utility>
#include <vector>

#include "fsr_constants.hpp"
#include "post_shaders.inc"
#include "shaders.inc"

namespace qilin::host {

namespace {
// SMAA's area and search tables (iryoku/smaa, MIT), fetched when the build is configured.
namespace tables {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif
#include "smaa/AreaTex.h"
#include "smaa/SearchTex.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
}  // namespace tables

constexpr VkFormat kFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat kEdgesFormat = VK_FORMAT_R8G8_UNORM;  // (edges to the left and above: two channels, half the memory and traffic)
constexpr VkShaderStageFlags kFsrStages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;  // (RCAS is either)
constexpr VkShaderStageFlags kSmaaStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
constexpr uint32_t kAreaW = 160, kAreaH = 560, kSearchW = 64, kSearchH = 16;

VkShaderModule module(const Gpu& gpu, std::span<const uint32_t> code) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = code.size_bytes();
    ci.pCode = code.data();
    VkShaderModule m;
    check(vkCreateShaderModule(gpu.device, &ci, nullptr, &m), "vkCreateShaderModule");
    return m;
}

}  // namespace

void Post::create(const Gpu& gpu) {
    gpu_ = &gpu;
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &n, nullptr);
    std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &n, families.data());
    compute_ = gpu.family < n && (families[gpu.family].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
}

void Post::destroy() {
    if (!gpu_ || !gpu_->device) return;
    const VkDevice dev = gpu_->device;
    for (Image& im : smaa_images_) im.destroy(*gpu_);
    for (Image& im : fsr_images_) im.destroy(*gpu_);
    area_.destroy(*gpu_), search_.destroy(*gpu_), tables_.destroy(*gpu_);
    for (VkPipeline p : smaa_pipelines_)
        if (p) vkDestroyPipeline(dev, p, nullptr);
    for (VkPipeline p : fsr_pipelines_)
        if (p) vkDestroyPipeline(dev, p, nullptr);
    for (const Final& f : finals_)
        for (VkPipeline p : f.pipelines)
            if (p) vkDestroyPipeline(dev, p, nullptr);
    if (smaa_layout_) vkDestroyPipelineLayout(dev, smaa_layout_, nullptr);
    if (fsr_layout_) vkDestroyPipelineLayout(dev, fsr_layout_, nullptr);
    if (smaa_set_layout_) vkDestroyDescriptorSetLayout(dev, smaa_set_layout_, nullptr);
    if (fsr_set_layout_) vkDestroyDescriptorSetLayout(dev, fsr_set_layout_, nullptr);
    if (pool_) vkDestroyDescriptorPool(dev, pool_, nullptr);
    if (linear_) vkDestroySampler(dev, linear_, nullptr);
    if (nearest_) vkDestroySampler(dev, nearest_, nullptr);
    *this = Post{};
}

// The pool and the samplers, for both.
void Post::make_shared() {
    const Gpu& gpu = *gpu_;
    if (!pool_) {
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * 3 + 2}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 5;
        dpi.poolSizeCount = 2;
        dpi.pPoolSizes = sizes;
        check(vkCreateDescriptorPool(gpu.device, &dpi, nullptr, &pool_), "vkCreateDescriptorPool");
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &linear_), "vkCreateSampler");
        sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &nearest_), "vkCreateSampler");
    }
}

// A full-screen triangle's pipeline into one image of `format`.
VkPipeline Post::graphics_pipeline(std::span<const uint32_t> vert, std::span<const uint32_t> frag, VkFormat format, VkPipelineLayout layout, bool graded) const {
    const Gpu& gpu = *gpu_;
    VkPipelineShaderStageCreateInfo stages[2]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                              {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    for (int i = 0; i < 2; ++i) {
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = module(gpu, i ? frag : vert);
        stages[i].pName = "main";
    }
    // (Only the shaders that can be the last have it; the others don't name the constant, which is allowed.)
    const Graded constant(graded);
    stages[1].pSpecializationInfo = &constant.info;
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState att{};
    att.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &att;
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dynamic;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &format;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pColorBlendState = &cb;
    info.pDynamicState = &dyn;
    info.layout = layout;
    VkPipeline p = VK_NULL_HANDLE;
    check(vkCreateGraphicsPipelines(gpu.device, cache_, 1, &info, nullptr, &p), "vkCreateGraphicsPipelines");
    for (const auto& s : stages) vkDestroyShaderModule(gpu.device, s.module, nullptr);
    return p;
}

// The last pass (RCAS, or SMAA's blending) for drawing into an image of `format`.
VkPipeline Post::final_pipeline(bool fsr, VkFormat format) {
    Final* f = std::find_if(std::begin(finals_), std::end(finals_), [format](const Final& x) { return x.format == format; });
    if (f == std::end(finals_)) {  // (a third format takes the older's place: a window moved to a 10-bit display)
        f = &finals_[next_final_];
        next_final_ ^= 1;
        for (VkPipeline& p : f->pipelines) {
            if (p) vkDestroyPipeline(gpu_->device, p, nullptr);
            p = VK_NULL_HANDLE;
        }
        f->format = format;
    }
    VkPipeline& p = f->pipelines[(fsr ? 1 : 0) + (colours_.any ? 2 : 0)];
    const bool half = gpu_->half_floats;
    if (!p) p = fsr ? graphics_pipeline(kPresentVert, half ? std::span<const uint32_t>(kFsrRcasDrawHalf) : kFsrRcasDraw, format, fsr_layout_, colours_.any)
                  : graphics_pipeline(kSmaa3Vert, kSmaa3Frag, format, smaa_layout_, colours_.any);
    return p;
}

// The images of what has been off for two seconds given back (SMAA and FSR 1 at 4K hold some 150 MB).
void Post::drop_unused(bool smaa, bool fsr) {
    const auto unused = [&](bool wanted, uint32_t& idle, std::span<Image> images) {
        if (wanted) idle = 0;
        else if (idle < kKeep && ++idle == kKeep)
            for (Image& im : images) im.destroy(*gpu_);
    };
    unused(smaa, smaa_idle_, smaa_images_);
    unused(fsr, fsr_idle_, fsr_images_);
}

// SMAA's layout, pipelines, sets and tables.
void Post::make_smaa() {
    const Gpu& gpu = *gpu_;
    if (smaa_layout_) return;
    VkDescriptorSetLayoutBinding b[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        b[i].binding = i;
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = 3;
    sl.pBindings = b;
    check(vkCreateDescriptorSetLayout(gpu.device, &sl, nullptr, &smaa_set_layout_), "vkCreateDescriptorSetLayout");
    const VkPushConstantRange push{kSmaaStages, 0, 68};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &smaa_set_layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    check(vkCreatePipelineLayout(gpu.device, &pl, nullptr, &smaa_layout_), "vkCreatePipelineLayout");
    const std::span<const uint32_t> code[2][2] = {{kSmaa1Vert, kSmaa1Frag}, {kSmaa2Vert, kSmaa2Frag}};
    for (uint32_t pass = 0; pass < 2; ++pass)  // (the third where it is used: into an image of its own, or the window's)
        smaa_pipelines_[pass] = graphics_pipeline(code[pass][0], code[pass][1], pass ? kFormat : kEdgesFormat, smaa_layout_);
    const VkDescriptorSetLayout layouts[3] = {smaa_set_layout_, smaa_set_layout_, smaa_set_layout_};
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = 3;
    ai.pSetLayouts = layouts;
    check(vkAllocateDescriptorSets(gpu.device, &ai, smaa_sets_), "vkAllocateDescriptorSets");
    // The tables: the area texture (two channels) and the search texture (one), uploaded by the first record().
    area_ = Image::create(gpu, kAreaW, kAreaH, VK_FORMAT_R8G8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    search_ = Image::create(gpu, kSearchW, kSearchH, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    static_assert(sizeof tables::areaTexBytes == size_t{kAreaW} * kAreaH * 2 && sizeof tables::searchTexBytes == size_t{kSearchW} * kSearchH);
    tables_ = Buffer::host_visible(gpu, sizeof tables::areaTexBytes + sizeof tables::searchTexBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    std::memcpy(tables_.mapped, tables::areaTexBytes, sizeof tables::areaTexBytes);
    std::memcpy(static_cast<uint8_t*>(tables_.mapped) + sizeof tables::areaTexBytes, tables::searchTexBytes, sizeof tables::searchTexBytes);
    tables_uploaded_ = false;
}

VkPipeline Post::compute_pipeline(std::span<const uint32_t> code) const {
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = module(*gpu_, code);
    ci.stage.pName = "main";
    ci.layout = fsr_layout_;
    VkPipeline p = VK_NULL_HANDLE;
    check(vkCreateComputePipelines(gpu_->device, cache_, 1, &ci, nullptr, &p), "vkCreateComputePipelines");
    vkDestroyShaderModule(gpu_->device, ci.stage.module, nullptr);
    return p;
}

void Post::make_fsr() {
    const Gpu& gpu = *gpu_;
    if (fsr_layout_) return;
    VkDescriptorSetLayoutBinding b[2]{};
    b[0].binding = 0;
    b[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b[1].binding = 1;
    b[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    for (auto& x : b) x.descriptorCount = 1, x.stageFlags = kFsrStages;
    b[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = 2;
    sl.pBindings = b;
    check(vkCreateDescriptorSetLayout(gpu.device, &sl, nullptr, &fsr_set_layout_), "vkCreateDescriptorSetLayout");
    const VkPushConstantRange push{kFsrStages, 0, 80};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &fsr_set_layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    check(vkCreatePipelineLayout(gpu.device, &pl, nullptr, &fsr_layout_), "vkCreatePipelineLayout");
    fsr_pipelines_[0] = compute_pipeline(gpu.half_floats ? std::span<const uint32_t>(kFsrEasuHalf) : kFsrEasu);  // (RCAS where it is used: into an image, or the window's)
    const VkDescriptorSetLayout layouts[2] = {fsr_set_layout_, fsr_set_layout_};
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = 2;
    ai.pSetLayouts = layouts;
    check(vkAllocateDescriptorSets(gpu.device, &ai, fsr_sets_), "vkAllocateDescriptorSets");
}

bool Post::fsr_upscales(uint32_t w, uint32_t h, uint32_t out_w, uint32_t out_h) const {
    return compute_ && w && h && out_w >= w && out_h >= h && (out_w > w || out_h > h) &&
           out_w <= gpu_->properties.limits.maxImageDimension2D && out_h <= gpu_->properties.limits.maxImageDimension2D;
}

Post::Result Post::prepare(VkImageView source, uint32_t w, uint32_t h, bool smaa, bool fsr, uint32_t out_w, uint32_t out_h, float sharpness,
                           VkFormat target, bool still, const Colours& colours) {
    colours_ = colours;
    smaa_ = fsr_ = false;
    draw_ = VK_NULL_HANDLE;
    const Made asked{source, w, h, out_w, out_h, smaa, fsr, sharpness};
    if (still && made_.source && made_ == asked) return made_result_;
    made_ = {};
    if (still) target = VK_FORMAT_UNDEFINED;
    Result r{source, w, h};
    if (!source || !w || !h) return r;
    const Gpu& gpu = *gpu_;
    fsr = fsr && fsr_upscales(w, h, out_w, out_h);
    drop_unused(smaa, fsr);
    // (Refused memory a moment ago: without them for now.)
    if (smaa && smaa_refused_) --smaa_refused_, smaa = false;
    if (fsr && fsr_refused_) --fsr_refused_, fsr = false;
    smaa_ = smaa, fsr_ = fsr, w_ = w, h_ = h;
    if (!smaa && !fsr) return r;
    // The last pass straight into the image shown: RCAS always gives its size, SMAA where the picture has it already.
    const bool draws = target != VK_FORMAT_UNDEFINED && (fsr || (w == out_w && h == out_h));
    make_shared();
    constexpr VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    constexpr VkDescriptorType sampled = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    // Three SMAA sets with three bindings each and two FSR sets with two each.
    VkDescriptorImageInfo infos[13];
    VkWriteDescriptorSet writes[13];
    uint32_t count = 0;
    const auto image_write = [&](VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkSampler sampler,
                                 VkImageView view, VkImageLayout layout) {
        infos[count] = {sampler, view, layout};
        VkWriteDescriptorSet& write = writes[count] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = type;
        write.pImageInfo = &infos[count++];
    };
    // `im` at this size: made anew if it isn't, given back if it isn't wanted. False: no graphics memory for it.
    const auto sized = [&](Image& im, bool wanted, uint32_t iw, uint32_t ih, VkFormat format, VkImageUsageFlags usage) {
        if (im.image && (!wanted || im.width != iw || im.height != ih)) im.destroy(gpu);
        if (wanted && !im.image) im = Image::try_create(gpu, iw, ih, format, usage);
        return !wanted || im.image != VK_NULL_HANDLE;
    };
    if (smaa) {
        make_smaa();
        const bool drawn = draws && !fsr;  // (its third image not needed)
        constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        bool made = true;
        for (uint32_t i = 0; i < 3 && made; ++i) made = sized(smaa_images_[i], i < 2 || !drawn, w, h, i ? kFormat : kEdgesFormat, usage);
        // No graphics memory for them: the picture without SMAA (tried again some pictures later).
        if (!made) {
            for (Image& im : smaa_images_) im.destroy(gpu);
            smaa_refused_ = kAskAgain;
            if (!std::exchange(smaa_refusal_said_, true)) note("no graphics memory for SMAA at %ux%u: the picture is shown without it", w, h);
            return prepare(source, w, h, false, fsr, out_w, out_h, sharpness, target, still, colours);
        }
        smaa_refusal_said_ = false;
        if (drawn) draw_ = final_pipeline(false, target);
        else if (!smaa_pipelines_[2]) smaa_pipelines_[2] = graphics_pipeline(kSmaa3Vert, kSmaa3Frag, kFormat, smaa_layout_);
        // What each pass reads: the colour; the edges, the area and search tables; the colour and the weights.
        const VkImageView inputs[3][3] = {{source, area_.view, search_.view},
                                          {smaa_images_[0].view, area_.view, search_.view},
                                          {source, smaa_images_[1].view, search_.view}};
        for (uint32_t pass = 0; pass < 3; ++pass)
            for (uint32_t i = 0; i < 3; ++i) image_write(smaa_sets_[pass], i, sampled, i == 2 ? nearest_ : linear_, inputs[pass][i], read);
        r.view = smaa_images_[2].view;  // (null where the pass draws)
    }
    if (fsr) {
        make_fsr();
        constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sized(fsr_images_[0], true, out_w, out_h, kFormat, usage) || !sized(fsr_images_[1], !draws, out_w, out_h, kFormat, usage)) {
            for (Image& im : fsr_images_) im.destroy(gpu);  // no graphics memory for them: without FSR
            fsr_refused_ = kAskAgain;
            if (!std::exchange(fsr_refusal_said_, true)) note("no graphics memory for FSR 1 at %ux%u: the picture is shown without it", out_w, out_h);
            return prepare(source, w, h, smaa, false, out_w, out_h, sharpness, target, still, colours);
        }
        fsr_refusal_said_ = false;
        const bool resized = fsr_push_[0][16] != out_w || fsr_push_[0][17] != out_h;
        for (auto& push : fsr_push_) push[16] = out_w, push[17] = out_h;
        if (resized || fsr_source_w_ != w || fsr_source_h_ != h) {
            fsr::easu_constants(w, h, out_w, out_h, fsr_push_[0]);
            fsr_source_w_ = w, fsr_source_h_ = h;
        }
        if (fsr_sharpness_ != sharpness) {
            fsr::rcas_constants(sharpness, fsr_push_[1]);
            fsr_sharpness_ = sharpness;
        }
        if (draws) draw_ = final_pipeline(true, target);
        else if (!fsr_pipelines_[1]) fsr_pipelines_[1] = compute_pipeline(gpu.half_floats ? std::span<const uint32_t>(kFsrRcasHalf) : kFsrRcas);
        const VkImageView in[2] = {r.view, fsr_images_[0].view};
        for (uint32_t pass = 0; pass < 2; ++pass) {
            image_write(fsr_sets_[pass], 0, sampled, linear_, in[pass], read);
            if (fsr_images_[pass].image)
                image_write(fsr_sets_[pass], 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_NULL_HANDLE, fsr_images_[pass].view, VK_IMAGE_LAYOUT_GENERAL);
        }
        r = {fsr_images_[1].view, out_w, out_h};
    }
    r.draws = draws;
    vkUpdateDescriptorSets(gpu.device, count, writes, 0, nullptr);
    if (still) made_ = asked, made_result_ = r;
    return r;
}

void Post::record(VkCommandBuffer cmd, ImageBarriers& barriers) {
    constexpr VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    constexpr VkPipelineStageFlags2 kNone = VK_PIPELINE_STAGE_2_NONE, kDrawn = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                    kPixels = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, kCompute = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    // Each pass's image becomes readable in the same command that readies the next pass's to be written.
    // (Nothing in flight uses them when a pass begins: prepare.)
    if (smaa_) {
        if (!tables_uploaded_) {
            const struct {
                Image* image;
                VkDeviceSize offset;
            } uploads[] = {{&area_, 0}, {&search_, sizeof tables::areaTexBytes}};
            for (const auto& u : uploads) {
                transition(cmd, u.image->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                VkBufferImageCopy region{};
                region.bufferOffset = u.offset;
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent = {u.image->width, u.image->height, 1};
                vkCmdCopyBufferToImage(cmd, tables_.buffer, u.image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                transition(cmd, u.image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, read);
            }
            tables_uploaded_ = true;
        }
        const float metrics[4] = {1.0f / float(w_), 1.0f / float(h_), float(w_), float(h_)};
        const uint32_t passes = draw_ && !fsr_ ? 2 : 3;
        for (uint32_t pass = 0; pass < passes; ++pass) {
            Image& out = smaa_images_[pass];
            barriers.add(out.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, kNone, kDrawn);
            barriers.flush(cmd);
            VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            ca.imageView = out.view;
            ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            ca.loadOp = pass ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_CLEAR;  // edge detection discards the rest
            ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {out.width, out.height}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &ca;
            vkCmdBeginRendering(cmd, &ri);
            const VkViewport viewport{0, 0, float(out.width), float(out.height), 0, 1};
            const VkRect2D scissor{{0, 0}, {out.width, out.height}};
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, smaa_pipelines_[pass]);
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            vkCmdSetScissor(cmd, 0, 1, &scissor);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, smaa_layout_, 0, 1, &smaa_sets_[pass], 0, nullptr);
            if (!pass) vkCmdPushConstants(cmd, smaa_layout_, kSmaaStages, 0, sizeof metrics, metrics);
            vkCmdDraw(cmd, 3, 1, 0, 0);
            vkCmdEndRendering(cmd);
            barriers.add(out.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, read, kDrawn, fsr_ && pass == 2 ? kCompute : kPixels);
            if (stamps_) stamps_->at(cmd, pass == 0 ? "SMAA edges" : pass == 1 ? "SMAA weights" : "SMAA blending");
        }
    }
    if (fsr_) {
        const uint32_t passes = draw_ ? 1 : 2;
        for (uint32_t pass = 0; pass < passes; ++pass) {
            Image& out = fsr_images_[pass];
            barriers.add(out.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, kNone, kCompute);
            barriers.flush(cmd);
            const auto& push = fsr_push_[pass];
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fsr_pipelines_[pass]);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fsr_layout_, 0, 1, &fsr_sets_[pass], 0, nullptr);
            vkCmdPushConstants(cmd, fsr_layout_, kFsrStages, 0, sizeof push, push);
            vkCmdDispatch(cmd, (out.width + 15) / 16, (out.height + 15) / 16, 1);  // a 16x16 tile a group
            barriers.add(out.image, VK_IMAGE_LAYOUT_GENERAL, read, kCompute, pass + 1 < passes ? kCompute : kPixels);
            if (stamps_) stamps_->at(cmd, pass ? "FSR sharpening" : "FSR upscaling");
        }
    }
}

void PassStamps::create(const Gpu& gpu) {
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &n, nullptr);
    std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &n, families.data());
    const uint32_t bits = gpu.family < n ? families[gpu.family].timestampValidBits : 0;
    if (!bits) return;
    mask_ = bits >= 64 ? UINT64_MAX : (uint64_t{1} << bits) - 1;
    VkQueryPoolCreateInfo ci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    ci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    ci.queryCount = kMost;
    check(vkCreateQueryPool(gpu.device, &ci, nullptr, &pool_), "vkCreateQueryPool");
    count_ = 0;
}
void PassStamps::destroy(const Gpu& gpu) {
    if (pool_) vkDestroyQueryPool(gpu.device, pool_, nullptr);
    *this = {};
}
void PassStamps::begin(VkCommandBuffer cmd) {
    if (!pool_) return;
    vkCmdResetQueryPool(cmd, pool_, 0, kMost);
    count_ = 0;
    at(cmd, "");
}
void PassStamps::at(VkCommandBuffer cmd, const char* what) {
    if (!pool_ || count_ == kMost) return;
    what_[count_] = what;
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, pool_, count_++);
}
void PassStamps::read(const Gpu& gpu, const std::function<void(const char*, double)>& each) const {
    uint64_t t[kMost] = {};
    if (count_ < 2 || vkGetQueryPoolResults(gpu.device, pool_, 0, count_, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
    for (uint32_t i = 1; i < count_; ++i) each(what_[i], double((t[i] - t[i - 1]) & mask_) * double(gpu.properties.limits.timestampPeriod) / 1e6);
}

void Post::draw(VkCommandBuffer cmd, VkRect2D place) {
    const VkViewport viewport{float(place.offset.x), float(place.offset.y), float(place.extent.width), float(place.extent.height), 0, 1};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_);
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &place);
    if (fsr_) {
        uint32_t push[20];
        std::copy(std::begin(fsr_push_[1]), std::end(fsr_push_[1]), push);
        push[18] = uint32_t(place.offset.x), push[19] = uint32_t(place.offset.y);
        for (size_t i = 0; i < 3; ++i) std::memcpy(&push[4 + 4 * i], colours_.rows[i].data(), 16);  // (RCAS reads the first four alone)
        std::memcpy(&push[16], &colours_.power, 4);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fsr_layout_, 0, 1, &fsr_sets_[1], 0, nullptr);
        vkCmdPushConstants(cmd, fsr_layout_, kFsrStages, 0, sizeof push, push);
    } else {
        float push[17] = {1.0f / float(w_), 1.0f / float(h_), float(w_), float(h_)};
        for (size_t k = 0; k < 3; ++k) std::copy(colours_.rows[k].begin(), colours_.rows[k].end(), push + 4 + 4 * k);
        push[16] = colours_.power;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, smaa_layout_, 0, 1, &smaa_sets_[2], 0, nullptr);
        vkCmdPushConstants(cmd, smaa_layout_, kSmaaStages, 0, sizeof push, push);
    }
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

}  // namespace qilin::host
