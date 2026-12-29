// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <utility>
#include <vector>

#include <boost/container/small_vector.hpp>
#include <fmt/ranges.h>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/bit_util.h"
#include "common/common_types.h"
#include "common/literals.h"
#include "common/logging.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

#ifdef __PROSPERO__
extern "C" [[gnu::weak]] bool eden_graphics_memory_short() noexcept;
#endif

namespace Vulkan {
namespace {

using namespace Common::Literals;

constexpr VkDeviceSize MAX_ALIGNMENT = 256;

#if defined(__FreeBSD__)
constexpr VkDeviceSize MAX_STREAM_BUFFER_SIZE = 128_MiB;
#else
constexpr VkDeviceSize MAX_STREAM_BUFFER_SIZE = 128_MiB;
#endif

constexpr VkDeviceSize STREAM_BUFFER_TAIL = 64_KiB;

size_t GetStreamBufferSize(const Device& device) {
    if (!device.HasDebuggingToolAttached()) {
        if (device.IsIntegrated()) {
            VkDeviceSize heap_size = 0;
            ForEachDeviceLocalHostVisibleHeap(
                device, [&heap_size](size_t, VkMemoryHeap& heap) {
                    heap_size = (std::max)(heap_size, heap.size);
                });
            if (heap_size != 0 && heap_size <= MAX_STREAM_BUFFER_SIZE) {
                return Common::AlignUp(heap_size * 3 / 4, MAX_ALIGNMENT);
            }
        }
        return MAX_STREAM_BUFFER_SIZE;
    }

    VkDeviceSize size{0};
    bool has_device_local_host_visible_heap{};
    ForEachDeviceLocalHostVisibleHeap(device, [&size, &has_device_local_host_visible_heap](
                                                  size_t index, VkMemoryHeap& heap) {
        has_device_local_host_visible_heap = true;
        size = (std::max)(size, heap.size);
    });
    if (has_device_local_host_visible_heap) {
        if (size <= MAX_STREAM_BUFFER_SIZE) {
            size = size * 40 / 100;
        }
    } else {
        size = MAX_STREAM_BUFFER_SIZE;
    }
    return (std::min)(Common::AlignUp(size, MAX_ALIGNMENT), MAX_STREAM_BUFFER_SIZE);
}
}

StagingBufferPool::StagingBufferPool(const Device& device_, MemoryAllocator& memory_allocator_,
                                     Scheduler& scheduler_)
    : device{device_}, memory_allocator{memory_allocator_}, scheduler{scheduler_},
      stream_buffer_size{GetStreamBufferSize(device)}, region_size{stream_buffer_size /
                                                                   StagingBufferPool::NUM_SYNCS} {}

StagingBufferPool::~StagingBufferPool() = default;

void StagingBufferPool::EnsureStreamBuffer() {
    if (stream_buffer) {
        return;
    }
    VkBufferCreateInfo stream_ci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = stream_buffer_size + STREAM_BUFFER_TAIL,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };
    if (device.IsExtTransformFeedbackSupported()) {
        stream_ci.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
    }
    if (device.IsBufferDeviceAddressSupported()) {
        stream_ci.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    stream_buffer = memory_allocator.CreateBuffer(stream_ci, MemoryUsage::Stream);
    if (device.HasDebuggingToolAttached()) {
        stream_buffer.SetObjectNameEXT("Stream Buffer");
    }
    if (device.IsBufferDeviceAddressSupported()) {
        stream_buffer_address = device.GetLogical().GetBufferDeviceAddress(*stream_buffer);
    }
    stream_pointer = stream_buffer.Mapped();
    ASSERT_MSG(!stream_pointer.empty(), "Stream buffer must be host visible!");
}

StagingBufferRef StagingBufferPool::Request(size_t size, MemoryUsage usage, bool deferred) {
    if (!deferred && usage == MemoryUsage::Upload && size <= region_size) {
        return GetStreamBuffer(size);
    }
    return GetStagingBuffer(size, usage, deferred);
}

void StagingBufferPool::FreeDeferred(StagingBufferRef& ref) {
    auto& level = GetCache(ref.usage)[ref.log2_level];
    auto& entries = level.entries;
    auto it = std::lower_bound(entries.begin(), entries.end(), ref.index,
                               [](const StagingBuffer& entry, u64 index) {
                                   return entry.index < index;
                               });
    ASSERT(it != entries.end() && it->index == ref.index);
    ASSERT(it->deferred);
    it->tick = scheduler.CurrentTick();
    it->deferred = false;
    level.free_ticks[std::distance(entries.begin(), it)] = it->tick;
}

void StagingBufferPool::TickFrame() {
    current_delete_level = (current_delete_level + 1) % NUM_LEVELS;

    ReleaseCache(MemoryUsage::DeviceLocal);
    ReleaseCache(MemoryUsage::Upload);
    ReleaseCache(MemoryUsage::Download);
#ifdef __PROSPERO__
    if (&eden_graphics_memory_short != nullptr && eden_graphics_memory_short()) {
        ReleaseCompleted();
        ReportShortage(0);
    }
#endif
}

void StagingBufferPool::ReleaseCompleted() {
    for (StagingBuffersCache* const cache : {&device_local_cache, &upload_cache, &download_cache}) {
        for (StagingBuffers& level : *cache) {
            size_t out = 0;
            for (size_t i = 0; i < level.entries.size(); ++i) {
                if (!level.entries[i].deferred && scheduler.IsFree(level.entries[i].tick)) {
                    continue;
                }
                if (out != i) {
                    level.entries[out] = std::move(level.entries[i]);
                    level.free_ticks[out] = level.free_ticks[i];
                }
                ++out;
            }
            level.entries.erase(level.entries.begin() + out, level.entries.end());
            level.free_ticks.resize(out);
            level.delete_index = 0;
            level.iterate_index = 0;
        }
    }
}

void StagingBufferPool::BoundOutstanding([[maybe_unused]] size_t upcoming) {
#ifdef __PROSPERO__
    constexpr u64 max_outstanding = u64{256} << 20;
    constexpr u64 min_upload = u64{256} << 10;
    if (upcoming < min_upload) {
        return;
    }
    u64 outstanding = 0;
    u64 newest = 0;
    boost::container::small_vector<std::pair<u64, u64>, 32> busy;
    for (const StagingBuffersCache* const cache : {&device_local_cache, &upload_cache}) {
        for (const StagingBuffers& level : *cache) {
            for (const StagingBuffer& entry : level.entries) {
                if (entry.deferred || scheduler.IsFree(entry.tick)) {
                    continue;
                }
                outstanding += entry.capacity;
                newest = (std::max)(newest, entry.tick);
                busy.emplace_back(entry.tick, entry.capacity);
            }
        }
    }
    if (busy.empty() || outstanding + 2 * u64{upcoming} <= max_outstanding) {
        return;
    }
    const u64 before = outstanding;
    if (newest >= scheduler.CurrentTick()) {
        scheduler.Flush();
    }
    std::ranges::sort(busy);
    u64 waited{};
    for (const auto& [tick, bytes] : busy) {
        if (outstanding + 2 * u64{upcoming} <= max_outstanding / 2) {
            break;
        }
        outstanding -= bytes;
        waited = tick;
    }
    scheduler.Wait(waited);
    if (&eden_graphics_memory_short != nullptr && eden_graphics_memory_short()) {
        ReleaseCompleted();
    }
    ReportShortage(before);
#endif
}

void StagingBufferPool::ReportShortage([[maybe_unused]] u64 outstanding) const {
#ifdef __PROSPERO__
    static std::chrono::steady_clock::time_point last{};
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds{2}) {
        return;
    }
    last = now;
    std::array<u64, 3> held{};
    size_t kind = 0;
    for (const StagingBuffersCache* const cache :
         {&device_local_cache, &upload_cache, &download_cache}) {
        for (const StagingBuffers& level : *cache) {
            for (const StagingBuffer& entry : level.entries) {
                held[kind] += entry.capacity;
            }
        }
        ++kind;
    }
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
    vmaGetHeapBudgets(device.GetAllocator(), budgets.data());
    u64 blocks = 0;
    u64 used = 0;
    for (const VmaBudget& budget : budgets) {
        blocks += budget.statistics.blockBytes;
        used += budget.statistics.allocationBytes;
    }
    LOG_INFO(Render_Vulkan,
             "Graphics memory: {} MiB in blocks, {} MiB of it used; transfer buffers {} MiB GPU, {} "
             "MiB upload, {} MiB download; {} MiB were waiting for the GPU",
             blocks >> 20, used >> 20, held[0] >> 20, held[1] >> 20, held[2] >> 20,
             outstanding >> 20);
#endif
}

