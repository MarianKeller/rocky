#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <vector>

namespace rocky
{
    struct GlidePathPose
    {
        double east, north, heading; // Metres and true heading in radians clockwise from north.
    };

    struct GlidePathLeg
    {
        double length; // Metres along the ground path.
        double curvature; // Radians per metre. Positive turns right.
        double lossPerMetre; // Conservative altitude loss for the straight or turning configuration.
    };

    struct GlideFootprint
    {
        double west, south, east, north;
    };

    enum class GlidePathStatus { Clear, Blocked, Unknown, Invalid, Incomplete };

    struct GlidePathAssessment
    {
        GlidePathStatus status;
        GlidePathPose end;
        double height;
        double distance;
        double minimumClearanceMargin;
    };

    //! Validates geometric clearance along one explicit path in a local ENU frame.
    //! The caller supplies conservative loss and curvature limits and a read-only terrain/obstacle envelope.
    //! The upperHeight callback returns no value for unknown coverage. All heights use the same reference.
    template<typename UpperHeight>
    GlidePathAssessment assessGlidePath(GlidePathPose initial, double initialHeight, const std::vector<GlidePathLeg>& path,
        double halfWidth, double clearance, double minimumRadius, double maxSegmentMetres, std::size_t maxSamples,
        UpperHeight upperHeight)
    {
        auto out = GlidePathAssessment{GlidePathStatus::Invalid, initial, initialHeight, 0,
            std::numeric_limits<double>::infinity()};
        if (!std::isfinite(initial.east) || !std::isfinite(initial.north) || !std::isfinite(initial.heading) ||
            !std::isfinite(initialHeight) || !std::isfinite(halfWidth) || !std::isfinite(clearance) ||
            !std::isfinite(minimumRadius) || !std::isfinite(maxSegmentMetres) || path.empty() ||
            halfWidth < 0 || clearance < 0 || minimumRadius <= 0 || maxSegmentMetres <= 0 || maxSamples == 0)
            return out;

        constexpr double maxTurn = 1.5707963267948966;
        for (const auto& leg : path)
        {
            if (!std::isfinite(leg.length) || !std::isfinite(leg.curvature) || !std::isfinite(leg.lossPerMetre) ||
                leg.length <= 0 || leg.lossPerMetre <= 0 || std::abs(leg.curvature) > 1.0 / minimumRadius)
                return out;
        }
        std::size_t samples = 0;
        for (const auto& leg : path)
        {
            const auto count = std::max(1.0, std::ceil(std::max(leg.length / maxSegmentMetres,
                leg.length * std::abs(leg.curvature) / maxTurn)));
            if (count > static_cast<double>(maxSamples - samples) ||
                count >= static_cast<double>(std::numeric_limits<std::size_t>::max()) || !std::isfinite(count))
            {
                out.status = GlidePathStatus::Incomplete;
                return out;
            }
            const auto steps = static_cast<std::size_t>(count);
            if (steps > maxSamples - samples)
            {
                out.status = GlidePathStatus::Incomplete;
                return out;
            }
            const auto length = leg.length / static_cast<double>(steps);
            const auto turn = leg.curvature * length;
            for (std::size_t i = 0; i < steps; ++i, ++samples)
            {
                // Mid-angle chord form stays well conditioned for nearly straight legs.
                const double halfTurn = 0.5 * turn;
                const double midpoint = out.end.heading + halfTurn;
                const double chord = halfTurn == 0 ? length : length * (std::sin(halfTurn) / halfTurn);
                const GlidePathPose next{out.end.east + chord * std::sin(midpoint),
                    out.end.north + chord * std::cos(midpoint), out.end.heading + turn};
                // The arc deviates from its chord by at most length * abs(turn) / 8 here.
                const auto pad = halfWidth + length * std::abs(turn) * 0.125;
                const auto nextHeight = out.height - leg.lossPerMetre * length;
                const GlideFootprint box{
                    std::min(out.end.east, next.east) - pad, std::min(out.end.north, next.north) - pad,
                    std::max(out.end.east, next.east) + pad, std::max(out.end.north, next.north) + pad
                };
                if (!std::isfinite(box.west) || !std::isfinite(box.south) || !std::isfinite(box.east) ||
                    !std::isfinite(box.north) || !std::isfinite(nextHeight))
                    return out;
                const auto upper = upperHeight(box);
                if (!upper || !std::isfinite(*upper))
                {
                    out.status = GlidePathStatus::Unknown;
                    return out;
                }
                const auto margin = nextHeight - clearance - *upper;
                if (!std::isfinite(margin)) return out;
                out.minimumClearanceMargin = std::min(out.minimumClearanceMargin, margin);
                if (margin < 0)
                {
                    out.status = GlidePathStatus::Blocked;
                    return out;
                }
                out.end = next;
                out.height = nextHeight;
                out.distance += length;
            }
        }
        out.status = GlidePathStatus::Clear;
        return out;
    }
}
