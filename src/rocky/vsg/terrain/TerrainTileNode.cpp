/**
 * rocky c++
 * Copyright 2025 Pelican Mapping
 * MIT License
 */
#include "TerrainTileNode.h"
#include "TerrainTileHost.h"
#include "TerrainSettings.h"
#include "SurfaceNode.h"

#include <rocky/Math.h>
#include <rocky/vsg/VSGUtils.h>

using namespace ROCKY_NAMESPACE;

#define LC "[TerrainTileNode] "

// uncomment to use SSE.
#define USE_SSE

// if you define this, the engine will be more aggressive about paging out tiles
// that are not in the frustum.
#define AGGRESSIVE_PAGEOUT

namespace
{
    // Scale and bias matrices, one for each TileKey quadrant.
    const glm::dmat4 scaleBias[4] =
    {
        glm::dmat4(0.5,0,0,0, 0,0.5,0,0, 0,0,1.0,0, 0.0,0.5,0,1.0),
        glm::dmat4(0.5,0,0,0, 0,0.5,0,0, 0,0,1.0,0, 0.5,0.5,0,1.0),
        glm::dmat4(0.5,0,0,0, 0,0.5,0,0, 0,0,1.0,0, 0.0,0.0,0,1.0),
        glm::dmat4(0.5,0,0,0, 0,0.5,0,0, 0,0,1.0,0, 0.5,0.0,0,1.0)
    }; 
}

void
TerrainTileNode::accept(vsg::ConstVisitor& visitor) const
{
    if (subtilesExist())
    {
        for (unsigned i = 1; i < children.size(); ++i)
        {
            // traverse all subtiles first
            children[i]->accept(visitor);
        }
    }
    else if (!children.empty())
    {
        // Only leaf bounds enclose the surface being queried. A parent's own surface bound may not enclose
        // higher-resolution child elevations, so rejecting an entire subtree with that bound can miss terrain.
        if (auto* intersector = visitor.cast<vsg::Intersector>())
        {
            if (bound.valid() && !intersector->intersects(bound))
                return;
        }
        children[0]->accept(visitor);
    }
}

void
TerrainTileNode::accept(vsg::RecordTraversal& rv) const
{
    ROCKY_SOFT_ASSERT_AND_RETURN(host != nullptr, void());

    auto frame = rv.getFrameStamp()->frameCount;

    // is this a new frame (since the last time we were here)?
    auto new_frame = lastTraversalFrame.exchange(frame) != frame;

    // swap out the range; used for page out
    lastTraversalRange.exchange(std::min(
        (float)(new_frame ? FLT_MAX : (float)lastTraversalRange),
        (float)distanceTo(bound.center, rv.getState())));

    // swap out the time; used for page out
    lastTraversalTime.exchange(rv.getFrameStamp()->time);

    if (subtilesExist())
    {
        needsSubtiles = false;
    }

    bool visitedChildren = false;
    if (surface->isVisible(rv))
    {
        auto state = rv.getState();
        visibleFrame.store(frame, std::memory_order_relaxed);

        // should we subdivide?
        bool subdivisionPossible = key.level < host->settings().maxLevel;
        bool subtilesInRange = false;
        bool traversePayload = true;

        if (subdivisionPossible)
        {
            auto vp = state->_commandBuffer->viewDependentState->viewportData->at(0);
            auto min_screen_height_ratio = (host->settings().tilePixelSize + host->settings().pixelError) / vp[3];

            auto& proj = state->projectionMatrixStack.top();

            if (is_orthographic_projection_matrix(proj))
            {
                auto d = std::abs(bound.r * proj[1][1]);
                subtilesInRange = (d > min_screen_height_ratio);
            }
            else // perspective
            {
                auto d = state->lodDistance(bound);
                subtilesInRange = (d > 0.0) && (bound.r > (d * min_screen_height_ratio));
            }

            // A distant surface can intersect the frustum while its unsupported strip lies beyond
            // the horizon. Let ordinary child culling distinguish them without suppressing any draw.
            if (_straddlesBoundary && key.level < host->settings().nativeBoundaryLevel)
                subtilesInRange = true;

            if (subtilesInRange && subtilesExist())
            {
                traversePayload = false;
                visitedChildren = true;

                // children are available, traverse them now.
                children[1]->accept(rv);

#ifdef AGGRESSIVE_PAGEOUT
                // always ping all children at once so the system can never
                // delete one of a quad.
                host->ping(subTile(0), this, rv);
                host->ping(subTile(1), this, rv);
                host->ping(subTile(2), this, rv);
                host->ping(subTile(3), this, rv);
#endif
            }
        }

        if (traversePayload)
        {
            if (rv.traversalMask != VSG_SHADOW_CAMERA_TRAVERSAL_MASK)
            {
                lastSurfaceFrame.store(frame);
                host->recordSurface(*this, subtilesInRange, rv);
            }
            // children do not exist or are out of range; use this tile's geometry
            children[0]->accept(rv);

            if (subtilesInRange && subtilesLoader.empty())
            {
                subdivisionFrame.store(frame, std::memory_order_relaxed);
                needsSubtiles = true;
            }
        }
    }

    if (!visitedChildren && host->settings().prefetchMargin.value() > 0.0f &&
        rv.traversalMask != VSG_SHADOW_CAMERA_TRAVERSAL_MASK)
        prefetch(rv);

#ifndef AGGRESSIVE_PAGEOUT
    if (subtilesExist())
    {
        // always ping all children at once so the system can never
        // delete one of a quad.
        host->ping(subTile(0), this, rv);
        host->ping(subTile(1), this, rv);
        host->ping(subTile(2), this, rv);
        host->ping(subTile(3), this, rv);
    }
#endif

    // keep this tile alive if requested
    if (doNotExpire)
    {
        host->ping(const_cast<TerrainTileNode*>(this), nullptr, rv);
    }
}

