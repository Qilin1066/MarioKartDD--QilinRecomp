// The host Vulkan layer, headless: a frame presented into a 64x36 target at a
// 2:1 aspect must land letterboxed, with black bars above and below.
// Exit 77 (skipped) where there's no Vulkan 1.3 device.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <vector>

#include <SDL3/SDL.h>

#include "qilin/host/display.hpp"
#include "qilin/host/linux_pads.hpp"
#include "qilin/host/vulkan.hpp"

namespace {
bool vulkan_13_device() {
    if (volkInitialize() != VK_SUCCESS || volkGetInstanceVersion() < VK_API_VERSION_1_3) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst;
    if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) return false;
    volkLoadInstance(inst);
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(inst, &n, devs.data());
    bool ok = false;
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        ok |= p.apiVersion >= VK_API_VERSION_1_3;
    }
    vkDestroyInstance(inst, nullptr);
    return ok;
}

// A gamecontrollerdb.txt in the folder use_controller_db is given: SDL reads its lines as it starts
// (a controller it had no layout for then has this one); without one, nothing is read.
int controller_db_test() {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path dir = fs::temp_directory_path(ec) / "qilin-vktest-controller-db";
    dir += "-" + std::to_string(std::random_device{}());  // this run's own: runs at once can't share it
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const std::u8string u8 = (dir / "").u8string();  // (ending in its separator, as SDL_GetBasePath's)
    const std::string folder(u8.begin(), u8.end());
    int failures = 0;
    if (qilin::host::use_controller_db(folder.c_str())) std::puts("vktest: a folder without gamecontrollerdb.txt was taken"), ++failures;
    const char* const guid = "03000000ff0000007e51000000000000";
    std::ofstream(dir / "gamecontrollerdb.txt") << "# a test\n" << guid << ",Qilin Test Pad,a:b0,b:b1,x:b2,y:b3,platform:" << SDL_GetPlatform() << ",\n";
    if (!qilin::host::use_controller_db(folder.c_str())) std::puts("vktest: the folder's gamecontrollerdb.txt wasn't taken"), ++failures;
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        std::printf("vktest: SDL can't start its gamepads: %s\n", SDL_GetError());
        ++failures;
    } else {
        char* mapping = SDL_GetGamepadMappingForGUID(SDL_StringToGUID(guid));
        if (!mapping || !std::strstr(mapping, "Qilin Test Pad")) std::printf("vktest: the file's layout isn't SDL's: %s\n", mapping ? mapping : "none"), ++failures;
        SDL_free(mapping);
        SDL_Quit();
    }
    SDL_ResetHint(SDL_HINT_GAMECONTROLLERCONFIG_FILE);
    {   // The same as Windows' Notepad saves it as "Unicode": UTF-16 with a mark, lines ending in \r\n; another system's line stays out.
        // (The lists have the Mac by its older name.)
        const std::string system = std::strcmp(SDL_GetPlatform(), "macOS") == 0 ? "Mac OS X" : SDL_GetPlatform();
        const std::string lines = std::string("# a test\r\n") + guid + ",Qilin Notepad Pad,a:b0,b:b1,x:b2,y:b3,platform:" + system + ",\r\n" + guid +
                                  ",Qilin Other Pad,a:b1,b:b0,platform:Elsewhere,\r\n";
        std::ofstream file(dir / "gamecontrollerdb.txt", std::ios::binary);
        file.write("\xFF\xFE", 2);
        for (const char c : lines) file.put(c).put('\0');
    }
    if (!qilin::host::use_controller_db(folder.c_str())) std::puts("vktest: Notepad's gamecontrollerdb.txt wasn't taken"), ++failures;
    if (SDL_Init(SDL_INIT_GAMEPAD)) {
        char* mapping = SDL_GetGamepadMappingForGUID(SDL_StringToGUID(guid));
        if (!mapping || !std::strstr(mapping, "Qilin Notepad Pad")) std::printf("vktest: Notepad's layout isn't SDL's: %s\n", mapping ? mapping : "none"), ++failures;
        SDL_free(mapping);
        SDL_Quit();
    }
    SDL_ResetHint(SDL_HINT_GAMECONTROLLERCONFIG);
    SDL_ResetHint(SDL_HINT_GAMECONTROLLERCONFIG_FILE);
    fs::remove_all(dir, ec);
    return failures;
}
// Two identical controllers without serials (one family), at two USB ports: unplugged and plugged in
// again in the other order, each takes its own number back. An unknown or missing path does not
// take a known device's number. Another family at the same path still has its own numbers.
int controller_key_test() {
    using qilin::host::controller_key;
    std::map<std::string, std::string> last;
    std::vector<std::string> open;
    const auto plug = [&](const std::string& family, const char* path) {
        std::string key = controller_key(family, path, open, last);
        if (path && *path) last[key] = path;
        open.push_back(key);
        return key;
    };
    int failures = 0;
    const auto expect = [&](const std::string& got, const char* want, const char* what) {
        if (got != want) std::printf("vktest: controller keys: %s is %s, not %s\n", what, got.c_str(), want), ++failures;
    };
    {
        const std::map<std::string, std::string> known{{"model:n:previous:2", "HID#A"}};
        expect(controller_key("model:n:new", "HID#A", {}, known), "model:n:previous:2", "a renamed controller");
        expect(controller_key("model:s:serial", "HID#A", {}, known), "model:n:previous:2", "a serial that appeared");
        expect(controller_key("model:n:previous", "HID#B", {}, known), "model:n:previous:2", "the only one remembered, on a new port");
        expect(controller_key("model:n:previous", nullptr, {}, known), "model:n:previous:2", "the only one remembered, without a path");
        expect(controller_key("model:n:previous", "HID#B", {"model:n:previous:2"}, known), "model:n:previous:0",
               "a twin of the only one remembered, while it is connected");
#if defined(_WIN32)
        expect(controller_key("model:n:previous", "hid#a", {}, known), "model:n:previous:2", "different case in a Windows HID path");
#endif
    }
    expect(plug("pad", "usb1"), "pad:0", "the first");
    expect(plug("pad", "usb2"), "pad:1", "the second");
    open.clear();
    expect(plug("pad", "usb2"), "pad:1", "the second, back first");
    expect(plug("pad", "usb1"), "pad:0", "the first, back second");
    open.clear();
    expect(plug("pad", nullptr), "pad:2", "one without a path");
    expect(plug("pad", "usb3"), "pad:3", "one with an unfamiliar path");
    expect(plug("pad", "usb1"), "pad:0", "the first, with its number still available");
    expect(plug("other", "usb2"), "other:0", "another kind at the second's port");
    expect(plug("pa", "usb2"), "pa:0", "a kind whose name begins the other's");
    return failures;
}

