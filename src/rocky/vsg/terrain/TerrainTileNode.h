/**
 * rocky c++
 * Copyright 2025 Pelican Mapping
 * MIT License
 */
#pragma once

#include <rocky/vsg/Common.h>
#include <rocky/vsg/terrain/TerrainState.h>
#include <rocky/vsg/terrain/SurfaceNode.h>
#include <rocky/Threading.h>
#include <rocky/TileKey.h>

namespace ROCKY_NAMESPACE
{
    class CreateTileManifest;
    class TerrainTileFactory;
    class TerrainSettings;
    class TerrainTileHost;

    /**
     * TileNode represents a single tile. TileNode has 5 children:
     * one SurfaceNode that renders the actual tile content under a MatrixTransform;
     * and four TileNodes representing the LOD+1 quadtree tiles under this tile.
     */
    class ROCKY_EXPORT TerrainTileNode : public vsg::Inherit<vsg::CullGroup, TerrainTileNode>
    {
    public:
        TileKey key;
        bool doNotExpire = false;
        Revision revision = 0;
        TerrainTileRenderModel renderModel;
        mutable std::mutex renderModelMutex; // serializes parent inheritance with vector publication
        vsg::ref_ptr<SurfaceNode> surface;
        vsg::ref_ptr<vsg::StateGroup> stategroup;
        
        mutable jobs::future<bool> subtilesLoader;
        mutable std::atomic<uint64_t> lastTraversalFrame = { 0 };
        //! Last main-view frame that actually drew this surface (not a cached parent or culled sibling).
        mutable std::atomic<uint64_t> lastSurfaceFrame = { UINT64_MAX };
        mutable std::atomic<vsg::time_point> lastTraversalTime;
        mutable std::atomic<float> lastTraversalRange = { FLT_MAX };

        //! True once the pager has resolved and published this tile's initial payload or its absence.
        bool baseDataResolved() const noexcept { return _baseDataResolved; }

        //! These flags describe the published surface. Read during record, never from a load worker.
        bool loadFailed() const noexcept { return _loadFailed; }
        //! Union of native source masks for this tile footprint, zero when unavailable.
        std::uint32_t nativeQuality() const noexcept { return _nativeQuality; }
        //! Whether every native post in the footprint is available, independent of visible imagery.
        bool nativeComplete() const noexcept { return _nativeComplete; }
        //! Whether a lower layer supplied any elevation in this texture.
        bool elevationFilled() const noexcept { return _elevationFilled; }
        //! Whether gap filling used a coarser tile.
        bool elevationResampled() const noexcept { return _elevationResampled; }

        //! Update this node (placeholder).
        //! @return true if any changes occur.
        bool update(const vsg::FrameStamp*, const IOOptions&) { return false; }

    public:
        //! Customized cull traversal
        void accept(vsg::RecordTraversal& visitor) const override;

        //! Visits resident leaf surfaces, rejecting intersection rays outside their elevation-aware bounds.
        //! Ancestor surface bounds cannot safely reject descendants with different elevation data.
        void accept(vsg::ConstVisitor& visitor) const override;
        
    protected:

        mutable std::atomic<bool> needsSubtiles{ false };
        mutable std::atomic<std::uint64_t> subdivisionFrame{ UINT64_MAX };
        mutable std::atomic<std::uint64_t> visibleFrame{ UINT64_MAX };
        mutable std::atomic<bool> speculative{ false };
        //! Distance to the forecast segment in tile radii. Refreshed for all siblings during record.
        mutable std::atomic<float> forecastRange{ FLT_MAX };

        //! Re-evaluate queued jobs after each traversal. A demand in any view promotes the same job.
        float pagingPriority(bool predictive = false, bool subdivision = false) const noexcept
        {
            const bool predicted = predictive && (speculative.load(std::memory_order_relaxed) ||
                (subdivision && subdivisionFrame.load(std::memory_order_relaxed) !=
                    lastTraversalFrame.load(std::memory_order_relaxed)));
            if (predicted)
            {
                // Approximate the admission order in the worker queue. Sorting by level here can starve
                // already admitted nearby tiles as new coarse dependencies keep arriving.
                const float range = forecastRange.load(std::memory_order_relaxed);
                return -10000000.0f - 10000.0f * std::min(range, 1000.0f);
            }
            const float distance = lastTraversalRange.load(std::memory_order_relaxed);
            if (!predictive)
                return -std::sqrt(distance) * key.level;

            // A distant ancestor can block an entire branch while the closest tiles keep
            // refining. Within each visibility class advance coarse levels first, then range.
            // One level uses the ordinary priority cost at 10 km. Keep speculative jobs in
            // their own low band even when sharing queues with non-predictive maps.
            constexpr float distanceScale = 10000.0f;
            const float range = std::isfinite(distance) && distance >= 0.0f ?
                distance / (distance + distanceScale) : 1.0f;
            return -std::sqrt(distanceScale) * (static_cast<float>(key.level) + range);
        }
        mutable bool needsUpdate = false;
        TerrainTileHost* host = nullptr;

        // set the tile's render model equal to the specified parent's
        // render model, and then apply a scale bias matrix so it
        // inherits the textures.
        void inheritFrom(vsg::ref_ptr<TerrainTileNode> parent);

    private:

        //! Record-thread traversal of speculative descendants. Never emits geometry or readiness samples.
        void prefetch(vsg::RecordTraversal&) const;

        //! Default frustum margin when no independent motion prediction is supplied.
        bool insideCameraMargin(vsg::RecordTraversal&) const;

        //! Whether child tiles are present
        inline bool subtilesExist() const
        {
            return children.size() >= 2;
        }

        //! access to subtiles. Make sure they exist before calling this.
        inline TerrainTileNode* subTile(unsigned i) const
        {
            return static_cast<TerrainTileNode*>(
                static_cast<vsg::QuadGroup*>(children[1].get())->children[i].get());
        }

        bool _baseDataResolved = false; // Written during update, read during record.

        std::uint32_t _nativeQuality = 0;
        bool _nativeComplete = false;
        // Set once before publication. The render model itself can be replaced concurrently on a loader.
        bool _straddlesBoundary = false;
        bool _loadFailed = false;
        bool _elevationFilled = false;
        bool _elevationResampled = false;

        friend class TerrainTileFactory;
        friend class TerrainTilePager;
    };
}

EVSG_type_name(rocky::TerrainTileNode)
