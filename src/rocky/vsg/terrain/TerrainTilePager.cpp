/**
 * rocky c++
 * Copyright 2026 Pelican Mapping
 * MIT License
 */
#include "TerrainTilePager.h"
#include "GeometryPool.h"
#include "TerrainTileFactory.h"
#include "TerrainSettings.h"
#include "TerrainTileNode.h"
#include "TerrainTileHost.h"
#include "SurfaceNode.h"
#include "../VSGUtils.h"
#include <rocky/TerrainTileModelFactory.h>
#include <rocky/Map.h>
#include <rocky/GeoPoint.h>
#include <rocky/BenchmarkTrace.h>
#include <rocky/ImageLayer.h>
#include <algorithm>
#include <limits>

using namespace ROCKY_NAMESPACE;
using namespace ROCKY_NAMESPACE::detail;

#define LC "[TerrainTilePager] "

#define RP_DEBUG if(false) Log()->info

namespace
{
    struct PrefetchCandidate
    {
        TerrainTilePager::TileInfo* info = nullptr;
        double score = std::numeric_limits<double>::infinity();
    };

    // Keep the best requests that fit this update's quota, in dispatch order. Entries borrow the
    // locked tile table. Return false when the quota forces this or an earlier request to be deferred.
    template<std::size_t N>
    bool offerPrefetch(std::array<PrefetchCandidate, N>& candidates, std::size_t limit,
        TerrainTilePager::TileInfo& info, const TerrainPrediction& prediction)
    {
        if (limit == 0) return false;
        const auto end = candidates.begin() + limit;
        const auto sameTile = [&info](const auto& candidate) { return candidate.info == &info; };
        if (std::any_of(candidates.begin(), end, sameTile)) return true;

        const auto& tile = *info.tile;
        // Compare the distance to the flight track in tile radii. A coarse tile covering a
        // large part of the horizon can unblock a whole subtree during a turn.
        const double radius = tile.bound.r;
        const double weighted = radius > 0.0 && std::isfinite(radius) ?
            prediction.distanceSquared(tile.bound.center) / (radius * radius) :
            std::numeric_limits<double>::infinity();
        const double score = std::isfinite(weighted) ? weighted : std::numeric_limits<double>::infinity();
        const auto position = std::find_if(candidates.begin(), end, [score](const auto& candidate) {
            return !candidate.info || score < candidate.score;
        });
        if (position == end) return false;

        const auto last = end - 1;
        const bool vacant = !last->info;
        std::move_backward(position, last, end);
        *position = {&info, score};
        return vacant;
    }
}

//----------------------------------------------------------------------------

TerrainTilePager::TerrainTilePager(const TerrainSettings& settings, TerrainTileHost* host, VSGContext vsgcontext) :
    _host(host),
    _settings(settings)
{
    _firstLOD = settings.minLevel;
}

TerrainTilePager::~TerrainTilePager()
{
    releaseAll();
}

void
TerrainTilePager::releaseAll()
{
    std::scoped_lock lock(_mutex);

    _tiles.clear();
    _tracker.reset();
    _createChildren.clear();
    _loadData.clear();
    _mergeData.clear();
    _updateData.clear();
    _vectorLoads.clear();
    _vectorDemand.clear();
    _numPredictedJobs = 0;
    _numPredictedReads = 0;
    _prefetch.reset();
    _prefetchAnchor = {};
    _prefetchStep = 0;
}

void
TerrainTilePager::recompileDescriptorSets(VSGContext vsgcontext)
{
    //nop
}

