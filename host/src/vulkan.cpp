// Vulkan 1.3 device setup (vulkan.hpp).
#include "qilin/host/vulkan.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "qilin/host/card_choice.hpp"

#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#endif

namespace qilin::host {

#if defined(QILIN_IOS)
PFN_vkGetInstanceProcAddr moltenvk_loader();  // moltenvk.cpp
#endif

namespace {
std::atomic<void (*)(const char*)> g_fatal{nullptr}, g_note{nullptr};
std::atomic<bool> g_software{false};  // the processor draws (wait_fence)
}  // namespace

void set_fatal_handler(void (*handler)(const char* message)) { g_fatal.store(handler, std::memory_order_release); }

void set_note_handler(void (*handler)(const char* message)) { g_note.store(handler, std::memory_order_release); }

void note(const char* format, ...) {
    char text[2048];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    if (const auto handler = g_note.load(std::memory_order_acquire)) handler(text);
    else std::fprintf(stderr, "mkdd: %s\n", text);
}

void die(const char* format, ...) {
    char text[2048];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    if (const auto handler = g_fatal.load(std::memory_order_acquire)) handler(text);  // (doesn't return)
    std::fprintf(stderr, "mkdd: %s\n", text);
    std::fflush(nullptr);
#if defined(QILIN_IOS)
    ios::show_fatal(text);  // before the game's own fatal path is set: nobody sees an app's stderr (from Punch-Out!!)
#endif
    std::_Exit(70);
}

const char* result_name(VkResult r) {
    switch (r) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_INCOMPLETE: return "VK_INCOMPLETE";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
    case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
    case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    case VK_ERROR_FRAGMENTED_POOL: return "VK_ERROR_FRAGMENTED_POOL";
    case VK_ERROR_OUT_OF_POOL_MEMORY: return "VK_ERROR_OUT_OF_POOL_MEMORY";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    case VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT: return "VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT";
    default: return "an unknown result";
    }
}

thread_local bool tl_throw_lost = false;
bool throw_lost(bool on) {
    const bool was = tl_throw_lost;
    tl_throw_lost = on;
    return was;
}

void check(VkResult r, const char* what) {
    if (r == VK_SUCCESS) return;
    if (r == VK_ERROR_DEVICE_LOST && tl_throw_lost) throw DeviceLost{what};
    // What a player can do about the commonest: a driver that stopped is the driver's (or the
    // GPU's) failure, not something a restart of this program alone prevents next time.
    const char* hint = r == VK_ERROR_DEVICE_LOST
                           ? ": the graphics driver stopped or reset the GPU (a driver crash or timeout, the GPU removed, or "
                             "the PC woken from sleep with a driver that loses its devices). Start the game again; if it "
                             "happens again, update the graphics driver"
                       : r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY
                           ? ": out of memory (a lower render resolution in the settings, F1, needs less)"
                           : "";
    die("Vulkan: %s failed with %s (%d)%s", what, result_name(r), static_cast<int>(r), hint);
}

void wait_fence(VkDevice device, VkFence fence, const char* what, uint64_t step_ns) {
    // In waits of a second (`step_ns`), counted (not the clock: a PC asleep part way through isn't the GPU's time).
    constexpr unsigned kSaid = 5, kGiveUp = 30;
    for (unsigned waited = 0;; ++waited) {
        const VkResult r = vkWaitForFences(device, 1, &fence, VK_TRUE, step_ns);
        if (r == VK_SUCCESS) {
            if (waited >= kSaid) note("Vulkan: the GPU finished %s after %u s", what, waited);
            return;
        }
        if (r != VK_TIMEOUT) check(r, what);
        if (waited + 1 == kSaid) note("Vulkan: the GPU hasn't finished %s in %u s (still waiting)", what, kSaid);
        if (waited + 1 == kGiveUp && !g_software.load(std::memory_order_relaxed))
            die("Vulkan: the GPU hasn't finished %s in %u s: the graphics driver has hung, or a Vulkan layer of another "
                "program's (an overlay or recorder: Steam's, OBS's, RivaTuner's...; the log lists them) holds the GPU. "
                "Start the game again; if it happens again, close those programs or start the game with "
                "QILIN_VULKAN_LAYERS=off, and update the graphics driver",
                what, kGiveUp);
    }
}

