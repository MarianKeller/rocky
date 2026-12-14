/**
 * rocky c++
 * Copyright 2023 Pelican Mapping
 * MIT License
 */
#pragma once

#include <rocky/Math.h>
#include <rocky/TileKey.h>
#include <rocky/IOTypes.h>
#include <rocky/vsg/VSGContext.h>
#include <array>
#include <atomic>
#include <list>
#include <map>
#include <tuple>
#include <vsg/core/observer_ptr.h>

#define VERTEX_VISIBLE       1 // draw it
#define VERTEX_BOUNDARY      2 // vertex lies on a skirt boundary
#define VERTEX_HAS_ELEVATION 4 // not subject to elevation texture
#define VERTEX_SKIRT         8 // it's a skirt vertex (bitmask)
#define VERTEX_CONSTRAINT   16 // part of a non-morphable constraint

namespace ROCKY_NAMESPACE
{
    class Map;
    class MeshEditor;
    class TerrainSettings;
    class GeometryCompileBatch;

    class SharedGeometry : public vsg::Inherit<vsg::Geometry, SharedGeometry>
    {
    public:
        //! Initializes one publication slot for each Vulkan logical device supported by VSG.
        SharedGeometry();

        //! Stages the immutable bindings for this device within the current terrain compile batch.
        void compile(vsg::Context& context) override;

        //! Records the published device bindings without taking a compiler or cache lock.
        void record(vsg::CommandBuffer& commandBuffer) const override;

        inline bool empty() const {
            return commands.empty();
        }

        bool hasConstraints = false;
        vsg::ref_ptr<vsg::vec3Array> verts, normals, uvs; // originals
        vsg::ref_ptr<vsg::ushortArray> indexArray; // original indices

    private:
        friend class GeometryCompileBatch;
        //! Tests the published device binding and validates the exclusive queue-family ownership.
        bool compiledFor(const vsg::Context& context) const;

        std::mutex _compileMutex;
        std::array<vsg::ref_ptr<vsg::Geometry>, VSG_MAX_DEVICES> _deviceDraws;
        std::array<std::uint32_t, VSG_MAX_DEVICES> _queueFamilies;
        std::array<std::atomic<vsg::Geometry*>, VSG_MAX_DEVICES> _publishedDraws;
    };

    //! Compiles one terrain subgraph, publishing its new device bindings only after upload completes.
    vsg::CompileResult compileTerrainGeometry(vsg::ref_ptr<vsg::Object> graph, VSGContext context);


    struct GeometryKey
    {
        TileKey tile;
        unsigned size = 0u;
        float skirtRatio = 0.0f;
        bool morphing = false;

        //! Orders exact geometry inputs, including the source SRS and vertical datum.
        bool operator < (const GeometryKey& rhs) const
        {
            const auto shape = std::tie(tile.level, tile.x, tile.y, size, skirtRatio, morphing);
            const auto other = std::tie(rhs.tile.level, rhs.tile.x, rhs.tile.y, rhs.size, rhs.skirtRatio, rhs.morphing);
            if (shape != other) return shape < other;
            const auto& srs = tile.profile.srs().definition();
            const auto& otherSrs = rhs.tile.profile.srs().definition();
            if (srs != otherSrs) return srs < otherSrs;
            return tile.profile < rhs.tile.profile;
        }

        //! Tests whether two requests share one immutable vertex and index layout.
        bool operator == (const GeometryKey& rhs) const
        {
            return !(*this < rhs) && !(rhs < *this);
        }
    };
}


EVSG_type_name(rocky::SharedGeometry)

namespace ROCKY_NAMESPACE
{
    class Profile;

    /**
     * Pool of terrain tile geometries.
     *
     * In a geocentric map, every tile at a particular LOD and a particular latitudinal
     * (north-south) extent shares exactly the same geometry; each tile is just shifted
     * and rotated differently when the transform preserves longitude symmetry.
     * Tiles in the same projected source and target SRS differ only by a translation.
     *
     * This object creates and returns geometries based on TileKeys, sharing instances
     * whenever possible.
     */
    class GeometryPool
    {
    public:
        //! Limits the retained vertex and index payload for one terrain profile and rendering SRS.
        ROCKY_EXPORT explicit GeometryPool(const SRS& renderingSRS, std::size_t retainedByteLimit = 32u * 1024u * 1024u);

        ROCKY_EXPORT ~GeometryPool();

        struct Settings {
            uint32_t tileSize = 17u;
            float skirtRatio = 0.0f;
            bool morphing = false;
        };

        //! Gets the Geometry associated with a tile key, creating a new one if
        //! necessary and storing it in the pool.
        ROCKY_EXPORT vsg::ref_ptr<SharedGeometry> getPooledGeometry(
            const TileKey& tileKey,
            const Settings& settings,
            Cancelable* state) const;

        //! The number of elements (incides) in the terrain skirt if applicable
        int getNumSkirtElements(const Settings& settings) const;

        //! Drops retained entries after callers stop using the pool and the viewer is idle.
        void clear();

        //! On the update thread, retire least-recently-used cache-only entries under pressure.
        ROCKY_EXPORT void sweep(VSGContext context);

        struct Stats
        {
            std::size_t entries = 0;
            std::size_t retainedBytes = 0;
            std::size_t peakRetainedBytes = 0;
            std::uint64_t hits = 0, misses = 0, creations = 0, evictions = 0;
            std::uint64_t preparationNanoseconds = 0, maxPreparationNanoseconds = 0;
        };

        //! Returns a synchronized snapshot. Byte counts describe buffer payload, independent of Vulkan allocation.
        ROCKY_EXPORT Stats stats() const;

        //! Returns the number of reusable entries.
        std::size_t size() const { return stats().entries; }

        //! Whether to pool geometries with compatible keys.
        bool enabled = true;

        bool debug = false;

    private:

        SRS _renderingSRS;
        const bool _shareWgs84Rows;
        const std::size_t _retainedByteLimit;
        static constexpr std::size_t _entryLimit = 2048;
        mutable detail::Gate<GeometryKey> _keygate;
        mutable std::mutex _mutex;
        struct Entry
        {
            vsg::ref_ptr<SharedGeometry> geometry;
            std::size_t bytes;
            std::list<GeometryKey>::iterator age;
        };
        mutable std::list<GeometryKey> _age;
        mutable std::map<GeometryKey, Entry> _sharedGeometries;
        mutable vsg::observer_ptr<vsg::ushortArray> _defaultIndices;
        mutable Settings _defaultIndicesSettings;
        mutable Stats _stats;
        mutable std::size_t _requestedBytes = 0;

        //! Reduces the tile coordinates only for transforms with known geometric symmetry.
        GeometryKey createKeyForTileKey(const TileKey& tileKey, const Settings& settings) const;

        //! Builds immutable arrays for the tile's local frame.
        vsg::ref_ptr<SharedGeometry> createGeometry(
            const TileKey& tileKey,
            const Settings& settings,
            Cancelable* progress) const;

        //! Reuses compatible CPU indices without retaining them independently of geometry.
        vsg::ref_ptr<vsg::ushortArray> getIndices(const Settings& settings) const;

        //! Builds the surface and optional skirt topology shared by compatible tiles.
        vsg::ref_ptr<vsg::ushortArray> createIndices(
            const Settings& settings) const;
    };
}