void
TerrainTileNode::prefetch(vsg::RecordTraversal& rv) const
{
    const auto& settings = host->settings();
    if (key.level >= settings.maxLevel || !bound.valid()) return;
    // Test the predicted track in world coordinates before consulting the camera. A chart pan
    // or a head turn must not change the protected neighborhood around the aircraft.
    if (settings.prediction)
    {
        const auto& projection = rv.getState()->projectionMatrixStack.top();
        if (is_orthographic_projection_matrix(projection))
        {
            // A chart has one useful scale across its whole plane. Never follow the forecast
            // down to the map's maximum LOD when the pilot is looking at a regional overview.
            const auto viewport = rv.getState()->_commandBuffer->viewDependentState->viewportData->at(0);
            const double pixels = static_cast<double>(settings.tilePixelSize.value() + settings.pixelError.value());
            const double height = static_cast<double>(viewport[3]);
            if (!(height > 0.0 && pixels > 0.0 && std::abs(bound.r * projection[1][1]) > pixels / height)) return;
            if (!settings.prediction->intersectsChart(bound.center, bound.r, settings.prefetchMargin.value()) &&
                !insideCameraMargin(rv)) return;
        }
        else if (!settings.prediction->intersects(bound.center, bound.r, settings.prefetchMargin.value()) &&
            !insideCameraMargin(rv))
        {
            // Boundary refinement ignores the perspective LOD test when drawn. Anticipate the
            // same extra levels in every azimuth, including a margin for climbing into view.
            if (!_straddlesBoundary || key.level >= settings.nativeBoundaryLevel ||
                !surface->aboveHorizon(rv, settings.prefetchMargin.value())) return;
        }
    }
    else if (!insideCameraMargin(rv))
        return;

    if (!subtilesExist())
    {
        if (subtilesLoader.empty()) needsSubtiles = true;
        return;
    }
    // Preserve the pager's sibling lifetime and parent-before-child publication invariants.
    for (unsigned i = 0; i < 4; ++i)
    {
        auto* child = subTile(i);
        child->prefetch(rv);
        host->ping(child, this, rv);
    }
}

bool
TerrainTileNode::insideCameraMargin(vsg::RecordTraversal& rv) const
{
    const auto& settings = host->settings();
    auto* state = rv.getState();
    const auto& projection = state->projectionMatrixStack.top();
    const auto viewport = state->_commandBuffer->viewDependentState->viewportData->at(0);
    const double pixels = settings.tilePixelSize.value() + settings.pixelError.value();
    if (!(pixels > 0.0) || !(viewport[3] > 0.0)) return false;

    const auto center = state->modelviewMatrixStack.top() * bound.center;
    const auto sx = std::abs(projection[0][0]), sy = std::abs(projection[1][1]);
    if (!(sx > 0 && sy > 0) || !std::isfinite(vsg::dot(center, center))) return false;
    // Limit the added margin in tile units even at extreme zoom or very high maximum levels.
    const double margin = std::min<double>(settings.prefetchMargin.value(), 3.0 * bound.r);
    const double threshold = pixels / viewport[3];
    if (is_orthographic_projection_matrix(projection))
    {
        if (bound.r * sy <= threshold || std::abs(center.x) > 1.0 / sx + bound.r + margin ||
            std::abs(center.y) > 1.0 / sy + bound.r + margin) return false;
    }
    else
    {
        // VSG's rigid-camera lodDistance uses eye depth times sqrt(2)/sy. Enclose the corner rays
        // in a sphere so yaw changes do not put a whole chain of ancestor requests on the draw path.
        const double depth = bound.r * sy / (std::sqrt(2.0) * threshold);
        // VSG tests each side plane separately. Include centers whose spheres touch both planes
        // near a corner, even if they miss the diagonal ray itself. Retain the prediction cap.
        const double x = depth / sx + bound.r * std::hypot(1.0, 1.0 / sx);
        const double y = depth / sy + bound.r * std::hypot(1.0, 1.0 / sy);
        const double envelope = std::sqrt(depth * depth + x * x + y * y) + margin;
        const double reach = settings.prediction ? std::min(6.0 * bound.r, envelope) : envelope;
        if (!std::isfinite(reach * reach) || vsg::dot(center, center) > reach * reach) return false;
    }
    return true;
}

void
TerrainTileNode::inheritFrom(vsg::ref_ptr<TerrainTileNode> parent)
{
    ROCKY_SOFT_ASSERT_AND_RETURN(parent, void());

    // copy the parent's model and apply a scale bias based on the new tile's quadrant
    auto& sb = scaleBias[key.getQuadrant()];

    {
        std::scoped_lock lock(parent->renderModelMutex);
        renderModel = parent->renderModel;
    }
    renderModel.applyScaleBias(sb);
    _elevationFilled = renderModel.elevationFilled;
    _elevationResampled = renderModel.elevationResampled;

    revision = parent->revision;

    // copy the parent's elevation data and recompute the bounding sphere
    surface->setElevation(renderModel.elevation.image, renderModel.elevation.matrix);

    renderModel.modelMatrix = to_glm(surface->matrix);
}