void
TerrainTilePager::ping(TerrainTileNode* tile, const TerrainTileNode* parent, vsg::RecordTraversal& rv)
{
    ScopedPredicateLock lock(_mutex, _settings.supportMultiThreadedRecord);

    // first, update the tracker to keep this tile alive.
    auto& info = _tiles[tile->key];
    if (!info.tile)
        info.tile = tile;

    if (info.trackerToken)
        info.trackerToken = _tracker.update(info.trackerToken);
    else
        info.trackerToken = _tracker.emplace(info.tile);

    // Keep the last recorded demand through idle updates in render-on-demand applications.
    // Only a new record frame replaces it; an idle update is not a visibility change.
    if (_vectorDemandFrame != rv.getFrameStamp()->frameCount)
    {
        _vectorDemand.clear();
        _vectorDemandFrame = rv.getFrameStamp()->frameCount;
    }
    // Sibling pings preserve terrain residency, but only drawn surfaces request vector work.
    if (tile->lastSurfaceFrame.load() == rv.getFrameStamp()->frameCount &&
        rv.traversalMask != VSG_SHADOW_CAMERA_TRAVERSAL_MASK)
        _vectorDemand.push_back(tile->key);

    const auto frame = rv.getFrameStamp()->frameCount;
    const bool predicted = _settings.prediction && tile->visibleFrame.load(std::memory_order_relaxed) != frame;
    if (_settings.prediction)
    {
        // A visible parent traverses every sibling, including those outside the frustum. Those
        // children bypass the recursive prefetch path and still need an up-to-date queue rank.
        const auto radius = tile->bound.r;
        const double squared = _settings.prediction->distanceSquared(tile->bound.center);
        const double range = radius > 0.0 && std::isfinite(radius) ? std::sqrt(squared) / radius : FLT_MAX;
        tile->forecastRange.store(range >= 0.0 && range < FLT_MAX ? static_cast<float>(range) : FLT_MAX,
            std::memory_order_relaxed);
    }
    tile->speculative.store(predicted, std::memory_order_relaxed);
    if (!info.seenOnScreen && tile->lastSurfaceFrame.load() == frame &&
        rv.traversalMask != VSG_SHADOW_CAMERA_TRAVERSAL_MASK)
    {
        info.seenOnScreen = true;
        if (tile->baseDataResolved() && !tile->loadFailed())
        {
            ++counters.firstUseHits;
            if (info.preparedOffscreen) ++counters.usefulPrefetches;
        }
        else
            ++counters.firstUseMisses;
    }

    // A climb can expose a distant sibling before its read completes. Use the existing
    // forecast margin around its culling point, independently of heading. Draw demand
    // bypasses this test. Below the forecast horizon keep residency and finish merges.
    if (!predicted || tile->surface->aboveHorizon(rv, _settings.prefetchMargin.value()))
    {
        // Record demand now. Test the dependency at update, after the last in-flight reads
        // have had the rest of the frame to complete.
        if (tile->needsSubtiles && info.childrenCreator.empty())
            _createChildren.push_back(tile->key);

        if (parent == nullptr)
        {
            // If this is a root tile, and it needs data, queue that up:
            if (info.dataLoader.empty())
            {
                _loadData.emplace_back(tile->key);
            }
        }
        else
        {
            // If this is a non-root tile that needs data, check to make sure the 
            // parent's tile is done loaded before queueing that up.
            auto parent_iter = _tiles.find(parent->key);
            if (parent_iter == _tiles.end())
            {
                // Parent was evicted from the tile cache but the child
                // still references it in the scene graph. This is benign;
                // the parent will be re-registered on its next ping.
            }
            else if (parent_iter->second.dataMerger.available() && info.dataLoader.empty())
            {
                _loadData.push_back(tile->key);
            }
        }
    }

    // Never block on a loader. Pending candidates are rechecked only if still demanded next frame.
    if (!info.dataLoader.empty() && info.dataMerger.empty())
        _mergeData.emplace_back(tile->key);

    // Tile updates are TBD.
    if (tile->needsUpdate)
    {
        _updateData.emplace_back(tile->key);
    }
}