void queue_submit(const Gpu& gpu, const VkSubmitInfo2& info, VkFence fence, const std::function<void()>& give_back) {
    constexpr int kTries = 60;
    const auto ran_out = [](VkResult r) { return r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY; };
    VkResult r = vkQueueSubmit2(gpu.queue, 1, &info, fence);
    for (int k = 0; ran_out(r) && k < kTries; ++k) {
        if (!k) {
            // (It can be so at every frame for as long as another program holds the card's memory.)
            static std::optional<std::chrono::steady_clock::time_point> said;
            if (const auto now = std::chrono::steady_clock::now(); !said || now - *said >= std::chrono::minutes(1)) {
                said = now;
                note("Vulkan: %s has no memory for a frame's work just now (another program holds it?): trying again for %d seconds (said once a minute)",
                     gpu.name.c_str(), kTries / 20);
            }
            check(vkDeviceWaitIdle(gpu.device), "vkDeviceWaitIdle before another try to submit");
            if (give_back) give_back();
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        r = vkQueueSubmit2(gpu.queue, 1, &info, fence);
    }
    check(r, "vkQueueSubmit2");
}

namespace {

// Other programs' implicit layers: overlays, recorders and shader caches that load into every Vulkan program (by their
// names' starts, any case), and the switches their makers give to keep them out of one (older loaders don't know
// VK_LOADER_LAYERS_DISABLE). Steam's are in by Steam, OBS's and RivaTuner's by their installers, and so on.
constexpr const char* kOverlayLayers[] = {
    "VK_LAYER_VALVE_steam_overlay", "VK_LAYER_VALVE_steam_fossilize", "VK_LAYER_OBS_HOOK",        "VK_LAYER_RTSS",
    "VK_LAYER_OW_OVERLAY",          "VK_LAYER_OW_OBS_HOOK",           "VK_LAYER_bandicam_helper", "VK_LAYER_reshade",
    "VK_LAYER_EOS_Overlay",         "VK_LAYER_MANGOHUD_overlay",
};
constexpr const char* kOverlaySwitches[] = {
    "DISABLE_VK_LAYER_VALVE_steam_overlay_1", "DISABLE_VK_LAYER_VALVE_steam_fossilize_1", "DISABLE_VULKAN_OBS_CAPTURE",
    "DISABLE_RTSS_LAYER", "DISABLE_MANGOHUD",
};
bool g_overlays_left_out = false;

void set_environment(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value);  // (the C library's copy and the process's, which the loader reads)
#else
    setenv(name, value, 1);
#endif
}

bool has_extension(std::span<const VkExtensionProperties> extensions, const char* name) {
    for (const auto& e : extensions)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

std::vector<VkExtensionProperties> device_extensions(VkPhysicalDevice device) {
    std::vector<VkExtensionProperties> extensions;
    check(detail::enumerate(extensions, [&](uint32_t* count, VkExtensionProperties* entries) {
        return vkEnumerateDeviceExtensionProperties(device, nullptr, count, entries);
    }), "vkEnumerateDeviceExtensionProperties");
    return extensions;
}

// Why a device below 1.3 can't be used, for the message: its version, and which of what the
// renderer takes from 1.3 the driver doesn't offer as an extension either.
std::string older_than_1_3(VkPhysicalDevice device, uint32_t version) {
    std::string why = "its driver has Vulkan " + std::to_string(VK_API_VERSION_MAJOR(version)) + "." +
                      std::to_string(VK_API_VERSION_MINOR(version)) + "." + std::to_string(VK_API_VERSION_PATCH(version)) +
                      ", older than 1.3";
    std::vector<VkExtensionProperties> extensions;
    if (detail::enumerate(extensions, [&](uint32_t* count, VkExtensionProperties* entries) {
            return vkEnumerateDeviceExtensionProperties(device, nullptr, count, entries);
        }) != VK_SUCCESS)
        return why;
    std::string missing;
    for (const char* name : {VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME})
        if (!has_extension(extensions, name)) missing += (missing.empty() ? "" : ", ") + std::string(name);
    if (!missing.empty()) why += " and without " + missing;
    return why;
}

// What the renderer requires beyond 1.3's mandatory features: each is in
// v3dv's set on a Pi 4. Missing one names it.
struct Requirement {
    const char* name;
    VkBool32 VkPhysicalDeviceVulkan13Features::* f13;
};
constexpr Requirement kRequired13[] = {
    {"dynamicRendering", &VkPhysicalDeviceVulkan13Features::dynamicRendering},
    {"synchronization2", &VkPhysicalDeviceVulkan13Features::synchronization2},
};

}  // namespace

namespace {
std::string g_preferred;
}  // namespace
void Gpu::prefer(const std::string& name) { g_preferred = name; }

bool Gpu::overlay_layer(const std::string& name) {
    for (const char* start : kOverlayLayers) {
        const size_t n = std::strlen(start);
        if (name.size() < n) continue;
        bool same = true;
        for (size_t i = 0; i < n && same; ++i)
            same = std::tolower(static_cast<unsigned char>(name[i])) == std::tolower(static_cast<unsigned char>(start[i]));
        if (same) return true;
    }
    return false;
}

void Gpu::leave_out_overlays() {
    // The loader's filter (1.3.234 and later): each name's start with a star after it, added to what is set already.
    std::string filter;
    if (const char* set = std::getenv("VK_LOADER_LAYERS_DISABLE"); set && *set) filter = set;
    for (const char* start : kOverlayLayers) {
        if (!filter.empty()) filter += ',';
        filter += start;
        filter += '*';
    }
    set_environment("VK_LOADER_LAYERS_DISABLE", filter.c_str());
    for (const char* name : kOverlaySwitches) set_environment(name, "1");
    g_overlays_left_out = true;
}

bool Gpu::overlays_left_out() { return g_overlays_left_out; }

int Gpu::score(VkPhysicalDeviceType type) {
    return type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 4
           : type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 3
           // (A software renderer last: llvmpipe or SwiftShader listed before a virtual machine's GPU
           // was chosen, at a few frames a second.)
           : type == VK_PHYSICAL_DEVICE_TYPE_CPU ? 1
                                                 : 2;
}

namespace {
// The best device not in `refused` chosen and opened into `g`: VK_SUCCESS, or what its driver answered.
// `not_started`: a line for each of `refused`, and its driver's answer.
VkResult open_device(Gpu& g, bool want_swapchain, VkSurfaceKHR surface, bool surface_maintenance, std::span<const VkPhysicalDevice> refused,
                     const std::string& not_started);
}  // namespace

Gpu Gpu::create(std::span<const char* const> instance_extensions, bool want_swapchain,
                VkSurfaceKHR (*make_surface)(VkInstance, void*), void* surface_arg, VkSurfaceKHR* surface_out) {
#if defined(QILIN_IOS)
    volkInitializeCustom(moltenvk_loader());  // linked in: nothing to look for
#else
    if (volkInitialize() != VK_SUCCESS)
        die("no Vulkan loader was found: install your GPU's Vulkan 1.3 driver (on macOS, MoltenVK)");
#endif
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3)
        die("the Vulkan loader is older than 1.3: update your GPU driver");

    Gpu g;
    // The layers the loader offers, for the log: another program's implicit layer comes into the game unasked, and one
    // that misbehaves can stop it starting with nothing said.
    {
        uint32_t count = 0;
        vkEnumerateInstanceLayerProperties(&count, nullptr);
        std::vector<VkLayerProperties> offered(count);
        if (count && vkEnumerateInstanceLayerProperties(&count, offered.data()) >= VK_SUCCESS) offered.resize(count);
        else offered.clear();
        for (const VkLayerProperties& l : offered)
            g.layers.push_back(std::string(l.layerName) + " (" + l.description + (overlay_layer(l.layerName) ? "; another program's overlay or recorder" : "") + ")");
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Mario Kart: Double Dash!! (MarioKartDD--QilinRecomp)";
    app.apiVersion = VK_API_VERSION_1_3;
    std::vector<const char*> ext(instance_extensions.begin(), instance_extensions.end());
    // What the instance offers: a missing extension is named, not a bare
    // VK_ERROR_EXTENSION_NOT_PRESENT.
    std::vector<VkExtensionProperties> offered;
    check(detail::enumerate(offered, [](uint32_t* count, VkExtensionProperties* entries) {
        return vkEnumerateInstanceExtensionProperties(nullptr, count, entries);
    }), "vkEnumerateInstanceExtensionProperties");
    const auto offers = [&](const char* name) { return has_extension(offered, name); };
#if defined(QILIN_IOS)
    for (const char* name : ext)
        if (!offers(name)) die("Vulkan: the instance has no %s, which the window needs", name);
#endif
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
#if defined(__APPLE__) || defined(QILIN_IOS)
    // Discover portability devices when the loader exposes this extension.
    if (offers(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        ext.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
#endif
    // What VK_EXT_swapchain_maintenance1 (Gpu::present_fences) needs of the instance, where it's offered.
    // QILIN_NO_PRESENT_FENCES=1 leaves it off (a driver that misbehaves with it).
    bool surface_maintenance = false;
    if (const char* off = std::getenv("QILIN_NO_PRESENT_FENCES"); want_swapchain && !(off && *off && *off != '0')) {
        surface_maintenance = offers(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME) && offers(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
        if (surface_maintenance)
            for (const char* name : {VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME})
                if (std::none_of(ext.begin(), ext.end(), [&](const char* e) { return std::strcmp(e, name) == 0; })) ext.push_back(name);
    }
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = static_cast<uint32_t>(ext.size());
    ici.ppEnabledExtensionNames = ext.data();
    check(vkCreateInstance(&ici, nullptr, &g.instance), "vkCreateInstance");
    volkLoadInstance(g.instance);

    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (make_surface) {
        surface = make_surface(g.instance, surface_arg);
        if (surface_out) *surface_out = surface;
    }

    // The best device whose driver starts: a laptop whose better GPU's driver is broken still plays
    // on the other (from The Simpsons: Road Rage), with a line in the log that says so.
    std::vector<VkPhysicalDevice> refused;
    std::string not_started;
    const Gpu empty = g;
    for (;;) {
        g = empty;
        const VkResult opened = open_device(g, want_swapchain, surface, surface_maintenance, refused, not_started);
        if (opened == VK_SUCCESS) break;
        if (g.others == 0) check(opened, "vkCreateDevice");
        note("the graphics driver of %s didn't start (%s): trying the next device", g.name.c_str(), result_name(opened));
        refused.push_back(g.physical);
        not_started += "\n  " + g.name + ": its driver can't start it (" + result_name(opened) + ")";
    }
    g_software.store(g.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU, std::memory_order_relaxed);
    if (g.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU)
        note("%s is a software renderer: the processor draws everything, slowly. The graphics card's own Vulkan 1.3 driver is missing", g.name.c_str());
    volkLoadDevice(g.device);
    vkGetDeviceQueue(g.device, g.family, 0, &g.queue);
    return g;
}

namespace {
VkResult open_device(Gpu& g, bool want_swapchain, VkSurfaceKHR surface, bool surface_maintenance, std::span<const VkPhysicalDevice> refused,
                     const std::string& not_started) {
    std::string rejected;  // a line for each device that can't be used, and why
    // The first device with Vulkan 1.3, the required features, and one queue
    // for graphics, compute and window presentation. Prefer a discrete GPU.
    std::vector<VkPhysicalDevice> devices;
    check(detail::enumerate(devices, [&](uint32_t* count, VkPhysicalDevice* entries) {
        return vkEnumeratePhysicalDevices(g.instance, count, entries);
    }), "vkEnumeratePhysicalDevices");
    std::vector<VkExtensionProperties> selected_extensions;
    struct Candidate {
        VkPhysicalDevice device;
        uint32_t family;
        VkPhysicalDeviceProperties properties;
        std::vector<VkExtensionProperties> extensions;
    };
    std::vector<Candidate> candidates;
    std::vector<Card> cards;  // of each candidate
    for (VkPhysicalDevice pd : devices) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd, &p);
        auto reject = [&](const char* why) {
            rejected += std::string("\n  ") + p.deviceName + ": " + why;
        };
        if (p.apiVersion < VK_API_VERSION_1_3) {
            reject(older_than_1_3(pd, p.apiVersion).c_str());
            continue;
        }
        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
        vkGetPhysicalDeviceFeatures2(pd, &f2);
        const Requirement* missing = nullptr;
        for (const auto& r : kRequired13)
            if (!(f13.*r.f13)) missing = &r;
        if (missing) {
            reject((std::string("no ") + missing->name).c_str());
            continue;
        }
        auto candidate_extensions = want_swapchain ? device_extensions(pd) : std::vector<VkExtensionProperties>{};
        if (want_swapchain && !has_extension(candidate_extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            reject("no swapchain");
            continue;
        }
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qs.data());
        constexpr VkQueueFlags required_queue = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        int family = -1;
        for (uint32_t i = 0; i < qn && family < 0; ++i) {
            if ((qs[i].queueFlags & required_queue) != required_queue) continue;
            // A family the query fails for (a lost surface, a driver's error) can't be shown to.
            VkBool32 present = surface ? VK_FALSE : VK_TRUE;
            if (surface && vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface, &present) != VK_SUCCESS) present = VK_FALSE;
            if (present) family = static_cast<int>(i);
        }
        if (family < 0) {
            reject(surface ? "no queue for graphics, compute and presentation" : "no queue for graphics and compute");
            continue;
        }
        Card card;
        card.name = p.deviceName;
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 with_id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        vkGetPhysicalDeviceProperties2(pd, &with_id);
        std::copy(std::begin(id.deviceUUID), std::end(id.deviceUUID), card.id.begin());
        card.score = std::find(refused.begin(), refused.end(), pd) != refused.end() ? 0  // (its driver couldn't start it)
                                                                                    : Gpu::score(p.deviceType);
        cards.push_back(std::move(card));
        candidates.push_back({pd, static_cast<uint32_t>(family), p, std::move(candidate_extensions)});
    }
    label_cards(cards);  // (two alike are told apart: "X" and "X (2)")
    for (const Card& c : cards)
        if (c.score > 0 && std::find(g.usable.begin(), g.usable.end(), c.label) == g.usable.end()) g.usable.push_back(c.label);
    const int chosen = choose_card(cards, g_preferred);
    g.others = size_t(std::count_if(cards.begin(), cards.end(), [](const Card& c) { return c.score > 0; })) - (chosen < 0 ? 0 : 1);
    if (chosen < 0)
        die("no GPU here has what the renderer needs (Vulkan 1.3 with dynamic rendering and synchronization2)%s",
            (rejected + not_started).empty() ? ": no Vulkan devices at all" : (rejected + not_started).c_str());
    {
        Candidate& c = candidates[size_t(chosen)];
        g.physical = c.device, g.family = c.family, g.properties = c.properties;
        selected_extensions.swap(c.extensions);
    }
    g.name = cards[size_t(chosen)].label;
    {
        // The driver as its maker numbers it ("NVIDIA 566.36"), the Vulkan it gives, and the loader's.
        VkPhysicalDeviceDriverProperties dp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &dp};
        vkGetPhysicalDeviceProperties2(g.physical, &p2);
        const uint32_t api = g.properties.apiVersion, loader = volkGetInstanceVersion(), v = g.properties.driverVersion;
        // The names are the driver's own (up to 256 bytes each): no fixed buffer to cut them short.
        std::string text = dp.driverName[0] ? std::string(dp.driverName) : std::string("a driver");
        if (dp.driverInfo[0]) text += std::string(" ") + dp.driverInfo;
        char numbers[128];
        std::snprintf(numbers, sizeof numbers, " (driver version %#x), Vulkan %u.%u.%u, loader %u.%u.%u", v, VK_API_VERSION_MAJOR(api),
                      VK_API_VERSION_MINOR(api), VK_API_VERSION_PATCH(api), VK_API_VERSION_MAJOR(loader), VK_API_VERSION_MINOR(loader),
                      VK_API_VERSION_PATCH(loader));
        g.driver = text + numbers;
    }
    if (!want_swapchain) selected_extensions = device_extensions(g.physical);
    // (Said in the log, and why when it is here but can't be used.)
    if (!g_preferred.empty() && g.name != g_preferred) {
        const std::string why_not = rejected + not_started, prefix = "\n  " + g_preferred + ": ";
        if (const size_t at = why_not.find(prefix); at != std::string::npos) {
            const size_t end = why_not.find('\n', at + 1);
            g.not_preferred = "it is here but can't be used: " +
                              why_not.substr(at + prefix.size(), end == std::string::npos ? std::string::npos : end - at - prefix.size());
        } else {
            g.not_preferred = "it isn't here";
        }
        note("the settings' graphics device \"%s\": %s. Using %s", g_preferred.c_str(), g.not_preferred.c_str(), g.name.c_str());
    }
    vkGetPhysicalDeviceMemoryProperties(g.physical, &g.memory);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = g.family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    for (const auto& r : kRequired13) f13.*r.f13 = VK_TRUE;
    // The shaders' discard is SPIR-V's demote to a helper invocation (glslang's for Vulkan 1.3): a
    // feature every 1.3 device has, but one to enable (VUID-VkShaderModuleCreateInfo-pCode-08740).
    {
        VkPhysicalDeviceVulkan13Features has13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &has13};
        vkGetPhysicalDeviceFeatures2(g.physical, &q);
        f13.shaderDemoteToHelperInvocation = has13.shaderDemoteToHelperInvocation;
        f13.shaderTerminateInvocation = has13.shaderTerminateInvocation;  // (SMAA's first pass: OpTerminateInvocation)
    }
    // Timeline semaphores (every 1.2 device has them): the renderer's copies the CPU reads.
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    f12.timelineSemaphore = VK_TRUE;
    // Optional features: on where the device has them.
    VkPhysicalDeviceFeatures have{};
    vkGetPhysicalDeviceFeatures(g.physical, &have);
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
    f2.features.dualSrcBlend = have.dualSrcBlend;
    g.dual_src_blend = have.dualSrcBlend;
    f2.features.logicOp = have.logicOp;
    f2.features.wideLines = have.wideLines;
    f2.features.largePoints = have.largePoints;
    f2.features.depthClamp = have.depthClamp;
    f2.features.samplerAnisotropy = have.samplerAnisotropy;
    // FSR 3's compute passes (the renderer's), where the device has them.
    f2.features.shaderStorageImageReadWithoutFormat = have.shaderStorageImageReadWithoutFormat;
    f2.features.shaderStorageImageWriteWithoutFormat = have.shaderStorageImageWriteWithoutFormat;
    f2.features.shaderStorageImageExtendedFormats = have.shaderStorageImageExtendedFormats;
    g.storage_without_format = have.shaderStorageImageReadWithoutFormat && have.shaderStorageImageWriteWithoutFormat;
    if (have.samplerAnisotropy) g.max_anisotropy = g.properties.limits.maxSamplerAnisotropy;
    g.logic_op = have.logicOp;
    g.wide_lines = have.wideLines;
    g.large_points = have.largePoints;
    g.depth_clamp = have.depthClamp;
    if (g.wide_lines) g.max_line_width = g.properties.limits.lineWidthRange[1];
    if (g.large_points) g.max_point_size = g.properties.limits.pointSizeRange[1];
    std::vector<const char*> dext;
    if (want_swapchain) dext.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    // Optional: waiting for a frame to reach the screen (see Gpu::present_wait).
    // QILIN_NO_PRESENT_WAIT=1 leaves it off (a driver that misbehaves with it).
    // Optional: blend state set per draw (see Gpu::dynamic_blend).
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT feds3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT feds2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
    {
        const char* off = std::getenv("QILIN_NO_DYNAMIC_BLEND");
        if (!(off && *off && *off != '0') && has_extension(selected_extensions, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME)) {
            const bool has2 = has_extension(selected_extensions, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
            feds3.pNext = has2 ? &feds2 : nullptr;
            VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &feds3};
            vkGetPhysicalDeviceFeatures2(g.physical, &q);
            if (feds3.extendedDynamicState3ColorBlendEnable && feds3.extendedDynamicState3ColorBlendEquation &&
                feds3.extendedDynamicState3ColorWriteMask) {
                g.dynamic_blend = true;
                g.dynamic_logic = g.logic_op && has2 && feds2.extendedDynamicState2LogicOp && feds3.extendedDynamicState3LogicOpEnable;
                // Enable only what's used.
                VkPhysicalDeviceExtendedDynamicState3FeaturesEXT on3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
                on3.extendedDynamicState3ColorBlendEnable = on3.extendedDynamicState3ColorBlendEquation =
                    on3.extendedDynamicState3ColorWriteMask = VK_TRUE;
                on3.extendedDynamicState3LogicOpEnable = g.dynamic_logic;
                feds3 = on3;
                dext.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
                if (g.dynamic_logic) {
                    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT on2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
                    on2.extendedDynamicState2LogicOp = VK_TRUE;
                    feds2 = on2;
                    feds2.pNext = f13.pNext;
                    feds3.pNext = &feds2;
                    dext.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
                } else {
                    feds3.pNext = f13.pNext;
                }
                f13.pNext = &feds3;
            }
        }
    }
    VkPhysicalDevicePresentIdFeaturesKHR fid{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    VkPhysicalDevicePresentWaitFeaturesKHR fwait{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    {
        const char* off = std::getenv("QILIN_NO_PRESENT_WAIT");
        if (want_swapchain && !(off && *off && *off != '0') && has_extension(selected_extensions, VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
            has_extension(selected_extensions, VK_KHR_PRESENT_WAIT_EXTENSION_NAME)) {
            fid.pNext = &fwait;
            VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fid};
            vkGetPhysicalDeviceFeatures2(g.physical, &q);
            if (fid.presentId && fwait.presentWait) {
                g.present_wait = true;
                dext.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
                dext.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
                fwait.pNext = f13.pNext;
                f13.pNext = &fid;  // into the device's feature chain
            }
        }
    }
    // Optional: a fence for each present (see Gpu::present_fences).
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT fsm1{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
    if (surface_maintenance && has_extension(selected_extensions, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME)) {
        VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fsm1};
        vkGetPhysicalDeviceFeatures2(g.physical, &q);
        if (fsm1.swapchainMaintenance1) {
            g.present_fences = true;
            dext.push_back(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
            fsm1.pNext = f13.pNext;
            f13.pNext = &fsm1;
        }
    }
#if defined(__APPLE__)
    // (Its structure type's name is only there with every beta extension on, which changes volk's tables.)
    VkPhysicalDevicePortabilitySubsetFeaturesKHR fsubset{static_cast<VkStructureType>(1000163000)};
    if (has_extension(selected_extensions, "VK_KHR_portability_subset")) {
        dext.push_back("VK_KHR_portability_subset");
        // What Metal has of it, all asked for: a feature left out counts as missing.
        VkPhysicalDeviceFeatures2 subset{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fsubset};
        vkGetPhysicalDeviceFeatures2(g.physical, &subset);
        g.sampler_lod_bias = fsubset.samplerMipLodBias == VK_TRUE;
        fsubset.pNext = f13.pNext;
        f13.pNext = &fsubset;
    }
#endif
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(dext.size());
    dci.ppEnabledExtensionNames = dext.data();
    return vkCreateDevice(g.physical, &dci, nullptr, &g.device);
}
}  // namespace

// ---- device memory for images, in blocks
// (From Wii Sports and Wii Play QilinRecomp.) Every image had a vkAllocateMemory of its own. A
// scene's start makes hundreds of images (its textures, its EFB copies), and an allocation can cost
// the driver up to a millisecond, all on the main thread; drivers allow as few as 4,096 at once. Images the caller lets share (textures; not what is drawn into)
// up to kPooledMost now share blocks of kBlockSize, each at an aligned offset in one (first fit, freed ranges joined);
// larger ones, those the driver wants alone (dedicated) and the rest have their own.
// QILIN_NO_IMAGE_POOL=1: every image its own again.
namespace {
constexpr VkDeviceSize kBlockSize = VkDeviceSize(64) << 20, kPooledMost = VkDeviceSize(8) << 20;
struct ImageBlock {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t type = 0;
    VkDeviceSize used = 0;
    std::map<VkDeviceSize, VkDeviceSize> free;  // offset -> length, none adjacent
};
struct ImagePool {
    std::mutex lock;
    std::vector<std::unique_ptr<ImageBlock>> blocks;
};
// (Never destroyed: a renderer thread may give an image back as the process exits.)
std::mutex& g_pools_lock = *new std::mutex;
std::map<VkDevice, std::unique_ptr<ImagePool>>& g_pools = *new std::map<VkDevice, std::unique_ptr<ImagePool>>;

bool pool_wanted() {
    static const bool on = [] {
        const char* v = std::getenv("QILIN_NO_IMAGE_POOL");
        return !(v && *v && std::strcmp(v, "0") != 0);
    }();
    return on;
}

ImagePool& pool_for(VkDevice device) {
    const std::lock_guard l(g_pools_lock);
    auto& p = g_pools[device];
    if (!p) p = std::make_unique<ImagePool>();
    return *p;
}

// `size` bytes at a multiple of `align` (a power of two, as Vulkan's are) from the block's free ranges.
bool take(ImageBlock& b, VkDeviceSize size, VkDeviceSize align, VkDeviceSize& at) {
    for (auto it = b.free.begin(); it != b.free.end(); ++it) {
        const VkDeviceSize from = it->first, end = it->first + it->second;
        const VkDeviceSize start = (from + align - 1) & ~(align - 1);
        if (start < from || start > end || end - start < size) continue;
        b.free.erase(it);
        if (start > from) b.free.emplace(from, start - from);
        if (start + size < end) b.free.emplace(start + size, end - start - size);
        b.used += size;
        at = start;
        return true;
    }
    return false;
}

void give_back(ImageBlock& b, VkDeviceSize at, VkDeviceSize size) {
    VkDeviceSize start = at, end = at + size;
    auto next = b.free.lower_bound(at);
    // A range given back twice (one image destroyed through two copies of it), or overlapping one
    // already free, would be handed to two images at once, each drawing over the other's pixels.
    // Kept out of the free list, and said once.
    if ((next != b.free.end() && next->first < end) || (next != b.free.begin() && std::prev(next)->first + std::prev(next)->second > start)) {
        static std::atomic<bool> said{false};
        if (!said.exchange(true))
            std::fprintf(stderr, "mkdd: Vulkan: image memory at %llu (%llu bytes) given back while already free: kept out of use\n",
                         static_cast<unsigned long long>(at), static_cast<unsigned long long>(size));
        return;
    }
    if (next != b.free.begin()) {
        const auto prev = std::prev(next);
        if (prev->first + prev->second == start) {
            start = prev->first;
            b.free.erase(prev);
        }
    }
    if (next != b.free.end() && next->first == end) {
        end = next->first + next->second;
        b.free.erase(next);
    }
    b.free.emplace(start, end - start);
    b.used -= size;
}
}  // namespace

// An instance done with. It stays until the next one is: NVIDIA's driver is unloaded with the last instance,
// also while a thread of its own is still busy with a device just ended, and the game crashed there.
static void let_go_of_instance(VkInstance instance) {
    static std::mutex lock;
    static VkInstance kept = VK_NULL_HANDLE;
    const std::lock_guard l(lock);
    if (const VkInstance before = std::exchange(kept, instance)) vkDestroyInstance(before, nullptr);
}

bool Gpu::offered([[maybe_unused]] bool software) {
    static int refused = [] {
        const char* n = std::getenv("QILIN_TEST_NO_CARD");
        return n ? std::atoi(n) : 0;
    }();
    if (refused > 0) return --refused, false;
#if defined(QILIN_IOS)
    return true;  // (linked in)
#else
    if (volkInitialize() != VK_SUCCESS) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
#if defined(__APPLE__)
    const char* const portability = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
    std::vector<VkExtensionProperties> known;
    (void)detail::enumerate(known, [](uint32_t* count, VkExtensionProperties* entries) {
        return vkEnumerateInstanceExtensionProperties(nullptr, count, entries);
    });
    if (std::any_of(known.begin(), known.end(), [&](const auto& e) { return std::strcmp(e.extensionName, portability) == 0; })) {
        ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        ici.enabledExtensionCount = 1;
        ici.ppEnabledExtensionNames = &portability;
    }
#endif
    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) return false;
    volkLoadInstance(instance);
    bool found = false;
    std::vector<VkPhysicalDevice> cards;
    if (detail::enumerate(cards, [&](uint32_t* count, VkPhysicalDevice* entries) {
            return vkEnumeratePhysicalDevices(instance, count, entries);
        }) == VK_SUCCESS)
        for (const VkPhysicalDevice card : cards) {
            VkPhysicalDeviceProperties about;
            vkGetPhysicalDeviceProperties(card, &about);
            if (found || about.apiVersion < VK_API_VERSION_1_3 || (about.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU && !software)) continue;
            // (A card may be listed before its driver takes work: a device is made on it to see.)
            const float priority = 1.0f;
            VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            queue_info.queueCount = 1;
            queue_info.pQueuePriorities = &priority;
            VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            device_info.queueCreateInfoCount = 1;
            device_info.pQueueCreateInfos = &queue_info;
            VkDevice made = VK_NULL_HANDLE;
            if (vkCreateDevice(card, &device_info, nullptr, &made) != VK_SUCCESS) continue;
            found = true;
            if (const auto end = reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(made, "vkDestroyDevice"))) end(made, nullptr);
        }
    let_go_of_instance(instance);
    return found;
#endif
}

