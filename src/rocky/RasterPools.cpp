/**
 * rocky c++
 * MIT License
 */
#include "RasterPools.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <new>
#ifdef ROCKY_HAS_POOLED_PNG
#include <gdal.h>
#ifndef GDAL_ROCKY_BLOCK_POOL
#error The Radxa raster profile requires the pinned GDAL block provider overlay
#endif
#endif

using namespace ROCKY_NAMESPACE;

namespace
{
    constexpr std::size_t KiB = 1024;
    constexpr std::size_t alignment = 64;
    constexpr std::size_t ownerBytes = 256;
    thread_local std::uint64_t failedBlocks = 0;

    //! A fixed LIFO free list. Payload pages remain untouched until a decoder or GDAL writes them.
    template<std::size_t Bytes, std::size_t Count, bool Shared = false>
    class Pool
    {
        static constexpr auto stride = Bytes + (Shared ? ownerBytes : 0);
        static_assert(stride % alignment == 0);
        struct alignas(alignment) Slot { unsigned char data[stride]; };

        std::unique_ptr<Slot[]> _slots{ new Slot[Count] };
        std::array<std::size_t, Count> _free{};
        std::array<bool, Count> _used{};
        std::mutex _mutex;
        RasterPools::Usage _usage;

    public:
        static constexpr auto payloadBytes = Bytes;
        static constexpr auto slotBytes = stride;

        //! Prepare the complete index stack before publication.
        explicit Pool(const char* name) : _usage{ name, Bytes, stride, Count }
        {
            for (std::size_t i = 0; i < Count; ++i)
                _free[i] = i;
        }

        //! Reserve one aligned slot. Never evict a consumer or wait for a free slot.
        unsigned char* take() noexcept
        {
            std::lock_guard<std::mutex> guard(_mutex);
            if (_usage.live == Count)
            {
                ++_usage.exhausted;
                return nullptr;
            }
            const auto index = _free[_usage.live++];
            _used[index] = true;
            ++_usage.acquired;
            _usage.peak = std::max(_usage.live, _usage.peak);
            return _slots[index].data;
        }

        //! Return false only for foreign pointers. Never forward a misaligned or duplicate return to free().
        bool release(void* ptr) noexcept
        {
            const auto offset = reinterpret_cast<std::uintptr_t>(ptr) - reinterpret_cast<std::uintptr_t>(_slots.get());
            if (offset >= Count * stride)
                return false;
            const auto index = offset / stride;
            std::lock_guard<std::mutex> guard(_mutex);
            if (offset % stride != 0 || !_used[index])
            {
                ++_usage.invalidReleases;
                return true;
            }
            _used[index] = false;
            _free[--_usage.live] = index;
            return true;
        }

        //! Copy the counters without holding a lock across reporting or another pool.
        RasterPools::Usage usage() noexcept
        {
            std::lock_guard<std::mutex> guard(_mutex);
            return _usage;
        }
    };

    //! Allocate the shared_ptr control block in the same slot. Weak references also pin the slot.
    template<class T, class Storage>
    struct OwnerAllocator
    {
        using value_type = T;
        Storage* pool;

        //! Bind this allocator to a process-lifetime pool.
        explicit OwnerAllocator(Storage& storage) noexcept : pool(&storage) {}

        //! Preserve the pool when allocate_shared rebinds to its private control type.
        template<class U>
        OwnerAllocator(const OwnerAllocator<U, Storage>& other) noexcept :
            pool(other.pool) {}

        //! A single combined allocation is required by this profile. Reject larger implementations.
        T* allocate(std::size_t count)
        {
            static_assert(sizeof(T) <= Storage::slotBytes && alignof(T) <= alignment);
            if (count == 1)
            {
                if (auto* slot = pool->take())
                    return reinterpret_cast<T*>(slot);
            }
            throw std::bad_alloc();
        }

        //! Recycle storage only after the control block has been destroyed.
        void deallocate(T* ptr, std::size_t) noexcept { pool->release(ptr); }

        //! Allocators are interchangeable only within one pool.
        template<class U>
        bool operator==(const OwnerAllocator<U, Storage>& other) const noexcept { return pool == other.pool; }

        //! Check whether deallocation would target a different pool.
        template<class U>
        bool operator!=(const OwnerAllocator<U, Storage>& other) const noexcept { return !(*this == other); }
    };

