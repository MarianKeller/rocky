#pragma once

#include <rocky/vsg/Application.h>

class PlanChart;

//! Owns the secondary view's map and camera while the flight changes its center.
struct FlightMapView
{
    vsg::ref_ptr<rocky::MapNode> map;
    vsg::ref_ptr<vsg::LookAt> camera;
    vsg::ref_ptr<vsg::Orthographic> projection;
    double aspect = 1.0;
    rocky::ViewIDType viewID = 0;
    std::shared_ptr<PlanChart> chart;

    //! Tracks the flight in a north-up orthographic view. An empty view needs no update.
    void follow(double lon, double lat) const;
};

//! Adds a flat side-by-side or circular view before realization. A HUD can also be requested for raster-only plans.
FlightMapView addFlightMapView(rocky::Application& app, rocky::Window& window,
    const std::string& location, bool inset, bool requireHUD = false);