void StagingBufferPool::RefreshActiveRegions() {
    const u64 gpu_tick = scheduler.GetMasterSemaphore().KnownGpuTick();
    if (gpu_tick == cached_gpu_tick) {
        return;
    }
    cached_gpu_tick = gpu_tick;
    active_regions = 0;
    for (size_t i = 0; i < NUM_SYNCS; ++i) {
        if (sync_ticks[i] > gpu_tick) {
            active_regions |= 1u << i;
        }
    }
}

void StagingBufferPool::MarkRegions(size_t region_begin, size_t region_end, u64 tick) {
    const u64 gpu_tick = scheduler.GetMasterSemaphore().KnownGpuTick();
    if (gpu_tick != cached_gpu_tick) {
        cached_gpu_tick = gpu_tick;
        active_regions = 0;
        for (size_t i = 0; i < NUM_SYNCS; ++i) {
            if (sync_ticks[i] > gpu_tick) {
                active_regions |= 1u << i;
            }
        }
    }
    for (size_t i = region_begin; i < region_end; ++i) {
        sync_ticks[i] = tick;
        if (tick > cached_gpu_tick) {
            active_regions |= 1u << i;
        } else {
            active_regions &= ~(1u << i);
        }
    }
}

StagingBufferRef StagingBufferPool::GetStreamBuffer(size_t size) {
    EnsureStreamBuffer();
    RefreshActiveRegions();
    if (AreRegionsActive(Region(free_iterator) + 1,
                         (std::min)(Region(iterator + size) + 1, NUM_SYNCS))) {
        return GetStagingBuffer(size, MemoryUsage::Upload);
    }
    const u64 current_tick = scheduler.CurrentTick();
    MarkRegions(Region(used_iterator), Region(iterator), current_tick);
    used_iterator = iterator;
    free_iterator = (std::max)(free_iterator, iterator + size);

    if (iterator + size >= stream_buffer_size) {
        MarkRegions(Region(used_iterator), NUM_SYNCS, current_tick);
        used_iterator = 0;
        iterator = 0;
        free_iterator = size;

        if (AreRegionsActive(0, Region(size) + 1)) {
            return GetStagingBuffer(size, MemoryUsage::Upload);
        }
    }
    const size_t offset = iterator;
    iterator = Common::AlignUp(iterator + size, MAX_ALIGNMENT);
    return StagingBufferRef{
        .buffer = *stream_buffer,
        .device_address = stream_buffer_address,
        .offset = static_cast<VkDeviceSize>(offset),
        .mapped_span = stream_pointer.subspan(offset, size),
        .usage{},
        .log2_level{},
        .index{},
    };
}

