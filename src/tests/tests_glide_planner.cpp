/** rocky c++; Copyright 2026 Pelican Mapping; MIT License */
#include "catch.hpp"
#include <rocky/GlideExchange.h>
#include <rocky/GlidePlanner.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

using namespace ROCKY_NAMESPACE;

namespace
{
    using Planner = GlidePlanner;
    using Outcome = Planner::Status;
    using Clock = Planner::Clock;
    using Snapshot = TerrainGridCache::Snapshot;
    constexpr Planner::Target destination{{8, 8, 0}, 100.0};
    constexpr double arcLoss = 1.5 * (250.0 * 1.5707963267948966) / 25.0;
    // Independent WGS84 equatorial scale factors in metres per degree.
    constexpr double eastScale = 111319.49079327357, northScale = 110574.27582159435;
    enum class Scene { Ridge, Barrier, ArcGap, Flat };

    //! Sample D07's valley in metres, with a high guard outside the declared test square.
    float terrainAt(int x, int y, Scene scene)
    {
        if (scene == Scene::Flat) return 0.0f;
        if (scene == Scene::ArcGap && x == 1900 && y == 50)
            return std::numeric_limits<float>::quiet_NaN();
        if (scene == Scene::Barrier && x >= 950 && x <= 1050)
            return 600.0f;
        if (x < -500 || y < -500 || x > 2500 || y > 2500)
            return 600.0f;
        return x >= 500 && x <= 1500 && y >= 500 && y <= 1500 ? 600.0f : 0.0f;
    }

    struct Index
    {
        float low = std::numeric_limits<float>::infinity(), high = -low;
        std::uint32_t count = 0, quality = 0;

        //! Accumulate the RKDEM03 source masks and elevations without querying the terrain implementation.
        void add(float value)
        {
            if (std::isfinite(value))
            {
                low = std::min(low, value);
                high = std::max(high, value);
                ++count;
                quality |= (1u << 1) | (1u << 15) | (1u << 31);
            }
            else
                quality |= 1u | (1u << 14) | (1u << 30);
        }
    };

    struct TemporaryGrid
    {
        std::filesystem::path directory;

        //! Atomically reserve a separate directory for each fixture, including concurrent test processes.
        TemporaryGrid()
        {
            static std::atomic<unsigned> next{0};
            const auto time = std::to_string(Clock::now().time_since_epoch().count());
            do
            {
                directory = std::filesystem::temp_directory_path() / ("rocky-glide-" + time + "-" + std::to_string(next++));
            } while (!std::filesystem::create_directory(directory));
        }

        //! Drop the single file after the mapping closes. The solver retains only a copied window.
        ~TemporaryGrid()
        {
            std::error_code error;
            std::filesystem::remove(directory / "valley.dem", error);
            std::filesystem::remove(directory, error);
        }
    };

