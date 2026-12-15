/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <rocky/TerrainGrid.h>
#include <rocky/vsg/Common.h>
#include <chrono>
#include <cstdint>
#include <iosfwd>
#include <memory>

class PlanChartRenderer;
namespace rocky_replay { class GlideReplay; }

//! Owns the relief and radial-control worker and paints the selected evaluation mode in the window HUD.
class GlideInset
{
public:
    //! Per-frame evidence of geometry submitted to the chart batch, before the independent flip check.
    struct Recorded
    {
        std::uint64_t state = 0, generation = 0;
        std::int64_t captureUs = 0;
        unsigned marks = 0;
        bool relief = false;
        const char* decision = "not_recorded";
        std::uint64_t requested = 0, staged = 0, published = 0, firstPublished = 0;
        std::int64_t acquireUs = 0;
    };

    //! Last completed draw on the viewer thread. Zero state means no complete preview was admitted.
    Recorded recorded() const;

    //! Starts the worker. A region preview only needs relief from this worker, so it skips the radial calculation.
    GlideInset(double ratio, double clearance, bool showRegion = false);

    //! Stops the worker and releases pinned DEM generations.
    ~GlideInset();

    //! Offers a timestamped state on the update thread. Invalid input revokes earlier work.
    void follow(std::chrono::steady_clock::time_point capture, double lon, double lat, double height,
        double heading, const rocky::TerrainGrid::Ptr& resident,
        const rocky::TerrainGrid::Ptr& source);

    //! Appends terrain and the selected estimate. The preview acquires a lease against the current resident snapshot.
    void draw(PlanChartRenderer&, VkExtent2D, const rocky_replay::GlideReplay* preview = nullptr,
        const std::shared_ptr<const rocky::TerrainGridCache::Snapshot>& terrain = {}) const;

    //! Tests the inset footprint to keep input from passing through to the ICAO view.
    bool covers(double left, double top, double right, double bottom, VkExtent2D) const;

    //! Logs analysis progress as part of the continuous replay telemetry.
    void report(std::ostream& out) const;

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
