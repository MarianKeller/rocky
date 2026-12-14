/**
 * rocky c++
 * Copyright 2026 Pelican Mapping
 * MIT License
 */
#include "TerrainNode.h"
#include "GeometryPool.h"
#include "TerrainTileNode.h"
#include "TerrainTileFactory.h"
#include "../VSGUtils.h"

#include <rocky/IOTypes.h>
#include <rocky/BenchmarkTrace.h>
#include <rocky/Heightfield.h>
#include <rocky/Map.h>
#include <rocky/TileLayer.h>
#include <algorithm>
#include <cmath>
#include <cfloat>

using namespace ROCKY_NAMESPACE;

TerrainProfileNode::TerrainProfileNode(const Profile& in_profile, TerrainNode& in_terrain, VSGContext vsgcontext) :
    profile(in_profile),
    terrain(in_terrain),
    _tiles(in_terrain, this, vsgcontext)
{
    //nop
}

TerrainProfileNode::~TerrainProfileNode()
{
#ifdef ROCKY_DEBUG_MEMCHECK
    Log()->debug("~TerrainProfileNode");
#endif
}

void
TerrainProfileNode::reset(VSGContext vsgcontext)
{
    for (auto& child : this->children)
    {
        vsgcontext->dispose(child);
    }

    children.clear();

    _tiles.releaseAll();

    // create a new engine to render this map
    _tileFactory = std::make_shared<TerrainTileFactory>(
        terrain.map,
        profile,
        terrain.renderingSRS,
        terrain.state,
        vsgcontext,
        settings(),
        this);      // host
}

Result<>
TerrainProfileNode::createRootTiles(VSGContext vsgcontext)
{
    ROCKY_SOFT_ASSERT_AND_RETURN(_tileFactory != nullptr, Failure_AssertionFailure);
    ROCKY_SOFT_ASSERT_AND_RETURN(_tileFactory->state->status.ok(), _tileFactory->state->status.error());
    ROCKY_HARD_ASSERT(children.empty(), "TerrainNode::createRootTiles() called with children already present");

    // once the pipeline exists, we can start creating tiles.
    auto keys = _tileFactory->profile.allKeysAtLOD(terrain.minLevel);
    auto roots = vsg::Group::create();

    for (auto& key : keys)
    {
        // create a tile with no parent:
        auto tile = _tileFactory->createTile(key, {}, vsgcontext);
        if (!tile)
        {
            vsgcontext->dispose(roots);
            return Failure("Failed to create terrain root tile " + key.str());
        }

        // ensure it can't page out:
        tile->doNotExpire = true;

        roots->addChild(tile);
    }

    auto cr = compileTerrainGeometry(roots, vsgcontext);
    if (cr.result != VK_SUCCESS)
    {
        vsgcontext->dispose(roots);
        return Failure("Failed to compile terrain root tiles: " + cr.message);
    }

    children.swap(roots->children);
    for (auto& key : keys)
        terrain.onTileBoundsChanged.fire(key);

    return ResultVoidOK;
}

bool
TerrainProfileNode::update(VSGContext vsgcontext)
{
    bool changes = false;

    if (terrain.status.ok())
    {
        if (children.empty())
        {
            auto r = createRootTiles(vsgcontext);
            if (r.failed())
            {
                terrain.status = r.error();
                Log()->warn("TerrainProfileNode initialize failed: " + terrain.status.error().message);
            }
            changes = true;
        }
        else
        {
            ROCKY_HARD_ASSERT(_tileFactory);

            _tileFactory->vectorStyleZoom = terrain.vectorStyleZoom();
            if (_tiles.update(_tileFactory, vsgcontext))
                changes = true;

            if (_tileFactory->update(vsgcontext))
                changes = true;
        }
    }

    return changes;
}

void
TerrainProfileNode::ping(TerrainTileNode* tile, const TerrainTileNode* parent, vsg::RecordTraversal& nv)
{
    _tiles.ping(tile, parent, nv);
}

