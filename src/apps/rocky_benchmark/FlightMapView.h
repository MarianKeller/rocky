#pragma once

#include <rocky/vsg/Application.h>

namespace rocky
{
    class ElevationLayer;
}

//! Owns the secondary view's map and camera while the flight changes its center.
struct FlightMapView
{
    vsg::ref_ptr<rocky::MapNode> map;
    vsg::ref_ptr<vsg::LookAt> camera;
    rocky::ViewIDType viewID = 0;

    //! Tracks the flight in a north-up orthographic view. An empty view needs no update.
    void follow(double lon, double lat) const;
};

//! Adds a side-by-side or circular plan view before realization. Both maps share the elevation layer.
FlightMapView addFlightMapView(rocky::Application& app, rocky::Window& window,
    const std::string& location, const std::shared_ptr<rocky::ElevationLayer>& elevation, bool inset);
