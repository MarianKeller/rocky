/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <rocky/GeoImage.h>
#include <rocky/TileKey.h>
#include <chrono>

namespace ROCKY_NAMESPACE
{
    struct VectorTile;

    //! Shared byte-budgeted RAM retention for color imagery and vector artwork. Elevation has its own cache.
    class ROCKY_EXPORT CartographyCache
    {
    public:
        static constexpr std::size_t defaultBudget = 100u * 1024u * 1024u;

        struct Stats
        {
            std::size_t budget = 0, bytes = 0, tiles = 0;
            std::uint64_t demandHits = 0, prefetchHits = 0, prefetched = 0;
            // Lookup counters exclude racing publications, which can still promote an existing entry.
            std::uint64_t foregroundHits = 0, foregroundMisses = 0, speculativeHits = 0, speculativeMisses = 0;
            std::uint64_t evictions = 0, rejected = 0, peakBytes = 0;
            std::uint64_t preparations = 0, preparationNanoseconds = 0, maxPreparationNanoseconds = 0;
        };

        //! Creates an empty cache. Budget bytes are available for tiles as they arrive.
        explicit CartographyCache(std::size_t budget);

        //! Releases the retained tiles. Callers may still own references to active tiles.
        ~CartographyCache();

        //! Looks up a decoded image and promotes it on foreground access.
        GeoImage image(const TileLayerCacheKey&, bool speculative);

        //! Retains a successful image. Returns the existing image if a concurrent request already published it.
        GeoImage store(const TileLayerCacheKey&, const GeoImage&, bool speculative);

        //! Looks up artwork scoped to its exact captured style input.
        std::shared_ptr<const VectorTile> vector(const TileLayerCacheKey&, std::optional<double> zoom, bool speculative);

        //! Retains validated artwork and returns the canonical value after racing publications.
        std::shared_ptr<const VectorTile> store(const TileLayerCacheKey&, std::optional<double> zoom,
            std::shared_ptr<const VectorTile>, bool speculative);

        //! Retrieves decoded provider geometry by native tile and archive or URI, before styling.
        std::shared_ptr<const void> decoded(const TileLayerCacheKey&, unsigned archive, const std::string& uri,
            bool speculative);

        //! Retains immutable provider geometry under the same budget as imagery and styled tiles.
        std::shared_ptr<const void> storeDecoded(const TileLayerCacheKey&, unsigned archive, const std::string& uri,
            const std::shared_ptr<const void>&, std::size_t bytes, bool speculative);

        //! Record one image or artwork build, including source reads and failed preparations.
        void recordPreparation(std::chrono::steady_clock::time_point start);

        //! Returns a consistent snapshot of the budget and access counters.
        Stats stats() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> _impl;
    };
}