void
TerrainProfileNode::recordSurface(const TerrainTileNode& tile, bool awaitingSubdivision, vsg::RecordTraversal& traversal)
{
    if (!terrain._trackReadiness)
        return;

    const auto view = traversal.getCommandBuffer()->viewID;
    auto& result = _readiness[view];
    const auto frame = traversal.getFrameStamp()->frameCount;
    if (result.frame != frame)
        result = {frame};

    ++result.drawn;
    result.awaitingSubdivision += awaitingSubdivision;
    result.awaitingData += !tile.baseDataResolved();
    if (!tile.baseDataResolved() || awaitingSubdivision)
        detail::BenchmarkScope::tile(tile.baseDataResolved() ? "tile_wait_children" : "tile_wait_data",
            _tileFactory->updateGroup, tile.key.level, tile.key.x, tile.key.y);
    result.failedLoads += tile.loadFailed();
    result.nativeQuality |= tile.nativeQuality();
    result.nativeCovered += tile.nativeComplete();
    result.nativeAttributed += tile.nativeComplete() && tile.nativeQuality() != 0;
    result.filledElevation += tile.elevationFilled();
    result.resampledElevation += tile.elevationResampled();
    bool inherited = false;
    if (const auto image = tile.surface->getElevationRaster())
    {
        const auto& matrix = tile.surface->getElevationMatrix();
        inherited = matrix[0][0] < 1.0f || matrix[1][1] < 1.0f;
        result.inheritedElevation += inherited;
        result.requestedElevation += !awaitingSubdivision && tile.baseDataResolved() && !inherited && !tile.loadFailed();
        result.elevationWithNoData += image->noDataValue() == 1.0f;
    }
    else
    {
        ++result.noElevation;
    }
    if (_tileFactory->coverageAuditEnabled() && !awaitingSubdivision && tile.baseDataResolved())
        _tileFactory->recordCoverage(view, tile, inherited);
}




TerrainNode::TerrainNode(VSGContext vsgcontext) :
    Inherit()
{
    // create the graphics pipeline to render this map
    state = std::make_shared<TerrainState>(vsgcontext);

    state->buildTerrainStateGroup(_profileNodes, vsgcontext);

    if (!_profileNodes)
    {
        status = Failure("Failed to set up terrain state group. Shaders not found?");
    }
    else
    {
        addChild(vsg::MASK_ALL, _profileNodes);
    }

    _sharedRenderData = vsgcontext->sharedRenderData;
}

TerrainNode::~TerrainNode()
{
    _callbacks.clear();

#ifdef ROCKY_DEBUG_MEMCHECK
    Log()->debug("~TerrainNode");
#endif
}

TerrainNode::Stats
TerrainNode::stats() const
{
    Stats result;
    for (auto& child : _profileNodes->children)
    {
        if (auto profileNode = child.cast<TerrainProfileNode>())
        {
            result.numResidentTiles += profileNode->tiles().size();
            result.geometryPoolSize += profileNode->tileFactory().geometryPool.size();
        }
    }
    return result;
}

TerrainNode::CacheStats
TerrainNode::cacheStats() const
{
    CacheStats out;
    if (!_profileNodes) return out;
    for (const auto& child : _profileNodes->children)
    {
        if (auto node = child.cast<TerrainProfileNode>())
        {
            const auto& pager = node->tiles().counters;
            out.terrain.predictedQuads += pager.predictedQuads;
            out.terrain.deferredQuads += pager.deferredQuads;
            out.terrain.retiredTiles += pager.retiredTiles;
            out.terrain.firstUseHits += pager.firstUseHits;
            out.terrain.firstUseMisses += pager.firstUseMisses;
            out.terrain.usefulPrefetches += pager.usefulPrefetches;
            const auto pool = node->tileFactory().geometryPool.stats();
            out.geometryHits += pool.hits;
            out.geometryMisses += pool.misses;
            out.geometryEvictions += pool.evictions;
            out.creations += pool.creations;
            out.retainedBytes += pool.retainedBytes;
            out.sumOfProfilePeaks += pool.peakRetainedBytes;
            out.preparationNanoseconds += pool.preparationNanoseconds;
            out.maxPreparationNanoseconds = std::max(out.maxPreparationNanoseconds, pool.maxPreparationNanoseconds);
        }
    }
    return out;
}

