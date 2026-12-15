/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <rocky/GlidePerformance.h>
#include <rocky/GlideLandings.h>
#include <atomic>
#include <chrono>
#include <optional>

namespace ROCKY_NAMESPACE
{
    //! Bounded planning on a local heading lattice. One worker owns a planner and all of its results.
    //! Evaluation only. Curvature and speed transitions are instantaneous in the affine grid.
    //! Search results are sampled trajectories under an explicit model, never landing authorizations.
    class ROCKY_EXPORT GlidePlanner
    {
    public:
        using Clock = std::chrono::steady_clock;
        static constexpr double unknown = std::numeric_limits<double>::quiet_NaN();

        //! Reference polars use horizontal true airspeed and positive downward sink in m/s.
        //! Turn polar must bound the entire allowed bank range. Mass includes ballast.
        struct Aircraft
        {
            QuadraticGlidePolar straight{}, turn{};
            double referenceMassKg = unknown, massKg = unknown;
            double referenceDensity = unknown, density = unknown; // kg/m^3
            double sinkMultiplier = unknown, minimumRadiusM = unknown, maxBankDeg = unknown; // Ground-path radius.
            double transitionLossM = unknown; // Additional conservative loss per turn, excluding speed energy.
            bool configurationValid = false;  // Unpowered drag, loading and scale model validated by the host.
        };

        //! One steady SI wind envelope covering the entire search area, height and flight time.
        struct Wind
        {
            double east = unknown, north = unknown, uncertainty = unknown, downward = unknown;
            bool bounded = false;
        };

        struct Margins
        {
            double safetyHeightM = unknown, obstacleClearanceM = unknown;
            double terrainErrorM = unknown, altitudeErrorM = unknown;
            double halfWidthM = unknown; // Includes navigation, projection, drift and maneuver uncertainty.
        };

        //! Host revision tokens are immutable. Changes to the safety allowance require a new margins token.
        struct Revision
        {
            std::uint64_t state = 0, configuration = 0, polar = 0, safetyMC = 0, wind = 0, margins = 0;
            std::uint64_t terrain = 0, obstacles = 0, destination = 0;
            Clock::time_point captured{}, validUntil{}; // Expiry is the earliest of all input deadlines.

            //! Matches all applicable identities and rejects future, expired and superseded fixes.
            bool current(const Revision& latest, Clock::time_point now) const noexcept;
        };

        enum class Scope { TerrainPreview, WithObstacles };
        enum class Policy { Safety, MCZero };
        enum class Status { Invalid, Unknown, Incomplete, RegionComplete, RouteFound, NoRoute };
        enum class Step { Origin, Straight, Left, Right };
        enum class Constraint { Terrain, Obstacle };

        //! Evidence at one lattice cell. Different approaches may meet different constraints.
        //! Absence of a sample never grants clearance across an unassessed interior.
        struct Evidence
        {
            bool reached = false, terrain = false, obstacle = false, unknownCoverage = false;
            bool wind = false, maneuver = false;
        };

        //! Coordinates in grid cells from the fix. Heading 0 follows grid north, then clockwise quarter turns.
        struct Node
        {
            int x = 0, y = 0;
            unsigned heading = 0;
        };

        struct Input
        {
            std::shared_ptr<const TerrainGridCache::Snapshot> terrain;
            GlideLandings::Ptr hazards;
            Revision revision;
            std::int64_t utcSeconds = 0;
            Aircraft aircraft;
            Wind wind;
            Margins margins;
            double longitude = unknown, latitude = unknown, heightHAE = unknown;
            double gridNorthDeg = 0.0, initialSpeed = unknown;
            unsigned initialHeading = 0;
            double safetyMC = unknown;
            Policy policy = Policy::Safety;
            Scope scope = Scope::WithObstacles;
            bool terrainBounded = false; // Independent evidence for the entire operating envelope.
            double spacingM = 250.0; // Also the ground turn radius.
            unsigned radiusCells = 48;
        };