bool StagingBufferPool::AreRegionsActive(size_t region_begin, size_t region_end) {
    RefreshActiveRegions();
    const u32 before = region_begin == 0 ? 0u : ((1u << region_begin) - 1u);
    const u32 through = region_end >= 32 ? ~0u : ((1u << region_end) - 1u);
    return (active_regions & (through & ~before)) != 0;
};

StagingBufferRef StagingBufferPool::GetStagingBuffer(size_t size, MemoryUsage usage,
                                                     bool deferred) {
    if (const std::optional<StagingBufferRef> ref = TryGetReservedBuffer(size, usage, deferred)) {
        return *ref;
    }
    return CreateStagingBuffer(size, usage, deferred);
}

std::optional<StagingBufferRef> StagingBufferPool::TryGetReservedBuffer(size_t size,
                                                                        MemoryUsage usage,
                                                                        bool deferred) {
    StagingBuffers& cache_level = GetCache(usage)[Common::Log2Ceil(size)];

    const u64 gpu_tick = scheduler.GetMasterSemaphore().KnownGpuTick();
    const auto is_free = [gpu_tick](u64 tick) { return tick <= gpu_tick; };
    auto& ticks = cache_level.free_ticks;
#ifdef __PROSPERO__
    for (size_t i = 0; i < ticks.size(); ++i) {
        StagingBuffer& candidate = cache_level.entries[i];
        if (candidate.capacity < size || !is_free(ticks[i])) {
            continue;
        }
        cache_level.iterate_index = i + 1;
        candidate.tick = deferred ? (std::numeric_limits<u64>::max)() : scheduler.CurrentTick();
        candidate.deferred = deferred;
        ticks[i] = candidate.tick;
        return candidate.Ref();
    }
    return std::nullopt;
#else
    const auto hint_it = ticks.begin() + cache_level.iterate_index;
    auto tick_it = std::find_if(hint_it, ticks.end(), is_free);
    if (tick_it == ticks.end()) {
        tick_it = std::find_if(ticks.begin(), hint_it, is_free);
        if (tick_it == hint_it) {
            return std::nullopt;
        }
    }
    const size_t position = static_cast<size_t>(std::distance(ticks.begin(), tick_it));
    StagingBuffer& entry = cache_level.entries[position];
    cache_level.iterate_index = position + 1;
    entry.tick = deferred ? (std::numeric_limits<u64>::max)() : scheduler.CurrentTick();
    ASSERT(!entry.deferred);
    entry.deferred = deferred;
    *tick_it = entry.tick;
    return entry.Ref();
#endif
}

