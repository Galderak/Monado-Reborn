#pragma once

// Mapped VMA allocations may use non-coherent memory, including after a
// budget fallback. VMA handles atom alignment and skips coherent allocations.
#ifdef RT_STANDALONE_TEST
void rt_flush_upload(VmaAllocation mem, VkDeviceSize bytes);
#else
static inline void rt_flush_upload(VmaAllocation mem, VkDeviceSize bytes) {
    VK_CHECK(vmaFlushAllocation(g_vk.vma, mem, 0, bytes));
}
#endif