TerrainFrameReadiness
TerrainNode::frameReadiness(ViewIDType view, std::uint64_t frame) const
{
    TerrainFrameReadiness result{frame};
    if (!_trackReadiness || !_profileNodes || view >= ROCKY_MAX_NUMBER_OF_VIEWS)
        return result;

    for (const auto& child : _profileNodes->children)
    {
        const auto profileNode = child.cast<TerrainProfileNode>();
        if (!profileNode)
            continue;
        const auto& source = profileNode->_readiness[view];
        if (source.frame != frame)
            continue;
        result.drawn += source.drawn;
        result.awaitingSubdivision += source.awaitingSubdivision;
        result.awaitingData += source.awaitingData;
        result.inheritedElevation += source.inheritedElevation;
        result.noElevation += source.noElevation;
        result.elevationWithNoData += source.elevationWithNoData;
        result.requestedElevation += source.requestedElevation;
        result.failedLoads += source.failedLoads;
        result.nativeQuality |= source.nativeQuality;
        result.nativeCovered += source.nativeCovered;
        result.nativeAttributed += source.nativeAttributed;
        result.filledElevation += source.filledElevation;
        result.resampledElevation += source.resampledElevation;
    }
    return result;
}

Result<>
TerrainNode::from_json(const std::string& JSON, const IOOptions& io)
{
    return TerrainSettings::from_json(JSON);
}

std::string
TerrainNode::to_json() const
{
    return TerrainSettings::to_json();
}

Result<>
TerrainNode::setMap(Map::Ptr in_map, const Profile& in_profile, const SRS& in_renderingSRS, VSGContext context)
{
    ROCKY_SOFT_ASSERT_AND_RETURN(in_map, Failure_AssertionFailure);
    ROCKY_SOFT_ASSERT_AND_RETURN(state->status.ok(), state->status.error());
    ROCKY_SOFT_ASSERT_AND_RETURN(_profileNodes && state->pipelineConfig,
        status.failed() ? status.error() : Failure_AssertionFailure);

    // remove old hooks:
    if (map)
    {
        _callbacks.clear();
    }

    // dispose of all children
    for (auto& c : _profileNodes->children)
    {
        context->dispose(c);
    }

    _profileNodes->children.clear();

    map = in_map;
    profile = in_profile;
    renderingSRS = in_renderingSRS;

    if (map)
    {
        _callbacks += map->onLayersChanged([this, context](auto...)
            {
                auto newLayers = map->layers([](auto layer) {
                    return TileLayer::cast(layer) != nullptr; });

                if (newLayers != _terrainLayers)
                {
                    reset(context);
                }
            });
    }

    auto r = createProfiles(context);
    if (r.ok())
    {
        status.clear();
        reset(context);
    }
    else
    {
        status = r.error();
    }

    if (status.ok())
        return ResultVoidOK;
    else
        return status.error();
}

void
TerrainNode::reset(VSGContext context)
{
    // Tile failures are recoverable, but reset cannot repair missing shaders or pipeline state.
    ROCKY_SOFT_ASSERT_AND_RETURN(state->status.ok(), void());
    ROCKY_SOFT_ASSERT_AND_RETURN(_profileNodes && state->pipelineConfig, void());

    // Permit another root creation attempt only after an explicit reset (including map/layer changes).
    status.clear();

    // reset all profile nodes:
    for (auto& child : _profileNodes->children)
    {
        if (auto c = child.cast<TerrainProfileNode>())
            c->reset(context);
    }

    ROCKY_HARD_ASSERT(this->referenceCount() > 0);

    // cache the terrain layers so we can detect changes later:
    if (map)
    {
        _terrainLayers = map->layers([](auto layer) {
            return TileLayer::cast(layer) != nullptr; });
    }

    // update the state data with the (possibly new) profile:
    state->updateProfile(profile);
    onTileBoundsChanged.fire(TileKey{});
}

