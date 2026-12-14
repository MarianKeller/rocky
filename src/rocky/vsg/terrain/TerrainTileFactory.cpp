/**
 * rocky c++
 * Copyright 2026 Pelican Mapping
 * MIT License
 */
#include "TerrainTileFactory.h"
#include "TerrainTilePager.h"
#include "TerrainTileHost.h"
#include "TerrainSettings.h"
#include "TerrainState.h"
#include "SurfaceNode.h"
#include "GeometryPool.h"
#include <rocky/TerrainTileModel.h>
#include <rocky/Map.h>
#include <rocky/ElevationLayer.h>
#include <rocky/ImageLayer.h>
#include <rocky/Rendering.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <limits>
#include <string_view>

using namespace ROCKY_NAMESPACE;

namespace
{
    // Zero is reserved for legacy metered updates without an explicit group.
    std::atomic_uint64_t nextUpdateGroup{1};

    //! Subdivide only regions containing native holes. Outside the pack the exact UV limits apply.
    //! Stop at one mesh cell on the demo's 33-post tiles, conservatively including the bilinear apron.
    void markGaps(NativeCoverage& coverage, const TerrainGrid& grid, const GeoExtent& box,
        unsigned x, unsigned y, unsigned size)
    {
        if (size == 1)
        {
            coverage.gaps[y / 4][y % 4] |= 1u << x;
            return;
        }
        const unsigned half = size / 2;
        for (auto j : {y, y + half})
        {
            for (auto i : {x, x + half})
            {
                const auto area = grid.footprintExtrema({
                    box.xmin() + box.width() * (i / 32.0), box.ymin() + box.height() * (j / 32.0),
                    box.xmin() + box.width() * ((i + half) / 32.0), box.ymin() + box.height() * ((j + half) / 32.0)});
                if (area.valid != area.total)
                    markGaps(coverage, grid, box, i, j, half);
            }
        }
    }
}

struct TerrainTileFactory::CoverageAudit
{
    struct Level
    {
        std::uint64_t draws = 0;
        std::uint64_t boundaryGaps = 0;
        std::uint64_t interiorGaps = 0;
        std::uint64_t inherited = 0;
        TerrainGrid::Bounds bounds{180.0, 90.0, -180.0, -90.0};
    };

    // TileKey uses unsigned indices. Keep an overflow bin for levels beyond their bit count.
    static constexpr auto levels = std::numeric_limits<unsigned>::digits + 1u;
    ViewLocal<std::array<Level, levels>> views{};
};


TerrainTileFactory::TerrainTileFactory(std::shared_ptr<const Map> new_map, const Profile& new_profile,
    const SRS& new_renderingSRS, std::shared_ptr<TerrainState> new_state,
    VSGContext vsgcontext, const TerrainSettings& new_settings, TerrainTileHost* new_host) :

    settings(new_settings),
    map(new_map),
    profile(new_profile),
    renderingSRS(new_renderingSRS),
    geometryPool(new_renderingSRS),
    state(new_state),
    host(new_host),
    updateGroup(nextUpdateGroup.fetch_add(1, std::memory_order_relaxed))
{
    ROCKY_SOFT_ASSERT(map, "Map is required");
    ROCKY_SOFT_ASSERT(profile.valid(), "Valid profile required");


    // Keep the topmost analysis grid fixed while visual layers can substitute one another.
    const auto layers = map->layers<ElevationLayer>();
    for (auto i = layers.rbegin(); i != layers.rend() && !nativeGrid; ++i)
    {
        nativeGrid = (*i)->nativeGrid(profile);
        if (nativeGrid)
            nativeCache = (*i)->nativeGridCache(profile);
    }
    const auto* audit = std::getenv("ROCKY_TERRAIN_BOUNDS_AUDIT");
    if (nativeGrid && audit && std::string_view(audit) == "1")
        _coverageAudit = std::make_unique<CoverageAudit>();

    // Never publish a partial model that silently omits a non-prefetchable layer.
    for (const auto& layer : layers)
        if (!layer->prefetch.value()) allowPrediction = false;
    for (const auto& layer : map->layers<ImageLayer>())
        if (!layer->prefetch.value()) allowPrediction = false;

    // Start at the requested size, including a single worker. Reuse an existing shared pool when present.
    auto* pool = vsgcontext->io.services().jobs.get_pool(loadSchedulerName, std::max(1u, settings.concurrency.value()));
    pool->set_concurrency(settings.concurrency);

    // geometry pooling not supported for QSC yet.
    if (new_profile.srs().isQSC())
    {
        geometryPool.enabled = false;
    }
}

