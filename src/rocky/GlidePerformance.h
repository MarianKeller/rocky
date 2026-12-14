#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

namespace rocky
{
    //! Quadratic sink model in true airspeed and positive downward SI units, for one validated configuration.
    struct QuadraticGlidePolar
    {
        double a, b, c;
        double minimumSpeed, maximumSpeed;
    };

    //! Wind components along and across the requested ground track, in metres per second.
    struct GlideWind
    {
        double tail = 0.0;
        double cross = 0.0;
        double downward = 0.0;
    };

    struct GlideSpeed
    {
        double trueAirspeed;
        double groundSpeed;
        double downwardSpeed;
    };

    //! Chooses speed on a fixed straight ground track with steady wind and bounded polar support.
    //! Returns no value for an invalid model or infeasible wind. MC influences the objective only.
    inline std::optional<GlideSpeed> glideSpeed(const QuadraticGlidePolar& polar, GlideWind wind, double macCready)
    {
        // Named values are capturable in C++17, including on compilers without C++20 binding capture.
        const double a = polar.a, b = polar.b, c = polar.c;
        const double minimum = polar.minimumSpeed, maximum = polar.maximumSpeed;
        if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c) || !std::isfinite(minimum) ||
            !std::isfinite(maximum) || !std::isfinite(wind.tail) || !std::isfinite(wind.cross) ||
            !std::isfinite(wind.downward) || !std::isfinite(macCready) ||
            a <= 0.0 || minimum <= 0.0 || maximum < minimum || wind.downward < 0.0 || macCready < 0.0)
            return std::nullopt;
        const auto sink = [=](double speed) { return (a * speed + b) * speed + c; };
        const auto worst = sink(std::clamp((-0.5 * b) / a, minimum, maximum));
        if (!std::isfinite(worst) || worst <= 0.0 || !std::isfinite(sink(maximum) + wind.downward + macCready))
            return std::nullopt;

        const auto cross = std::abs(wind.cross);
        const auto feasible = wind.tail < 0.0 ? std::hypot(cross, wind.tail) : cross;
        double low = std::max(minimum, feasible);
        double high = maximum;
        // At equality with a headwind, subtracting two rounded speeds can invent forward motion.
        if (high < low || (wind.tail <= 0.0 && high <= feasible)) return std::nullopt;
        // sqrt((v-c)(v+c)) avoids cancellation at marginal crosswind.
        const auto along = [=](double speed) { return std::sqrt(speed - cross) * std::sqrt(speed + cross); };
        const auto ground = [=](double speed) { return along(speed) + wind.tail; };
        if (!(ground(high) > 0.0) || !std::isfinite(ground(high))) return std::nullopt;

        double speed;
        if (wind.tail == 0.0 && cross == 0.0)
        {
            const auto optimumSquared = (c + wind.downward + macCready) / a;
            speed = optimumSquared > 0.0 ? std::clamp(std::sqrt(optimumSquared), low, high) : low;
        }
        else
        {
            // The loss numerator is positive and convex. Forward speed is positive and concave.
            // The sign of q' * g - q * g' is monotone, so bounded bisection also handles endpoint minima.
            const auto increasing = [=](double v)
            {
                const auto horizontal = along(v);
                const auto forward = horizontal + wind.tail;
                if (horizontal == 0.0 || forward <= 0.0) return false;
                const auto objectiveSink = sink(v) + wind.downward + macCready;
                return (2.0 * a * v + b) * forward * horizontal >= objectiveSink * v;
            };
            if (increasing(low)) speed = low;
            else if (!increasing(high)) speed = high;
            else
            {
                for (unsigned i = 0; i < 48 && high - low > 1e-8; ++i)
                {
                    const auto mid = low + (high - low) * 0.5;
                    if (increasing(mid)) high = mid;
                    else low = mid;
                }
                speed = high;
            }
        }
        if (wind.tail <= 0.0 && speed <= feasible) return std::nullopt;
        const auto g = ground(speed);
        const auto loss = sink(speed) + wind.downward;
        if (!(g > 0.0) || !std::isfinite(g) || !(loss > 0) || !std::isfinite(loss)) return std::nullopt;
        return GlideSpeed{speed, g, loss};
    }
}
