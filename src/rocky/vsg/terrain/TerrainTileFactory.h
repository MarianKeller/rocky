/**
 * rocky c++
 * Copyright 2023 Pelican Mapping
 * MIT License
 */
#pragma once

#include <rocky/vsg/VSGContext.h>
#include <rocky/vsg/terrain/TerrainSettings.h>
#include <rocky/vsg/terrain/GeometryPool.h>
#include <rocky/vsg/terrain/TerrainState.h>
#include <rocky/vsg/terrain/TerrainTilePager.h>

namespace ROCKY_NAMESPACE
{
    class Map;
    class TerrainGrid;
    class TerrainGridCache;

    /**
     * Access to all terrain-specific logic, data, and settings
     * associated with a Map.
     */
    class TerrainTileFactory
    {
    public:
        TerrainTileFactory(
            std::shared_ptr<const Map> map,
            const Profile& profile,
            const SRS& renderingSRS,
            std::shared_ptr<TerrainState> state,
            VSGContext context,
            const TerrainSettings& settings,
            TerrainTileHost* host);

        ~TerrainTileFactory();

        //! Terrain settings.
        const TerrainSettings& settings;

        //! the map this terrain is rendering
        std::shared_ptr<const Map> map;

        //! Pinned analysis source for this factory revision. Does not follow display overviews.
        std::shared_ptr<const TerrainGrid> nativeGrid;
        std::shared_ptr<TerrainGridCache> nativeCache;

        //! Speculative full payloads require every participating base layer to opt in.
        bool allowPrediction = true;

        //! tiling profile for querying the map
        Profile profile;

        //! SRS of the rendered terrain
        SRS renderingSRS;

        //! Builds geometry for terrain tiles
        GeometryPool geometryPool;

        //! Holds the state group objects for terrain rendering
        std::shared_ptr<TerrainState> state;

        TerrainTileHost* host = nullptr;

        //! name of job arena used to load data
        std::string loadSchedulerName = "rocky::terrain_loader";

        //! Tiles from this terrain profile share one turn in the global frame update queue.
        const std::uint64_t updateGroup;

        //! View style snapshot supplied by the terrain at update, independent of application cameras.
        std::optional<double> vectorStyleZoom;

        //! Create a single terrain tile; returns null if its descriptors fail to compile.
        vsg::ref_ptr<TerrainTileNode> createTile(
            const TileKey& key,
            vsg::ref_ptr<TerrainTileNode> parent,
            VSGContext context);

        bool update(VSGContext context);

        //! True in a native DEM profile with bounds diagnostics enabled at factory creation.
        bool coverageAuditEnabled() const noexcept { return bool(_coverageAudit); }

        //! Accumulates settled draw footprints by view and level. The factory logs the totals when released.
        void recordCoverage(unsigned view, const TerrainTileNode& tile, bool inherited) const noexcept;

    private:
        struct CoverageAudit;
        std::unique_ptr<CoverageAudit> _coverageAudit;
    };
}