bool
TerrainTilePager::update(std::shared_ptr<TerrainTileFactory> tileFactory, VSGContext vsgcontext)
{
    const BenchmarkScope trace("terrain_pager_update");
    std::unique_lock lock(_mutex, std::defer_lock);
    {
        const BenchmarkScope stage("pager_lock");
        lock.lock();
    }

    auto fs = vsgcontext->viewer()->getFrameStamp();
    auto& io = vsgcontext->io;

    bool changes = !_updateData.empty() || !_loadData.empty();

    //Log::info()
    //    << "Frame " << fs->frameCount << ": "
    //    << "tiles=" << _tracker._list.size()-1 << " "
    //    << "needsSubtiles=" << _loadSubtiles.size() << " "
    //    << "needsLoad=" << _loadData.size() << " "
    //    << "needsMerge=" << _mergeData.size() << std::endl;

    {
        const BenchmarkScope stage("pager_tile_updates");
        // update any tiles that asked for it
        for (auto& key : _updateData)
        {
            auto iter = _tiles.find(key);
            if (iter != _tiles.end())
            {
                if (iter->second.tile->update(fs, io))
                    changes = true;
            }
        }
        _updateData.clear();
    }

    {
        const BenchmarkScope stage("pager_loads");
        // Bound offscreen reads separately. Rendering a previously speculative tile promotes its
        // existing queued read. The forecast pools cannot occupy the foreground loader pool.
        std::size_t pending = 0;
        for (std::size_t i = 0; i < _numPredictedReads; ++i)
        {
            const auto iter = _tiles.find(_predictedReads[i]);
            if (iter != _tiles.end() && iter->second.dataLoader.working())
                _predictedReads[pending++] = iter->first;
        }
        _numPredictedReads = pending;
        std::array<PrefetchCandidate, std::tuple_size_v<decltype(_predictedReads)>> candidates{};
        const auto limit = _predictedReads.size() - _numPredictedReads;
        for (auto& key : _loadData)
        {
            auto iter = _tiles.find(key);
            if (iter != _tiles.end())
            {
                auto& info = iter->second;
                if (!info.dataLoader.empty()) continue;
                if (info.tile->speculative.load(std::memory_order_relaxed))
                {
                    if (tileFactory->allowPrediction && _settings.prediction)
                        offerPrefetch(candidates, limit, info, *_settings.prediction);
                    continue;
                }
                requestLoadData(info, io, tileFactory, vsgcontext);
                // Immediate hits and empty ancestors may resolve before the merge pass below.
                // Keep descriptor publication metered and never wait for the worker here.
                _mergeData.push_back(key);
            }

            changes = true;
        }
        for (const auto& candidate : candidates)
        {
            if (!candidate.info) break;
            auto& info = *candidate.info;
            _predictedReads[_numPredictedReads++] = info.tile->key;
            requestLoadData(info, io, tileFactory, vsgcontext);
            changes = true;
        }
        _loadData.clear();
    }

    {
        const BenchmarkScope stage("pager_merges");
        // Resolve empty layers before admitting child jobs. A non-empty layer still has to publish
        // its descriptors on the metered update queue before a child may inherit them.
        for (const auto& key : _mergeData)
        {
            auto iter = _tiles.find(key);
            if (iter == _tiles.end() || !iter->second.dataLoader.available()) continue;
            requestMergeData(iter->second, io, tileFactory, vsgcontext);
            changes = true;
        }
        _mergeData.clear();
    }

    {
        const BenchmarkScope stage("pager_children");
        // Do not let speculative quads fill the shared pool or the update queue after a large jump.
        // Count only jobs still owned by this pager. Actual visible demand bypasses both restrictions.
        std::size_t pending = 0;
        for (std::size_t i = 0; i < _numPredictedJobs; ++i)
        {
            const auto iter = _tiles.find(_predictedJobs[i]);
            if (iter != _tiles.end() && iter->second.childrenCreator.working())
                _predictedJobs[pending++] = iter->first;
        }
        _numPredictedJobs = pending;
        std::array<PrefetchCandidate, 8> candidates{};
        const auto limit = std::min(candidates.size(), _predictedJobs.size() - _numPredictedJobs);
        for (auto& key : _createChildren)
        {
            auto iter = _tiles.find(key);
            if (iter != _tiles.end())
            {
                auto& info = iter->second;
                if (!info.dataMerger.available() || !info.childrenCreator.empty()) continue;
                if (_settings.prediction && info.tile->subdivisionFrame.load() != _vectorDemandFrame)
                {
                    if (!tileFactory->allowPrediction || !offerPrefetch(candidates, limit, info, *_settings.prediction))
                        ++counters.deferredQuads;
                    continue;
                }
                requestCreateChildren(info, tileFactory, vsgcontext);
                info.tile->needsSubtiles = false;
                changes = true;
            }
        }
        for (const auto& candidate : candidates)
        {
            if (!candidate.info) break;
            auto& info = *candidate.info;
            _predictedJobs[_numPredictedJobs++] = info.tile->key;
            ++counters.predictedQuads;
            requestCreateChildren(info, tileFactory, vsgcontext);
            info.tile->needsSubtiles = false;
            changes = true;
        }
        _createChildren.clear();
    }

    {
        const BenchmarkScope stage("pager_prefetch_vectors");
        if (!changes)
            prefetchNearby(*tileFactory, vsgcontext);
        changes = updateVectors(tileFactory, vsgcontext) || changes;
    }

    // Flush unused tiles (i.e., tiles that failed to ping) out of the system.
    // Sibling pings keep a quad live as a unit. Idle updates leave the cache alone.
    if (fs->frameCount > _lastUpdate)
    {
        const BenchmarkScope stage("pager_retire");
        std::vector<vsg::ref_ptr<vsg::Node>> detached;
        const auto dispose = [&](TerrainTileNode* tile)
        {
            if (!tile->doNotExpire)
            {
                auto key = tile->key;
                auto parent_iter = _tiles.find(key.createParentKey());
                if (parent_iter != _tiles.end())
                {
                    auto parent = parent_iter->second.tile;
                    if (parent && parent->subtilesExist() && parent->subTile(key.getQuadrant()) == tile)
                    {
                        detached.push_back(parent->children[1]);
                        parent->children.resize(1);
                        parent_iter->second.childrenCreator.reset();
                        parent->subtilesLoader.reset();
                        parent->needsSubtiles = false;
                        _host->activity().onTileBoundsChanged.fire(parent->key);
                    }
                }
                counters.retiredTiles += _tiles.erase(key);
                return true;
            }
            return false;
        };

        // Spread camera jumps across frames instead of queuing the whole old view for one release.
        // Keep retiring at least a quarter of the excess under sustained pressure. Any descendants
        // of a detached quad must still leave the registry together before the next record traversal.
        const auto cache = _settings.tileCacheSize.value_or(0u);
        const auto excess = _tracker._size > cache ? _tracker._size - cache : 0u;
        _tracker.flush(std::max(32u, excess / 4u), cache, dispose);

        // Remove the other retired nodes after flush has finished iterating the tracker.
        // A later request for the same key must not see an orphan's loading state.
        const auto forget = [&](auto&& recurse, vsg::Node& node) -> void
        {
            for (const auto& child : static_cast<vsg::QuadGroup&>(node).children)
            {
                auto& tile = static_cast<TerrainTileNode&>(*child);
                const auto iter = _tiles.find(tile.key);
                if (iter != _tiles.end() && iter->second.tile.get() == &tile)
                {
                    _tracker.erase(iter->second.trackerToken);
                    _tiles.erase(iter);
                    ++counters.retiredTiles;
                }
                if (tile.subtilesExist())
                    recurse(recurse, *tile.children[1]);
            }
        };
        for (auto& quad : detached)
        {
            forget(forget, *quad);
            vsgcontext->dispose(quad);
        }
    }

    // synchronize
    _lastUpdate = fs->frameCount;

    return changes;
}