// The window's pixel format: 8-bit UNORM where offered, a 10-bit UNORM one on a display offering only
// that and _SRGB formats (never an _SRGB one: the picture would be encoded twice, pale), the first otherwise.
int surface_format_test() {
    using F = VkSurfaceFormatKHR;
    constexpr VkColorSpaceKHR srgb = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, hdr = VK_COLOR_SPACE_HDR10_ST2084_EXT;
    int failures = 0;
    const auto expect = [&](const std::vector<F>& offered, VkFormat want, const char* what) {
        const F got = qilin::host::choose_surface_format(offered);
        if (got.format != want || (want != VK_FORMAT_UNDEFINED && got.colorSpace != srgb))
            std::printf("vktest: the window's format, %s: %d (colour space %d)\n", what, int(got.format), int(got.colorSpace)), ++failures;
    };
    expect({{VK_FORMAT_B8G8R8A8_SRGB, srgb}, {VK_FORMAT_B8G8R8A8_UNORM, srgb}, {VK_FORMAT_A2B10G10R10_UNORM_PACK32, srgb}},
           VK_FORMAT_B8G8R8A8_UNORM, "8-bit among others");
    expect({{VK_FORMAT_B8G8R8A8_SRGB, srgb}, {VK_FORMAT_A2B10G10R10_UNORM_PACK32, srgb}}, VK_FORMAT_A2B10G10R10_UNORM_PACK32,
           "10-bit and sRGB-encoded only");
    expect({{VK_FORMAT_A2B10G10R10_UNORM_PACK32, hdr}, {VK_FORMAT_R16G16B16A16_SFLOAT, srgb}}, VK_FORMAT_R16G16B16A16_SFLOAT,
           "HDR10's colour space and a float format");
    expect({{VK_FORMAT_B8G8R8A8_UNORM, hdr}, {VK_FORMAT_B8G8R8A8_UNORM, srgb}}, VK_FORMAT_B8G8R8A8_UNORM, "8-bit in two colour spaces");
    expect({{VK_FORMAT_B8G8R8A8_SRGB, srgb}, {VK_FORMAT_R16G16B16A16_SFLOAT, srgb}}, VK_FORMAT_R16G16B16A16_SFLOAT, "sRGB-encoded or float");
    expect({}, VK_FORMAT_UNDEFINED, "none");
    return failures;
}
// The present mode: FIFO with vsync; without, immediate on a variable-refresh display (mailbox turns it off),
// else mailbox, else immediate, else FIFO.
int present_mode_test() {
    using qilin::host::present_mode;
    constexpr VkPresentModeKHR fifo = VK_PRESENT_MODE_FIFO_KHR, mailbox = VK_PRESENT_MODE_MAILBOX_KHR, immediate = VK_PRESENT_MODE_IMMEDIATE_KHR;
    int failures = 0;
    const auto expect = [&](const std::vector<VkPresentModeKHR>& offered, bool vsync, bool vrr, VkPresentModeKHR want, const char* what) {
        if (const VkPresentModeKHR got = present_mode(offered, vsync, vrr); got != want)
            std::printf("vktest: the present mode, %s: %d, not %d\n", what, int(got), int(want)), ++failures;
    };
    expect({fifo, mailbox, immediate}, true, false, fifo, "vsync");
    expect({fifo, mailbox, immediate}, true, true, fifo, "vsync, variable refresh");
    expect({fifo, mailbox, immediate}, false, false, mailbox, "no vsync");
    expect({fifo, mailbox, immediate}, false, true, immediate, "no vsync, variable refresh");
    expect({fifo, mailbox}, false, true, mailbox, "no vsync, variable refresh, no immediate");
    expect({fifo, immediate}, false, false, immediate, "no vsync, no mailbox");
    expect({fifo}, false, false, fifo, "FIFO alone");
    return failures;
}

// A window made to fit its display, its shape kept, and the count of a surface lost again and again.
int window_test() {
    using qilin::host::fit_window;
    using qilin::host::SurfaceTries;
    int failures = 0;
    const auto expect = [&](qilin::host::WindowSize got, uint32_t w, uint32_t h, const char* what) {
        if (got.width != w || got.height != h) std::printf("vktest: a window, %s: %ux%u, not %ux%u\n", what, got.width, got.height, w, h), ++failures;
    };
    expect(fit_window(960, 720, 1920, 1040, 0.9), 960, 720, "that fits");
    expect(fit_window(960, 720, 1280, 400, 0.9), 480, 360, "too high for the display");
    expect(fit_window(1600, 400, 1000, 1000, 0.8), 800, 240, "never under 240 lines");
    expect(fit_window(960, 720, 0, 0, 0.9), 960, 720, "on a display that doesn't say");
    SurfaceTries tries;
    std::chrono::steady_clock::time_point now{};
    bool ok = true;
    for (int i = 0; i < 5; ++i) ok = ok && tries.lost(now) == SurfaceTries::Next::again;
    for (int i = 0; i < 300; ++i) ok = ok && tries.lost(now += std::chrono::milliseconds(100)) == SurfaceTries::Next::wait;
    ok = ok && tries.lost(now += std::chrono::milliseconds(100)) == SurfaceTries::Next::give_up;
    ok = ok && tries.lost(now += std::chrono::minutes(10)) == SurfaceTries::Next::again && tries.count() == 1;  // (asleep in between)
    tries.shown();
    if (!ok || tries.count() != 0) std::puts("vktest: a surface lost again and again isn't counted by time"), ++failures;
    return failures;
}

