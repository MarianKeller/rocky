/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <rocky/Common.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace ROCKY_NAMESPACE
{
    //! Optional process-wide storage for the pinned Radxa visual raster profile.
    class ROCKY_EXPORT RasterPools
    {
    public:
        struct Usage
        {
            const char* name = "";
            std::size_t payloadBytes = 0, stride = 0, slots = 0, live = 0, peak = 0;
            std::uint64_t acquired = 0, exhausted = 0, invalidReleases = 0;
        };

        struct Report
        {
            std::array<Usage, 6> pools{};
            std::size_t reservedBytes = 0;
            std::uint64_t unsupported = 0, decodeFailures = 0;
        };

        //! Install once at single-threaded startup before opening datasets. False on unsupported builds or failure.
        static bool enable() noexcept;

        //! True for the remainder of this process after successful installation.
        static bool active() noexcept;

        //! Sample counters under each class lock. Unused profiles return a zero report.
        static Report report() noexcept;

        //! Current worker's failed GDAL requests, including attempts hidden by GDAL resampling.
        static std::uint64_t blockFailures() noexcept;

        static constexpr std::size_t scratchBytes = 2u * 1024u * 1024u;

        //! Lease one decoder workspace or return empty without growing the pool.
        static std::shared_ptr<unsigned char> acquireScratch() noexcept;

        //! Lease an encoded PNG buffer large enough for bytes or return empty.
        static std::shared_ptr<unsigned char> acquireInput(std::size_t bytes) noexcept;

        //! Lease an exact RGBA8 tile slot until the final owner releases it, or return empty.
        static std::shared_ptr<unsigned char> acquireImage(std::size_t bytes) noexcept;

        //! Count a PNG rejected during decoding, including scratch arena overflow.
        static void recordDecodeFailure() noexcept;
    };
}