vsg::ref_ptr<TerrainTileNode>
TerrainTilePager::getTile(const TileKey& key) const
{
    std::scoped_lock lock(_mutex);
    auto iter = _tiles.find(key);
    return
        iter != _tiles.end() ? iter->second.tile :
        vsg::ref_ptr<TerrainTileNode>(nullptr);
}

void
TerrainTilePager::requestCreateChildren(TileInfo& info, std::shared_ptr<TerrainTileFactory> tileFactory, VSGContext vsgcontext) const
{
    ROCKY_SOFT_ASSERT_AND_RETURN(info.tile && tileFactory, void());

    // make sure we're not already working on it
    if (!info.childrenCreator.empty())
        return;

    RP_DEBUG("requestLoadSubtiles -> {}", info.tile->key.str());

    std::weak_ptr<TerrainTileFactory> weak_tileFactory(tileFactory);
    vsg::observer_ptr<TerrainTileNode> weak_parent(info.tile);

    // function that will create all 4 children and compile them
    auto create_children = [weak_tileFactory, weak_parent, vsgcontext](Cancelable& p) -> vsg::ref_ptr<vsg::Node>
    {
        vsg::ref_ptr<vsg::Node> result;

        auto tileFactory = weak_tileFactory.lock();
        if (!tileFactory) return result;

        auto parent = weak_parent.ref_ptr();
        if (!parent) return result;

        auto quad = vsg::QuadGroup::create();

        for (unsigned quadrant = 0; quadrant < 4; ++quadrant)
        {
            if (p.canceled())
                return result;

            TileKey childkey = parent->key.createChildKey(quadrant);

            auto tile = tileFactory->createTile(childkey, parent, vsgcontext);

            if (!tile)
            {
                vsgcontext->dispose(quad);
                return {};
            }

            quad->children[quadrant] = tile;
        }

        // assign the result once all 4 children are added
        result = quad;

        if (result)
        {
            auto cr = compileTerrainGeometry(result, vsgcontext);
            if (cr.result != VK_SUCCESS)
            {
                Log()->warn("TerrainTilePager: children of {} failed to compile ({}): {}",
                    parent->key.str(), cr.result, cr.message);
                vsgcontext->dispose(result);
                return {};
            }

            vsgcontext->onNextUpdate([result, weak_parent, weak_tileFactory](VSGContext vsgcontext)
                {
                    const auto parent = weak_parent.ref_ptr();
                    const auto factory = weak_tileFactory.lock();
                    if (parent && factory && factory->host->tiles().getTile(parent->key) == parent)
                    {
                        parent->addChild(result);
                        factory->host->activity().onTileBoundsChanged.fire(parent->key);
                        vsgcontext->requestFrame();
                    }
                    else
                        vsgcontext->dispose(result);
                });

            vsgcontext->requestFrame();
        }

        return result;
    };

    // a callback that will return the loading priority of a tile
    auto priority_func = [weak_parent, predictive = _settings.prediction.has_value()]() -> float
    {
        auto tile = weak_parent.ref_ptr();
        return tile ? tile->pagingPriority(predictive, true) : -FLT_MAX;
    };

    auto& jobs = vsgcontext->io.services().jobs;

    const auto& parentKey = info.tile->key;
    BenchmarkScope::tile("tile_split", tileFactory->updateGroup, parentKey.level, parentKey.x, parentKey.y);
    info.childrenCreator = jobs.dispatch(
        create_children,
        jobs::context {
            "create child " + info.tile->key.str(),
            jobs.get_pool(tileFactory->loadSchedulerName),
            priority_func,
            nullptr
        });
}

