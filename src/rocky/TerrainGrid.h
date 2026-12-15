/**
 * rocky c++
 * Copyright 2026 Pelican Mapping
 * MIT License
 */
#pragma once

#include <rocky/Result.h>

#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>

namespace ROCKY_NAMESPACE
{
    class TerrainGridCache;
    class ElevationLayer;

    /**
     * An immutable grid of WGS84 ellipsoidal elevations.
     * Calls may run concurrently. Keep a mapped file intact while the grid is open.
     */
    class ROCKY_EXPORT TerrainGrid
    {
    public:
        using Ptr = std::shared_ptr<const TerrainGrid>;

        struct Bounds
        {
            double west, south, east, north; // Degrees; bounds do not cross the antimeridian.
        };

        //! Union of source codes across contributing native posts. A legacy grid has no quality evidence.
        struct Quality
        {
            std::uint32_t bits = 0;
            //! Bit n identifies a Copernicus editing code n, including zero for void.
            unsigned editingCodes() const noexcept { return bits & 0x3fffu; }
            //! Bit n identifies a Copernicus filling code n, preserving mixed-source footprints.
            unsigned fillingCodes() const noexcept { return (bits >> 14) & 0xffffu; }
            //! True when at least one post has undergone editing.
            bool edited() const noexcept { return (editingCodes() & ~3u) != 0; }
            //! True for external infill identified by either source mask.
            bool filled() const noexcept { return (editingCodes() & 4u) || (fillingCodes() & ~7u); }
            //! Identifies interpolation by the source producer, independent of query interpolation.
            bool interpolated() const noexcept { return (editingCodes() & 8u) != 0; }
            //! True only when the source provides a height error for every contributing post.
            bool hasHeightError() const noexcept { return (bits >> 30) == 2u; }
        };

        struct Extrema
        {
            float minimum = std::numeric_limits<float>::quiet_NaN();
            float maximum = std::numeric_limits<float>::quiet_NaN();
            std::uint64_t valid = 0;
            std::uint64_t total = 0;
            bool contained = false;
            Quality quality;

            //! True when the area was in bounds and all inspected source samples exist.
            bool complete() const noexcept { return contained && total != 0 && valid == total; }
        };

        //! Maps an analysis pack and validates its header, exact size and block index.
        static Result<Ptr> open(const std::filesystem::path&);

        //! Bound simultaneous source mappings, including all summaries. Zero keeps whole-file mapping.
        //! Segmented mappings require a POSIX host with compatible page alignment and an immutable package.
        static Result<Ptr> open(const std::filesystem::path&, std::uint64_t mappingLimitBytes);

        struct MappingStats
        {
            std::uint64_t fileBytes = 0, indexBytes = 0, capacityBytes = 0, mappedBytes = 0;
            std::uint64_t hits = 0, misses = 0, evictions = 0, failures = 0;
        };

        //! Snapshot source mapping spans and reuse off the render path. Mapped bytes are not a physical RSS sample.
        MappingStats mappingStats() const;

        //! Releases the mapping or owned storage when the last shared owner releases this grid.
        ~TerrainGrid();

        //! Bounds of the sample centers, in conventional longitude/latitude order.
        Bounds bounds() const noexcept;

        //! Spacing of adjacent sample centers in degrees, east and south respectively.
        double longitudeStep() const noexcept { return _dx; }
        double latitudeStep() const noexcept { return _dy; }

        //! Bilinear height, or NaN outside the grid or if any contributing sample is missing.
        float sample(double lon, double lat) const noexcept;

        //! Write 2 to 1024 evenly spaced samples including both endpoints into a caller-owned row.
        //! Worker only. Missing posts yield NaN. Invalid bounds, destination or count fail without writing.
        bool sampleRow(double west, double east, double lat, float* row, unsigned count) const noexcept;

        //! Like sample(), returning provenance of all positive-weight posts even when rejected.
        float sample(double lon, double lat, Quality& quality) const noexcept;

        //! Exact extrema and coverage counts of the sample centers inside the closed rectangle.
        //! Inspect contained and valid/total before interpreting the extrema as complete coverage.
        Extrema extrema(Bounds) const noexcept;

        //! Conservative bounds for bilinear terrain over an area, including every contributing sample.
        //! A caller can use complete() to distinguish unknown coverage from a valid height interval.
        Extrema footprintExtrema(Bounds) const noexcept;