StagingBufferRef StagingBufferPool::CreateStagingBuffer(size_t size, MemoryUsage usage, bool deferred) {
    auto const log2_size = Common::Log2Ceil<u32>(u32(size));
    VkDeviceSize capacity = 1ULL << log2_size;
#ifdef __PROSPERO__
    constexpr VkDeviceSize step = VkDeviceSize{4} << 20;
    if (size > 2 * step) {
        capacity = Common::AlignUp(VkDeviceSize{size}, step);
    }
#endif
    VkBufferCreateInfo buffer_ci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = capacity,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                 VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };
    if (device.IsExtTransformFeedbackSupported()) {
        buffer_ci.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
    }
    if (device.IsBufferDeviceAddressSupported()) {
        buffer_ci.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    vk::Buffer buffer = memory_allocator.CreateBuffer(buffer_ci, usage);
    if (device.HasDebuggingToolAttached()) {
        ++buffer_index;
        buffer.SetObjectNameEXT(fmt::format("Staging Buffer {}", buffer_index).c_str());
    }
    const std::span<u8> mapped_span = buffer.Mapped();
    const VkDeviceAddress buffer_address =
        device.IsBufferDeviceAddressSupported()
            ? device.GetLogical().GetBufferDeviceAddress(*buffer)
            : VkDeviceAddress{};
    StagingBuffers& level = GetCache(usage)[log2_size];
    StagingBuffer& entry = level.entries.emplace_back(StagingBuffer{
        .buffer = std::move(buffer),
        .device_address = buffer_address,
        .mapped_span = mapped_span,
        .usage = usage,
        .log2_level = log2_size,
        .index = unique_ids++,
        .tick = deferred ? (std::numeric_limits<u64>::max)() : scheduler.CurrentTick(),
        .deferred = deferred,
        .capacity = capacity,
    });
    level.free_ticks.push_back(entry.tick);
    return entry.Ref();
}

StagingBufferPool::StagingBuffersCache& StagingBufferPool::GetCache(MemoryUsage usage) {
    switch (usage) {
    case MemoryUsage::DeviceLocal:
        return device_local_cache;
    case MemoryUsage::Upload:
        return upload_cache;
    case MemoryUsage::Download:
        return download_cache;
    default:
        ASSERT_MSG(false, "Invalid memory usage={}", usage);
        return upload_cache;
    }
}

void StagingBufferPool::ReleaseCache(MemoryUsage usage) {
    ReleaseLevel(GetCache(usage), current_delete_level);
}

void StagingBufferPool::ReleaseLevel(StagingBuffersCache& cache, size_t log2) {
    constexpr size_t deletions_per_tick = 16;
    auto& staging = cache[log2];
    auto& entries = staging.entries;
    const size_t old_size = entries.size();

    const auto is_deletable = [this](const StagingBuffer& entry) {
        return scheduler.IsFree(entry.tick);
    };
    const size_t begin_offset = (std::min)(staging.delete_index, old_size);
    const size_t end_offset = (std::min)(begin_offset + deletions_per_tick, old_size);
    size_t out = begin_offset;
    for (size_t i = begin_offset; i < end_offset; ++i) {
        if (is_deletable(entries[i])) {
            continue;
        }
        if (out != i) {
            entries[out] = std::move(entries[i]);
            staging.free_ticks[out] = staging.free_ticks[i];
        }
        ++out;
    }
    entries.erase(entries.begin() + out, entries.begin() + end_offset);
    staging.free_ticks.erase(staging.free_ticks.begin() + out,
                             staging.free_ticks.begin() + end_offset);

    const size_t new_size = entries.size();
    staging.delete_index += deletions_per_tick;
    if (staging.delete_index >= new_size) {
        staging.delete_index = 0;
    }
    if (staging.iterate_index > new_size) {
        staging.iterate_index = 0;
    }
}

}