void Gpu::destroy() {
    if (device) {
        std::unique_ptr<ImagePool> pool;
        {
            const std::lock_guard l(g_pools_lock);
            if (const auto it = g_pools.find(device); it != g_pools.end()) {
                pool = std::move(it->second);
                g_pools.erase(it);
            }
        }
        if (pool)
            for (const auto& b : pool->blocks) vkFreeMemory(device, b->memory, nullptr);
    }
    if (device) vkDestroyDevice(device, nullptr);
    if (instance) let_go_of_instance(instance);
    device = VK_NULL_HANDLE;
    instance = VK_NULL_HANDLE;
}

uint32_t Gpu::memory_type(uint32_t bits, VkMemoryPropertyFlags want) const {
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & want) == want) return i;
    die("Vulkan: no memory type with properties %#x", static_cast<unsigned>(want));
}

bool Gpu::pipeline_cache_fits(const void* data, size_t size) const {
    // VkPipelineCacheHeaderVersionOne: its length and version, then the device and driver that made it.
    struct {
        uint32_t length, version, vendor, device;
        uint8_t uuid[VK_UUID_SIZE];
    } h;
    static_assert(sizeof h == 32);
    if (!data || size < sizeof h) return false;
    std::memcpy(&h, data, sizeof h);
    return h.length >= sizeof h && h.length <= size && h.version == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           h.vendor == properties.vendorID && h.device == properties.deviceID &&
           std::memcmp(h.uuid, properties.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

Buffer Buffer::host_visible(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage) { return make(gpu, size, usage, false); }
Buffer Buffer::readback(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage) { return make(gpu, size, usage, true); }

Buffer Buffer::make(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage, bool read) {
    Buffer b;
    b.size = size;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = usage;
    check(vkCreateBuffer(gpu.device, &bci, nullptr, &b.buffer), "vkCreateBuffer");
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(gpu.device, b.buffer, &req);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    constexpr VkMemoryPropertyFlags kCoherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    mai.memoryTypeIndex = UINT32_MAX;
    // What the CPU reads back from cached memory where the device has it: from write-combined memory,
    // fine to write to, every read is an uncached one, a hundred times slower.
    for (uint32_t i = 0; read && i < gpu.memory.memoryTypeCount && mai.memoryTypeIndex == UINT32_MAX; ++i)
        if ((req.memoryTypeBits & (1u << i)) &&
            (gpu.memory.memoryTypes[i].propertyFlags & (kCoherent | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) == (kCoherent | VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
            mai.memoryTypeIndex = i;
    if (mai.memoryTypeIndex == UINT32_MAX) mai.memoryTypeIndex = gpu.memory_type(req.memoryTypeBits, kCoherent);
    check(vkAllocateMemory(gpu.device, &mai, nullptr, &b.memory), "vkAllocateMemory");
    check(vkBindBufferMemory(gpu.device, b.buffer, b.memory, 0), "vkBindBufferMemory");
    check(vkMapMemory(gpu.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped), "vkMapMemory");
    return b;
}

void Buffer::destroy(const Gpu& gpu) {
    if (buffer) vkDestroyBuffer(gpu.device, buffer, nullptr);
    if (memory) vkFreeMemory(gpu.device, memory, nullptr);
    *this = {};
}

bool is_depth(VkFormat f) {
    return f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_X8_D24_UNORM_PACK32 || f == VK_FORMAT_D16_UNORM ||
           f == VK_FORMAT_D16_UNORM_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

namespace {
bool out_of_memory(VkResult r) { return r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_TOO_MANY_OBJECTS; }
}  // namespace
std::atomic<int> Image::refuse_for_test{0};

Image Image::create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, uint32_t levels,
                    VkSampleCountFlagBits samples, bool shared) {
    VkResult r = VK_SUCCESS;
    const Image im = make(gpu, width, height, format, usage, levels, samples, shared, r);
    if (!im.image) check(r, "vkAllocateMemory (an image)");
    return im;
}
Image Image::try_create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, uint32_t levels,
                        VkSampleCountFlagBits samples, bool shared) {
    for (int left = refuse_for_test.load(); left > 0;)
        if (refuse_for_test.compare_exchange_weak(left, left - 1)) return {};
    VkResult r = VK_SUCCESS;
    return make(gpu, width, height, format, usage, levels, samples, shared, r);
}

Image Image::make(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, uint32_t levels,
                  VkSampleCountFlagBits samples, bool shared, VkResult& result) {
    Image im;
    im.format = format;
    im.width = width;
    im.height = height;
    im.levels = levels;
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {width, height, 1};
    ici.mipLevels = levels;
    ici.arrayLayers = 1;
    ici.samples = samples;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    result = vkCreateImage(gpu.device, &ici, nullptr, &im.image);
    if (out_of_memory(result)) return {};
    check(result, "vkCreateImage");
    VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 req2{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
    req2.pNext = &dedicated;
    VkImageMemoryRequirementsInfo2 rqi{VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2};
    rqi.image = im.image;
    vkGetImageMemoryRequirements2(gpu.device, &rqi, &req2);
    const VkMemoryRequirements& req = req2.memoryRequirements;
    const uint32_t type = gpu.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    // (One the driver wants alone, or would rather have alone, gets memory of its own.)
    const bool alone = dedicated.requiresDedicatedAllocation || dedicated.prefersDedicatedAllocation;
    // Only the images the caller says may share a block do (`shared`), the renderer's textures.
    // (One drawn into never shares: with NVIDIA's 581.80 on a GTX 1080 Ti, one bound into a block already in
    // use, just after buffers were allocated, lost all that was drawn into it for as long as it lived. An
    // uploaded one doesn't. An allocation costs about 0.75 ms more, once an image: they are kept and used again.)
    const bool drawn_into = (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) != 0;
    if (shared && !drawn_into && !alone && samples == VK_SAMPLE_COUNT_1_BIT && pool_wanted() && req.size <= kPooledMost && req.alignment != 0 && std::has_single_bit(req.alignment)) {
        ImagePool& pool = pool_for(gpu.device);
        const std::lock_guard l(pool.lock);
        ImageBlock* in = nullptr;
        VkDeviceSize at = 0;
        for (const auto& b : pool.blocks)
            if (b->type == type && take(*b, req.size, req.alignment, at)) {
                in = b.get();
                break;
            }
        if (!in) {
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.allocationSize = kBlockSize;
            mai.memoryTypeIndex = type;
            auto b = std::make_unique<ImageBlock>();
            b->type = type;
            // (A device short of memory for a whole block: the image gets its own below.)
            if (vkAllocateMemory(gpu.device, &mai, nullptr, &b->memory) == VK_SUCCESS) {
                b->free.emplace(0, kBlockSize);
                if (take(*b, req.size, req.alignment, at)) in = b.get();
                pool.blocks.push_back(std::move(b));
            }
        }
        if (in) {
            im.memory = in->memory;
            im.pool_block = in;
            im.pool_offset = at;
            im.pool_size = req.size;
            check(vkBindImageMemory(gpu.device, im.image, im.memory, at), "vkBindImageMemory");
        }
    }
    if (!im.pool_block) {
        VkMemoryDedicatedAllocateInfo dai{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dai.image = im.image;
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        if (alone) mai.pNext = &dai;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        result = vkAllocateMemory(gpu.device, &mai, nullptr, &im.memory);
        if (out_of_memory(result)) {
            vkDestroyImage(gpu.device, im.image, nullptr);
            return {};
        }
        check(result, "vkAllocateMemory");
        check(vkBindImageMemory(gpu.device, im.image, im.memory, 0), "vkBindImageMemory");
    }
    // An image only copied to and from (FSR 3's shrunk scene) has no view: Vulkan allows one only on
    // an image some view can be used for (VUID-VkImageViewCreateInfo-image-04441).
    constexpr VkImageUsageFlags kViewed = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT |
                                          VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    if (!(usage & kViewed)) return im;
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = im.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange = {is_depth(format) ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT), 0, levels, 0, 1};
    check(vkCreateImageView(gpu.device, &vci, nullptr, &im.view), "vkCreateImageView");
    return im;
}

void Image::destroy(const Gpu& gpu) {
    if (view) vkDestroyImageView(gpu.device, view, nullptr);
    if (image) vkDestroyImage(gpu.device, image, nullptr);
    if (pool_block) {
        // Its range given back; a block left empty is freed while another empty one is kept.
        ImagePool& pool = pool_for(gpu.device);
        const std::lock_guard l(pool.lock);
        auto* const block = static_cast<ImageBlock*>(pool_block);
        give_back(*block, pool_offset, pool_size);
        if (block->used == 0) {
            const bool another_empty = std::any_of(pool.blocks.begin(), pool.blocks.end(), [block](const auto& b) {
                return b.get() != block && b->used == 0 && b->type == block->type;
            });
            if (another_empty) {
                vkFreeMemory(gpu.device, block->memory, nullptr);
                std::erase_if(pool.blocks, [block](const auto& b) { return b.get() == block; });
            }
        }
    } else if (memory) {
        vkFreeMemory(gpu.device, memory, nullptr);
    }
    *this = {};
}

VkImageMemoryBarrier2 image_barrier(VkImage image, VkImageLayout from, VkImageLayout to, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
    return b;
}

void transition(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkImageAspectFlags aspect) {
    const VkImageMemoryBarrier2 b = image_barrier(image, from, to, aspect);
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

}  // namespace qilin::host