void
TerrainNode::rebuildRenderPipeline(VSGContext context)
{
    state->rebuildPipeline(context);
    state->buildTerrainStateGroup(_profileNodes, context);
}

Result<>
TerrainNode::createProfiles(VSGContext vsgcontext)
{
    if (profile.isComposite())
    {
        for (auto& subprofile : profile.subprofiles())
        {
            _profileNodes->addChild(TerrainProfileNode::create(subprofile, *this, vsgcontext));
        }
    }
    else
    {
        _profileNodes->addChild(TerrainProfileNode::create(profile, *this, vsgcontext));
    }

    return ResultVoidOK;
}

void TerrainNode::accept(vsg::RecordTraversal& rv) const
{
    if (rv.traversalMask != VSG_SHADOW_CAMERA_TRAVERSAL_MASK && map &&
        !map->layers<VectorTileLayer>().empty())
    {
        auto* recordState = rv.getState();
        const auto viewport = recordState->_commandBuffer->viewDependentState->viewportData->at(0);
        const auto zoom = terrainViewStyleZoom(renderingSRS, to_glm(recordState->modelviewMatrixStack.top()),
            to_glm(recordState->projectionMatrixStack.top()), viewport[3]);
        std::scoped_lock lock(_vectorViewMutex);
        const auto frame = rv.getFrameStamp()->frameCount;
        if (_vectorViewFrame != frame) { _recordedVectorZoom.reset(); _vectorViewFrame = frame; }
        if (zoom && (!_recordedVectorZoom || *zoom > *_recordedVectorZoom)) _recordedVectorZoom = zoom;
    }
    Inherit::accept(rv);
}

std::optional<double> TerrainNode::vectorStyleZoom() const
{
    std::scoped_lock lock(_vectorViewMutex);
    return _vectorZoom;
}

bool
TerrainNode::update(VSGContext vsgcontext)
{
    {
        std::scoped_lock lock(_vectorViewMutex);
        if (_recordedVectorZoom) _vectorZoom = _recordedVectorZoom;
    }
    bool changes = false;
    auto revision = _sharedDataRevision;
    if (vsgcontext->sharedRenderData->sharedDescriptorsChanged(revision))
    {
        ROCKY_NAMESPACE::detail::BenchmarkScope trace("terrain_descriptor_refresh");
        vsg::ref_ptr<vsg::StateGroup> replacement;
        state->buildTerrainStateGroup(replacement, vsgcontext);
        if (!replacement || !state->pipelineConfig)
            return false;

        // A shared atlas revision changes the bindings, not the compiled shader or resident tiles.
        // Keep the full traversal for a new pipeline, whose layout can affect descendants.
        // Compare with the published command so a failed pipeline replacement still gets a full retry.
        const auto* pipeline = state->pipelineConfig->bindGraphicsPipeline.get();
        const auto& active = _profileNodes->stateCommands;
        auto dirty = replacement;
        if (pipeline && std::any_of(active.begin(), active.end(),
            [pipeline](const auto& command) { return command.get() == pipeline; }))
        {
            dirty = vsg::StateGroup::create();
            for (auto& command : replacement->stateCommands)
                if (command.get() != pipeline)
                    dirty->stateCommands.push_back(command);
        }
        else
        {
            dirty->children = _profileNodes->children;
        }

        const auto result = vsgcontext->compile(dirty);
        if (result.result != VK_SUCCESS)
        {
            Log()->warn("TerrainNode: failed to compile shared descriptors: {}", result.message);
            vsgcontext->dispose(replacement);
            vsgcontext->requestFrame();
            return false;
        }
        // Publish only after compilation. In-flight records may still reference the old commands.
        _profileNodes->stateCommands.swap(replacement->stateCommands);
        vsgcontext->dispose(replacement);
        _sharedDataRevision = revision;
        changes = true;
    }

    for (auto& child : _profileNodes->children)
    {
        if (auto c = child.cast<TerrainProfileNode>())
        {
            changes = c->update(vsgcontext) || changes;
        }
    }

    // check for settings changes
    this->children[0].mask = castShadows ? vsg::MASK_ALL : (vsg::MASK_ALL & ~VSG_SHADOW_CAMERA_TRAVERSAL_MASK);

    state->updateSettings(*this);

    // Paging transitions also need a new record pass in render-on-demand applications.
    if (changes) vsgcontext->requestFrame();
    return changes;
}

