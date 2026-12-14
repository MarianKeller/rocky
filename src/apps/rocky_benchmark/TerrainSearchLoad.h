#pragma once

#include <rocky/TerrainGrid.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <queue>
#include <vector>

namespace terrain_load
{
    //! Exercises A* corridor queries on a terrain slice at a fixed benchmark height.
    //! This fixture measures data access and search costs without an aircraft or wind model.
    inline std::pair<double, std::uint64_t> searchTerrain(const rocky::TerrainGrid& grid, rocky::TerrainGrid::Bounds box)
    {
        constexpr int size = 48;
        constexpr int start = (size / 2) * size + 1, goal = (size / 2) * size + size - 2;
        constexpr double ceiling = 2500;
        constexpr std::array<std::pair<int, int>, 4> moves{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
        const auto dx = (box.east - box.west) / size, dy = (box.north - box.south) / size;

        // Unit edge costs and Manhattan distance give a consistent heuristic on this four-neighbor grid.
        const auto distance = [=](int cell)
        {
            return std::abs(cell % size - goal % size) + std::abs(cell / size - goal / size);
        };
        std::array<std::array<int, size>, size> cost;
        for (auto& row : cost)
            row.fill(std::numeric_limits<int>::max());
        using Candidate = std::pair<int, int>;
        std::priority_queue<Candidate, std::vector<Candidate>, std::greater<Candidate>> frontier;
        cost[start / size][start % size] = 0;
        frontier.emplace(distance(start), start);

        while (!frontier.empty())
        {
            const auto [priority, cell] = frontier.top();
            frontier.pop();
            const auto x = cell % size, y = cell / size;
            const auto currentCost = cost[y][x];
            if (priority != currentCost + distance(cell))
                continue;
            if (cell == goal)
                return {double(currentCost), 1};

            for (const auto& [stepX, stepY] : moves)
            {
                const auto nx = x + stepX, ny = y + stepY;
                if (nx < 0 || nx >= size || ny < 0 || ny >= size)
                    continue;
                auto& nextCost = cost[ny][nx];
                const auto steps = currentCost + 1;
                if (steps >= nextCost)
                    continue;
                const auto probe = grid.footprintExtrema({
                    box.west + (std::min(x, nx) + 0.25) * dx, box.south + (std::min(y, ny) + 0.25) * dy,
                    box.west + (std::max(x, nx) + 0.75) * dx, box.south + (std::max(y, ny) + 0.75) * dy});
                if (!probe.complete() || probe.maximum > ceiling)
                    continue;
                nextCost = steps;
                const auto next = ny * size + nx;
                frontier.emplace(steps + distance(next), next);
            }
        }
        return {0.0, 0};
    }
}