        //! Terrain preview only. Returns the maximum over the bilinear apron or NaN for missing/partial coverage.
        //! Does not qualify source quality. Analysis requiring provenance must use footprintExtrema instead.
        float previewMaximum(Bounds) const noexcept;

        //! Reads the pages of intersecting blocks on the caller's thread and returns bytes warmed.
        //! Schedule away from frame updates. The operating system manages retention.
        std::uint64_t warm(Bounds) const noexcept;

        //! Copies the requested area and bilinear apron into an independently owned, block-aligned RAM window.
        //! Call on a worker. Fails if the bounds exceed coverage or the copy exceeds the caller's byte budget.
        Result<Ptr> loadWindow(Bounds, std::uint64_t maxBytes) const;

    private:
        friend class TerrainGridCache;
        struct Mapping;
        struct Window { std::uint32_t x0, y0, x1, y1; };
        struct BlockIndex { float minimum, maximum; std::uint32_t valid, reserved; };
        struct BlockView
        {
            const unsigned char *index = nullptr, *cells = nullptr, *data = nullptr, *quality = nullptr;
            std::unique_lock<std::mutex> pin{}; // Empty for contiguous and immutable resident storage.
        };

        //! One synchronous sampling operation can reuse a single block without nesting stripe locks.
        struct SampleCursor
        {
            BlockView view;
            std::uint64_t block = 0;
        };

        //! Bilinear interpolation at local post coordinates. Release the cursor before any cross-block lookup.
        float samplePost(double x, double y, SampleCursor& cursor) const noexcept;

        //! Constructs a grid to be filled and validated by open().
        TerrainGrid();

        //! Clips a rectangle to sample centers, optionally adding the bilinear interpolation apron.
        bool window(Bounds, Window&, bool& contained, bool apron) const noexcept;

        //! Copies an inclusive block rectangle into a detached, adequately sized destination.
        bool copyBlocks(Window blocks, TerrainGrid& destination) const noexcept;

        //! Sets the destination geometry while preserving its original angular coordinate origin.
        void describeWindow(Window blocks, TerrainGrid& destination) const noexcept;

        //! Resolves one block in the mapped, detached or shared resident storage.
        BlockView blockView(std::uint64_t block) const noexcept;

        //! Returns the serialized byte charge of one block, including all summaries and optional quality.
        std::size_t blockStorageBytes() const noexcept;

        //! Reads an in-range sample from its block without copying or allocating a row.
        float at(std::uint32_t x, std::uint32_t y) const noexcept;

        //! Summarizes an exact sample rectangle after clipping to the local grid.
        Extrema summarize(Window, bool contained) const noexcept;

        //! Reads block index data from its serialized offset.
        BlockIndex blockIndex(std::uint64_t block) const noexcept;

        //! Accumulates a partial block using cell summaries and exact samples along clipped edges.
        void accumulateCells(std::uint64_t block, Window full, Window area, BlockIndex&) const noexcept;

        std::unique_ptr<Mapping> _mapping;
        std::unique_ptr<unsigned char[]> _storage;
        const unsigned char* _index = nullptr;
        const unsigned char* _data = nullptr;
        const unsigned char* _cells = nullptr;
        const unsigned char* _quality = nullptr; // Optional block-ordered EDM, FLM and HEM availability.
        // A shared resident window borrows both arrays from its generation's owning arena.
        const unsigned char* _blockArena = nullptr;
        const std::size_t* _blockSlots = nullptr;
        std::size_t _blockStride = 0;
        bool _hasQuality = false;
        std::uint32_t _width = 0, _height = 0, _blocksX = 0;
        // A window retains the original grid's origin so coordinate conversion is identical on a cache hit.
        std::uint32_t _xOffset = 0, _yOffset = 0;
        double _west = 0, _north = 0, _dx = 0, _dy = 0, _scaleX = 0, _scaleY = 0;
    };

    /**
     * Reserved memory for one moving DEM working set. All consumers of the same installed pack
     * can share the service. Readers pin a read-only generation and can query it concurrently.
     */
    class ROCKY_EXPORT TerrainGridCache
    {
    public:
        using Ptr = std::shared_ptr<TerrainGridCache>;
        static constexpr std::uint64_t defaultBudget = 100u * 1024u * 1024u;

