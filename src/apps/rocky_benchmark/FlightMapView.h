#pragma once

#include <rocky/vsg/Application.h>
#include <nlohmann/json_fwd.hpp>

class PlanChart;

//! Owns the secondary view's map and camera while the flight changes its center.
struct FlightMapView
{
    static constexpr double defaultGroundHeightMetres = 15000.0;
    vsg::ref_ptr<rocky::MapNode> map;
    vsg::ref_ptr<vsg::LookAt> camera;
    vsg::ref_ptr<vsg::Orthographic> projection;
    double aspect = 1.0;
    rocky::ViewIDType viewID = 0;
    std::shared_ptr<PlanChart> chart;

    //! Tracks the flight in a north-up orthographic view. An empty view needs no update.
    void follow(double lon, double lat, double scale = 1.0) const;
};

//! Adds a flat side-by-side or circular view before realization. A HUD can also be requested for raster-only plans.
FlightMapView addFlightMapView(rocky::Application& app, rocky::Window& window,
    const std::string& location, bool inset, bool requireHUD, float pixelsPerMm, bool chartUI);

//! Loads a plan-only map into the given node before its view is created.
nlohmann::json configurePlanMap(rocky::Application&, rocky::MapNode&, const std::string& location);

//! Installs the full-window orthographic chart on the primary map node.
FlightMapView makeFullPlanView(rocky::Application&, rocky::Window&, const std::string& location,
    const nlohmann::json&, float pixelsPerMm, bool chartUI);