// Which device is taken first, and which layers are another program's overlay.
int device_choice_test() {
    using qilin::host::Gpu;
    int failures = 0;
    const int discrete = Gpu::score(VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU), integrated = Gpu::score(VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU),
              virtual_gpu = Gpu::score(VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU), software = Gpu::score(VK_PHYSICAL_DEVICE_TYPE_CPU);
    if (!(discrete > integrated && integrated > virtual_gpu && virtual_gpu > software)) std::puts("vktest: the devices' order"), ++failures;
    if (!Gpu::overlay_layer("VK_LAYER_OBS_HOOK") || !Gpu::overlay_layer("vk_layer_reshade_64") || Gpu::overlay_layer("VK_LAYER_KHRONOS_validation"))
        std::puts("vktest: the overlays' layers"), ++failures;
    return failures;
}

// Linux's list of input devices: a gamepad, a keyboard that says it is a joystick too, and a mouse.
int linux_pads_test() {
    const auto pads = qilin::host::listed_pads(
        "I: Bus=0003 Vendor=045e Product=028e Version=0114\nN: Name=\"Microsoft X-Box 360 pad\"\nH: Handlers=event7 js0 \n"
        "B: EV=20000b\nB: KEY=7cdb000000000000 0 0 0 0\n\n"
        "I: Bus=0003 Vendor=1b1c Product=1b13 Version=0111\nN: Name=\"A \"gaming\" keyboard\"\nH: Handlers=sysrq kbd event3 js1 \n"
        "B: KEY=1000000000007 ff9f207ac14057ff febeffdfffefffff fffffffffffffffe\n\n"
        "I: Bus=0003 Vendor=046d Product=c52b Version=0111\nN: Name=\"A mouse\"\nH: Handlers=mouse0 event5 \nB: KEY=ffff0000 0 0 0 0\n");
    if (pads.size() == 1 && pads[0].name == "Microsoft X-Box 360 pad" && pads[0].event == "event7" && qilin::host::listed_pads("").empty()) return 0;
    std::printf("vktest: Linux's list of input devices gives %zu controllers\n", pads.size());
    return 1;
}
}  // namespace

// Saving the pipelines into a folder that can't take them: told once, at the third failure in a row,
// then never tried again; a save that works in between starts the count again.
int save_failures_test() {
    qilin::host::SaveFailures s;
    int failures = 0;
    const bool told[] = {s.record(false), s.record(true), s.record(false), s.record(false), s.record(false), s.record(false), s.record(true)};
    const bool want[] = {false, false, false, false, true, false, false};
    for (size_t i = 0; i < std::size(told); ++i)
        if (told[i] != want[i]) std::printf("vktest: save %zu: told %d\n", i, int(told[i])), ++failures;
    if (!s.given_up()) std::puts("vktest: saving goes on after three failures in a row"), ++failures;
    return failures;
}

#if defined(_WIN32)  // (elsewhere a hidden window's present may wait for a picture to be wanted)
// A window that is never shown: its swapchain, vsync changed from picture to picture, and a new size. Skipped
// where the system has no windows to give.
int window_present_test() {
    qilin::host::Display::Options o;
    o.width = 320;
    o.height = 240;
    o.never_shown = true;
    o.title = "qilin_vktest";
    qilin::host::Display d(o);
    int failures = 0;
    std::vector<uint8_t> frame(64 * 48 * 4, 200);
    qilin::host::Picture pic;
    pic.low_latency = false;  // (nothing is ever seen of it, to wait for)
    using Clock = std::chrono::steady_clock;
    double longest_switch = 0, vsync_ms = 0;
    for (int i = 0; i < 24; ++i) {
        const auto began = Clock::now();
        const bool vsync = i / 4 % 2 == 0;
        if (vsync != pic.vsync) pic.vsync = vsync, d.set_picture(pic);
        pic.smaa = i >= 8 && i < 16, pic.fsr = i >= 12;
        d.set_picture(pic);
        if (i == 18) SDL_SetWindowSize(static_cast<SDL_Window*>(d.sdl_window()), 400, 300);
        bool shown = false;
        for (int tries = 0; tries < 5 && !shown; ++tries) {
            d.poll();
            shown = d.present(64, 48, frame.data(), 4.0f / 3.0f, 48);
        }
        if (!shown) std::printf("vktest: a hidden window's picture %d wasn't presented\n", i), ++failures;
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
        if (i && i % 4 == 0 && i != 8 && i != 12) longest_switch = std::max(longest_switch, ms);
        if (vsync && i % 4 == 3) vsync_ms = ms;
    }
    uint32_t w = 0, h = 0;
    const std::vector<uint8_t> shot = d.capture(w, h);
    if (shot.size() != size_t{w} * h * 4 || w == 0 || shot[(size_t{h} / 2 * w + w / 2) * 4] != 200)
        std::printf("vktest: the hidden window's capture (%ux%u) isn't its picture\n", w, h), ++failures;
    uint32_t small_w = 0, small_h = 0;
    const auto small = d.capture(small_w, small_h, 160 * 120);
    if (!small_w || !small_h || uint64_t{small_w} * small_h > 160 * 120 || small.size() != size_t{small_w} * small_h * 4 ||
        std::abs(double(small_w) / small_h - double(w) / h) > 0.02 || small[(size_t{small_h} / 2 * small_w + small_w / 2) * 4] != 200)
        std::printf("vktest: the bounded capture (%ux%u) lost its picture or proportions\n", small_w, small_h), ++failures;
    // Swapchains refused, as while another program has the screen: some pictures aren't shown, and then they are again.
    const auto shown_within = [&](int most) {
        for (int i = 0; i < most; ++i) {
            d.poll();
            if (d.present(64, 48, frame.data(), 4.0f / 3.0f, 48)) return i;
        }
        return most;
    };
    d.refuse_swapchains_for_test(3);
    d.poll();
    if (d.present(64, 48, frame.data(), 4.0f / 3.0f, 48) || !d.capture(small_w, small_h).empty())
        std::printf("vktest: a refused present was offered as a screenshot\n"), ++failures;
    if (const int n = shown_within(12); n < 2 || n == 12) std::printf("vktest: after the remaining 2 refused swapchains %d pictures weren't shown\n", n), ++failures;
    // The window has a new surface, said by no event of SDL's, and it is gone again before it was asked anything (an app
    // left as it comes back), twice: the third is shown.
    d.lose_surfaces_for_test(2);
    qilin::host::Display::surface_renewed();
    if (const int n = shown_within(12); n != 2) std::printf("vktest: after 2 lost surfaces %d pictures weren't shown\n", n), ++failures;
    // Errors that aren't a lost surface's, from the acquire and from the present (a phone's driver, as its window goes).
    d.refuse_pictures_for_test(2, 2);
    if (const int n = shown_within(12); n < 4 || n == 12) std::printf("vktest: after 4 refused pictures %d weren't shown\n", n), ++failures;
    // The device lost under a window: the same window goes on with a new one.
    void* const window = d.sdl_window();
    qilin::host::throw_lost(true);
    qilin::host::lose_submit_for_test();
    bool lost = false;
    try {
        (void)shown_within(3);
    } catch (const qilin::host::DeviceLost&) {
        lost = true;
    }
    qilin::host::throw_lost(false);
    const auto lost_at = Clock::now();
    if (lost) d.renew_device();
    if (!lost || d.sdl_window() != window || shown_within(5) == 5) std::puts("vktest: a lost device under a window: no picture on a new one"), ++failures;
    std::printf("vktest: a window's first picture on a new device after %.0f ms\n", std::chrono::duration<double, std::milli>(Clock::now() - lost_at).count());
    std::printf("vktest: a hidden window: %d failures; a present with vsync %.2f ms, the longest where vsync changed %.2f ms\n", failures, vsync_ms, longest_switch);
    return failures;
}
#endif

