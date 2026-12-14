/**
 * rocky c++
 * MIT License
 */
#pragma once

#include "FlightMapView.h"
#include "CockpitAction.h"
#include <nlohmann/json_fwd.hpp>
#include <functional>

class PlanChart;
class PlanChartRenderer;
struct PlanChartGeometryCacheStats;

//! Loads and attaches a screen-space feature stack to one plan view. Catalogs are read only at setup.
std::shared_ptr<PlanChart> addPlanChart(rocky::Application&, const rocky::Window&, const FlightMapView&,
    const nlohmann::json&, const std::string& referrer, const VkRect2D&, bool circular, float pixelsPerMm, bool interactive);

namespace rocky_panel { struct CockpitSnapshot; }

//! Switch the chart toolbar to the separate Qt producer. Keep native map interactions on the replay thread.
void useCockpitControls(PlanChart&);

//! Report whether this frame emitted a freshly prepared chart batch. Query only after record traversal joins.
bool recordedPlanChart(const PlanChart&, std::uint64_t frame);

//! Reports GPU chart prefix reuse, allocation and preparation after recording has joined.
PlanChartGeometryCacheStats planChartGeometryCacheStats(const PlanChart&);

//! Apply one acknowledged-session chart command between frames, before camera traversal.
void controlPlanChart(PlanChart&, rocky_panel::CockpitAction);

//! Return the current view, effective layer visibility and selected feature without transferring object pointers.
void describePlanChart(const PlanChart&, rocky_panel::CockpitSnapshot&);

//! Marks a fresh, unpanned camera pose for input processing on the next viewer update.
void requestPlanChartUpdate(PlanChart&);

//! Supplies a WGS84 position and true heading in radians before chart traversal.
void setPlanOwnship(PlanChart&, double lon, double lat, double heading);

//! Composites an auxiliary overlay and prevents picking through it. The optional prepared callback runs
//! on the record thread after the final geometry rebuild. A skipped traversal need not invoke it.
void setPlanChartOverlay(PlanChart&, std::function<void(PlanChartRenderer&, VkExtent2D)> draw,
    std::function<bool(double, double, double, double, VkExtent2D)> covers, std::function<void()> prepared = {});