void
TerrainTilePager::requestLoadData(TileInfo& info, const IOOptions& in_io,
    std::shared_ptr<TerrainTileFactory> tileFactory, VSGContext vsgcontext) const
{
    ROCKY_SOFT_ASSERT_AND_RETURN(info.tile, void());

    // make sure we're not already working on it
    if (info.dataLoader.working() || info.dataLoader.available())
    {
        return;
    }

    auto key = info.tile->key;
    auto tile = info.tile;

    RP_DEBUG("requestLoadData -> {}", key.str());

    IOOptions io(in_io);
    const bool predicted = tile->speculative.load(std::memory_order_relaxed);

    auto load = [key, tile, tileFactory, io, vsgcontext, predicted](Cancelable& p) -> LoadResult
    {
        if (p.canceled())
            return {};

        TerrainTileModelFactory factory;
        factory.compositeColorLayers = true;

        const bool offscreen = predicted && tile->speculative.load(std::memory_order_relaxed);
        BenchmarkScope::tile("tile_start", tileFactory->updateGroup, key.level, key.x, key.y);
        auto dataModel = [&]() {
            BenchmarkScope profile("terrain_read_and_assemble");
            auto options = io.with(p);
            if (offscreen)
            {
                options.speculativeTileRead = true;
                options.maxNetworkAttempts = 1;
            }
            return factory.createTileModel(tileFactory->map.get(), key, options);
        }();

        BenchmarkScope::tile("tile_assembled", tileFactory->updateGroup, key.level, key.x, key.y);
        LoadResult result{false, dataModel.elevation.failed, offscreen};
        if (!dataModel.empty())
        {
            std::scoped_lock lock(tile->renderModelMutex);
            BenchmarkScope profile("terrain_prepare_resources");
            auto newRenderModel = tileFactory->state->tryUpdateRenderModel(tile->key, tile->renderModel, dataModel, vsgcontext);

            if (newRenderModel.failed())
            {
                vsgcontext->requestFrame();
                result.failed = true;
                return result;
            }

            tile->renderModel = newRenderModel.release();

            result.publish = true;
        }

        // Even a parent with no local data may now release a waiting visible child quad.
        vsgcontext->requestFrame();
        return result;
    };

    // The queued load already owns the tile. Read its atomic range directly during each queue scan,
    // avoiding an observer lock and reference-count round trip per candidate under the scheduler mutex.
    // Cancellation still follows the job's promise, independently of the tile reference.
    auto priority_func = [tile, predictive = _settings.prediction.has_value()]() -> float
    {
        return tile->pagingPriority(predictive);
    };

    auto& jobs = vsgcontext->io.services().jobs;

    // Slow projected chart overview reads must not occupy both all-azimuth terrain workers.
    // Reuse the one existing cartography worker. Foreground demand keeps its normal pool.
    const auto pool = !predicted ? jobs.get_pool(tileFactory->loadSchedulerName) :
        tileFactory->renderingSRS.isProjected() ? jobs.get_pool("rocky::cartography_prefetch", 1u) :
        jobs.get_pool("rocky::terrain_prefetch", 2u);
    BenchmarkScope::tile(predicted ? "tile_predict" : "tile_demand", tileFactory->updateGroup, key.level, key.x, key.y);
    info.dataLoader = jobs.dispatch(load, jobs::context{"load data " + key.str(), pool, priority_func, nullptr});
}

void
TerrainTilePager::requestMergeData(TileInfo& info, const IOOptions& in_io,
    std::shared_ptr<TerrainTileFactory> tileFactory, VSGContext vsgcontext) const
{
    ROCKY_SOFT_ASSERT_AND_RETURN(info.tile, void());

    // make sure we're not already working on it
    if (info.dataMerger.working() || info.dataMerger.available())
    {
        return;
    }

    auto key = info.tile->key;

    // if the loader didn't load anything, we're done.
    const auto loaded = info.dataLoader.value();
    info.preparedOffscreen = loaded.preparedOffscreen;
    info.tile->_loadFailed = loaded.failed;
    BenchmarkScope::tile(loaded.failed ? "tile_failure" : "tile_merge", tileFactory->updateGroup, key.level, key.x, key.y);
    if (!loaded.publish)
    {
        info.tile->_baseDataResolved = true;
        info.dataMerger.resolve(true);
        return;
    }

    // operation to dispose of the old state command and replace it with a new one:
    std::weak_ptr<TerrainTileFactory> weak_tileFactory(tileFactory);

    vsg::observer_ptr<TerrainTileNode> weak_tile(info.tile);
    auto merge = [key, weak_tileFactory, weak_tile, vsgcontext](Cancelable& c) -> bool
    {
        BenchmarkScope profile("terrain_publish");
        if (c.canceled()) return false;
        auto tileFactory = weak_tileFactory.lock();
        if (!tileFactory) return false;

        auto tile = tileFactory->host->tiles().getTile(key);
        if (tile && tile == weak_tile.ref_ptr())
        {
            {
                // Serialize publication with worker-side base-data updates and parent inheritance.
                std::scoped_lock lock(tile->renderModelMutex);
                // get rid of old state:
                for (auto c : tile->stategroup->stateCommands)
                    vsgcontext->dispose(c);

                // set new ones:
                tile->stategroup->stateCommands = {
                    tile->renderModel.descriptors.bind
                };

                // Update the surface proxy with the new elevation data.
                tile->surface->setElevation(
                    tile->renderModel.elevation.image,
                    tile->renderModel.elevation.matrix);

                // Keep the tile's LOD/culling sphere synchronized with the
                // elevation-aware bounds recomputed by SurfaceNode::setElevation().
                tile->bound = tile->surface->recomputeBound();
                tile->_elevationFilled = tile->renderModel.elevationFilled;
                tile->_elevationResampled = tile->renderModel.elevationResampled;
                tile->_baseDataResolved = true;
            }

            BenchmarkScope::tile("tile_published", tileFactory->updateGroup, key.level, key.x, key.y);
            // The latest record explicitly requested this visible quad. The parent is now published
            // and unlocked, so start geometry immediately. Offscreen requests retain the pager quotas.
            auto& pager = tileFactory->host->tiles();
            if (tile->needsSubtiles && tile->subdivisionFrame.load() == pager._vectorDemandFrame)
            {
                std::scoped_lock lock(pager._mutex);
                auto iter = pager._tiles.find(key);
                if (iter != pager._tiles.end() && iter->second.tile == tile && iter->second.childrenCreator.empty())
                {
                    pager.requestCreateChildren(iter->second, tileFactory, vsgcontext);
                    tile->needsSubtiles = false;
                }
            }

            // notify the activity interface
            tileFactory->host->activity().onTileLoaded.fire(key);
            tileFactory->host->activity().onTileBoundsChanged.fire(key);

            vsgcontext->requestFrame();
            return true;
        }
        return false;
    };

    auto merge_operation = PromiseOperation<bool>::create(merge);
    info.dataMerger = merge_operation->future();

    auto priority_func = [weak_tile, predictive = _settings.prediction.has_value()]() -> float
    {
        auto tile = weak_tile.ref_ptr();
        return tile ? tile->pagingPriority(predictive) : -FLT_MAX;
    };

    vsgcontext->scheduleMeteredUpdate(merge_operation, priority_func, tileFactory->updateGroup);
}