const TerrainSettings&
TerrainProfileNode::settings() const
{
    return terrain;
}

TerrainActivity&
TerrainProfileNode::activity()
{
    return terrain;
}

namespace
{
    //! Accumulates leaf tile boxes and covered map-space area, rejecting missing/invalid resident surfaces.
    //! Descending the hierarchy avoids including enormous ancestor boxes in an otherwise local query.
    bool accumulateHeightRange(
        const TerrainTileNode& tile, const GeoExtent& footprint, const glm::dmat4& worldToLocal,
        glm::dvec2& range, double& coveredArea)
    {
        const auto overlap = tile.key.extent().intersectionSameSRS(footprint);
        if (!overlap.valid() || overlap.width() <= 0.0 || overlap.height() <= 0.0)
            return true;

        if (tile.children.size() > 1u)
        {
            auto* quad = tile.children[1]->cast<vsg::QuadGroup>();
            if (!quad)
                return false;
            for (const auto& child : quad->children)
            {
                auto* childTile = child ? child->cast<TerrainTileNode>() : nullptr;
                if (!childTile || !accumulateHeightRange(*childTile, footprint, worldToLocal, range, coveredArea))
                    return false;
            }
            return true;
        }

        if (!tile.surface || !tile.surface->localbbox.valid())
            return false;

        const auto& box = tile.surface->localbbox;
        const auto matrix = worldToLocal * to_glm(tile.surface->matrix);
        for (unsigned corner = 0u; corner < 8u; ++corner)
        {
            const glm::dvec4 local(
                (corner & 1u) ? box.max.x : box.min.x,
                (corner & 2u) ? box.max.y : box.min.y,
                (corner & 4u) ? box.max.z : box.min.z, 1.0);
            const auto point = matrix * local;
            if (!std::isfinite(point.z))
                return false;
            range.x = std::min(range.x, point.z);
            range.y = std::max(range.y, point.z);
        }
        coveredArea += overlap.width() * overlap.height();
        return true;
    }

    //! Rejects invalid transforms and non-finite coordinates before constructing an intersection ray.
    bool finitePoint(const GeoPoint& point)
    {
        return point.valid() && std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
    }

    //! Finds the first loaded terrain triangle along a world-space segment; callers synchronize scene changes.
    Result<TerrainIntersection> intersectSegment(
        const TerrainNode& terrain, const vsg::dvec3& start, const vsg::dvec3& end)
    {
        vsg::LineSegmentIntersector lsi(start, end);
        terrain.accept(lsi);

        if (lsi.intersections.empty())
            return Failure{};

        auto closest = std::min_element(
            lsi.intersections.begin(), lsi.intersections.end(),
            [](const auto& lhs, const auto& rhs) { return lhs->ratio < rhs->ratio; });

        // Terrain geometry stores float vertices in a local frame, with a double-precision world transform.
        auto verts = closest->get()->arrays.front()->cast<vsg::vec3Array>();
        auto& indices = closest->get()->indexRatios;
        vsg::vec3 normal = vsg::normalize(vsg::cross(
            verts->at(indices[1].index) - verts->at(indices[0].index),
            verts->at(indices[2].index) - verts->at(indices[0].index)));

        auto worldNormal = glm::dmat3(to_glm(closest->get()->localToWorld)) * glm::dvec3(to_glm(normal));

        TerrainIntersection result;
        result.point = GeoPoint(terrain.renderingSRS, closest->get()->worldIntersection);
        result.normal = glm::normalize(worldNormal);
        return result;
    }
}