        struct Snapshot
        {
            TerrainGrid::Ptr grid;
            std::uint64_t generation;
            std::uint64_t populatedBytes;
            std::uint64_t loadedBlocks = 0, reusedBlocks = 0, preparationNanoseconds = 0;
        };

        struct Stats
        {
            // Payload includes indices and provenance. Resident bytes count unique blocks, including idle blocks.
            std::uint64_t budgetBytes = 0, reservedBytes = 0, residentBytes = 0, peakResidentBytes = 0;
            // Fixed administrative storage charge, excluding allocator and shared ownership bookkeeping.
            std::uint64_t metadataBytes = 0;
            std::uint64_t generations = 0, loadedBlocks = 0, reusedBlocks = 0, evictedBlocks = 0;
            // Selector counts from gridFor(), including requests before the first publication.
            std::uint64_t residentHits = 0, mappedMisses = 0;
            // Prefetch counts classify processed requests. Deferred requests wait for a reader to release storage.
            std::uint64_t prefetchHits = 0, prefetchMisses = 0, deferredPrefetches = 0;
            // Explicit lookahead uses only the existing arena. Prepared windows have no authority until promoted.
            std::uint64_t stagedWindows = 0, promotedWindows = 0, discardedWindows = 0;
            // Preparation covers lookup and copies for built windows and excludes time waiting for readers.
            std::uint64_t preparationNanoseconds = 0, maxPreparationNanoseconds = 0;
        };

        //! Reserves a fixed block arena and starts an idle worker. Requires a valid source grid.
        static Result<Ptr> create(TerrainGrid::Ptr source, std::uint64_t budgetBytes = defaultBudget);

        //! Joins the worker. Any snapshots still held by readers remain usable.
        ~TerrainGridCache();

        //! Requests a native-resolution square around the aircraft in degrees. Coalesces rapid updates.
        //! Use one position producer per cache. Requests outside the pack leave the current snapshot in place.
        void prefetch(double lon, double lat);

        //! On first use, publish a smaller centered rectangle before completing the normal window.
        //! Initial bytes cap payload in the same fixed arena. Zero disables the intermediate publication.
        //! Both snapshots are complete for their own extents. Check coverage on every acquisition.
        void prefetch(double lon, double lat, std::uint64_t initialBytes);

        //! Opportunistically prepare a known future center without publishing it. Use the same producer
        //! as prefetch(). The next valid prefetch promotes a matching window or drops the prediction.
        //! A busy producer or pinned blocks can prevent staging. Never use a prediction as the active fix.
        void stage(double lon, double lat);

        //! Acquires the latest published snapshot without waiting for input or I/O. Empty until the first fill.
        std::shared_ptr<const Snapshot> snapshot() const noexcept;

        //! Pins the current window for a fully covered query, or returns the source without reading it.
        TerrainGrid::Ptr gridFor(TerrainGrid::Bounds) const noexcept;

        //! Underlying full-resolution grid. Direct reads can incur file I/O.
        TerrainGrid::Ptr source() const noexcept { return _source; }

        //! Arena payload reservation, including all block and cell index space.
        std::uint64_t reservedBytes() const noexcept;

        //! Captures residency and worker counters under the cache mutex for instrumentation outside the frame path.
        Stats stats() const;

    private:
        struct State;

        //! Allocates the backing store. The factory starts the thread after construction.
        TerrainGridCache(TerrainGrid::Ptr source, std::size_t windowBlocks, std::uint64_t budgetBytes);

        //! Assembles a read-only window from resident and newly copied blocks outside the frame path.
        void populate();

        //! Chooses a centered, approximately square block rectangle within the slot's capacity.
        TerrainGrid::Window blocksAround(double lon, double lat, std::uint64_t capacity) const noexcept;

        TerrainGrid::Ptr _source;
        std::shared_ptr<State> _state;
        std::shared_ptr<const Snapshot> _active;
        // Protected by State::mutex. Kept outside State because a grid lease itself retains State.
        std::shared_ptr<const Snapshot> _staged;
        std::thread _worker;
    };

    //! Creates a geodetic render layer backed by the same DEM as analysis. Layer tile reads use a resident
    //! snapshot when it covers the tile and the mapped source otherwise. Null means missing or mismatched inputs.
    ROCKY_EXPORT std::shared_ptr<ElevationLayer> makeTerrainGridElevationLayer(
        TerrainGrid::Ptr source, TerrainGridCache::Ptr cache = {});
}
