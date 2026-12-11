/**
 * rocky c++
 * Copyright 2026 Pelican Mapping
 * MIT License
 */
#include <rocky/TerrainGrid.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <queue>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace ROCKY_NAMESPACE;

namespace
{
    using Clock = std::chrono::steady_clock;
    constexpr double pi = 3.14159265358979323846;

    struct Point { double lon, lat; };

    //! Parses decimal degrees without accepting trailing characters or non-finite values.
    double coordinate(const char* value)
    {
        std::size_t end;
        const auto result = std::stod(value, &end);
        if (value[end] || !std::isfinite(result)) throw std::invalid_argument("Invalid coordinate");
        return result;
    }

    //! Loads a grid or forwards its actionable error to the command line.
    TerrainGrid::Ptr open(const char* path)
    {
        auto grid = TerrainGrid::open(std::filesystem::u8path(path));
        if (!grid) throw std::runtime_error(grid.error().string());
        return grid.release();
    }

    //! Prints the exact count and covered extent of a grid rectangle.
    void printExtrema(const TerrainGrid::Extrema& extent)
    {
        std::cout << extent.minimum << ',' << extent.maximum << ',' << extent.valid << ','
            << extent.total << ',' << extent.contained << '\n';
    }

    //! Generates locality representative of radial scans from a single aircraft position.
    std::vector<Point> radial(TerrainGrid::Bounds box)
    {
        std::vector<Point> points;
        constexpr unsigned bearings = 180, steps = 512;
        points.reserve(bearings * steps);
        const auto cx = (box.west + box.east) * 0.5, cy = (box.south + box.north) * 0.5;
        for (unsigned i = 0; i < bearings; ++i)
        {
            const auto theta = 2.0 * pi * i / bearings;
            const auto dx = (box.east - cx) * std::cos(theta), dy = (box.north - cy) * std::sin(theta);
            for (unsigned j = 0; j < steps; ++j)
            {
                const double r = (double(j) + 0.5) / steps;
                points.push_back({cx + r * dx, cy + r * dy});
            }
        }
        return points;
    }

    //! Generates overlapping rectangular scans similar to field search neighborhoods.
    std::vector<TerrainGrid::Bounds> neighborhoods(TerrainGrid::Bounds box)
    {
        std::vector<TerrainGrid::Bounds> areas;
        const auto dx = (box.east - box.west) / 24, dy = (box.north - box.south) / 24;
        for (unsigned y = 0; y < 16; ++y)
            for (unsigned x = 0; x < 16; ++x)
                areas.push_back({box.west + x * dx, box.south + y * dy,
                    box.west + (x + 5) * dx, box.south + (y + 5) * dy});
        return areas;
    }

    //! Measures whole work batches. The checksum and valid count make omissions visible.
    template<typename Query>
    void measure(const char* workload, std::size_t points, unsigned repeats, Query query, std::ostream& out = std::cout)
    {
        std::vector<double> durations;
        std::uint64_t totalValid = 0;
        double checksum = 0.0;
        durations.reserve(repeats);
        for (unsigned repeat = 0; repeat < repeats; ++repeat)
        {
            const auto start = Clock::now();
            for (std::size_t i = 0; i < points; ++i)
            {
                const auto [value, valid] = query(i);
                totalValid += valid;
                checksum += value;
            }
            durations.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        }
        std::sort(durations.begin(), durations.end());
        const auto middle = durations[durations.size() / 2];
        const auto p95 = durations[(durations.size() * 95 + 99) / 100 - 1];
        out << workload << ',' << points << ',' << repeats << ',' << middle << ',' << p95 << ','
            << middle * 1.0e6 / points << ',' << totalValid << ',' << checksum << '\n';
    }

    //! Times mapped and resident workloads over the same region and queries.
    void run(const TerrainGrid& grid, TerrainGrid::Bounds box, bool residentOnly)
    {
        const auto coverage = grid.bounds();
        if (box.west < coverage.west || box.south < coverage.south ||
            box.east > coverage.east || box.north > coverage.north || box.west >= box.east || box.south >= box.north)
            throw std::invalid_argument("Benchmark bounds must be a nonempty rectangle within the pack");
        const auto points = radial(box);
        const auto areas = neighborhoods(box);
        const auto sample = [&](const TerrainGrid& active, std::size_t i)
        {
            const auto h = active.sample(points[i].lon, points[i].lat);
            const auto valid = std::isfinite(h);
            return std::pair{valid ? double(h) : 0.0, std::uint64_t(valid)};
        };
        const auto extrema = [&](const TerrainGrid& active, std::size_t i)
        {
            const auto r = active.extrema(areas[i]);
            return std::pair{r.valid ? double(r.minimum) + r.maximum : 0.0, r.valid};
        };
        std::cout << "workload,queries_per_batch,batches,median_ms,p95_ms,median_ns_per_query,valid,checksum\n";
        if (!residentOnly)
        {
            measure("radial_first", points.size(), 1, [&](std::size_t i) { return sample(grid, i); });
            const auto start = Clock::now();
            const auto warmed = grid.warm(box);
            std::cerr << "Warmed " << warmed << " bytes in "
                << std::chrono::duration<double, std::milli>(Clock::now() - start).count() << " ms\n";
            measure("radial_warm", points.size(), 40, [&](std::size_t i) { return sample(grid, i); });
            measure("neighborhood_warm", areas.size(), 20, [&](std::size_t i) { return extrema(grid, i); });
        }
        const auto start = Clock::now();
        const auto copy = grid.loadWindow(box, 256u * 1024u * 1024u);
        if (!copy) throw std::runtime_error(copy.error().string());
        std::cerr << "Prepared a resident window in "
            << std::chrono::duration<double, std::milli>(Clock::now() - start).count() << " ms\n";
        const auto& active = *copy.value();
        measure("radial_resident", points.size(), 40, [&](std::size_t i) { return sample(active, i); });
        measure("neighborhood_resident", areas.size(), 20, [&](std::size_t i) { return extrema(active, i); });
    }
    //! Exercises A* corridor queries on a terrain slice at a fixed benchmark height.
    //! This fixture measures data access and search costs without an aircraft or wind model.
    std::pair<double, std::uint64_t> searchTerrain(const TerrainGrid& grid, TerrainGrid::Bounds box)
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
        std::array<int, size * size> cost;
        cost.fill(std::numeric_limits<int>::max());
        using Candidate = std::pair<int, int>;
        std::priority_queue<Candidate, std::vector<Candidate>, std::greater<Candidate>> frontier;
        cost[start] = 0;
        frontier.emplace(distance(start), start);

