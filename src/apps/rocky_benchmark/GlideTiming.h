#pragma once

#include <chrono>

namespace glide_timing
{
    using Clock = std::chrono::steady_clock;
    constexpr auto lifetime = std::chrono::seconds(2);
    constexpr auto period = std::chrono::milliseconds(250);
    constexpr auto deadline = std::chrono::milliseconds(200);

    //! Checks snapshot age at publication or use, using the original measurement time.
    constexpr bool fresh(Clock::time_point capture, Clock::time_point now)
    {
        return now >= capture && now - capture < lifetime;
    }

    //! Includes queueing time in the worker's publication deadline.
    constexpr bool publishable(Clock::time_point capture, Clock::time_point release, Clock::time_point now)
    {
        return fresh(capture, now) && now >= release && now - release <= deadline;
    }
}
