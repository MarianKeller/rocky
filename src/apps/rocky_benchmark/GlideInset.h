/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <rocky/TerrainGrid.h>
#include <rocky/vsg/Common.h>
#include <chrono>
#include <iosfwd>

class PlanChartRenderer;

//! Owns the demo glide analysis worker and paints its latest result in the window HUD.
class GlideInset
{
public:
    //! Starts one worker for the assumed still-air glide ratio and terrain clearance, in metres.
    GlideInset(double ratio, double clearance);

    //! Stops the worker and releases pinned DEM generations.
    ~GlideInset();

    //! Offers a timestamped state on the update thread. Invalid input revokes earlier work.
    void follow(std::chrono::steady_clock::time_point capture, double lon, double lat, double height,
        double heading, const rocky::TerrainGrid::Ptr& resident,
        const rocky::TerrainGrid::Ptr& source);

    //! Appends the terrain map and reach estimate to the native window chart batch.
    void draw(PlanChartRenderer&, VkExtent2D) const;

    //! Tests the inset footprint to keep input from passing through to the ICAO view.
    bool covers(double left, double top, double right, double bottom, VkExtent2D) const;

    //! Logs analysis progress as part of the continuous replay telemetry.
    void report(std::ostream& out) const;

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
