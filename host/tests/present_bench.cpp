// What showing the picture costs the GPU, pass by pass, off-screen (Display::measure_passes): the picture sizes and
// the settings players use, at 1080p, 1440p and 4K.
//   qilin_present_bench [pictures of each] [picture.ppm: that picture, stretched to each size, for the made-up one]
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "qilin/host/display.hpp"
#include "qilin/host/vulkan.hpp"

namespace {
using qilin::host::Buffer;
using qilin::host::check;
using qilin::host::Display;
using qilin::host::Gpu;
using qilin::host::Image;
using qilin::host::Look;
using qilin::host::Picture;
using qilin::host::Scaling;

double middle(std::vector<double> v) {
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end());
    return v[v.size() / 2];
}

// A binary PPM's (mkdd_render_test --render-dff writes them), at w x h by its nearest pixels; empty if it isn't one.
std::vector<uint8_t> from_file(const char* path, uint32_t w, uint32_t h) {
    std::vector<uint8_t> px;
    std::FILE* f = std::fopen(path, "rb");
    if (!f) return px;
    unsigned fw = 0, fh = 0;
    if (std::fscanf(f, "P6 %u %u 255", &fw, &fh) == 2 && fw && fh && fw <= 8192 && fh <= 8192 && std::fgetc(f) != EOF) {
        std::vector<uint8_t> rgb(size_t{fw} * fh * 3);
        if (std::fread(rgb.data(), 1, rgb.size(), f) == rgb.size()) {
            px.resize(size_t{w} * h * 4, 255);
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x)
                    std::memcpy(&px[(size_t{y} * w + x) * 4], &rgb[(size_t(uint64_t{y} * fh / h) * fw + size_t(uint64_t{x} * fw / w)) * 3], 3);
        }
    }
    std::fclose(f);
    return px;
}

// A picture with flat areas, edges at every angle and some noise, as a game's has.
std::vector<uint8_t> scene(uint32_t w, uint32_t h) {
    std::vector<uint8_t> px(size_t{w} * h * 4, 255);
    std::mt19937 random(1);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t* p = &px[(size_t{y} * w + x) * 4];
            const uint32_t u = x * 640 / w, v = y * 448 / h;
            const bool in = (u / 40 + v / 40) % 2 == 0 ? u % 40 + v % 40 < 40 : (u % 40) * 2 > v % 40;
            p[0] = in ? 200 : 40, p[1] = uint8_t(v / 2), p[2] = uint8_t(u / 3);
            if (v > 300 && u > 400) p[1] = uint8_t(random() % 256);
        }
    return px;
}
// The picture as the renderer hands it over: in the GPU's memory, ready to be copied from.
Image uploaded(const Gpu& gpu, uint32_t w, uint32_t h, const std::vector<uint8_t>& px) {
    Image im = Image::create(gpu, w, h, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    Buffer from = Buffer::host_visible(gpu, px.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    std::memcpy(from.mapped, px.data(), px.size());
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.queueFamilyIndex = gpu.family;
    VkCommandPool pool;
    check(vkCreateCommandPool(gpu.device, &pci, nullptr, &pool), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.commandBufferCount = 1;
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(gpu.device, &cai, &cmd), "vkAllocateCommandBuffers");
    const VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    qilin::host::transition(cmd, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {w, h, 1};
    vkCmdCopyBufferToImage(cmd, from.buffer, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    qilin::host::transition(cmd, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    VkCommandBufferSubmitInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    ci.commandBuffer = cmd;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &ci;
    qilin::host::queue_submit(gpu, si, VK_NULL_HANDLE);
    vkDeviceWaitIdle(gpu.device);
    vkDestroyCommandPool(gpu.device, pool, nullptr);
    from.destroy(gpu);
    return im;
}
}  // namespace

int main(int argc, char** argv) {
    const int pictures = argc > 1 ? std::max(3, std::atoi(argv[1])) : 60;
    struct Case {
        const char* name;
        uint32_t scale;  // of the console's 640x448
        void (*set)(Picture&);
    };
    const Case cases[] = {
        {"plain, a 2x picture", 2, [](Picture&) {}},
        {"plain, an 8x picture", 8, [](Picture&) {}},
        {"CRT", 2, [](Picture& p) { p.look = Look::crt; }},
        {"SMAA", 3, [](Picture& p) { p.smaa = true; }},
        {"FSR", 2, [](Picture& p) { p.fsr = true; }},
        {"SMAA and FSR", 2, [](Picture& p) { p.smaa = p.fsr = true; }},
        {"plain with the player's colours", 2, [](Picture& p) { p.saturation = 120, p.gamma = 110; }},
    };
    const uint32_t sizes[][2] = {{1920, 1080}, {2560, 1440}, {3840, 2160}};
    for (const auto& size : sizes) {
        Display::Options o;
        o.headless = true;
        o.width = size[0], o.height = size[1];
        Display d(o);
        d.measure_passes(true);
        std::printf("%s, %ux%u\n", d.device_name().c_str(), size[0], size[1]);
        for (const Case& c : cases) {
            Picture p;
            c.set(p);
            d.set_picture(p);
            std::vector<uint8_t> px = argc > 2 ? from_file(argv[2], 640 * c.scale, 448 * c.scale) : scene(640 * c.scale, 448 * c.scale);
            if (px.empty()) {
                std::fprintf(stderr, "%s isn't a binary PPM\n", argv[2]);
                return 2;
            }
            Image picture = uploaded(d.gpu(), 640 * c.scale, 448 * c.scale, px);
            std::map<std::string, std::vector<double>> passes;
            std::vector<std::string> order;
            std::vector<double> all, cpu;
            for (int i = 0; i < pictures; ++i) {
                (void)d.pass_times();  // (the one before is done: the CPU's time is the present's own)
                const auto t0 = std::chrono::steady_clock::now();
                d.present_image(picture.image, picture.view, picture.width, picture.height, 16.0f / 9.0f, 448);
                cpu.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
                double sum = 0;
                for (const Display::PassTime& t : d.pass_times()) {
                    if (!passes.count(t.what)) order.push_back(t.what);
                    passes[t.what].push_back(t.ms), sum += t.ms;
                }
                all.push_back(sum);
            }
            std::printf("  %-32s %6.3f ms GPU, %5.3f ms CPU:", c.name, middle(all), middle(cpu));
            for (const std::string& name : order) std::printf(" %s %.3f;", name.c_str(), middle(passes[name]));
            std::puts("");
            d.measure_passes(true);  // (nothing in flight)
            picture.destroy(d.gpu());
        }
    }
    return 0;
}