    //! Encode one little-endian RKDEM03 block on a supported host, then pin its resident copy for the solve.
    std::shared_ptr<const Snapshot> valley(Scene scene)
    {
        constexpr unsigned side = 128, posts = side * side;
        constexpr std::size_t offset = 4096;
        static_assert(sizeof(Index) == 16);
        std::vector<char> bytes(offset + posts * (sizeof(float) + sizeof(std::uint16_t)));
        std::memcpy(bytes.data(), "RKDEM03", 8);
        const std::uint32_t dimensions[] = {side, side, side, 4979};
        const double geometry[] = {-3200.0 / eastScale, 3200.0 / northScale, 50.0 / eastScale, 50.0 / northScale};
        const std::uint32_t cell = 16;
        std::memcpy(bytes.data() + 8, dimensions, sizeof(dimensions));
        std::memcpy(bytes.data() + 24, geometry, sizeof(geometry));
        std::memcpy(bytes.data() + 56, &cell, sizeof(cell));
        Index block;
        std::array<Index, 64> cells{};
        for (unsigned index = 0; index < posts; ++index)
        {
            const auto x = index % side, y = index / side;
            const float height = terrainAt(static_cast<int>(x) * 50 - 3200, 3200 - static_cast<int>(y) * 50, scene);
            block.add(height);
            cells[y / cell * 8 + x / cell].add(height);
            const std::uint16_t code = std::isfinite(height) ? 0x111 : 0;
            std::memcpy(bytes.data() + offset + index * sizeof(height), &height, sizeof(height));
            std::memcpy(bytes.data() + offset + posts * sizeof(height) + index * sizeof(code), &code, sizeof(code));
        }
        std::memcpy(bytes.data() + 64, &block, sizeof(block));
        std::memcpy(bytes.data() + 80, cells.data(), cells.size() * sizeof(Index));
        const TemporaryGrid file;
        const auto path = file.directory / "valley.dem";
        std::ofstream out(path, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.close();
        REQUIRE(out.good());
        auto source = TerrainGrid::open(path);
        REQUIRE(source.ok());
        const auto charge = bytes.size() - offset + 65 * sizeof(Index);
        auto loaded = source.value()->loadWindow({-0.01, -0.01, 0.01, 0.01}, charge);
        REQUIRE(loaded.ok());
        return std::make_shared<const Snapshot>(Snapshot{loaded.release(), 17, charge});
    }

    //! Supply a complete synthetic still-air request with exact D07 speeds and independent revision tokens.
    Planner::Input request(Scene scene = Scene::Ridge)
    {
        Planner::Input input;
        input.terrain = valley(scene);
        const auto now = Clock::now();
        input.revision = {1, 2, 3, 4, 5, 6, 7, 0, 9, now, now + std::chrono::minutes(1)};
        input.aircraft = {{0.0016, -0.08, 2.0, 25.0, 25.0}, {0.0016, -0.08, 2.5, 25.0, 25.0},
            400.0, 400.0, 1.225, 1.225, 1.0, 250.0, 45.0, 0.0, true};
        input.wind = {0.0, 0.0, 0.0, 0.0, true};
        input.margins = {100.0, 100.0, 0.0, 0.0, 10.0};
        input.longitude = input.latitude = 0.0;
        input.heightHAE = 500.0;
        input.initialSpeed = 25.0;
        input.initialHeading = 1;
        input.safetyMC = 0.0;
        input.scope = Planner::Scope::TerrainPreview;
        input.radiusCells = 12;
        return input;
    }

    //! Allow the whole small graph to settle without treating host execution time as a benchmark.
    Planner::Limits fullSearch()
    {
        return {Clock::now() + std::chrono::seconds(30), 10000, nullptr};
    }

    //! Compare every step with the unique least-loss route, which has one turn and two 1750 m straights.
    void checkDetour(const Planner& planner)
    {
        std::array<Planner::Point, 16> path{};
        CHECK(planner.path(destination.node, path.data(), path.size() - 1) == 0);
        REQUIRE(planner.path(destination.node, path.data(), path.size()) == path.size());
        for (unsigned i = 0; i < path.size(); ++i)
        {
            CAPTURE(i);
            const int x = static_cast<int>(std::min(i, 8u));
            const int y = i < 8 ? 0 : static_cast<int>(i - 7);
            const auto step = i == 0 ? Planner::Step::Origin : i == 8 ? Planner::Step::Left : Planner::Step::Straight;
            const double lowerHeight = 500.0 - 10.0 * (i < 8 ? i : i - 1) - (i < 8 ? 0.0 : arcLoss);
            CHECK(path[i].node.x == x);
            CHECK(path[i].node.y == y);
            CHECK(path[i].node.heading == (i < 8 ? 1u : 0u));
            CHECK(path[i].incoming == step);
            CHECK(std::abs(path[i].lowerHeightHAE - lowerHeight) <= 1e-6);
            CHECK(std::abs(path[i].longitude * eastScale - x * 250.0) <= 1e-4);
            CHECK(std::abs(path[i].latitude * northScale - y * 250.0) <= 1e-4);
            if (i != 0)
                CHECK(std::abs(path[i].marginM - (lowerHeight - 100.0)) <= 1e-6);
        }
    }
}

TEST_CASE("D07 ridge detour has the same physical loss in a region and an exact-pose route", "[glide][planner]")
{
    Planner planner(12);
    const auto bytes = planner.reservedBytes();
    REQUIRE(bytes > 0);
    auto input = request();
    const auto region = planner.solve(input, fullSearch());
    REQUIRE(region.status == Outcome::RegionComplete);
    CHECK(region.generation == 17);
    CHECK(region.terrainLimits > 0);
    REQUIRE(planner.evidence(8, 8).has_value());
    CHECK(planner.evidence(8, 8)->reached);
    CHECK_FALSE(planner.evidence(13, 0).has_value());
    CHECK_FALSE(planner.evidence(4, 4)->reached);
    CHECK_FALSE(planner.best(4, 4).has_value());
    REQUIRE(planner.best(8, 8).has_value());
    const auto terminal = planner.point(destination.node);
    REQUIRE(terminal.has_value());
    checkDetour(planner);

    const auto route = planner.solve(input, fullSearch(), destination);
    REQUIRE(route.status == Outcome::RouteFound);
    REQUIRE(planner.point(destination.node).has_value());
    CHECK(planner.point(destination.node)->lowerHeightHAE == Approx(terminal->lowerHeightHAE));
    CHECK(route.arrivalMarginM == Approx(500.0 - 140.0 - arcLoss - 100.0));
    REQUIRE(route.limiting.has_value());
    CHECK(route.limiting->constraint == Planner::Constraint::Terrain);
    CHECK(route.limiting->marginM == Approx(route.arrivalMarginM));
    CHECK(route.limiting->elapsedSeconds == Approx(140.0 + arcLoss / 1.5));
    CHECK(route.limiting->footprint.south < terminal->latitude);
    CHECK(route.limiting->footprint.north > terminal->latitude);
    CHECK_FALSE(planner.evidence(8, 8).has_value());
    CHECK_FALSE(planner.best(8, 8).has_value());
    CHECK_FALSE(planner.point({1, 0, 1}).has_value());
    checkDetour(planner);
    CHECK(planner.reservedBytes() == bytes);
}

TEST_CASE("D07 rejects paths across a barrier, an unknown turn or an infeasible maneuver", "[glide][planner]")
{
    Planner planner(12);
    SECTION("The full-height transverse barrier closes every path")
    {
        const auto input = request(Scene::Barrier);
        REQUIRE(planner.solve(input, fullSearch()).status == Outcome::RegionComplete);
        CHECK_FALSE(planner.best(8, 8).has_value());
        CHECK(planner.solve(input, fullSearch(), destination).status == Outcome::NoRoute);
    }
    SECTION("A missing post near the arc midpoint invalidates the reference despite two clear endpoints")
    {
        const auto input = request(Scene::ArcGap);
        const auto result = planner.solve(input, fullSearch(), destination);
        CHECK(result.unknownLimits > 0);
        if (result.status == Outcome::RouteFound)
        {
            REQUIRE(planner.point(destination.node).has_value());
            CHECK(planner.point(destination.node)->lowerHeightHAE < 360.0 - arcLoss - 1e-6);
        }
        else
        {
            CHECK(result.status == Outcome::Unknown);
            CHECK_FALSE(planner.point(destination.node).has_value());
        }
    }
    SECTION("A 300 m minimum radius excludes the 250 m turn without invalidating straight flight")
    {
        auto input = request();
        input.aircraft.minimumRadiusM = 300.0;
        CHECK(planner.solve(input, fullSearch(), destination).status == Outcome::NoRoute);
        CHECK(planner.solve(input, fullSearch(), Planner::Target{{3, 0, 1}, 100.0}).status == Outcome::RouteFound);
    }
    SECTION("Tailwind bounds bank at ground speed even when true airspeed is unchanged")
    {
        auto input = request();
        input.aircraft.maxBankDeg = 18.0;
        input.wind.east = 5.0;
        CHECK(planner.solve(input, fullSearch(), destination).status == Outcome::NoRoute);
    }
    SECTION("A slower feasible turn remains available when the unconstrained optimum exceeds the bank limit")
    {
        auto input = request();
        input.aircraft.turn = {0.0016, -0.08, 2.5, 20.0, 40.0};
        input.aircraft.maxBankDeg = 18.0;
        input.wind.east = 5.0;
        CHECK(planner.solve(input, fullSearch(), Planner::Target{{1, 1, 0}, 100.0}).status == Outcome::RouteFound);
    }
    SECTION("A surveyed 350 m cable at x=1900 m intersects the swept turn before the northbound leg")
    {
        constexpr auto cable = R"({
            "format":"rocky-landing-1","height_crs":"EPSG:4979","bounds":[-0.1,-0.1,0.1,0.1],
            "qualification":"Q3","coverage":"verified","obstacle_coverage_exclusions":[],
            "sources":[{"id":"test","provider":"Fixture",
                "sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}],
            "obstacles":[{"id":"span","name":"D07","source":"test","kind":"line","extent_resolved":true,
                "points":[[0.01706799039827,0,350],[0.01706799039827,0.00135655421558,350]],
                "extent_bounds":[0.01706799039827,0,0.01706799039827,0.00135655421558],
                "maximum_hae_m":350,"radius_m":0,"horizontal_uncertainty_m":0,"vertical_uncertainty_m":0}],
            "landings":[]
        })";
        auto hazards = GlideLandings::openVerified(cable, {"fixture", 100, 1800, true, false});
        REQUIRE(hazards.ok());
        auto input = request();
        input.hazards = hazards.release();
        input.terrainBounded = true;
        input.scope = Planner::Scope::WithObstacles;
        input.revision.obstacles = 8;
        input.utcSeconds = 150;
        GlideExchange exchange(12);
        REQUIRE(exchange.solve(input, fullSearch()).status == Outcome::RegionComplete);
        REQUIRE(exchange.acquire(input, Clock::now()).report());
        auto replacement = GlideLandings::openVerified(cable, {"fixture", 100, 1800, true, false});
        REQUIRE(replacement.ok());
        auto candidate = input;
        candidate.hazards = replacement.release();
        CHECK_FALSE(exchange.acquire(candidate, Clock::now()).report());

        const auto result = planner.solve(input, fullSearch(), destination);
        CHECK(result.obstacleLimits > 0);
        if (result.status == Outcome::RouteFound)
        {
            REQUIRE(planner.point(destination.node).has_value());
            CHECK(planner.point(destination.node)->lowerHeightHAE < 360.0 - arcLoss - 1e-6);
        }
        else
            CHECK(result.status == Outcome::NoRoute);
        input.utcSeconds = 1799;
        CHECK_FALSE(result.current(input, Clock::now()));
        CHECK(planner.solve(input, fullSearch(), destination).status == Outcome::Unknown);
        const auto truncated = planner.solve(input, fullSearch());
        CHECK(truncated.status == Outcome::Incomplete);
        CHECK(truncated.unknownLimits > 0);
        CHECK(truncated.reachedCells == 0);
        CHECK_FALSE(planner.best(0, 0).has_value());
        input.utcSeconds = 1800;
        CHECK(planner.solve(input, fullSearch(), destination).status == Outcome::Unknown);
    }
}

TEST_CASE("A marginal headwind cannot yield progress through rounding", "[glide][planner]")
{
    const QuadraticGlidePolar fixed{0.001, -0.02, 0.9, 25.0, 25.0};
    CHECK_FALSE(glideSpeed(fixed, {-20.0, 15.0, 0.0}, 0.0).has_value());
    CHECK_FALSE(glideSpeed(fixed, {0.0, 25.0, 0.0}, 0.0).has_value());
    const auto tail = glideSpeed(fixed, {1.0, 25.0, 0.0}, 0.0);
    REQUIRE(tail.has_value());
    CHECK(tail->groundSpeed == Approx(1.0));
}

TEST_CASE("Glide reserves constrain the path and terminal independently", "[glide][planner]")
{
    Planner planner(12);
    auto input = request();
    const Planner::Target target{{4, 0, 1}, 150.0};
    input.margins.terrainErrorM = 7.0;
    input.margins.altitudeErrorM = 5.0;
    for (double reserve : {100.0, 125.0, 300.0})
    {
        input.margins.safetyHeightM = reserve;
        ++input.revision.margins;
        const auto route = planner.solve(input, fullSearch(), target);
        REQUIRE(route.status == Outcome::RouteFound);
        const auto point = planner.point(target.node);
        REQUIRE(point.has_value());
        // 1000 m at 25 m/s loses 40 m. Aircraft uncertainty lowers the fix, terrain uncertainty raises the floor.
        CHECK(point->lowerHeightHAE == Approx(455.0));
        CHECK(point->marginM == Approx(455.0 - 7.0 - reserve));
        CHECK(route.arrivalMarginM == Approx(455.0 - 150.0));
        CHECK(route.revision.margins == input.revision.margins);
        CHECK(route.safetyHeightM == reserve);
        CHECK(route.current(input, Clock::now()));
        auto changed = input;
        changed.margins.safetyHeightM += 1.0;
        CHECK_FALSE(route.current(changed, Clock::now()));
        changed.margins = input.margins;
        ++changed.revision.margins;
        CHECK_FALSE(route.current(changed, Clock::now()));
    }
    auto higherTarget = target;
    higherTarget.minimumArrivalHAE = 456.0;
    ++input.revision.destination;
    CHECK(planner.solve(input, fullSearch(), higherTarget).status == Outcome::NoRoute);
    ++input.revision.destination;
    input.margins.safetyHeightM = 449.0;
    ++input.revision.margins;
    CHECK(planner.solve(input, fullSearch(), target).status == Outcome::NoRoute);
    CHECK_FALSE(planner.point(target.node).has_value());
}

TEST_CASE("A higher terrain reserve can only remove locations from a complete region", "[glide][planner]")
{
    Planner planner(12);
    auto input = request();
    input.revision.destination = 0;
    std::array<bool, 25 * 25> previous{};
    previous.fill(true);
    std::size_t lastCount = previous.size();
    for (double reserve : {100.0, 350.0, 445.0})
    {
        input.margins.safetyHeightM = reserve;
        ++input.revision.margins;
        const auto report = planner.solve(input, fullSearch());
        REQUIRE(report.status == Outcome::RegionComplete);
        std::size_t index = 0, count = 0;
        for (int y = -12; y <= 12; ++y)
        {
            for (int x = -12; x <= 12; ++x, ++index)
            {
                const bool reachable = planner.best(x, y).has_value();
                if (reachable)
                {
                    INFO("Terrain reserve " << reserve << " m at cell " << x << ", " << y);
                    CHECK(previous[index]);
                    ++count;
                }
                previous[index] = reachable;
            }
        }
        CHECK(count > 0);
        CHECK(count < lastCount);
        lastCount = count;
    }
}

TEST_CASE("Glide integrates real sink independently of wind and the MacCready objective", "[glide][planner]")
{
    Planner planner(12);
    auto input = request();
    const Planner::Target target{{4, 0, 1}, 100.0};
    SECTION("Ground speed on the eastward track accounts for crosswind, headwind and tailwind")
    {
        for (const double tail : {-5.0, 0.0, 5.0})
        {
            input.wind = {tail, 15.0, 0.0, 0.5, true};
            ++input.revision.wind;
            const auto route = planner.solve(input, fullSearch(), target);
            REQUIRE(route.status == Outcome::RouteFound);
            // The 15-20-25 velocity triangle leaves 20 m/s along track before adding wind.
            CHECK(route.arrivalMarginM == Approx(400.0 - 1500.0 / (20.0 + tail)));
        }
        input.wind.north = 26.0;
        ++input.revision.wind;
        CHECK(planner.solve(input, fullSearch(), target).status == Outcome::Unknown);
        input.wind = {-25.0, 0.0, 0.0, 0.0, true};
        ++input.revision.wind;
        CHECK(planner.solve(input, fullSearch(), target).status == Outcome::Unknown);
    }
    SECTION("A larger sink multiplier increases physical loss and cannot improve reach")
    {
        input.aircraft.sinkMultiplier = 1.25;
        const auto result = planner.solve(input, fullSearch(), target);
        REQUIRE(result.status == Outcome::RouteFound);
        CHECK(result.arrivalMarginM == Approx(350.0));
    }
    SECTION("The bounded polar gives 35 m/s at MC 0.48 and 25 m/s at MC zero")
    {
        input.aircraft.straight = {0.0008, 0, 0.5, 20, 35};
        input.aircraft.turn = {0.0008, 0, 1.0, 20, 35};
        input.initialSpeed = 35.0;
        input.safetyMC = 0.48;
        const auto safety = planner.solve(input, fullSearch(), target);
        REQUIRE(safety.status == Outcome::RouteFound);
        REQUIRE(planner.point(target.node).has_value());
        CHECK(planner.point(target.node)->speedMps == Approx(35.0));
        CHECK(safety.arrivalMarginM == Approx(400.0 - 1000.0 * 1.48 / 35.0));
        input.policy = Planner::Policy::MCZero;
        input.initialSpeed = 25.0;
        ++input.revision.state;
        const auto comparison = planner.solve(input, fullSearch(), target);
        REQUIRE(comparison.status == Outcome::RouteFound);
        CHECK(comparison.policy == Planner::Policy::MCZero);
        REQUIRE(planner.point(target.node).has_value());
        CHECK(planner.point(target.node)->speedMps == Approx(25.0));
        CHECK(comparison.arrivalMarginM == Approx(360.0));
    }
}

// Rotate all first-leg shapes through an oblique grid. Reuse one workspace across changes of model and geometry.
TEST_CASE("Glide launch energy and swept boxes follow the current fix on every heading", "[glide][planner]")
{
    Planner planner(12);
    const auto bytes = planner.reservedBytes();
    auto input = request(Scene::Flat);
    input.aircraft.straight = {0.0008, 0, 0.5, 20, 35};
    input.aircraft.transitionLossM = 3.0;
    constexpr std::array<int, 4> dx{0, 1, 0, -1}, dy{1, 0, -1, 0};
    for (unsigned heading = 0; heading < 4; ++heading)
    {
        for (const bool fast : {true, false})
        {
            CAPTURE(heading);
            CAPTURE(fast);
            ++input.revision.state;
            input.initialHeading = heading;
            input.initialSpeed = fast ? 20.0 : 35.0;
            input.gridNorthDeg = fast ? 37.0 : -62.0;
            input.spacingM = fast ? 250.0 : 315.0;
            input.margins.halfWidthM = fast ? 17.0 : 42.0;
            input.safetyMC = fast ? 0.48 : 0.0;
            const auto speed = fast ? 35.0 : 25.0;
            const auto angle = input.gridNorthDeg * std::acos(-1.0) / 180.0;
            REQUIRE(planner.solve(input, fullSearch()).status == Outcome::RegionComplete);
            CHECK(planner.reservedBytes() == bytes);
            for (const unsigned offset : {0u, 1u, 3u})
            {
                CAPTURE(offset);
                const auto exitHeading = (heading + offset) % 4;
                const auto x = dx[heading] + (offset ? dx[exitHeading] : 0);
                const auto y = dy[heading] + (offset ? dy[exitHeading] : 0);
                const auto point = planner.point({x, y, exitHeading});
                REQUIRE(point.has_value());
                // Both accelerations in a turn add to the same kinetic energy as a straight launch.
                // Neither leg receives credit when slowing down.
                const double energy = fast ? (35.0 * 35.0 - 20.0 * 20.0) / (2.0 * 9.80665) : 0.0;
                const double time = offset ? input.spacingM * std::acos(-1.0) / 50.0 : input.spacingM / speed;
                const double sink = offset ? 1.5 : 0.0008 * speed * speed + 0.5;
                CHECK(point->elapsedSeconds == Approx(time));
                CHECK(point->lowerHeightHAE == Approx(500.0 - energy - time * sink - (offset ? 3.0 : 0.0)));

                // Independently project all corners of the segment or square and then pad in metres.
                double west = 0, east = 0, south = 0, north = 0;
                for (int i : {0, x})
                    for (int j : {0, y})
                    {
                        const double e = (i * std::cos(angle) + j * std::sin(angle)) * input.spacingM;
                        const double n = (j * std::cos(angle) - i * std::sin(angle)) * input.spacingM;
                        west = std::min(west, e);
                        east = std::max(east, e);
                        south = std::min(south, n);
                        north = std::max(north, n);
                    }
                const auto pad = input.margins.halfWidthM;
                CHECK(point->footprint.west * eastScale == Approx(west - pad));
                CHECK(point->footprint.east * eastScale == Approx(east + pad));
                CHECK(point->footprint.south * northScale == Approx(south - pad));
                CHECK(point->footprint.north * northScale == Approx(north + pad));
            }
        }
    }
}

// An independent pull-based Bellman-Ford oracle checks both heap searches on a rotated, windy disk.
TEST_CASE("Glide region and selected routes match every pose of a windy reference lattice", "[glide][planner]")
{
    constexpr int radius = 4;
    constexpr int side = 2 * radius + 1;
    constexpr int states = side * side * 4;
    // Grid north points east. A wind toward the southeast blows 3 m/s east and 4 m/s south.
    // The true airspeed is fixed at 25 m/s on all actions. The aircraft sinks at 1 or 1.5 m/s.
    const std::array<double, 4> speed{
        std::sqrt(609.0) + 3.0, std::sqrt(616.0) + 4.0, std::sqrt(609.0) - 3.0, std::sqrt(616.0) - 4.0};
    const double turn = 1.75 * 125.0 * std::acos(-1.0) / 20.0;
    constexpr std::array<int, 4> dx{0, 1, 0, -1}, dy{1, 0, -1, 0};
    const auto index = [](int x, int y, int h) { return ((y + radius) * side + x + radius) * 4 + h; };
    const auto inside = [](int x, int y) { return x * x + y * y <= radius * radius; };
    auto input = request(Scene::Flat);
    input.radiusCells = radius;
    input.gridNorthDeg = 90;
    input.wind = {3, -4, 0, 0.25, true};
    input.heightHAE = 320;
    input.initialHeading = 0;
    input.margins.safetyHeightM = 100;
    std::array<double, states> arrivals;
    arrivals.fill(-1.0);
    arrivals[index(0, 0, 0)] = 320;
    for (int pass = 0; pass < states; ++pass)
    {
        const auto previous = arrivals;
        for (int y = -radius; y <= radius; ++y)
        {
            for (int x = -radius; x <= radius; ++x)
            {
                if (!inside(x, y)) continue;
                for (int h = 0; h < 4; ++h)
                {
                    const auto sx = x - dx[h], sy = y - dy[h];
                    auto& best = arrivals[index(x, y, h)];
                    if (inside(sx, sy))
                        best = std::max(best, previous[index(sx, sy, h)] - 312.5 / speed[h]);
                    for (int prior : {(h + 1) % 4, (h + 3) % 4})
                    {
                        const int px = sx - dx[prior], py = sy - dy[prior];
                        if (inside(px, py))
                            best = std::max(best, previous[index(px, py, prior)] - turn);
                    }
                    if (best < 100.0) best = -1.0;
                }
            }
        }
        if (previous == arrivals) break;
    }

    Planner region(radius), selected(radius);
    REQUIRE(region.solve(input, fullSearch()).status == Outcome::RegionComplete);
    for (int y = -radius; y <= radius; ++y)
    {
        for (int x = -radius; x <= radius; ++x)
        {
            if (!inside(x, y)) continue;
            for (int h = 0; h < 4; ++h)
            {
                INFO("Pose " << x << ", " << y << " heading " << h);
                const Planner::Node pose{x, y, static_cast<unsigned>(h)};
                const auto expected = arrivals[index(x, y, h)];
                const auto reached = region.point(pose);
                ++input.revision.destination;
                const auto route = selected.solve(input, fullSearch(), Planner::Target{pose, 100.0});
                if (expected < 0.0)
                {
                    CHECK_FALSE(reached.has_value());
                    CHECK(route.status == Outcome::NoRoute);
                }
                else
                {
                    REQUIRE(reached.has_value());
                    CHECK(std::abs(reached->lowerHeightHAE - expected) < 1e-8);
                    REQUIRE(route.status == Outcome::RouteFound);
                    CHECK(std::abs(route.arrivalMarginM + 100.0 - expected) < 1e-8);
                }
            }
        }
    }
}

TEST_CASE("Glide cutoffs and invalid requests revoke previously available paths", "[glide][planner]")
{
    REQUIRE_THROWS_AS(Planner(0), std::invalid_argument);
    REQUIRE_THROWS_AS(Planner(97), std::invalid_argument);
    Planner planner(12);
    auto input = request();
    REQUIRE(planner.solve(input, fullSearch()).status == Outcome::RegionComplete);
    REQUIRE(planner.point(destination.node).has_value());
    std::atomic<bool> cancel{true};
    auto limits = fullSearch();
    auto expected = Outcome::Incomplete;
    SECTION("One expansion is not a complete region") { limits.expansions = 1; }
    SECTION("An already canceled job cannot publish") { limits.cancel = &cancel; }
    SECTION("The execution budget has elapsed") { limits.deadline = Clock::now() - std::chrono::seconds(1); }
    SECTION("Expired state is unavailable")
    {
        input.revision.captured -= std::chrono::seconds(2);
        input.revision.validUntil = Clock::now() - std::chrono::seconds(1);
        expected = Outcome::Unknown;
    }
    SECTION("Future state is unavailable")
    {
        input.revision.captured += std::chrono::seconds(30);
        expected = Outcome::Unknown;
    }
    SECTION("Missing authorization for obstacle bounds is not an empty inventory")
    {
        input.scope = Planner::Scope::WithObstacles;
        input.revision.obstacles = 1;
        input.terrainBounded = true;
        input.utcSeconds = 150;
        expected = Outcome::Unknown;
    }
    SECTION("Wind outside its validated domain cannot default to calm")
    {
        input.wind.bounded = false;
        expected = Outcome::Unknown;
    }
    SECTION("A negative terrain reserve cannot increase reach")
    {
        input.margins.safetyHeightM = -1.0;
        expected = Outcome::Invalid;
    }
    SECTION("An unresolved height reserve cannot increase reach")
    {
        input.margins.safetyHeightM = Planner::unknown;
        expected = Outcome::Invalid;
    }
    SECTION("Capacity cannot grow during a solve")
    {
        input.radiusCells = 13;
        expected = Outcome::Invalid;
    }
    const auto result = planner.solve(input, limits);
    CHECK(result.status == expected);
    CHECK_FALSE(planner.point(destination.node).has_value());
    CHECK_FALSE(planner.best(0, 0).has_value());
    std::array<Planner::Point, 16> path{};
    CHECK(planner.path(destination.node, path.data(), path.size()) == 0);
}

TEST_CASE("Glide validity ends on expiry or the first mismatched dependency", "[glide][planner]")
{
    const auto now = Clock::now();
    const Planner::Revision accepted{1, 2, 3, 4, 5, 6, 7, 8, 9, now, now + std::chrono::seconds(2)};
    CHECK(accepted.current(accepted, now));
    CHECK_FALSE(accepted.current(accepted, now - std::chrono::milliseconds(1)));
    CHECK_FALSE(accepted.current(accepted, accepted.validUntil));
    using Revision = Planner::Revision;
    for (auto member : {&Revision::state, &Revision::configuration, &Revision::polar, &Revision::safetyMC,
                        &Revision::wind, &Revision::margins, &Revision::terrain, &Revision::obstacles,
                        &Revision::destination})
    {
        auto latest = accepted;
        ++(latest.*member);
        CHECK_FALSE(accepted.current(latest, now));
    }
}

TEST_CASE("Glide exchange admits only current results and keeps leased paths immutable", "[glide][exchange]")
{
    GlideExchange exchange(12);
    const auto original = request();
    const Planner::Target target{{4, 0, 1}, 100.0};
    const auto reserved = exchange.reservedBytes();
    CHECK_FALSE(exchange.acquire(original, Clock::now()).report());

    REQUIRE(exchange.solve(original, fullSearch(), target).status == Outcome::RouteFound);
    const auto held = exchange.acquire(original, Clock::now());
    REQUIRE(held.report());
    REQUIRE(held.planner());
    REQUIRE(held.planner()->point(target.node).has_value());
    const auto originalMargin = held.planner()->point(target.node)->marginM;
    CHECK(held.report()->safetyHeightM == original.margins.safetyHeightM);
    CHECK_FALSE(exchange.acquire(original, original.revision.validUntil).report());
    CHECK_FALSE(exchange.acquire(original, original.revision.captured - std::chrono::milliseconds(1)).report());

    auto latest = original;
    ++latest.revision.state;
    CHECK_FALSE(exchange.acquire(latest, Clock::now()).report());
    latest = original;
    // Independent caches can reuse a generation number. The lease is bound to the exact captured snapshot.
    latest.terrain = std::make_shared<const Snapshot>(*original.terrain);
    CHECK_FALSE(exchange.acquire(latest, Clock::now()).report());
    latest = original;
    ++latest.revision.margins;
    CHECK_FALSE(exchange.acquire(latest, Clock::now()).report());
    latest = original;
    latest.margins.safetyHeightM += 25.0;
    CHECK_FALSE(exchange.acquire(latest, Clock::now()).report());
    latest.margins.safetyHeightM = Planner::unknown;
    CHECK_FALSE(exchange.acquire(latest, Clock::now()).report());

    latest.margins.safetyHeightM = original.margins.safetyHeightM + 25.0;
    ++latest.revision.margins;
    REQUIRE(exchange.solve(latest, fullSearch(), target).status == Outcome::RouteFound);
    const auto updated = exchange.acquire(latest, Clock::now());
    REQUIRE(updated.report());
    REQUIRE(updated.planner());
    CHECK(updated.planner() != held.planner());
    CHECK(updated.report()->revision.margins == latest.revision.margins);
    CHECK(updated.report()->safetyHeightM == latest.margins.safetyHeightM);
    REQUIRE(updated.planner()->point(target.node).has_value());
    CHECK(updated.planner()->point(target.node)->marginM == Approx(originalMargin - 25.0));
    CHECK_FALSE(exchange.acquire(original, Clock::now()).report());
    CHECK(held.report()->revision.margins == original.revision.margins);
    REQUIRE(held.planner()->point(target.node).has_value());
    CHECK(held.planner()->point(target.node)->marginM == Approx(originalMargin));

    latest.margins.safetyHeightM = original.margins.safetyHeightM;
    ++latest.revision.margins;
    CHECK_FALSE(exchange.acquire(latest, Clock::now()).report());
    auto partial = fullSearch();
    partial.expansions = 1;
    CHECK(exchange.solve(latest, partial, target).status == Outcome::Incomplete);
    CHECK_FALSE(exchange.acquire(latest, Clock::now()).planner());
    auto previous = latest;
    previous.margins.safetyHeightM += 25.0;
    --previous.revision.margins;
    CHECK_FALSE(exchange.acquire(previous, Clock::now()).report());
    CHECK(exchange.reservedBytes() == reserved);
    REQUIRE(held.planner()->point(target.node).has_value());
    CHECK(held.planner()->point(target.node)->marginM == Approx(originalMargin));
}

TEST_CASE("Glide exchange withdraws on workspace exhaustion and recovers after one lease releases", "[glide][exchange]")
{
    auto exchange = std::make_unique<GlideExchange>(12);
    auto input = request();
    auto latestPublished = input;
    const Planner::Target target{{4, 0, 1}, 100.0};
    std::array<GlideExchange::Lease, 3> held;
    const auto reserved = exchange->reservedBytes();
    for (auto& lease : held)
    {
        REQUIRE(exchange->solve(input, fullSearch(), target).status == Outcome::RouteFound);
        lease = exchange->acquire(input, Clock::now());
        REQUIRE(lease.report());
        REQUIRE(lease.planner());
        CHECK(lease.report()->revision.state == input.revision.state);
        CHECK(lease.report()->safetyHeightM == input.margins.safetyHeightM);
        latestPublished = input;
        ++input.revision.state;
        ++input.revision.margins;
        input.margins.safetyHeightM += 25.0;
    }
    CHECK(held[0].planner() != held[1].planner());
    CHECK(held[0].planner() != held[2].planner());
    CHECK(held[1].planner() != held[2].planner());

    const auto exhausted = exchange->solve(input, fullSearch(), target);
    CHECK(exhausted.status == Outcome::Incomplete);
    CHECK(exhausted.revision.state == input.revision.state);
    CHECK(exhausted.safetyHeightM == input.margins.safetyHeightM);
    CHECK_FALSE(exchange->acquire(input, Clock::now()).report());
    CHECK_FALSE(exchange->acquire(latestPublished, Clock::now()).report());
    CHECK(held[0].report()->safetyHeightM == input.margins.safetyHeightM - 75.0);
    CHECK(held[2].report()->safetyHeightM == input.margins.safetyHeightM - 25.0);

    held[1] = GlideExchange::Lease{};
    REQUIRE(exchange->solve(input, fullSearch(), target).status == Outcome::RouteFound);
    auto recovered = exchange->acquire(input, Clock::now());
    REQUIRE(recovered.report());
    REQUIRE(recovered.planner());
    REQUIRE(recovered.planner()->point(target.node).has_value());
    const auto recoveredMargin = recovered.planner()->point(target.node)->marginM;
    CHECK(recovered.report()->revision.state == input.revision.state);
    CHECK(recovered.report()->safetyHeightM == input.margins.safetyHeightM);
    CHECK(exchange->reservedBytes() == reserved);

    exchange.reset();
    const auto recoveredPoint = recovered.planner()->point(target.node);
    const auto firstPoint = held[0].planner()->point(target.node);
    const auto thirdPoint = held[2].planner()->point(target.node);
    REQUIRE(recoveredPoint.has_value());
    REQUIRE(firstPoint.has_value());
    REQUIRE(thirdPoint.has_value());
    CHECK(recoveredPoint->marginM == Approx(recoveredMargin));
    CHECK(firstPoint->marginM == Approx(recoveredMargin + 75.0));
    CHECK(thirdPoint->marginM == Approx(recoveredMargin + 25.0));
    std::array<Planner::Point, 8> path{};
    CHECK(recovered.planner()->path(target.node, path.data(), path.size()) == 5);
}
