// Host controls for the continuous panel demo only. Never pause the render or monitoring clocks.
#pragma once

#include "CockpitLink.h"
#include "PlanChart.h"
#include "telemetry/ReplayLog.h"

namespace rocky_panel
{
    class ReplayControls
    {
    public:
        //! Bind once before continuous playback. Standalone desktop runs keep their original toolbar.
        explicit ReplayControls(PlanChart* chart) : _chart(chart)
        {
#ifdef __linux__
            if (_chart && _link.enabled()) useCockpitControls(*_chart);
#endif
        }

        //! Consume at most one command before camera traversal and return whether to hold the simulated pose.
        bool update(std::string_view track, rocky_benchmark::ReplayLog& log)
        {
#ifdef __linux__
            if (!_chart || !_link.enabled()) return false;
            const auto now = cockpitUs();
            if (_link.connectPeer(now))
            {
                CockpitRequest request;
                const auto received = _link.read(request);
                if (received && (request.reserved || request.command > 1 + uint32_t(CockpitAction::ClearSelection)))
                    _link.disconnect();
                if (_link.live(cockpitUs()))
                {
                    if (received && request.command)
                    {
                        const auto action = CockpitAction(request.command - 1);
                        if (action == CockpitAction::ToggleReplay) _paused = !_paused;
                        else controlPlanChart(*_chart, action);
                        _changed = true;
                    }
                    if (_link.due(now) || (received && request.command))
                    {
                        CockpitSnapshot state;
                        describePlanChart(*_chart, state);
                        state.paused = _paused;
                        copyField(state.replay, track);
                        if (received && request.command)
                        {
                            char line[180];
                            std::snprintf(line, sizeof(line),
                                "Panel command=%u zoom=%.3f layers=%u available=%u paused=%u selected=%d\n",
                                request.command, state.zoom, state.enabled, state.available, state.paused,
                                int(state.title[0] != 0));
                            log.post(line);
                        }
                        if (_link.write(state)) return _paused;
                    }
                    else return _paused;
                }
            }
            if (_changed)
            {
                // Filters and a held pose must never silently outlive the UI that announces them.
                CockpitSnapshot state;
                describePlanChart(*_chart, state);
                for (uint32_t i = 0; i < std::size(layerNames); ++i)
                    if ((state.available & ~state.enabled) & (1u << i))
                        controlPlanChart(*_chart, CockpitAction(uint32_t(CockpitAction::ToggleAirspaces) + i));
                _paused = _changed = false;
                log.post("Panel controls lost, resumed replay and enabled chart categories\n");
            }
#else
            static_cast<void>(track);
            static_cast<void>(log);
#endif
            return false;
        }

    private:
        PlanChart* _chart;
#ifdef __linux__
        CockpitLink _link{true};
        bool _paused = false, _changed = false;
#endif
    };
}