void TerrainTilePager::prefetchNearby(const TerrainTileFactory& factory, VSGContext context)
{
    const auto now = std::chrono::steady_clock::now();
    const auto frame = context->viewer()->getFrameStamp()->frameCount;
    if (!_settings.prefetchNearby || !context->io.services().cartographyCache || _prefetch.working() ||
        now < _nextPrefetch || frame > _vectorDemandFrame + 1u)
        return;
    _nextPrefetch = now + std::chrono::milliseconds(125);

    // Work around the nearest drawn leaf and leave paging slots free for visible geometry.
    const TerrainTileNode* nearest = nullptr;
    for (const auto& visible : _vectorDemand)
    {
        const auto i = _tiles.find(visible);
        if (i == _tiles.end() || i->second.dataLoader.working() || visible.level < 2)
            continue;
        const auto& tile = i->second.tile;
        if (!nearest || tile->lastTraversalRange < nearest->lastTraversalRange)
            nearest = tile.get();
    }
    if (!nearest)
        return;

    const auto mayPrefetch = [](auto layer) { return layer->isOpen() && layer->prefetch.value(); };
    auto images = factory.map->layers<ImageLayer>(mayPrefetch);
    const auto vectors = factory.map->layers<VectorTileLayer>(mayPrefetch);
    if (images.empty() && vectors.empty())
        return;
    std::size_t signature = 0;
    const auto includeRevision = [&signature](const auto& layer) {
        detail::hashCombine(signature, layer->uid());
        detail::hashCombine(signature, layer->revision());
    };
    for (const auto& layer : images) includeRevision(layer);
    for (const auto& layer : vectors)
    {
        includeRevision(layer);
        if (factory.vectorStyleZoom)
            if (const auto zoom = layer->viewStyleZoom(*factory.vectorStyleZoom))
                detail::hashCombine(signature, std::hash<double>{}(*zoom));
    }
    auto anchor = nearest->key;
    if (_settings.prediction)
    {
        const GeoPoint forecast(factory.renderingSRS, _settings.prediction->endpoint());
        const auto candidate = TileKey::createTileKeyContainingPoint(forecast, anchor.level, anchor.profile);
        if (candidate.valid()) anchor = candidate;
    }
    if (_prefetchAnchor != anchor || _prefetchSignature != signature)
    {
        _prefetchAnchor = anchor;
        _prefetchSignature = signature;
        _prefetchStep = 0;
    }
    // Look past the currently rendered footprint. Its immediate neighbors are often already demanded.
    static const auto offsets = [] {
        std::vector<std::pair<int, int>> ring;
        for (int y = -3; y <= 3; ++y)
            for (int x = -3; x <= 3; ++x)
                ring.emplace_back(x, y);
        std::stable_sort(ring.begin(), ring.end(), [](const auto& a, const auto& b) {
            return a.first * a.first + a.second * a.second < b.first * b.first + b.second * b.second;
        });
        return ring;
    }();
    TileKey key;
    const auto high = _prefetchAnchor.profile.numTiles(_prefetchAnchor.level).y;
    while (_prefetchStep < offsets.size())
    {
        const auto [x, y] = offsets[_prefetchStep++];
        const auto row = std::int64_t(_prefetchAnchor.y) + y;
        if (row < 0 || row >= high) continue;
        auto candidate = _prefetchAnchor.createNeighborKey(x, y);
        const auto i = _tiles.find(candidate);
        if (i != _tiles.end() && !i->second.dataLoader.empty()) continue;
        key = std::move(candidate);
        break;
    }
    if (!key.valid())
        return;
    std::vector<std::pair<ImageLayer::Ptr, TileKey>> imageRequests;
    for (const auto& layer : images)
    {
        auto best = layer->bestAvailableTileKey(key);
        if (best.valid())
            imageRequests.emplace_back(layer, std::move(best));
    }
    auto vectorRequests = terrainVectorRequest(*factory.map, key, factory.vectorStyleZoom).sources;
    vectorRequests.erase(std::remove_if(vectorRequests.begin(), vectorRequests.end(),
        [&](const auto& source) { return !mayPrefetch(source.layer); }), vectorRequests.end());
    if (imageRequests.empty() && vectorRequests.empty())
        return;

    auto& jobs = context->io.services().jobs;
    auto pool = jobs.get_pool("rocky::cartography_prefetch", 1u);
    pool->set_concurrency(1);
    IOOptions options = context->io;
    options.speculativeTileRead = true;
    options.maxNetworkAttempts = 1;
    _prefetch = jobs.dispatch(
        [options, images = std::move(imageRequests), vectors = std::move(vectorRequests)](Cancelable& job) {
            const auto io = options.with(job);
            for (const auto& [layer, key] : images)
            {
                if (job.canceled()) return false;
                static_cast<void>(layer->createTile(key, io));
            }
            for (const auto& source : vectors)
            {
                if (job.canceled()) return false;
                if (source.layer->revision() == source.revision)
                    static_cast<void>(source.layer->createSharedTile(source.key, io, source.styleZoom));
            }
            return !job.canceled();
        },
        // An opportunistic read must yield to all admitted tile work, including promoted chart reads.
        jobs::context{ "prefetch " + key.str(), pool, [] { return -FLT_MAX; }, nullptr });
}

