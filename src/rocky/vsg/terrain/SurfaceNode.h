/**
 * rocky c++
 * Copyright 2023 Pelican Mapping
 * MIT License
 */
#pragma once

#include <rocky/vsg/Common.h>
#include <rocky/Image.h>
#include <rocky/SRS.h>
#include <rocky/TileKey.h>
#include <rocky/Horizon.h>
#include <rocky/Rendering.h>

namespace ROCKY_NAMESPACE
{
    /**
     * SurfaceNode holds the geometry and transform information
     * for one terrain tile surface.
     */
    class ROCKY_EXPORT SurfaceNode : public vsg::Inherit<vsg::MatrixTransform, SurfaceNode>
    {
    public:
        SurfaceNode(const TileKey& tilekey, const SRS& worldSRS);

        //! Update the elevation raster associated with this tile
        void setElevation(Image::Ptr raster, const glm::fmat4& scaleBias);

        //! Elevation raster representing this surface
        std::shared_ptr<Image> getElevationRaster() const {
            return _elevationRaster;
        }

        //! Elevation matrix representing to this surface
        const glm::fmat4& getElevationMatrix() const {
            return _elevationMatrix;
        }
        
        //! World-space visibility check (includes bounding box
        //! and horizon checks)
        inline bool isVisible(vsg::RecordTraversal& rv) const;

        //! Test a terrain proxy against the current view's horizon, independent of its heading.
        //! Use during record traversal only. Missing horizon information cannot exclude a tile.
        //! A positive margin in world metres is for predictive reads only. Draw culling uses zero.
        inline bool aboveHorizon(vsg::RecordTraversal& rv, double margin = 0.0) const;

        //! Force a recompute of the bounding box and culling information
        const vsg::dsphere& recomputeBound();

        vsg::dsphere worldBoundingSphere;
        vsg::dbox localbbox;

    public:

        inline void traverse(vsg::ConstVisitor& v) const override
        {
            if (_proxyGeom)
            {
                if (auto i = v.cast<vsg::Intersector>())
                {                    
                    i->apply(*_proxyGeom);
                    return;
                }
            }
            Inherit::traverse(v);
        }

    protected:

        TileKey _tilekey;
        int _lastFramePassedCull = 0;
        std::shared_ptr<Image> _elevationRaster;
        glm::fmat4 _elevationMatrix;
        std::vector<vsg::dvec3> _worldPoints;
        bool _boundsDirty = true;
        std::optional<vsg::dvec3> _horizonCullingPoint;
        vsg::ref_ptr<vsg::Geometry> _proxyGeom;
        vsg::ref_ptr<vsg::vec3Array> _proxyVerts;
        // Reserved to preserve the exported class layout until the next ABI change.
        ViewLocal<Horizon>* _reservedHorizon = nullptr;
    };


    inline bool SurfaceNode::isVisible(vsg::RecordTraversal& rv) const
    {
        auto* state = rv.getState();

        if (_worldPoints.size() < 8)
            return false;

        // bounding box visibility check; this is much tighter than the bounding sphere.
        // state->_frustumStack.top() contains the frustum in world coordinates.
        // https://github.com/vsg-dev/VulkanSceneGraph/blob/master/include/vsg/vk/State.h#L267
        // The first 8 points in _worldPoints are the 8 corners of the bounding box
        // in world coordinates.
        // Note: POLYTOPE_SIZE is defined in vsg plane.h
        auto& frustum = state->_frustumStack.top();
        int p;
        for (int f = 0; f < POLYTOPE_SIZE; ++f)
        {
            for (p = 0; p < 8; ++p)
                if (vsg::distance(frustum.face[f], _worldPoints[p]) > 0.0) // visible?
                    break;

            if (p == 8)
                return false;
        }

        return aboveHorizon(rv);
    }

    inline bool SurfaceNode::aboveHorizon(vsg::RecordTraversal& rv, double margin) const
    {
        if (_worldPoints.size() < 4) return false;

        // Traversals can use different profiles or run concurrently. A missing value in
        // this view must not reuse a previous geocentric view's horizon.
        ViewLocal<Horizon>* horizons = nullptr;
        rv.getValue("rocky.horizon", horizons);

        if (horizons)
        {
            auto viewID = rv.getCommandBuffer()->viewID;
            auto& horizon = (*horizons)[viewID];

            if (_horizonCullingPoint.has_value())
            {
                return horizon.isVisible(_horizonCullingPoint.value(), margin);
            }
            else
            {
                for (int p = 0; p < 4; ++p)
                {
                    auto& wp = _worldPoints[p];
                    if (horizon.isVisible(wp.x, wp.y, wp.z, margin))
                        return true;
                }
                return false;
            }
        }

        return true;
    }
}

EVSG_type_name(rocky::SurfaceNode)
