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

namespace ROCKY_NAMESPACE
{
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

        struct Extrema
        {
            float minimum = std::numeric_limits<float>::quiet_NaN();
            float maximum = std::numeric_limits<float>::quiet_NaN();
            std::uint64_t valid = 0;
            std::uint64_t total = 0;
            bool contained = false;
        };

        //! Maps an analysis pack and validates its header, exact size and block index.
        static Result<Ptr> open(const std::filesystem::path&);

        //! Releases the mapping or owned storage when the last shared owner releases this grid.
        ~TerrainGrid();

        //! Bounds of the sample centers, in conventional longitude/latitude order.
        Bounds bounds() const noexcept;

        //! Spacing of adjacent sample centers in degrees, east and south respectively.
        double longitudeStep() const noexcept { return _dx; }
        double latitudeStep() const noexcept { return _dy; }

        //! Bilinear height, or NaN outside the grid or if any contributing sample is missing.
        float sample(double lon, double lat) const noexcept;

        //! Exact extrema and coverage counts of the sample centers inside the closed rectangle.
        //! Inspect contained and valid/total before interpreting the extrema as complete coverage.
        Extrema extrema(Bounds) const noexcept;

        //! Reads the pages of intersecting blocks on the caller's thread and returns bytes warmed.
        //! Schedule away from frame updates. The operating system manages retention.
        std::uint64_t warm(Bounds) const noexcept;

        //! Copies the requested area and bilinear apron into an independently owned, block-aligned RAM window.
        //! Call on a worker. Fails if the bounds exceed coverage or the copy exceeds the caller's byte budget.
        Result<Ptr> loadWindow(Bounds, std::uint64_t maxBytes) const;

    private:
        struct Mapping;
        struct Window { std::uint32_t x0, y0, x1, y1; };
        struct BlockIndex { float minimum, maximum; std::uint32_t valid, reserved; };

        //! Constructs a grid to be filled and validated by open().
        TerrainGrid();

        //! Clips a rectangle to sample centers, optionally adding the bilinear interpolation apron.
        bool window(Bounds, Window&, bool& contained, bool apron) const noexcept;

        //! Reads an in-range sample from its block without copying or allocating a row.
        float at(std::uint32_t x, std::uint32_t y) const noexcept;

        //! Reads block index data from its serialized offset.
        BlockIndex blockIndex(std::uint64_t block) const noexcept;

        //! Accumulates a partial block using cell summaries and exact samples along clipped edges.
        void accumulateCells(std::uint64_t block, Window full, Window area, BlockIndex&) const noexcept;

        std::unique_ptr<Mapping> _mapping;
        std::unique_ptr<unsigned char[]> _storage;
        const unsigned char* _index = nullptr;
        const unsigned char* _data = nullptr;
        const unsigned char* _cells = nullptr;
        std::uint32_t _width = 0, _height = 0, _blocksX = 0;
        double _west = 0, _north = 0, _dx = 0, _dy = 0, _scaleX = 0, _scaleY = 0;
    };
}
