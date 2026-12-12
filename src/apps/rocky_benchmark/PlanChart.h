/**
 * rocky c++
 * MIT License
 */
#pragma once

#include "FlightMapView.h"
#include <nlohmann/json_fwd.hpp>

class PlanChart;
class PlanChartRenderer;

//! Loads and attaches a screen-space feature stack to one plan view. Catalogs are read only at setup.
std::shared_ptr<PlanChart> addPlanChart(rocky::Application&, const rocky::Window&, const FlightMapView&,
    const nlohmann::json&, const std::string& referrer, const VkRect2D&, bool circular, float pixelsPerMm, bool interactive);

//! Applies any requested plan changes during update, before render traversal.
void updatePlanChart(PlanChart&, const FlightMapView&);

//! Composites an auxiliary overlay above the chart and prevents picking through its footprint.
void setPlanChartOverlay(PlanChart&, std::function<void(PlanChartRenderer&, VkExtent2D)> draw,
    std::function<bool(double, double, VkExtent2D)> covers);