    //! Allocate the fixed control area followed by a byte payload in the same backing array.
    template<class Storage>
    std::shared_ptr<unsigned char> lease(Storage& pool) noexcept
    {
        try
        {
            struct alignas(alignment) Payload
            {
                unsigned char data[Storage::payloadBytes];

                //! A successful decoder writes all pixels. Do not clear the entire slot on reuse.
                Payload() noexcept {}
            };
            auto owner = std::allocate_shared<Payload>(OwnerAllocator<Payload, Storage>(pool));
            return std::shared_ptr<unsigned char>(owner, owner->data);
        }
        catch (const std::bad_alloc&)
        {
            return {};
        }
    }

    struct State
    {
        Pool<64 * KiB, 768> band{ "gdal_byte" };
        Pool<256 * KiB, 192> elevation{ "gdal_float" };
        // Each format must fit the whole 256 MiB cache plus new decodes before admission can evict.
        Pool<256 * KiB, 1088, true> small{ "rgba_256" };
        Pool<1024 * KiB, 288, true> large{ "rgba_512" };
        Pool<2048 * KiB, 12, true> input{ "png_input" };
        Pool<RasterPools::scratchBytes, 12, true> scratch{ "png_scratch" };
        std::atomic<std::uint64_t> unsupported{ 0 }, decodeFailures{ 0 };
    };

    // GDAL can release blocks during static teardown. Never destroy the registered provider or its backing.
    std::atomic<State*> installed{ nullptr };

#ifdef ROCKY_HAS_POOLED_PNG
    //! The package uses 256-square byte bands and float heights, including every overview.
    void* takeBlock(std::size_t bytes) noexcept
    {
        auto& state = *installed.load();
        void* data = nullptr;
        if (bytes == 64 * KiB)
            data = state.band.take();
        else if (bytes == 256 * KiB)
            data = state.elevation.take();
        else
            ++state.unsupported;
        if (!data)
            ++failedBlocks;
        return data;
    }

    //! GDAL may recycle a block across bands and return it on a different worker.
    int returnBlock(void* ptr) noexcept
    {
        auto& state = *installed.load();
        return state.band.release(ptr) || state.elevation.release(ptr);
    }
#endif
}

bool RasterPools::enable() noexcept
{
#ifdef ROCKY_HAS_POOLED_PNG
    if (active())
        return true;
    static constexpr GDALRockyBlockPool provider{ takeBlock, returnBlock };
    try
    {
        std::unique_ptr<State> candidate(new State);
        installed.store(candidate.get());
        if (GDALRockyInstallBlockPool(&provider))
        {
            candidate.release();
            return true;
        }
        installed.store(nullptr);
    }
    catch (const std::bad_alloc&)
    {
        return false;
    }
#endif
    return false;
}

bool RasterPools::active() noexcept
{
    return installed.load() != nullptr;
}

RasterPools::Report RasterPools::report() noexcept
{
    Report result;
    if (auto* state = installed.load())
    {
        result.pools = { state->band.usage(), state->elevation.usage(), state->small.usage(),
            state->large.usage(), state->input.usage(), state->scratch.usage() };
        result.reservedBytes = sizeof(State);
        for (const auto& usage : result.pools)
            result.reservedBytes += usage.stride * usage.slots;
        result.unsupported = state->unsupported.load();
        result.decodeFailures = state->decodeFailures.load();
    }
    return result;
}

std::uint64_t RasterPools::blockFailures() noexcept
{
    return failedBlocks;
}

std::shared_ptr<unsigned char> RasterPools::acquireScratch() noexcept
{
    if (auto* state = installed.load())
        return lease(state->scratch);
    return {};
}

std::shared_ptr<unsigned char> RasterPools::acquireInput(std::size_t bytes) noexcept
{
    if (auto* state = installed.load())
    {
        if (bytes > 0 && bytes <= 2048 * KiB)
            return lease(state->input);
        ++state->unsupported;
    }
    return {};
}

std::shared_ptr<unsigned char> RasterPools::acquireImage(std::size_t bytes) noexcept
{
    if (auto* state = installed.load())
    {
        if (bytes == 256 * KiB)
            return lease(state->small);
        if (bytes == 1024 * KiB)
            return lease(state->large);
        ++state->unsupported;
    }
    return {};
}

void RasterPools::recordDecodeFailure() noexcept
{
    if (auto* state = installed.load())
        ++state->decodeFailures;
}