        while (!frontier.empty())
        {
            const auto [priority, cell] = frontier.top();
            frontier.pop();
            if (priority != cost[cell] + distance(cell))
                continue;
            if (cell == goal)
                return {double(cost[cell]), 1};

            const auto x = cell % size, y = cell / size;
            for (const auto& [stepX, stepY] : moves)
            {
                const auto nx = x + stepX, ny = y + stepY;
                if (nx < 0 || nx >= size || ny < 0 || ny >= size)
                    continue;
                const auto next = ny * size + nx;
                const auto steps = cost[cell] + 1;
                if (steps >= cost[next])
                    continue;
                const auto probe = grid.footprintExtrema({
                    box.west + (std::min(x, nx) + 0.25) * dx, box.south + (std::min(y, ny) + 0.25) * dy,
                    box.west + (std::max(x, nx) + 0.75) * dx, box.south + (std::max(y, ny) + 0.75) * dy});
                if (!probe.complete() || probe.maximum > ceiling)
                    continue;
                cost[next] = steps;
                frontier.emplace(steps + distance(next), next);
            }
        }
        return {0.0, 0};
    }

    //! Runs simultaneous radial and A* query batches against one published generation.
    void runShared(const TerrainGrid::Ptr& source, TerrainGrid::Bounds box)
    {
        auto setup = TerrainGridCache::create(source);
        if (!setup) throw std::runtime_error(setup.error().string());
        auto cache = setup.release();
        const auto start = Clock::now();
        cache->prefetch((box.west + box.east) * 0.5, (box.south + box.north) * 0.5);
        auto snapshot = cache->snapshot();
        while (!snapshot && Clock::now() - start < std::chrono::seconds(30))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            snapshot = cache->snapshot();
        }
        if (!snapshot) throw std::runtime_error("DEM cache did not publish an initial window");
        const auto coverage = snapshot->grid->bounds();
        if (box.west < coverage.west || box.south < coverage.south ||
            box.east > coverage.east || box.north > coverage.north || box.west >= box.east || box.south >= box.north)
            throw std::invalid_argument("Benchmark bounds must fit within the cache's published window");

        std::cerr << "Published DEM generation " << snapshot->generation << ", " << snapshot->populatedBytes
            << " of " << cache->reservedBytes() << " reserved bytes in "
            << std::chrono::duration<double, std::milli>(Clock::now() - start).count() << " ms\n";

        const auto points = radial(box);
        auto radialQueries = std::async(std::launch::async, [snapshot, &points]
        {
            std::ostringstream result;
            result << std::setprecision(10);
            measure("shared_radial", points.size(), 40, [&](std::size_t i)
            {
                const auto height = snapshot->grid->sample(points[i].lon, points[i].lat);
                const auto valid = std::isfinite(height);
                return std::pair{valid ? double(height) : 0.0, std::uint64_t(valid)};
            }, result);
            return result.str();
        });
        auto searchQueries = std::async(std::launch::async, [snapshot, box]
        {
            std::ostringstream result;
            result << std::setprecision(10);
            measure("shared_astar", 1, 40, [&](std::size_t) { return searchTerrain(*snapshot->grid, box); }, result);
            return result.str();
        });
        std::cout << "workload,queries_per_batch,batches,median_ms,p95_ms,median_ns_per_query,valid,checksum\n";
        std::cout << radialQueries.get() << searchQueries.get();
    }
}

//! Runs the workload, or prints probes for cross-checking against the source DEM.
int main(int argc, char** argv)
{
    try
    {
        std::cout << std::setprecision(10);
        const auto mode = argc > 2 ? std::string(argv[2]) : std::string();
        if (mode == "--samples" && argc == 3)
        {
            const auto grid = open(argv[1]);
            double lon, lat;
            while (std::cin >> lon >> lat)
                std::cout << grid->sample(lon, lat) << '\n';
            return std::cin.eof() ? 0 : 2;
        }
        if (argc == 7 && (mode == "--extrema" || mode == "--replay" || mode == "--resident" || mode == "--shared"))
        {
            const auto grid = open(argv[1]);
            const TerrainGrid::Bounds box{coordinate(argv[3]), coordinate(argv[4]),
                coordinate(argv[5]), coordinate(argv[6])};
            if (mode == "--extrema") printExtrema(grid->extrema(box));
            else if (mode == "--shared") runShared(grid, box);
            else run(*grid, box, mode == "--resident");
            return 0;
        }
        std::cerr << "Usage: rocky_dem_benchmark PACK {--replay|--resident|--extrema|--shared} WEST SOUTH EAST NORTH\n"
            << "       rocky_dem_benchmark PACK --samples < lon_lat_pairs.txt\n";
        return 2;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