Result<glm::dvec2>
TerrainNode::localHeightRange(const GeoExtent& footprint, const glm::dmat4& worldToLocal) const
{
    if (!footprint.valid() || !renderingSRS.valid() || !_profileNodes)
        return Failure{};
    for (unsigned column = 0; column < 4u; ++column)
        for (unsigned row = 0; row < 4u; ++row)
            if (!std::isfinite(worldToLocal[column][row]))
                return Failure{};

    for (const auto& child : _profileNodes->children)
    {
        auto* profileNode = child->cast<TerrainProfileNode>();
        if (!profileNode)
            continue;
        const auto query = footprint.transform(profileNode->profile.srs());
        if (!query.valid() || !profileNode->profile.extent().contains(query))
            continue;

        glm::dvec2 range(DBL_MAX, -DBL_MAX);
        double coveredArea = 0.0;
        for (const auto& root : profileNode->children)
        {
            auto* tile = root->cast<TerrainTileNode>();
            if (!tile || !accumulateHeightRange(*tile, query, worldToLocal, range, coveredArea))
                return Failure{};
        }
        const double queryArea = query.width() * query.height();
        if (queryArea > 0.0 && std::isfinite(queryArea) &&
            coveredArea >= queryArea * (1.0 - 1e-9) && range.x <= range.y)
            return range;
    }
    return Failure{};
}

Result<TerrainIntersection>
TerrainNode::intersect(const GeoPoint& input) const
{
    GeoPoint world = input.transform(renderingSRS);
    if (!finitePoint(world))
        return Failure{};

    if (renderingSRS.isGeocentric())
        return intersectSegment(*this, to_vsg(world) * 2.0, vsg::dvec3(0.0, 0.0, 0.0));
    else
        return intersectSegment(*this, { world.x, world.y, 1e6 }, { world.x, world.y, -1e6 });
}

Result<TerrainIntersection>
TerrainNode::intersectVertical(const GeoPoint& input) const
{
    if (!finitePoint(input) || !renderingSRS.valid())
        return Failure{};

    // On an ellipsoid, varying geodetic height follows the surface normal, not the center-to-point radius.
    // On a projected map, keep map XY fixed instead. Neither ray depends on the anchor's current altitude.
    const auto querySRS = renderingSRS.isGeocentric() ? renderingSRS.geodeticSRS() : renderingSRS;
    auto location = input.transform(querySRS);
    if (!finitePoint(location))
        return Failure{};

    location.z = 1e6;
    auto start = location.transform(renderingSRS);
    location.z = -1e6;
    auto end = location.transform(renderingSRS);
    if (!finitePoint(start) || !finitePoint(end))
        return Failure{};

    return intersectSegment(*this, to_vsg(start), to_vsg(end));
}

Result<GeoPoint>
TerrainNode::sampleResidentElevation(const GeoPoint& point) const
{
    if (!_profileNodes)
        return Failure_ResourceUnavailable;
    for (const auto& child : _profileNodes->children)
    {
        auto node = child.cast<TerrainProfileNode>();
        if (!node)
            continue;
        auto sample = point.transform(node->profile.srs());
        if (!finitePoint(sample))
            continue;
        auto key = TileKey::createTileKeyContainingPoint(sample.x, sample.y, maxLevel, node->profile);
        for (; key.valid(); key.makeParent())
        {
            auto tile = node->tiles().getTile(key);
            if (!tile || !tile->surface)
                continue;
            const auto raster = tile->surface->getElevationRaster();
            if (!raster)
                continue;

            const auto extent = key.extent();
            const auto& matrix = tile->surface->getElevationMatrix();
            const auto u = (sample.x - extent.xmin()) / extent.width();
            const auto v = (sample.y - extent.ymin()) / extent.height();
            const float h = Heightfield(raster).supportedHeightAtUV(
                float(u * matrix[0][0] + matrix[3][0]), float(v * matrix[1][1] + matrix[3][1]));
            // An explicit gap on the published child cannot be answered by a coarser parent.
            if (h == NO_DATA_VALUE || !std::isfinite(h))
                return Failure_ResourceUnavailable;
            sample.z = h;
            auto result = sample.transform(renderingSRS);
            if (finitePoint(result))
                return result;
        }
    }
    return Failure_ResourceUnavailable;
}