        struct Target
        {
            Node node;
            double minimumArrivalHAE = unknown; // Includes terminal reserves, independent of en-route clearance.
        };

        struct Limits
        {
            Clock::time_point deadline{};
            std::size_t expansions = 0;
            const std::atomic<bool>* cancel = nullptr; // Optional borrowed flag, live throughout solve.
        };

        struct Point
        {
            Node node;
            Step incoming = Step::Origin;
            double longitude = unknown, latitude = unknown, lowerHeightHAE = unknown;
            double marginM = unknown; // Minimum over the incoming swept footprint, including its endpoint.
            double speedMps = unknown; // Planned straight airspeed at this node.
            Constraint constraint = Constraint::Terrain;
            TerrainGrid::Bounds footprint{}; // Incoming clearance box, not an interpolated critical post.
            double elapsedSeconds = 0.0;
        };

        struct Report
        {
            Status status = Status::Invalid;
            Revision revision;
            Policy policy = Policy::Safety;
            Scope scope = Scope::WithObstacles;
            std::uint64_t generation = 0, elapsedNs = 0;
            std::size_t expanded = 0, reachedCells = 0, footprintQueries = 0, reusedQueries = 0;
            std::size_t terrainLimits = 0, obstacleLimits = 0, unknownLimits = 0, extentLimits = 0, windLimits = 0;
            std::size_t maneuverLimits = 0;
            double arrivalMarginM = unknown, safetyHeightM = unknown;
            std::optional<Point> limiting; // Selected route's least corridor margin, separate from arrival.
            std::int64_t obstacleHorizonSeconds = 0;

            //! Check before every publication. The latest host input must identify the same selection and snapshot.
            bool current(const Input& latest, Clock::time_point now) const noexcept;
        };

        //! Bounds the departure height in the terrain-only evaluation lattice. Heights are WGS84 HAE.
        //! Departure heights are available only when status is RouteFound. No live result is published.
        struct ReturnReport
        {
            Status status = Status::Invalid;
            Revision revision;
            double lowerBoundDepartureHeightHAE = unknown, validatedDepartureHeightHAE = unknown;
            std::size_t backwardExpansions = 0, forwardExpansions = 0;
            std::uint64_t elapsedNs = 0;
        };

        //! Reserve fixed storage once. Throws invalid_argument outside 1..96 cells or bad_alloc on exhaustion.
        explicit GlidePlanner(unsigned capacityCells);
        ~GlidePlanner();
        GlidePlanner(const GlidePlanner&) = delete;
        GlidePlanner& operator=(const GlidePlanner&) = delete;

        //! Dijkstra region or A* to one exact pose. Invalidates the previous result, including on cancellation.
        //! No allocations or file access by the solver. Pin a resident snapshot for predictable query latency.
        Report solve(const Input&, const Limits&, std::optional<Target> target = {}) noexcept;

        //! Find and forward-check a departure height within toleranceM of the lattice minimum.
        //! Accepts only Safety and TerrainPreview. Search and forward check share one absolute budget.
        //! The successful path is available until the next solve. The input height is ignored.
        ReturnReport solveReturnAltitude(const Input&, const Limits&, Target, double toleranceM) noexcept;

        //! Only settled samples of a completed region or the selected terminal of a completed route are exposed.
        std::optional<Point> point(Node) const noexcept;

        //! Best settled heading at this cell. Absent outside a completed region.
        std::optional<Point> best(int x, int y) const noexcept;

        //! Return tested approach outcomes within a completed region, including blocked cells.
        std::optional<Evidence> evidence(int x, int y) const noexcept;

        //! Writes a checked path from the origin to the sample. Returns zero on failure or insufficient storage.
        std::size_t path(Node, Point* output, std::size_t capacity) const noexcept;

        //! Byte charge for reserved solver objects and arrays, excluding allocator metadata and borrowed inputs.
        std::size_t reservedBytes() const noexcept;

    private:
        struct Impl;
        std::unique_ptr<Impl> _impl;
    };
}
