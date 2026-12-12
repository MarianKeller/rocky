#pragma once

#include "GlidePath.h"
#include <cstddef>
#include <limits>
#include <queue>

namespace rocky
{
    struct GlideRouteEdge
    {
        std::size_t next;
        std::vector<GlidePathLeg> legs;
    };

    struct GlideRouteNode
    {
        GlidePathPose pose;
        std::vector<GlideRouteEdge> edges;
    };

    enum class GlideRouteStatus { Found, NoProvenRoute, Incomplete, Invalid };

    struct GlideRoute
    {
        struct Step
        {
            std::size_t from, edge;
        };
        GlideRouteStatus status = GlideRouteStatus::Invalid;
        double arrivalHeight = 0.0;
        bool unknownCoverage = false;
        std::vector<Step> path;
    };

    //! Searches a graph whose nodes include position and heading and whose edges carry continuous turns.
    //! Edge loss and terrain must be independent of time and altitude. The higher arriving label then
    //! dominates a lower one at the same node. The zero heuristic keeps the result valid for any graph.
    //! The caller supplies conservative flight parameters and an immutable terrain/obstacle envelope.
    template<typename UpperHeight>
    GlideRoute findGlideRoute(const std::vector<GlideRouteNode>& graph, std::size_t start, std::size_t goal,
        double initialHeight, double requiredArrivalHeight, double halfWidth, double clearance,
        double minimumRadius, double stepMetres, std::size_t edgeBudget, std::size_t footprintBudget,
        UpperHeight upperHeight)
    {
        GlideRoute out;
        if (start >= graph.size() || goal >= graph.size() || !std::isfinite(initialHeight) ||
            !std::isfinite(requiredArrivalHeight) || !std::isfinite(halfWidth) || !std::isfinite(clearance) ||
            !std::isfinite(minimumRadius) || !std::isfinite(stepMetres) || halfWidth < 0 || clearance < 0 ||
            minimumRadius <= 0 || stepMetres <= 0 || edgeBudget == 0 || footprintBudget == 0 || start == goal)
            return out;

        const auto invalid = graph.size();
        std::vector<double> best(graph.size(), -std::numeric_limits<double>::infinity());
        std::vector<GlideRoute::Step> predecessors(graph.size(), {invalid, 0});
        using Candidate = std::pair<double, std::size_t>;
        std::priority_queue<Candidate> frontier;
        best[start] = initialHeight;
        frontier.emplace(initialHeight, start);
        std::size_t probes = 0;
        while (!frontier.empty())
        {
            const auto [height, node] = frontier.top();
            frontier.pop();
            if (height != best[node]) continue;
            if (height < requiredArrivalHeight) break;
            if (node == goal)
            {
                for (auto current = goal; current != start;)
                {
                    const auto previous = predecessors[current];
                    if (previous.from == invalid) return {};
                    out.path.push_back(previous);
                    current = previous.from;
                }
                std::reverse(out.path.begin(), out.path.end());
                out.status = GlideRouteStatus::Found;
                out.arrivalHeight = height;
                return out;
            }
            const auto& from = graph[node];
            for (std::size_t edgeIndex = 0; edgeIndex < from.edges.size(); ++edgeIndex)
            {
                if (edgeBudget == 0 || probes == footprintBudget)
                {
                    out.status = GlideRouteStatus::Incomplete;
                    return out;
                }
                --edgeBudget;
                const auto& edge = from.edges[edgeIndex];
                if (edge.next >= graph.size()) return out;
                // Every usable transition loses height. It cannot improve a label already at this altitude.
                if (height <= best[edge.next]) continue;
                const auto assessment = assessGlidePath(from.pose, height, edge.legs, halfWidth, clearance,
                    minimumRadius, stepMetres, footprintBudget - probes,
                    [&](GlideFootprint box)
                    {
                        ++probes;
                        return upperHeight(box);
                    });
                if (assessment.status == GlidePathStatus::Invalid) return out;
                if (assessment.status == GlidePathStatus::Incomplete)
                {
                    out.status = GlideRouteStatus::Incomplete;
                    return out;
                }
                if (assessment.status == GlidePathStatus::Unknown) out.unknownCoverage = true;
                if (assessment.status != GlidePathStatus::Clear || assessment.height <= best[edge.next]) continue;
                const auto& target = graph[edge.next].pose;
                constexpr double twoPi = 6.283185307179586;
                const auto turnError = std::remainder(assessment.end.heading - target.heading, twoPi);
                constexpr double endpointToleranceMetres = 1e-5;
                constexpr double headingTolerance = 1e-8;
                if (!std::isfinite(turnError) || std::abs(turnError) > headingTolerance ||
                    !(std::hypot(assessment.end.east - target.east, assessment.end.north - target.north) <=
                        endpointToleranceMetres)) return out;
                best[edge.next] = assessment.height;
                predecessors[edge.next] = {node, edgeIndex};
                frontier.emplace(assessment.height, edge.next);
            }
        }
        out.status = GlideRouteStatus::NoProvenRoute;
        return out;
    }
}
