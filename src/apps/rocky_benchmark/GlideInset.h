/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <rocky/TerrainGrid.h>
#include <rocky/vsg/Common.h>

class PlanChartRenderer;

//! Owns the demo glide analysis worker and paints its latest result in the window HUD.
class GlideInset
{
public:
    //! Starts one worker for the assumed still-air glide ratio and terrain clearance, in metres.
    GlideInset(double ratio, double clearance);

    //! Stops the worker and releases pinned DEM generations.
    ~GlideInset();

    //! Offers the latest simulated aircraft state. DEM queries run on the worker.
    void follow(double lon, double lat, double height, double heading, const rocky::TerrainGrid::Ptr& resident,
        const rocky::TerrainGrid::Ptr& source);

    //! Appends the terrain map and reach estimate to the native window chart batch.
    void draw(PlanChartRenderer&, VkExtent2D) const;

    //! Tests the inset footprint to keep input from passing through to the ICAO view.
    bool covers(double x, double y, VkExtent2D) const;

    //! Logs analysis progress as part of the continuous replay telemetry.
    void report() const;

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
