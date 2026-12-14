/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <rocky/vsg/Common.h>
#include <algorithm>
#include <cmath>
#include <optional>

namespace ROCKY_NAMESPACE
{
    //! A short, all-azimuth swept volume in world metres. For paging only, never for flight guidance.
    class TerrainPrediction
    {
    public:
        //! Construct on the update thread from a valid fix. Reject malformed or implausible motion.
        static std::optional<TerrainPrediction> create(vsg::dvec3 position, vsg::dvec3 velocity, double seconds,
            double unitsPerMetre = 1.0)
        {
            const double speedSquared = vsg::dot(velocity, velocity);
            if (!std::isfinite(vsg::dot(position, position)) || !std::isfinite(speedSquared) ||
                !(unitsPerMetre > 0.0 && unitsPerMetre <= 12.0) ||
                speedSquared > 250.0 * 250.0 * unitsPerMetre * unitsPerMetre ||
                !(seconds >= 0.0 && seconds <= 30.0))
                return std::nullopt;

            const double speed = std::sqrt(speedSquared);
            const auto displacement = velocity * (speed > 0.0 ? std::min(seconds, 2000.0 * unitsPerMetre / speed) : 0.0);
            return TerrainPrediction(position, displacement);
        }

        //! Closest squared distance to the finite track, including its present and forecast endpoints.
        double distanceSquared(const vsg::dvec3& point) const noexcept
        {
            const auto relative = point - _origin;
            const auto t = std::clamp(vsg::dot(relative, _delta) * _inverseLengthSquared, 0.0, 1.0);
            const auto offset = relative - _delta * t;
            return vsg::dot(offset, offset);
        }

        //! Intersect a world-space tile sphere with a ring scaled by LOD. Bound fine-LOD speculation
        //! even when the map author supplied a very large margin. Visible LOD selection is independent.
        bool intersects(const vsg::dvec3& center, double radius, double margin) const noexcept
        {
            if (!(radius > 0.0 && margin > 0.0) || !std::isfinite(margin)) return false;
            const auto reach = 3.0 * radius + std::min(margin, 3.0 * radius);
            const auto limit = reach * reach;
            return std::isfinite(limit) && distanceSquared(center) <= limit;
        }

        //! A flat chart only needs tiles touching the swept assessment disk. Using a perspective LOD
        //! radius here retains several rings of unnecessary siblings at every coarse map level.
        bool intersectsChart(const vsg::dvec3& center, double radius, double margin) const noexcept
        {
            if (!(radius > 0.0 && margin > 0.0) || !std::isfinite(margin)) return false;
            const auto reach = radius + std::min(margin, 3.0 * radius);
            const auto limit = reach * reach;
            return std::isfinite(limit) && distanceSquared(center) <= limit;
        }

        //! Forecast position in the same rendering SRS as the current fix.
        vsg::dvec3 endpoint() const noexcept { return _origin + _delta; }

    private:
        //! Cache the reciprocal once per fix. A stationary fix degenerates to a sphere.
        TerrainPrediction(vsg::dvec3 origin, vsg::dvec3 delta) : _origin(origin), _delta(delta)
        {
            const double squared = vsg::dot(delta, delta);
            _inverseLengthSquared = squared > 1e-12 ? 1.0 / squared : 0.0;
        }

        vsg::dvec3 _origin, _delta;
        double _inverseLengthSquared;
    };
}
