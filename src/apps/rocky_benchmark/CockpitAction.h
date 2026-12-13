// Bench-only commands shared by the independent Qt and replay processes.
#pragma once

#include <cstdint>

namespace rocky_panel
{
    enum class CockpitAction : uint32_t
    {
        ZoomIn, ZoomOut, Recenter, ToggleReplay, ToggleAirspaces, ToggleAerodromes, ToggleHeliports,
        ToggleReportingPoints, ToggleObstacles, ToggleNavaids, ClearSelection
    };
}
