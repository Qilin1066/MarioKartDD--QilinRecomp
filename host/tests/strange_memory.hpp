// For tests: every piece of graphics memory is full of one strange value as the driver gives it out, where it is mostly
// zeros (and now and then another program's pixels). What is read before it was written shows, every time.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

#include "qilin/host/vulkan.hpp"

namespace qilin::host::strange {

inline constexpr uint32_t kFill = 0xC5D3E1B7u;
struct State {
    std::recursive_mutex lock;  // the queue's: the renderer's other threads ask for memory too
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    PFN_vkAllocateMemory allocate = nullptr;
    PFN_vkQueueSubmit2 submit2 = nullptr;
    PFN_vkQueueWaitIdle queue_idle = nullptr;
    PFN_vkDeviceWaitIdle device_idle = nullptr;
    uint64_t filled = 0, left = 0;  // pieces; left: memory no buffer may lie in
};
inline State& state() {
    static State& s = *new State;  // (a thread of the renderer's may still be asking as the program ends)
    return s;
}
// False: no buffer may lie in this kind of memory.
inline bool fill(VkDevice device, VkDeviceMemory memory, VkDeviceSize size, uint32_t type) {
    State& s = state();
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size & ~VkDeviceSize{3}, bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    if (!bi.size || vkCreateBuffer(device, &bi, nullptr, &buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    bool done = (req.memoryTypeBits & (1u << type)) && req.size <= size && vkBindBufferMemory(device, buffer, memory, 0) == VK_SUCCESS;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = s.pool, ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, ai.commandBufferCount = 1;
    if (done && (done = vkAllocateCommandBuffers(device, &ai, &cmd) == VK_SUCCESS)) {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkCommandBufferSubmitInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        ci.commandBuffer = cmd;
        VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        si.commandBufferInfoCount = 1, si.pCommandBufferInfos = &ci;
        done = vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS;
        if (done) vkCmdFillBuffer(cmd, buffer, 0, VK_WHOLE_SIZE, kFill);
        done = done && vkEndCommandBuffer(cmd) == VK_SUCCESS && s.submit2(s.queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS && s.queue_idle(s.queue) == VK_SUCCESS;
        vkFreeCommandBuffers(device, s.pool, 1, &cmd);
    }
    vkDestroyBuffer(device, buffer, nullptr);
    return done;
}
// From here on, for this device (the one in use: volk's functions are replaced).
inline void begin(const Gpu& gpu) {
    State& s = state();
    s.queue = gpu.queue;
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.queueFamilyIndex = gpu.family;
    check(vkCreateCommandPool(gpu.device, &pi, nullptr, &s.pool), "vkCreateCommandPool (strange memory)");
    s.allocate = vkAllocateMemory, s.submit2 = vkQueueSubmit2, s.queue_idle = vkQueueWaitIdle, s.device_idle = vkDeviceWaitIdle;
    vkQueueSubmit2 = [](VkQueue q, uint32_t n, const VkSubmitInfo2* si, VkFence f) {
        const std::lock_guard l(state().lock);
        return state().submit2(q, n, si, f);
    };
    vkQueueWaitIdle = [](VkQueue q) {
        const std::lock_guard l(state().lock);
        return state().queue_idle(q);
    };
    vkDeviceWaitIdle = [](VkDevice d) {
        const std::lock_guard l(state().lock);
        return state().device_idle(d);
    };
    vkAllocateMemory = [](VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* callbacks, VkDeviceMemory* memory) {
        VkMemoryAllocateInfo plain = *info;
        // (Memory for one image alone may hold no buffer: taken as any other. Only the driver's wish is lost.)
        if (info->pNext && static_cast<const VkBaseInStructure*>(info->pNext)->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO)
            plain.pNext = static_cast<const VkBaseInStructure*>(info->pNext)->pNext;
        const VkResult r = state().allocate(device, &plain, callbacks, memory);
        if (r == VK_SUCCESS) {
            const std::lock_guard l(state().lock);
            ++(fill(device, *memory, plain.allocationSize, plain.memoryTypeIndex) ? state().filled : state().left);
        }
        return r;
    };
}
inline void end(const Gpu& gpu) {
    State& s = state();
    vkAllocateMemory = s.allocate, vkQueueSubmit2 = s.submit2, vkQueueWaitIdle = s.queue_idle, vkDeviceWaitIdle = s.device_idle;
    vkDestroyCommandPool(gpu.device, s.pool, nullptr);
    s.pool = VK_NULL_HANDLE;
}

}  // namespace qilin::host::strange