// An image that is drawn into, made just after buffers in the memory the CPU writes the GPU's through,
// keeps what is drawn into it, whether or not images may share memory (ImageMemory: a driver that lost it).
static int drawn_into_images_test() {
    using namespace qilin::host;
    Gpu gpu = Gpu::create({}, false);
    constexpr uint32_t kSide = 64, kRounds = 6;
    constexpr VkDeviceSize kBytes = VkDeviceSize(kSide) * kSide * 4;
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.queueFamilyIndex = gpu.family;
    VkCommandPool pool = VK_NULL_HANDLE;
    std::vector<Image> images;
    std::vector<std::pair<VkBuffer, VkDeviceMemory>> buffers;
    Buffer back = Buffer::host_visible(gpu, kBytes * kRounds, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    int failures = vkCreateCommandPool(gpu.device, &pci, nullptr, &pool) != VK_SUCCESS;
    for (uint32_t round = 0; round < kRounds && !failures; ++round) {
        constexpr VkMemoryPropertyFlags kBoth = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        for (const VkDeviceSize size : {VkDeviceSize(3) << 20, VkDeviceSize(1) << 20, VkDeviceSize(256) << 10}) {
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bci.size = size, bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
            VkBuffer buffer = VK_NULL_HANDLE;
            if (vkCreateBuffer(gpu.device, &bci, nullptr, &buffer) != VK_SUCCESS) continue;
            VkMemoryRequirements req;
            vkGetBufferMemoryRequirements(gpu.device, buffer, &req);
            VkDeviceMemory memory = VK_NULL_HANDLE;
            for (uint32_t i = 0; i < gpu.memory.memoryTypeCount && !memory; ++i) {
                if (!(req.memoryTypeBits & (1u << i)) || (gpu.memory.memoryTypes[i].propertyFlags & kBoth) != kBoth) continue;
                VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                mai.allocationSize = req.size, mai.memoryTypeIndex = i;
                if (vkAllocateMemory(gpu.device, &mai, nullptr, &memory) != VK_SUCCESS) memory = VK_NULL_HANDLE;
            }
            if (memory) (void)vkBindBufferMemory(gpu.device, buffer, memory, 0);
            buffers.emplace_back(buffer, memory);
        }
        constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        images.push_back(Image::create(gpu, kSide, kSide, VK_FORMAT_R8G8B8A8_UNORM, kUsage, 1, VK_SAMPLE_COUNT_1_BIT, true));
        const Image& im = images.back();
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool, cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, cai.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if (vkAllocateCommandBuffers(gpu.device, &cai, &cmd) != VK_SUCCESS || vkBeginCommandBuffer(cmd, &begin) != VK_SUCCESS) {
            ++failures;
            break;
        }
        transition(cmd, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo red{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        red.imageView = im.view, red.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        red.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, red.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        red.clearValue.color.float32[0] = red.clearValue.color.float32[3] = 1.0f;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea.extent = {kSide, kSide}, ri.layerCount = 1, ri.colorAttachmentCount = 1, ri.pColorAttachments = &red;
        vkCmdBeginRendering(cmd, &ri);
        vkCmdEndRendering(cmd);
        transition(cmd, im.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.bufferOffset = kBytes * round;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {kSide, kSide, 1};
        vkCmdCopyImageToBuffer(cmd, im.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buffer, 1, &copy);
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mb.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT, mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.memoryBarrierCount = 1, dep.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cmd, &dep);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1, si.pCommandBuffers = &cmd;
        if (vkEndCommandBuffer(cmd) != VK_SUCCESS || vkQueueSubmit(gpu.queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS || vkQueueWaitIdle(gpu.queue) != VK_SUCCESS) {
            ++failures;
            break;
        }
        const auto* px = static_cast<const uint8_t*>(back.mapped) + size_t(kBytes) * round;
        if (px[0] != 255 || px[1] != 0 || px[2] != 0 || px[3] != 255) {
            std::printf("vktest: image %u lost what was drawn into it: %u,%u,%u,%u\n", round, px[0], px[1], px[2], px[3]);
            ++failures;
        }
    }
    vkDeviceWaitIdle(gpu.device);
    for (Image& im : images) im.destroy(gpu);
    for (const auto& [buffer, memory] : buffers) {
        vkDestroyBuffer(gpu.device, buffer, nullptr);
        vkFreeMemory(gpu.device, memory, nullptr);
    }
    back.destroy(gpu);
    vkDestroyCommandPool(gpu.device, pool, nullptr);
    gpu.destroy();
    return failures;
}

// The display lets go of its device and waits for a card (wait_for_card), here one that isn't there at the first look; a
// wait can be ended; and after either the same display draws on a new device.
static int card_wait_test() {
    using qilin::host::Display;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        if (!ok) std::printf("vktest: the wait for a card: %s\n", what), ++failures;
    };
#if defined(_WIN32)
    _putenv_s("QILIN_TEST_NO_CARD", "1");
#else
    setenv("QILIN_TEST_NO_CARD", "1", 1);
#endif
    Display::Options o;
    o.headless = true;
    o.width = 64, o.height = 36;
    Display d(o);
    const uint8_t white[4] = {255, 255, 255, 255};
    unsigned steps = 0, missing = 0;
    const auto end = d.wait_for_card([&](unsigned none_yet) {
        ++steps, missing = std::max(missing, none_yet);
        return true;
    });
    check(end == Display::CardWait::Back && missing == 1 && steps > 5, "it goes on once there is one, having asked again");
    d.renew_device();
    check(d.present(1, 1, white, 16.0f / 9.0f, 1), "a picture on the new device");
    check(d.wait_for_card([](unsigned) { return false; }) == Display::CardWait::Closed, "it ends when it is told to");
    d.renew_device();
    check(d.present(1, 1, white, 16.0f / 9.0f, 1), "and a picture after that");
    return failures;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // (what was found before a crash is seen)
    if (const int failures = controller_db_test() + save_failures_test() + controller_key_test() + surface_format_test() + present_mode_test() + window_test() +
                             device_choice_test() + linux_pads_test())
        return failures;
    if (!vulkan_13_device()) {
        std::puts("vktest: no Vulkan 1.3 device here: skipped");
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;
    }
    if (const int failures = drawn_into_images_test()) return failures;
    if (const int failures = card_wait_test()) return failures;
    qilin::host::Display::Options o;
    o.headless = true;
    o.width = 64;
    o.height = 36;
    qilin::host::Display d(o);
    std::vector<uint8_t> frame(8 * 4 * 4);
    for (size_t i = 0; i < frame.size(); i += 4) frame[i] = 255, frame[i + 1] = 0, frame[i + 2] = 0, frame[i + 3] = 255;  // red
    d.present(8, 4, frame.data(), 2.0f, 4);  // 64x32 inside 64x36: bars of 2 rows
    const std::vector<uint8_t> px = d.read_back();
    auto at = [&](int x, int y) { return &px[static_cast<size_t>(y * 64 + x) * 4]; };
    int failures = 0;
#if defined(_WIN32)
    if (SDL_InitSubSystem(SDL_INIT_VIDEO)) failures += window_present_test();
#endif
    auto expect = [&](int x, int y, uint8_t r, const char* what) {
        if (at(x, y)[0] != r || at(x, y)[1] != 0 || at(x, y)[2] != 0) {
            std::printf("vktest: %s at (%d,%d) is %u,%u,%u\n", what, x, y, at(x, y)[0], at(x, y)[1], at(x, y)[2]);
            ++failures;
        }
    };
    expect(32, 0, 0, "the top bar");
    expect(32, 35, 0, "the bottom bar");
    expect(32, 18, 255, "the frame");
    expect(0, 2, 255, "the frame's corner");

    // Fill the window: no bars.
    qilin::host::Picture pic;
    pic.scaling = qilin::host::Scaling::stretch;
    d.set_picture(pic);
    d.present(8, 4, frame.data(), 2.0f, 4);
    {
        const std::vector<uint8_t> s = d.read_back();
        if (s[0] != 255 || s[(35 * 64 + 32) * 4] != 255) {
            std::puts("vktest: stretched, the picture doesn't reach the corners");
            ++failures;
        }
    }
    // Whole multiples: a 4-line, 2:1 picture is 8x4; 64x36 holds it 8 times (64x32), so it's
    // 64x32 again; with 6 lines (12x6), 5 times: 60x30, from (2,3).
    pic.scaling = qilin::host::Scaling::integer;
    d.set_picture(pic);
    d.present(8, 4, frame.data(), 2.0f, 6);
    {
        const std::vector<uint8_t> s = d.read_back();
        auto red = [&](int x, int y) { return s[static_cast<size_t>(y * 64 + x) * 4] == 255; };
        if (red(1, 18) || !red(2, 18) || !red(61, 18) || red(62, 18) || red(32, 2) || !red(32, 3) || !red(32, 32) || red(32, 33)) {
            std::puts("vktest: whole multiples: the picture isn't at 60x30 from (2,3)");
            ++failures;
        }
    }
    // Soft bars: a grey 4:3 picture in the 16:9 window (48x36 from (8,0)) has itself beside it, dark, in place of
    // black; through the passes before the look as well, and not where it fills the window.
    {
        const std::vector<uint8_t> grey(8 * 6 * 4, 200);
        for (const bool smoothed : {false, true})
            for (const bool soft : {false, true}) {
                qilin::host::Picture p;
                p.soft_bars = soft, p.smaa = p.fsr = smoothed;
                d.set_picture(p);
                d.present(8, 6, grey.data(), 4.0f / 3.0f, 6);
                const std::vector<uint8_t> s = d.read_back();
                const auto shade = [&](int x, int y) { return int(s[static_cast<size_t>(y * 64 + x) * 4]); };
                const int bar = soft ? 70 : 0;
                if (std::abs(shade(3, 18) - bar) > 2 || std::abs(shade(60, 1) - bar) > 2 || std::abs(shade(7, 35) - bar) > 2 || std::abs(shade(32, 18) - 200) > 2 ||
                    std::abs(shade(9, 18) - 200) > 2)
                    std::printf("vktest: the bars (soft: %d, smoothed: %d) are %d, %d and %d, the picture %d\n", soft, smoothed, shade(3, 18), shade(60, 1), shade(7, 35), shade(32, 18)), ++failures;
            }
    }
    // A CRT: mid grey on 4 raster lines into 36 rows (9 a line, enough for the
    // gaps to show): a line's centre is bright, the gap between two dark.
    // (Bright lines spread to nearly fill their gaps, as a tube's do.)
    pic.scaling = qilin::host::Scaling::stretch;
    pic.look = qilin::host::Look::crt;
    pic.scanlines = 1.0f;
    pic.mask = 0.0f;
    d.set_picture(pic);
    std::vector<uint8_t> grey(8 * 4 * 4, 128);
    d.present(8, 4, grey.data(), 2.0f, 4);
    {
        const std::vector<uint8_t> s = d.read_back();
        auto g = [&](int y) { return int(s[static_cast<size_t>(y * 64 + 32) * 4 + 1]); };
        // 36 rows, 9 a line: centres at 4.5, 13.5 ...; the gap at 9.
        // crt.frag's beams worked out by hand for grey 128: 148 at a centre, 103 in the gap.
        if (std::abs(g(4) - 148) > 3 || std::abs(g(13) - 148) > 3 || std::abs(g(9) - 103) > 3) {
            std::printf("vktest: CRT: line centre %d, gap %d, next centre %d\n", g(4), g(9), g(13));
            ++failures;
        }
    }
    // A capture: the last picture as it was shown (the CRT's, here), at the target's size.
    {
        const std::vector<uint8_t> shown = d.read_back();
        uint32_t cw = 0, ch = 0;
        const std::vector<uint8_t> shot = d.capture(cw, ch);
        if (cw != 64 || ch != 36 || shot != shown) {
            std::printf("vktest: a capture is %ux%u, %s the picture shown\n", cw, ch, shot == shown ? "and" : "and not");
            ++failures;
        }
    }
    // SMAA: a staircase edge (white where x > y) shown pixel for pixel. Without it every pixel is
    // black or white; with it the steps are blended and the flat areas are untouched.
    pic = qilin::host::Picture{};
    pic.scaling = qilin::host::Scaling::stretch;
    pic.smooth = false;
    std::vector<uint8_t> stairs(64 * 36 * 4, 255);
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 64; ++x)
            if (x <= y)
                for (int c = 0; c < 3; ++c) stairs[static_cast<size_t>(y * 64 + x) * 4 + static_cast<size_t>(c)] = 0;
    const auto shades = [&](bool smaa, bool& flat_kept) {
        pic.smaa = smaa;
        d.set_picture(pic);
        d.present(64, 36, stairs.data(), 64.0f / 36.0f, 36);
        const std::vector<uint8_t> s = d.read_back();
        int between = 0;
        for (size_t i = 0; i < s.size(); i += 4) between += s[i] > 8 && s[i] < 247;
        flat_kept = s[(30 * 64 + 2) * 4] == 0 && s[(2 * 64 + 60) * 4] == 255;  // far below and far above the edge
        return between;
    };
    {
        bool flat_plain = false, flat_smaa = false;
        const int plain = shades(false, flat_plain), smoothed = shades(true, flat_smaa);
        if (plain != 0 || smoothed < 20 || !flat_plain || !flat_smaa) {
            std::printf("vktest: SMAA: %d blended pixels without it, %d with it (the flat areas %s)\n", plain, smoothed,
                        flat_plain && flat_smaa ? "kept" : "changed");
            ++failures;
        }
        // And once more without: the pass is really off again.
        if (shades(false, flat_plain) != 0) {
            std::puts("vktest: SMAA stays on after it's switched off");
            ++failures;
        }
    }
    // FSR 1: a 16x9 picture, black on the left half and white on the right, shown four times its
    // size. Flat areas stay as they are, and the edge is sharper than bilinear filtering leaves it.
    if (d.fsr_available()) {
        std::vector<uint8_t> halves(16 * 9 * 4, 255);
        for (int y = 0; y < 9; ++y)
            for (int x = 0; x < 8; ++x)
                for (int c = 0; c < 3; ++c) halves[static_cast<size_t>(y * 16 + x) * 4 + static_cast<size_t>(c)] = 0;
        const auto row = [&](bool fsr) {
            pic = qilin::host::Picture{};
            pic.scaling = qilin::host::Scaling::stretch;
            pic.fsr = fsr;
            pic.sharpness = 0.8f;
            d.set_picture(pic);
            d.present(16, 9, halves.data(), 16.0f / 9.0f, 9);
            const std::vector<uint8_t> s = d.read_back();
            std::vector<int> out(64);
            for (int x = 0; x < 64; ++x) out[static_cast<size_t>(x)] = s[static_cast<size_t>(18 * 64 + x) * 4];
            return out;
        };
        const std::vector<int> soft = row(false), sharp = row(true);
        // Bilinear: 32 and 223 a pixel and a half either side of the edge (x = 30, 33).
        const bool soft_ok = std::abs(soft[30] - 32) <= 3 && std::abs(soft[33] - 223) <= 3;
        const bool flat = sharp[4] == 0 && sharp[20] == 0 && sharp[44] == 255 && sharp[60] == 255;
        const bool sharper = sharp[30] + (255 - sharp[33]) < soft[30] + (255 - soft[33]) - 20;
        if (!soft_ok || !flat || !sharper) {
            std::printf("vktest: FSR: across the edge bilinear gives %d %d %d %d, FSR %d %d %d %d; flat areas %d %d %d %d\n", soft[30], soft[31],
                        soft[32], soft[33], sharp[30], sharp[31], sharp[32], sharp[33], sharp[4], sharp[20], sharp[44], sharp[60]);
            ++failures;
        }
        // At whole multiples FSR stands aside (the pixels are the point): exactly the plain picture.
        pic.scaling = qilin::host::Scaling::integer, pic.smooth = false, pic.fsr = false;
        d.set_picture(pic);
        d.present(16, 9, halves.data(), 16.0f / 9.0f, 9);
        const std::vector<uint8_t> whole = d.read_back();
        pic.fsr = true;
        d.set_picture(pic);
        d.present(16, 9, halves.data(), 16.0f / 9.0f, 9);
        if (d.read_back() != whole) {
            std::puts("vktest: FSR changes the picture at whole multiples");
            ++failures;
        }
        // Both together, then a capture of it: the passes run for a capture as for a present.
        pic.scaling = qilin::host::Scaling::stretch, pic.smaa = true, pic.fsr = true;
        d.set_picture(pic);
        d.present(16, 9, halves.data(), 16.0f / 9.0f, 9);
        const std::vector<uint8_t> both = d.read_back();
        uint32_t cw = 0, ch = 0;
        if (d.capture(cw, ch) != both || both[(18 * 64 + 4) * 4] != 0 || both[(18 * 64 + 60) * 4] != 255) {
            std::puts("vktest: SMAA and FSR together: the capture isn't the picture shown, or the flat areas changed");
            ++failures;
        }
        // Shown again untouched (the paused menu): made once more with every pass into an image, then from that one.
        for (int i = 0; i < 3; ++i) {
            d.present_again();
            if (d.read_back() != both) std::printf("vktest: a still picture shown again (%d) isn't the same\n", i), ++failures;
        }
        // 16-bit floats against 32-bit ones, on a picture of every kind of edge.
#if defined(_WIN32)
        _putenv_s("QILIN_HALF", "1");
#else
        setenv("QILIN_HALF", "1", 1);
#endif
        if (qilin::host::Display full(o); full.gpu().half_floats) {
            std::mt19937 random(7);
            std::vector<uint8_t> noise(16 * 9 * 4);
            for (uint8_t& v : noise) v = uint8_t(random() % 4 * 85);
            pic.smaa = false;
            d.set_picture(pic), full.set_picture(pic);
            d.present(16, 9, noise.data(), 16.0f / 9.0f, 9), full.present(16, 9, noise.data(), 16.0f / 9.0f, 9);
            const std::vector<uint8_t> a = d.read_back(), b = full.read_back();
            int most = 0;
            for (size_t i = 0; i < a.size(); ++i) most = std::max(most, std::abs(int(a[i]) - int(b[i])));
            std::printf("vktest: FSR in 16-bit floats is at most %d of 255 from 32-bit ones\n", most);
            // (A software renderer rounds half floats in its own way: llvmpipe is up to 38 off on this noise. Said, not failed:
            // they are only used where QILIN_HALF=1 asks for them.)
            const bool card = d.gpu().properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU;
            if (d.gpu().half_floats || (card && most > 6)) ++failures;
        }
    } else {
        std::puts("vktest: this device's queue has no compute shaders: FSR not tested");
    }
    // A window a pixel wide and a 4:1 picture: a quarter of a pixel high, it's still drawn (a pixel),
    // not given a viewport with no height.
    {
        qilin::host::Display::Options thin;
        thin.headless = true;
        thin.width = 1;
        thin.height = 36;
        qilin::host::Display t(thin);
        t.present(8, 4, frame.data(), 4.0f, 4);
        const std::vector<uint8_t> s = t.read_back();
        if (s.size() != 36 * 4 || s[17 * 4] != 255) {
            std::puts("vktest: a picture under a pixel high isn't shown in a window a pixel wide");
            ++failures;
        }
    }
    // Saved pipeline cache data: the device's own fits; another device's or driver's (its cache
    // UUID), a cut-off header or none doesn't.
    {
        const qilin::host::Gpu& g = d.gpu();
        VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        VkPipelineCache cache;
        qilin::host::check(vkCreatePipelineCache(g.device, &ci, nullptr, &cache), "vkCreatePipelineCache");
        size_t n = 0;
        vkGetPipelineCacheData(g.device, cache, &n, nullptr);
        std::vector<uint8_t> own(n);
        vkGetPipelineCacheData(g.device, cache, &n, own.data());
        vkDestroyPipelineCache(g.device, cache, nullptr);
        std::vector<uint8_t> other = own, cut(own.begin(), own.begin() + std::min<size_t>(own.size(), 31));
        if (other.size() > 16) other[16] ^= 1;
        if (!g.pipeline_cache_fits(own.data(), own.size()) || g.pipeline_cache_fits(other.data(), other.size()) ||
            g.pipeline_cache_fits(cut.data(), cut.size()) || g.pipeline_cache_fits(nullptr, 0)) {
            std::puts("vktest: the pipeline cache's header isn't told apart");
            ++failures;
        }
    }
    // No memory for an image the game can do without: an empty one, and the next is made as usual.
    {
        using qilin::host::Image;
        const qilin::host::Gpu& g = d.gpu();
        Image::refuse_for_test = 1;
        const Image none = Image::try_create(g, 16, 16, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT);
        Image made = Image::try_create(g, 16, 16, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT);
        if (none.image || !made.image) std::puts("vktest: an image refused, or the one after it"), ++failures;
        if (made.image) made.destroy(g);
        // SMAA's images refused: the picture is shown without it.
        pic = qilin::host::Picture{};
        pic.scaling = qilin::host::Scaling::stretch, pic.smooth = false, pic.smaa = true;
        qilin::host::Display::Options small = o;
        qilin::host::Display t(small);
        t.present(64, 36, stairs.data(), 64.0f / 36.0f, 36);  // (the upload's own memory: there already)
        Image::refuse_for_test = 1;
        t.set_picture(pic);
        t.present(64, 36, stairs.data(), 64.0f / 36.0f, 36);
        const std::vector<uint8_t> s = t.read_back();
        Image::refuse_for_test = 0;
        if (s[(30 * 64 + 2) * 4] != 0 || s[(2 * 64 + 60) * 4] != 255) std::puts("vktest: no memory for SMAA: no picture"), ++failures;
    }
    // No memory for a screenshot, or for an uploaded picture: none, and the next is as ever.
    {
        using qilin::host::Image;
        uint32_t cw = 0, ch = 0;
        bool good = true;
        for (const int refused : {1, 2}) {
            qilin::host::Display t(o);
            t.present(8, 4, frame.data(), 2.0f, 4);
            Image::refuse_for_test = refused;
            good = t.capture(cw, ch).empty() && good;
            Image::refuse_for_test = 0;
            good = t.capture(cw, ch) == t.read_back() && good;
            Image::refuse_for_test = refused;
            good = !t.present(refused * 16u, 8, stairs.data(), 2.0f, 4) && good;
            Image::refuse_for_test = 0;
            t.present_again();
            good = t.present(refused * 16u, 8, stairs.data(), 2.0f, 4) && good;
        }
        if (!good) std::puts("vktest: no memory for a screenshot or a picture: not left out, or not made after"), ++failures;
    }
    // A driver that refuses a device with the optional extensions gives one without: the same picture, and the next is whole again.
    {
        using qilin::host::Gpu;
        pic = qilin::host::Picture{};
        qilin::host::Display whole(o);
        whole.set_picture(pic);
        whole.present(16, 9, stairs.data(), 16.0f / 9.0f, 9);
        Gpu::refuse_devices_for_test = 1;
        qilin::host::Display t(o);
        Gpu::refuse_devices_for_test = 0;
        t.set_picture(pic);
        t.present(16, 9, stairs.data(), 16.0f / 9.0f, 9);
        const Gpu& g = t.gpu();
        if (whole.gpu().plain || !g.plain || g.dynamic_blend || g.present_wait || g.device_fault || !g.extensions.empty() || t.read_back() != whole.read_back())
            std::puts("vktest: a device refused with its extensions: none without, or another picture"), ++failures;
        bool named = true;
        for (const std::string& line : g.described()) named = named && line.size() > 20;
        if (!named || g.described().size() != 3) std::puts("vktest: a device's description for the log"), ++failures;
    }
    // The device lost between two pictures: made again on a new one, the same.
    {
        qilin::host::Display t(o);
        pic = qilin::host::Picture{};
        pic.smaa = pic.fsr = true;
        t.set_picture(pic);
        t.present(16, 9, stairs.data(), 16.0f / 9.0f, 9);
        const std::vector<uint8_t> was = t.read_back();
        for (int round = 0; round < 2; ++round) {
            bool lost = false;
            qilin::host::throw_lost(true);
            qilin::host::lose_submit_for_test();
            try {
                t.present(16, 9, stairs.data(), 16.0f / 9.0f, 9);
            } catch (const qilin::host::DeviceLost&) {
                lost = true;
            }
            qilin::host::throw_lost(false);
            t.renew_device();
            t.present(16, 9, stairs.data(), 16.0f / 9.0f, 9);
            if (!lost || t.read_back() != was) std::puts("vktest: a lost device: the picture on the new one isn't the same"), ++failures;
        }
    }
    // The player's colours: as worked out from colours_of, whichever pass draws the picture; and a plain grey stays grey
    // whatever the aid.
    {
        using qilin::host::ColourAid;
        qilin::host::Display t(o);
        std::vector<uint8_t> flat(64 * 36 * 4);
        for (size_t i = 0; i < flat.size(); i += 4) flat[i] = 180, flat[i + 1] = 90, flat[i + 2] = 40, flat[i + 3] = 255;
        const struct {
            uint8_t bright, contrast, gamma, saturation;
            ColourAid aid;
        } wishes[] = {{100, 100, 100, 100, ColourAid::none}, {120, 80, 140, 100, ColourAid::none}, {100, 100, 100, 0, ColourAid::none},
                      {90, 120, 80, 150, ColourAid::protan}, {100, 100, 100, 100, ColourAid::deutan}, {100, 100, 100, 100, ColourAid::tritan}};
        for (const auto& wish : wishes)
            for (int way = 0; way < 6; ++way) {  // the picture's own size, larger, smaller (the area filter), a CRT, SMAA, FSR
                pic = qilin::host::Picture{};
                pic.scaling = qilin::host::Scaling::stretch;
                pic.look = way == 3 ? qilin::host::Look::crt : qilin::host::Look::plain;
                pic.scanlines = pic.mask = 0;
                pic.smaa = way == 4, pic.fsr = way == 5;
                const uint32_t w = way == 1 || way == 5 ? 32 : 64, h = way == 1 || way == 5 ? 18 : 36;
                qilin::host::Display::Options half = o;
                half.width = 32, half.height = 18;
                std::unique_ptr<qilin::host::Display> smaller;
                if (way == 2) smaller = std::make_unique<qilin::host::Display>(half);
                qilin::host::Display& on = smaller ? *smaller : t;
                on.set_picture(pic);
                on.present(w, h, flat.data(), 16.0f / 9.0f, h);
                const std::vector<uint8_t> plain = on.read_back();
                pic.brightness = wish.bright, pic.contrast = wish.contrast, pic.gamma = wish.gamma, pic.saturation = wish.saturation;
                pic.colour_aid = wish.aid;
                on.set_picture(pic);
                on.present(w, h, flat.data(), 16.0f / 9.0f, h);
                const std::vector<uint8_t> s = on.read_back();
                const qilin::host::Colours want = qilin::host::colours_of(pic);
                const size_t at_middle = (size_t{smaller ? 9u : 18u} * (smaller ? 32u : 64u) + 16u) * 4;
                for (size_t i = 0; i < 3; ++i) {
                    float v = want.rows[i][3];
                    for (size_t j = 0; j < 3; ++j) v += want.rows[i][j] * float(plain[at_middle + j]) / 255.0f;
                    const float out = want.any ? std::pow(std::clamp(v, 0.0f, 1.0f), want.power) * 255.0f : float(plain[at_middle + i]);
                    if (std::abs(float(s[at_middle + i]) - out) > 1.6f)
                        std::printf("vktest: colours: way %d, gamma %d, aid %d: %zu is %d, not %.1f\n", way, wish.gamma, int(wish.aid), i,
                                    s[at_middle + i], double(out)), ++failures;
                }
            }
        for (const ColourAid aid : {ColourAid::protan, ColourAid::deutan, ColourAid::tritan}) {
            pic = qilin::host::Picture{};
            pic.colour_aid = aid;
            for (const auto& row : qilin::host::colours_of(pic).rows)
                if (std::abs(row[0] + row[1] + row[2] - 1.0f) > 1e-4f) std::puts("vktest: colours: an aid tints greys"), ++failures;
        }
    }
    // A fence signalled a moment later is waited for, past the first step.
    {
        const qilin::host::Gpu& g = d.gpu();
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VkFence fence;
        qilin::host::check(vkCreateFence(g.device, &fci, nullptr, &fence), "vkCreateFence");
        qilin::host::wait_fence(g.device, fence, "the test's work", 1000);
        vkDestroyFence(g.device, fence, nullptr);
    }
    std::printf("vktest: %s on %s\n", failures ? "FAILED" : "passed", d.device_name().c_str());
    return failures ? 1 : 0;
}