TerrainTileFactory::~TerrainTileFactory()
{
    if (_coverageAudit)
    {
        const auto pack = nativeGrid->bounds();
        Log()->info("Native terrain pack bounds west={} south={} east={} north={}",
            pack.west, pack.south, pack.east, pack.north);
        for (unsigned view = 0; view < _coverageAudit->views.size(); ++view)
        {
            for (unsigned lod = 0; lod < CoverageAudit::levels; ++lod)
            {
                const auto& level = _coverageAudit->views[view][lod];
                if (!level.draws) continue;
                const auto& box = level.bounds;
                Log()->info("Native terrain view={} lod={} draws={} boundary_gaps={} interior_gaps={} inherited={} "
                    "west={} south={} east={} north={}", view, lod, level.draws, level.boundaryGaps,
                    level.interiorGaps, level.inherited, box.west, box.south, box.east, box.north);
            }
        }
    }
#ifdef ROCKY_DEBUG_MEMCHECK
    Log()->debug("~TerrainTileFactory");
#endif
}

vsg::ref_ptr<TerrainTileNode>
TerrainTileFactory::createTile(const TileKey& key, vsg::ref_ptr<TerrainTileNode> parent, VSGContext context)
{
    GeometryPool::Settings geomSettings
    {
        settings.tileSize,
        settings.skirtRatio,
        false // morphing
    };

    // Get a shared geometry from the pool that corresponds to this tile key:
    auto geometry = geometryPool.getPooledGeometry(key, geomSettings, nullptr);

    // Make the new terrain tile
    auto tile = TerrainTileNode::create();
    tile->key = key;
    tile->renderModel.descriptors = state->defaultTileDescriptors;
    tile->doNotExpire = (parent == nullptr);
    tile->stategroup = vsg::StateGroup::create();
    tile->stategroup->addChild(geometry);
    tile->surface = SurfaceNode::create(key, renderingSRS);
    tile->surface->addChild(tile->stategroup);
    tile->addChild(tile->surface);
    tile->host = host;

    // inherit model data from the parent
    if (parent)
        tile->inheritFrom(parent);

    // Resolve the child footprint before its first draw, including when it still uses a parent texture.
    tile->renderModel.coverage.reset();
    if (nativeGrid)
    {
        const auto box = key.extent();
        const TerrainGrid::Bounds bounds{box.xmin(), box.ymin(), box.xmax(), box.ymax()};
        const auto grid = nativeCache ? nativeCache->gridFor(bounds) : nativeGrid;
        const auto source = grid->footprintExtrema(bounds);
        tile->_nativeQuality = source.quality.bits;
        tile->_nativeComplete = source.complete();
        if (!source.complete())
        {
            auto coverage = std::make_shared<NativeCoverage>();
            const auto limits = nativeGrid->bounds();
            const bool overlaps = limits.west < bounds.east && limits.east > bounds.west &&
                limits.south < bounds.north && limits.north > bounds.south;
            tile->_straddlesBoundary = overlaps && (limits.west > bounds.west || limits.east < bounds.east ||
                limits.south > bounds.south || limits.north < bounds.north);
            coverage->limits = glm::fvec4(
                (limits.west - box.xmin()) / box.width(), (limits.south - box.ymin()) / box.height(),
                (limits.east - box.xmin()) / box.width(), (limits.north - box.ymin()) / box.height());
            if (source.valid != source.total)
                markGaps(*coverage, *grid, box, 0, 0, 32);
            tile->renderModel.coverage = std::move(coverage);
        }
    }

    // update the bounding sphere for culling
    tile->bound = tile->surface->recomputeBound();

    // Generate its state objects:
    auto renderModel = state->tryUpdateRenderModel(tile->key, tile->renderModel, {}, context);
    if (renderModel.failed())
    {
        context->dispose(tile);
        return {};
    }
    tile->renderModel = renderModel.release();

    // install the bind command.
    tile->stategroup->add(tile->renderModel.descriptors.bind);

    return tile;
}

void
TerrainTileFactory::recordCoverage(unsigned view, const TerrainTileNode& tile, bool inherited) const noexcept
{
    auto& result = _coverageAudit->views[view][std::min(tile.key.level, CoverageAudit::levels - 1)];
    const auto box = tile.key.extent();
    ++result.draws;
    result.inherited += inherited;
    result.bounds.west = std::min(result.bounds.west, box.xmin());
    result.bounds.south = std::min(result.bounds.south, box.ymin());
    result.bounds.east = std::max(result.bounds.east, box.xmax());
    result.bounds.north = std::max(result.bounds.north, box.ymax());
    if (!tile.nativeComplete())
    {
        const auto pack = nativeGrid->bounds();
        const bool inside = box.xmin() >= pack.west && box.ymin() >= pack.south &&
            box.xmax() <= pack.east && box.ymax() <= pack.north;
        result.boundaryGaps += !inside;
        result.interiorGaps += inside;
    }
}

bool TerrainTileFactory::update(VSGContext vc)
{
    bool changes = false;

    geometryPool.sweep(vc);

    auto pool = vc->io.services().jobs.get_pool(loadSchedulerName);

    if (pool->concurrency() != settings.concurrency)
    {
        pool->set_concurrency(settings.concurrency);
        changes = true;
    }

    return changes;
}