bool TerrainTilePager::updateVectors(std::shared_ptr<TerrainTileFactory> factory, VSGContext context)
{
#ifndef ROCKY_HAS_SLUGHORN
    _vectorDemand.clear();
    return false;
#else
    if (factory->map->layers<VectorTileLayer>().empty())
    {
        _vectorDemand.clear();
        return false;
    }
    const auto frame = context->viewer()->getFrameStamp()->frameCount;
    // A main view that stopped traversing this terrain must eventually release its demand.
    if (frame > _vectorDemandFrame + 1u) _vectorDemand.clear();
    std::sort(_vectorDemand.begin(), _vectorDemand.end());
    _vectorDemand.erase(std::unique(_vectorDemand.begin(), _vectorDemand.end()), _vectorDemand.end());
    auto& jobs = context->io.services().jobs;
    auto pool = jobs.get_pool(factory->loadSchedulerName);
    auto device = context->device();
    const auto limit = device ? device->getPhysicalDevice()->getProperties().limits.maxImageDimension2D : 0u;
    bool changed = false;

    // Reset stale tile publications before the metered queue can install obsolete artwork.
    // Cached, invisible tiles retain their last good resource but produce no new vector work.
    for (auto& entry : _tiles)
    {
        if (!std::binary_search(_vectorDemand.begin(), _vectorDemand.end(), entry.first))
        {
            if (!entry.second.vectorPreparation.empty()) entry.second.vectorPreparation.reset();
            if (!entry.second.vectorMerger.empty()) entry.second.vectorMerger.reset();
            entry.second.vectorRequest.reset();
        }
    }
    for (auto& entry : _vectorLoads) entry.second.priority->store(-FLT_MAX);

    for (const auto& key : _vectorDemand)
    {
        auto found = _tiles.find(key);
        if (found == _tiles.end()) continue;
        auto& info = found->second;
        auto tile = info.tile;
        const auto request = terrainVectorRequest(*factory->map, key, factory->vectorStyleZoom);
        const auto identity = std::make_pair(request.key, request.signature);
        if (info.vectorRequest != identity)
        {
            info.vectorPreparation.reset();
            info.vectorMerger.reset();
            info.failedVectorPublication.reset();
            info.vectorRequest = identity;
        }
        TerrainTileRenderModel current;
        {
            std::scoped_lock lock(tile->renderModelMutex);
            current = tile->renderModel;
        }
        if (request.sources.empty() && !current.vectors) continue;
        const bool upToDate = current.vectors && current.vectors->key == request.key &&
            current.vectors->signature == request.signature;
        auto cached = _vectorLoads.find(identity);
        if (cached != _vectorLoads.end()) cached->second.lastUsed = frame;
        if (upToDate)
        {
            if (!info.vectorPreparation.empty()) info.vectorPreparation.reset();
            if (!info.vectorMerger.empty()) info.vectorMerger.reset();
            continue;
        }
        if (info.failedVectorPublication == identity) continue;

        auto& load = _vectorLoads[identity];
        load.lastUsed = frame;
        const float priority = _settings.prediction ? tile->pagingPriority(true) :
            -(std::sqrt(tile->lastTraversalRange.load()) * std::max(1u, key.level));
        load.priority->store(std::max(load.priority->load(), priority));
        if (load.future.empty())
        {
            auto io = context->io;
            auto getPriority = [weak = std::weak_ptr<std::atomic<float>>(load.priority)]() {
                auto p = weak.lock(); return p ? p->load() : -FLT_MAX;
            };
            load.future = jobs.dispatch([request, io, limit, context](Cancelable& cancel)
                -> Result<vsg::ref_ptr<TerrainVectorTexture>>
                {
                    BenchmarkScope profile("terrain_vector_build");
                    auto result = buildTerrainVectorTexture(request, io.with(cancel), limit);
                    context->requestFrame();
                    return result;
                }, jobs::context{ "terrain vectors " + request.key.str(), pool, getPriority, nullptr });
        }
        if (!load.future.available()) continue;
        const auto& result = load.future.value();
        if (result.failed())
        {
            if (!load.reportedFailure)
            {
                Log()->warn("Terrain vectors {}: {}", request.key.str(), result.error().message);
                load.reportedFailure = true;
            }
            continue;
        }

        // Compile a snapshot on a terrain worker, alongside imagery/elevation loading.
        // No scene mutation or lengthy Vulkan compilation takes place in updateVectors.
        vsg::observer_ptr<TerrainTileNode> weakTile(tile);
        auto getPriority = [weakTile, predictive = _settings.prediction.has_value()]() {
            auto t = weakTile.ref_ptr();
            if (t && predictive) return t->pagingPriority(true);
            return t ? -(std::sqrt(t->lastTraversalRange.load()) * std::max(1u, t->key.level)) : -FLT_MAX;
        };
        if (info.vectorPreparation.empty())
        {
            auto resource = result.value();
            auto state = factory->state;
            info.vectorPreparation = jobs.dispatch([key, current, resource, state, context](Cancelable& cancel)
                -> std::shared_ptr<VectorPublication>
                {
                    if (cancel.canceled()) return {};
                    auto publication = std::make_shared<VectorPublication>();
                    publication->context = context;
                    publication->base = current.descriptors.bind;
                    BenchmarkScope profile("terrain_vector_prepare_resources");
                    auto updated = state->tryUpdateRenderModel(key, current, {}, context, resource);
                    if (updated.ok()) publication->model = updated.release();
                    else Log()->warn("Terrain vector publication {}: {}", key.str(), updated.error().message);
                    context->requestFrame();
                    return cancel.canceled() ? nullptr : publication;
                }, jobs::context{ "prepare terrain vectors " + key.str(), pool, getPriority, nullptr });
        }
        if (!info.vectorPreparation.available()) continue;
        auto publication = info.vectorPreparation.value();
        if (!publication || !publication->model)
        {
            info.failedVectorPublication = identity;
            info.vectorPreparation.reset();
            continue;
        }
        if (info.vectorMerger.available())
        {
            // An imagery update won the race. Rebase the vector descriptor snapshot on its latest model.
            if (!info.vectorMerger.value())
            {
                info.vectorPreparation.reset();
                info.vectorMerger.reset();
                context->requestFrame();
            }
            continue;
        }
        if (!info.vectorMerger.empty()) continue;
        std::weak_ptr<TerrainTileFactory> weakFactory(factory);
        auto merge = [weakTile, weakFactory, publication, context](Cancelable& cancel) -> bool
        {
            if (cancel.canceled()) return false;
            auto tile = weakTile.ref_ptr();
            auto factory = weakFactory.lock();
            if (!tile || !factory || factory->host->tiles().getTile(tile->key) != tile) return false;
            std::scoped_lock lock(tile->renderModelMutex);
            if (tile->renderModel.descriptors.bind != publication->base) return false;
            BenchmarkScope profile("terrain_vector_publish");
            for (auto& command : tile->stategroup->stateCommands) context->dispose(command);
            tile->renderModel = *publication->model;
            tile->stategroup->stateCommands = { tile->renderModel.descriptors.bind };
            context->requestFrame();
            return true;
        };
        auto operation = PromiseOperation<bool>::create(merge);
        info.vectorMerger = operation->future();
        context->scheduleMeteredUpdate(operation, getPriority, factory->updateGroup);
        context->requestFrame();
        changed = true;
    }
    // This is a sharing table for current terrain demand, not a second resident cache.
    // Releasing its last future cooperatively cancels obsolete work on the terrain loader.
    for (auto i = _vectorLoads.begin(); i != _vectorLoads.end(); )
        if (i->second.lastUsed != frame) i = _vectorLoads.erase(i);
        else ++i;
    return changed;
#endif
}
