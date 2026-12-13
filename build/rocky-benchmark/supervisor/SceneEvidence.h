// Same-build snapshot passed synchronously from the benchmark to its Linux presentation layer.
#pragma once

#include <cstdint>

namespace rocky_panel
{
    constexpr uint32_t syntheticView = 1u, chartView = 2u, stationary = 4u;
    constexpr uint32_t sceneViews = syntheticView | chartView;

    //! A viewer record and sampled camera, independent of FIFO transport and display serials.
    struct SceneEvidence
    {
        uint64_t record = 0, sampleUs = 0, pose = 0;
        uint32_t views = 0, complete = 0;
        uint64_t chartPose = 0;
    };
    static_assert(sizeof(SceneEvidence) == 40);
}
