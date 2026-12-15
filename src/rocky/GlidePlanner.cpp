/**
 * rocky c++
 * MIT License
 */
#include "GlidePlanner.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <tuple>

using namespace ROCKY_NAMESPACE;

namespace
{
    constexpr double pi = 3.14159265358979323846;
    constexpr double gravity = 9.80665;
    constexpr double infinity = std::numeric_limits<double>::infinity();
    constexpr unsigned none = std::numeric_limits<unsigned>::max();
    constexpr std::array<int, 4> dx{0, 1, 0, -1}, dy{1, 0, -1, 0};

    //! Reject NaN, infinity and negative allowances before any path arithmetic.
    bool allowance(double value) noexcept
    {
        return value >= 0.0 && std::isfinite(value);
    }

    //! First-order similarity correction, only within the configuration validated by the host.
    QuadraticGlidePolar corrected(QuadraticGlidePolar p, double scale, double drag) noexcept
    {
        return {p.a * drag / scale, p.b * drag, p.c * scale * drag, p.minimumSpeed * scale, p.maximumSpeed * scale};
    }

    //! Intersect turn-polar support with a conservative all-heading bank bound before optimizing.
    //! With constant TAS in steady wind, lateral acceleration is groundSpeed^2 / (radius * cos(crab)).
    std::optional<GlideSpeed> turnSpeed(QuadraticGlidePolar polar, double radius, double bank,
        double wind, double down, double mc) noexcept
    {
        if (!(wind < polar.maximumSpeed)) return {};
        const double limit = gravity * std::tan(bank * pi / 180.0) * radius;
        const auto permitted = [=](double speed) {
            if (!(speed > wind)) return false;
            const double fastest = speed + wind;
            const double ratio = wind / speed;
            return fastest * fastest <= limit * std::sqrt(1.0 - ratio * ratio);
        };
        // The acceleration bound decreases then increases, with a single stationary point above |W|.
        const double minimum = std::clamp(wind * (1.0 + std::sqrt(3.0)) / 2.0, polar.minimumSpeed, polar.maximumSpeed);
        if (!permitted(minimum)) return {};
        const auto feasibleEnd = [&](double value) {
            if (permitted(value)) return value;
            double valid = minimum;
            for (unsigned i = 0; i < 48; ++i)
            {
                const double midpoint = (valid + value) * 0.5;
                if (permitted(midpoint)) valid = midpoint;
                else value = midpoint;
            }
            return valid;
        };
        polar.minimumSpeed = feasibleEnd(polar.minimumSpeed);
        polar.maximumSpeed = feasibleEnd(polar.maximumSpeed);
        return glideSpeed(polar, {-wind, 0, down}, mc);
    }

    //! No recovery credit on deceleration. Only charge increases in kinetic energy.
    double speedCost(double from, double to) noexcept
    {
        return std::max(0.0, (to - from) * (to + from)) / (2.0 * gravity);
    }

    enum class Rounding { Nearest, Down, Up };

    //! Bound the exact sum of the represented terms without changing the thread's rounding mode.
    //! The difference from the larger-magnitude term recovers the rounding residual.
    double addLoss(double height, double loss, Rounding rounding) noexcept
    {
        const auto sum = height + loss;
        if (rounding == Rounding::Nearest || loss == 0.0) return sum;
        if (!std::isfinite(sum)) return rounding == Rounding::Down ? std::nextafter(sum, -infinity) : sum;
        const bool heightLarger = std::abs(height) >= loss;
        const auto large = heightLarger ? height : loss;
        const auto small = heightLarger ? loss : height;
        const auto residual = small - (sum - large);
        if (rounding == Rounding::Down && residual < 0.0) return std::nextafter(sum, -infinity);
        if (rounding == Rounding::Up && residual > 0.0) return std::nextafter(sum, infinity);
        return sum;
    }
}

bool GlidePlanner::Revision::current(const Revision& latest, Clock::time_point now) const noexcept
{
    return state && configuration && polar && safetyMC && wind && margins && terrain &&
        captured != Clock::time_point{} && captured <= now && now < validUntil &&
        std::tie(state, configuration, polar, safetyMC, wind, margins, terrain, obstacles, destination, captured, validUntil) ==
        std::tie(latest.state, latest.configuration, latest.polar, latest.safetyMC, latest.wind, latest.margins,
            latest.terrain, latest.obstacles, latest.destination, latest.captured, latest.validUntil);
}

bool GlidePlanner::Report::current(const Input& latest, Clock::time_point now) const noexcept
{
    return (status == Status::RegionComplete || status == Status::RouteFound) &&
        revision.current(latest.revision, now) && safetyHeightM == latest.margins.safetyHeightM &&
        scope == latest.scope && policy == latest.policy && latest.aircraft.configurationValid &&
        latest.wind.bounded && latest.terrain && latest.terrain->grid && latest.terrain->generation == generation &&
        (scope == Scope::TerrainPreview || (latest.terrainBounded && latest.hazards &&
            latest.utcSeconds <= std::numeric_limits<std::int64_t>::max() - obstacleHorizonSeconds &&
            latest.hazards->obstaclesCurrent(latest.utcSeconds) &&
            latest.hazards->obstaclesCurrent(latest.utcSeconds + obstacleHorizonSeconds)));
}

struct GlidePlanner::Impl
{
    struct Label
    {
        double loss = infinity, priority = infinity, margin = unknown, elapsed = 0;
        unsigned parent = none, queue = none;
        Step step = Step::Origin;
        bool settled = false;
        Constraint constraint = Constraint::Terrain;
    };

    enum class Limit : unsigned char { Unread, Terrain, Obstacle, Unknown };
    struct Floor
    {
        double required = infinity;
        Limit limit = Limit::Unread;
    };
    struct Cell : Evidence
    {
        // Undirected horizontal and vertical segments and the shared square enclosing all four turn arcs.
        std::array<Floor, 3> floors{};
    };

    struct Leg
    {
        double entryLoss = 0, originLoss = 0, length = 0, sinkGradient = 0, transitionLoss = 0, seconds = 0;
    };

    const unsigned capacity;
    const unsigned side;
    const unsigned cells;
    std::unique_ptr<Label[]> labels;
    std::unique_ptr<Cell[]> grid;
    std::unique_ptr<unsigned[]> heap;
    unsigned queued = 0;
    unsigned terminal = none;
    Input input;
    Report report;
    std::optional<Target> goal;
    Rounding terrainRounding = Rounding::Nearest;
    double sinNorth = 0, cosNorth = 1, lonStep = 0, latStep = 0, halfSpacing = 0;
    std::array<std::array<double, 2>, 4> footprintPadding{};
    std::array<std::array<Leg, 4>, 4> legs{};
    double startHeight = 0, unitLowerLoss = 0, originRequired = 0;
    std::array<std::optional<GlideSpeed>, 4> speeds;
    std::optional<GlideSpeed> turn;

    //! Allocate the full declared lattice once. The caller validates capacity before construction.
    explicit Impl(unsigned radius) :
        capacity(radius), side(2 * radius + 1), cells(side * side), labels(new Label[cells * 4]),
        grid(new Cell[cells]), heap(new unsigned[cells * 4]) { }

    //! Invalidate previous results and retain the new dependencies for one search.
    void reset(const Input& request, std::optional<Target> target, Rounding rounding = Rounding::Nearest) noexcept
    {
        report = {};
        queued = 0;
        terminal = none;
        input = request;
        goal = target;
        terrainRounding = rounding;
        report.scope = input.scope;
        report.policy = input.policy;
        report.safetyHeightM = input.margins.safetyHeightM;
        report.revision = input.revision;
        report.generation = input.terrain ? input.terrain->generation : 0;
        std::fill_n(grid.get(), cells, Cell{});
        std::fill_n(labels.get(), cells * 4, Label{});
    }

    //! Close the search deadline and drop borrowed data while preserving reconstructed paths.
    void finish(const Limits& limits, Clock::time_point start) noexcept
    {
        input.terrain.reset();
        input.hazards.reset();
        if (report.status != Status::Invalid && report.status != Status::Unknown && expired(limits))
            report.status = Status::Incomplete;
        if (report.status == Status::Incomplete)
        {
            report.reachedCells = 0;
            report.arrivalMarginM = unknown;
            report.limiting.reset();
        }
        report.elapsedNs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
    }

    //! Tests the circular search extent before indexing, including untrusted integer endpoints.
    bool inside(int x, int y) const noexcept
    {
        const auto radius = static_cast<int>(input.radiusCells);
        return x >= -radius && x <= radius && y >= -radius && y <= radius && x*x + y*y <= radius*radius;
    }

    //! Encodes a prechecked cell and arrival heading in the fixed-capacity arrays.
    unsigned index(Node node) const noexcept
    {
        const auto x = static_cast<unsigned>(node.x + static_cast<int>(capacity));
        const auto y = static_cast<unsigned>(node.y + static_cast<int>(capacity));
        return ((y * side + x) * 4u) + node.heading;
    }

    //! Recovers the sample pose from one queue or predecessor entry.
    Node nodeAt(unsigned id) const noexcept
    {
        return {static_cast<int>(id / 4 % side) - static_cast<int>(capacity),
            static_cast<int>(id / 4 / side) - static_cast<int>(capacity), id % 4};
    }

    //! Defines the local affine grid using the WGS84 radii of curvature at the captured fix.
    bool position() noexcept
    {
        if (!(std::abs(input.latitude) <= 80.0 && std::abs(input.longitude) < 180.0 &&
            std::abs(input.gridNorthDeg) <= 360.0 && std::abs(input.heightHAE) <= 30000.0)) return false;
        const double latitude = input.latitude * pi / 180.0;
        const double eccentricity2 = 6.6943799901413165e-3;
        const double sine = std::sin(latitude);
        const double t = 1.0 - eccentricity2 * sine * sine;
        const double n = 6378137.0 / std::sqrt(t);
        const double m = n * (1.0 - eccentricity2) / t;
        lonStep = 180.0 / (pi * n * std::cos(latitude));
        latStep = 180.0 / (pi * m);
        sinNorth = std::sin(input.gridNorthDeg * pi / 180.0);
        cosNorth = std::cos(input.gridNorthDeg * pi / 180.0);
        const double span = (input.radiusCells + 2.0) * input.spacingM + input.margins.halfWidthM;
        if (!(std::abs(input.longitude) + span * lonStep < 180 && std::abs(input.latitude) + span * latStep <= 81))
            return false;

        // A point, axis segment or unit square bounds every edge, independent of its midpoint.
        halfSpacing = 0.5 * input.spacingM;
        for (int height = 0; height <= 1; ++height)
            for (int width = 0; width <= 1; ++width)
                footprintPadding[width + 2 * height] = {
                    halfSpacing * (width * std::abs(cosNorth) + height * std::abs(sinNorth)) + input.margins.halfWidthM,
                    halfSpacing * (width * std::abs(sinNorth) + height * std::abs(cosNorth)) + input.margins.halfWidthM};
        return true;
    }

    //! Reject incomplete models. A terrain-only preview is a separate, explicit caller choice.
    bool valid() noexcept
    {
        const auto& a = input.aircraft;
        const auto& m = input.margins;
        const auto& w = input.wind;
        return input.radiusCells && input.radiusCells <= capacity && input.initialHeading < 4 &&
            input.spacingM >= 10 && input.spacingM * input.radiusCells <= 30000 &&
            input.initialSpeed > 0 && input.initialSpeed <= 200 &&
            (input.policy == Policy::Safety || input.policy == Policy::MCZero) &&
            (input.scope == Scope::TerrainPreview || input.scope == Scope::WithObstacles) &&
            allowance(input.safetyMC) && allowance(m.safetyHeightM) && allowance(m.obstacleClearanceM) &&
            allowance(m.halfWidthM) && allowance(m.altitudeErrorM) && allowance(m.terrainErrorM) &&
            a.referenceMassKg > 0 && a.massKg > 0 && a.density > 0 && a.referenceDensity > 0 &&
            a.sinkMultiplier >= 1 && a.minimumRadiusM > 0 && a.maxBankDeg > 0 && a.maxBankDeg < 90 &&
            allowance(a.transitionLossM) && std::isfinite(a.minimumRadiusM) &&
            (!w.bounded || (std::isfinite(w.east) && std::isfinite(w.north) &&
                allowance(w.uncertainty) && allowance(w.downward))) &&
            (!goal || (inside(goal->node.x, goal->node.y) && goal->node.heading < 4 &&
                std::isfinite(goal->minimumArrivalHAE) && input.revision.destination)) && position();
    }

    //! Cache fixed edge terms for this solve, including the distinct energy cost at the starting pose.
    //! Leave the path-loss additions and sink multiplication ordered at the point of clearance testing.
    void prepareLeg(unsigned heading, Step step) noexcept
    {
        const bool straight = step == Step::Straight;
        const unsigned nextHeading = straight ? heading : (heading + (step == Step::Left ? 3u : 1u)) % 4;
        const auto& from = speeds[heading];
        const auto& to = speeds[nextHeading];
        const auto& speed = straight ? from : turn;
        if (!from || !to || !speed) return;

        const auto length = straight ? input.spacingM : input.spacingM * (pi / 2.0);
        legs[heading][static_cast<unsigned>(step)] = {
            speedCost(from->trueAirspeed, speed->trueAirspeed),
            speedCost(input.initialSpeed, speed->trueAirspeed),
            length, speed->downwardSpeed / speed->groundSpeed,
            straight ? 0 : input.aircraft.transitionLossM + speedCost(speed->trueAirspeed, to->trueAirspeed),
            length / speed->groundSpeed};
    }

    //! Optimize each straight under the adverse component envelope. A turn must support every tangent.
    bool performance() noexcept
    {
        const auto& a = input.aircraft;
        const auto& w = input.wind;
        const double scale = std::sqrt((a.massKg / a.referenceMassKg) * (a.referenceDensity / a.density));
        const auto straight = corrected(a.straight, scale, a.sinkMultiplier);
        const auto banked = corrected(a.turn, scale, a.sinkMultiplier);
        const double mc = input.policy == Policy::Safety ? input.safetyMC : 0.0;
        if (!glideSpeed(straight, {}, mc) || !glideSpeed(banked, {}, mc) ||
            straight.maximumSpeed > 200.0 || banked.maximumSpeed > 200.0 ||
            input.initialSpeed < straight.minimumSpeed || input.initialSpeed > straight.maximumSpeed)
            return false;

        unitLowerLoss = infinity;
        for (unsigned h = 0; h < 4; ++h)
        {
            const double east = dx[h] * cosNorth + dy[h] * sinNorth;
            const double north = dy[h] * cosNorth - dx[h] * sinNorth;
            const double tail = w.east * east + w.north * north - w.uncertainty;
            const double cross = std::abs(w.east * north - w.north * east) + w.uncertainty;
            const auto optimum = glideSpeed(straight, {tail, cross, w.downward}, mc);
            speeds[h] = optimum;
            if (optimum) unitLowerLoss = std::min(unitLowerLoss, optimum->downwardSpeed / optimum->groundSpeed);
        }
        // At fixed airspeed V the slowest ground speed over all headings is V - |W|.
        const double bound = std::hypot(w.east, w.north) + w.uncertainty;
        turn = input.spacingM < a.minimumRadiusM ? std::nullopt :
            turnSpeed(banked, input.spacingM, a.maxBankDeg, bound, w.downward, mc);
        if (turn) unitLowerLoss = std::min(unitLowerLoss, turn->downwardSpeed / turn->groundSpeed);
        for (unsigned h = 0; h < 4; ++h)
        {
            prepareLeg(h, Step::Straight);
            prepareLeg(h, Step::Left);
            prepareLeg(h, Step::Right);
        }
        return true;
    }

    //! A monotone A* lower bound. No turn penalty, obstacles or future speed change improves this bound.
    double estimate(Node pose) const noexcept
    {
        if (!goal) return 0;
        return std::hypot(pose.x - goal->node.x, pose.y - goal->node.y) * input.spacingM * unitLowerLoss;
    }

    //! Deterministic ordering gives equal-cost searches reproducible predecessors.
    bool before(unsigned a, unsigned b) const noexcept
    {
        return labels[a].priority < labels[b].priority ||
            (labels[a].priority == labels[b].priority && a < b);
    }

    //! Heap moves update the reverse index, so an improved label never appends a duplicate.
    void move(unsigned slot, unsigned id) noexcept
    {
        heap[slot] = id;
        labels[id].queue = slot;
    }

    //! Inserts or decreases a key in the bounded open set.
    void push(unsigned id) noexcept
    {
        auto slot = labels[id].queue;
        if (slot == none) slot = queued++;
        while (slot > 0 && before(id, heap[(slot - 1) / 2]))
        {
            move(slot, heap[(slot - 1) / 2]);
            slot = (slot - 1) / 2;
        }
        move(slot, id);
    }

    //! Settles the least-cost pose and restores the priority queue.
    unsigned pop() noexcept
    {
        const auto id = heap[0];
        labels[id].queue = none;
        labels[id].settled = true;
        const auto last = heap[--queued];
        unsigned slot = 0;
        while (2 * slot + 1 < queued)
        {
            auto child = 2 * slot + 1;
            if (child + 1 < queued && before(heap[child + 1], heap[child])) ++child;
            if (!before(heap[child], last)) break;
            move(slot, heap[child]);
            slot = child;
        }
        if (queued) move(slot, last);
        return id;
    }

    //! Bound the complete segment or swept quarter-turn square, including the safety and uncertainty pads.
    TerrainGrid::Bounds footprint(int x, int y, int width, int height) const noexcept
    {
        const double midX = (2 * x + width) * halfSpacing, midY = (2 * y + height) * halfSpacing;
        const double east = midX * cosNorth + midY * sinNorth;
        const double north = midY * cosNorth - midX * sinNorth;
        const auto [padE, padN] = footprintPadding[width + 2 * height];
        return {
            input.longitude + (east - padE) * lonStep, input.latitude + (north - padN) * latStep,
            input.longitude + (east + padE) * lonStep, input.latitude + (north + padN) * latStep};
    }

    //! Resolve one complete clearance footprint. A missing contributor cannot be inferred from its neighbors.
    Floor assess(int x, int y, int width, int height) noexcept
    {
        ++report.footprintQueries;
        const auto& m = input.margins;
        const auto box = footprint(x, y, width, height);
        double highest;
        if (input.scope == Scope::TerrainPreview)
            highest = input.terrain->grid->previewMaximum(box);
        else
        {
            const auto terrain = input.terrain->grid->footprintExtrema(box);
            if (!terrain.complete()) return {infinity, Limit::Unknown};
            highest = terrain.maximum;
        }
        if (!std::isfinite(highest)) return {infinity, Limit::Unknown};
        const auto terrainWithError = addLoss(highest, m.terrainErrorM, terrainRounding);
        Floor floor{addLoss(terrainWithError, m.safetyHeightM, terrainRounding), Limit::Terrain};
        if (input.scope == Scope::WithObstacles)
        {
            const auto obstacles = input.hazards->obstacles(box, input.utcSeconds);
            if (obstacles.status != GlideLandings::ObstacleStatus::Known) return {infinity, Limit::Unknown};
            if (obstacles.maximumHAE)
            {
                const double required = *obstacles.maximumHAE + m.obstacleClearanceM;
                if (!std::isfinite(required)) return {infinity, Limit::Unknown};
                if (required > floor.required) floor = {required, Limit::Obstacle};
            }
        }
        if (!std::isfinite(floor.required)) return {infinity, Limit::Unknown};
        return floor;
    }

    //! Reuse conservative heights for both traversal directions and all tangent headings.
    Floor floorFor(Node a, Node b) noexcept
    {
        const auto x = std::min(a.x, b.x), y = std::min(a.y, b.y);
        const int width = std::abs(a.x - b.x), height = std::abs(a.y - b.y);
        const unsigned kind = width && height ? 2u : width ? 0u : 1u;
        auto& floor = grid[index({x, y, 0}) / 4].floors[kind];
        if (floor.limit == Limit::Unread) floor = assess(x, y, width, height);
        else ++report.reusedQueries;
        return floor;
    }

    //! Classify the binding constraint. Equality at the reserved height is permitted.
    bool permits(const Floor& floor, double loss, Cell& cell) noexcept
    {
        if (floor.limit == Limit::Unknown || !allowance(loss))
        {
            cell.unknownCoverage = true;
            ++report.unknownLimits;
        }
        else if (startHeight - loss >= floor.required) return true;
        else if (floor.limit == Limit::Obstacle)
        {
            cell.obstacle = true;
            ++report.obstacleLimits;
        }
        else
        {
            cell.terrain = true;
            ++report.terrainLimits;
        }
        return false;
    }

    //! One prescribed airspeed per heading makes lower-loss arrivals dominate all others at the same pose.
    void expand(unsigned id, Node from, Step step) noexcept
    {
        const auto heading = from.heading;
        const bool straight = step == Step::Straight;
        const unsigned nextHeading = straight ? heading : (heading + (step == Step::Left ? 3u : 1u)) % 4;
        Node next{from.x + dx[heading], from.y + dy[heading], nextHeading};
        if (!straight)
        {
            next.x += dx[nextHeading];
            next.y += dy[nextHeading];
        }
        if (!inside(next.x, next.y))
        {
            ++report.extentLimits;
            return;
        }
        const unsigned child = index(next);
        auto& dst = labels[child];
        if (dst.settled) return;
        const auto& fromSpeed = speeds[heading];
        const auto& toSpeed = speeds[nextHeading];
        const auto& legSpeed = straight ? fromSpeed : turn;
        auto& cell = grid[child / 4];
        if (!fromSpeed || !toSpeed)
        {
            cell.wind = true;
            ++report.windLimits;
            return;
        }
        if (!legSpeed)
        {
            cell.maneuver = true;
            ++report.maneuverLimits;
            return;
        }

        const auto& leg = legs[heading][static_cast<unsigned>(step)];
        const auto entryLoss = labels[id].step == Step::Origin ? leg.originLoss : leg.entryLoss;
        const auto loss = labels[id].loss + entryLoss + leg.length * leg.sinkGradient + leg.transitionLoss;
        if (loss >= dst.loss) return;
        const auto elapsed = labels[id].elapsed + leg.seconds;
        const auto floor = floorFor(from, next);
        if (!permits(floor, loss, cell)) return;
        dst.constraint = floor.limit == Limit::Terrain ? Constraint::Terrain : Constraint::Obstacle;

        dst.elapsed = elapsed;
        dst.loss = loss;
        dst.margin = startHeight - loss - floor.required;
        dst.priority = loss + estimate(next);
        dst.parent = id;
        dst.step = step;
        push(child);
    }

    //! Test time only on settled output. Pruning a slower low-loss arrival by time could discard a faster
    //! alternative at the same pose and make increasing the requested safety height appear to add reach.
    bool withinHorizon(double elapsed) noexcept
    {
        if (!(elapsed >= 0.0 && elapsed <= 86400.0)) return false;
        if (input.scope != Scope::WithObstacles) return true;
        const auto travel = static_cast<std::int64_t>(std::ceil(elapsed));
        if (input.utcSeconds > std::numeric_limits<std::int64_t>::max() - travel ||
            !input.hazards->obstaclesCurrent(input.utcSeconds + travel)) return false;
        report.obstacleHorizonSeconds = std::max(report.obstacleHorizonSeconds, travel);
        return true;
    }

    //! Test cancellation and absolute deadlines on the worker, including at publication.
    bool expired(const Limits& limits) const noexcept
    {
        return (limits.cancel && limits.cancel->load(std::memory_order_relaxed)) ||
            Clock::now() >= std::min(limits.deadline, input.revision.validUntil);
    }

    //! Validate the common input and prepare costs for either search direction.
    std::optional<Status> unavailable(const Limits& limits, Clock::time_point now) noexcept
    {
        if (!valid()) return Status::Invalid;
        if (!input.revision.current(input.revision, now) || !input.wind.bounded || !input.aircraft.configurationValid ||
            !input.terrain || !input.terrain->grid || !input.terrain->generation ||
            (input.scope == Scope::WithObstacles && (!input.terrainBounded || !input.hazards || !input.revision.obstacles)))
            return Status::Unknown;
        if (expired(limits) || limits.expansions == 0) return Status::Incomplete;
        if (!performance()) return Status::Invalid;
        if (!speeds[input.initialHeading]) return Status::Unknown;
        return {};
    }

    //! Search to exhaustion for the region, or terminate when the optimal target heading is settled.
    Status run(const Limits& limits, Clock::time_point now) noexcept
    {
        if (const auto status = unavailable(limits, now)) return *status;
        const auto origin = index({0, 0, input.initialHeading});
        const auto destination = goal ? index(goal->node) : none;
        startHeight = input.heightHAE - input.margins.altitudeErrorM;
        const auto floor = assess(0, 0, 0, 0);
        originRequired = floor.required;
        if (!permits(floor, 0, grid[origin / 4]))
        {
            if (floor.limit == Limit::Unknown) return Status::Unknown;
            return goal ? Status::NoRoute : Status::RegionComplete;
        }
        labels[origin].constraint = floor.limit == Limit::Terrain ? Constraint::Terrain : Constraint::Obstacle;
        labels[origin].loss = 0;
        labels[origin].priority = 0;
        labels[origin].margin = startHeight - floor.required;
        push(origin);
        while (queued)
        {
            if (expired(limits) || report.expanded >= limits.expansions) return Status::Incomplete;
            const auto id = pop();
            ++report.expanded;
            if ((!goal || id == destination) && !withinHorizon(labels[id].elapsed))
            {
                ++report.unknownLimits;
                report.reachedCells = 0;
                return goal ? Status::Unknown : Status::Incomplete;
            }
            auto& reached = grid[id / 4].reached;
            if (!reached)
            {
                ++report.reachedCells;
                reached = true;
            }
            if (goal && id == destination)
            {
                report.arrivalMarginM = startHeight - labels[id].loss - goal->minimumArrivalHAE;
                if (report.arrivalMarginM < 0) return report.unknownLimits ? Status::Unknown : Status::NoRoute;
                unsigned limiting = id;
                for (auto i = id; i != none; i = labels[i].parent)
                    if (labels[i].margin < labels[limiting].margin) limiting = i;
                report.limiting = sample(limiting);
                terminal = id;
                return Status::RouteFound;
            }
            const auto pose = nodeAt(id);
            expand(id, pose, Step::Straight);
            expand(id, pose, Step::Left);
            expand(id, pose, Step::Right);
        }
        if (!goal) return Status::RegionComplete;
        return report.unknownLimits ? Status::Unknown : Status::NoRoute;
    }

    //! Propagate the required height through one predecessor using the same directed edge as a forward solve.
    //! Unknown floors contribute only an optimistic bound and cannot produce a path.
    void expandBackward(Node to, Step step, unsigned origin, double needed, double& uncertain) noexcept
    {
        const bool straight = step == Step::Straight;
        const auto heading = straight ? to.heading : (to.heading + (step == Step::Left ? 1u : 3u)) % 4;
        const Node from{
            to.x - dx[heading] - (straight ? 0 : dx[to.heading]),
            to.y - dy[heading] - (straight ? 0 : dy[to.heading]), heading};
        if (!inside(from.x, from.y) || !speeds[heading] || !speeds[to.heading] || (!straight && !turn)) return;
        const auto id = index(from);
        auto& dst = labels[id];
        if (dst.settled) return;

        const auto& leg = legs[heading][static_cast<unsigned>(step)];
        const auto entry = id == origin ? leg.originLoss : leg.entryLoss;
        const auto sink = leg.length * leg.sinkGradient;
        if (!allowance(entry) || !allowance(sink) || !allowance(leg.transitionLoss))
        {
            uncertain = std::min(uncertain, needed);
            return;
        }
        const auto floor = floorFor(from, to);
        const auto endHeight = floor.limit == Limit::Unknown ? needed : std::max(needed, floor.required);
        const auto afterTransition = addLoss(endHeight, leg.transitionLoss, Rounding::Down);
        const auto afterFlight = addLoss(afterTransition, sink, Rounding::Down);
        const auto height = addLoss(afterFlight, entry, Rounding::Down);
        if (floor.limit == Limit::Unknown)
        {
            uncertain = std::min(uncertain, height);
            ++report.unknownLimits;
        }
        else if (height < dst.loss)
        {
            dst.loss = dst.priority = height;
            push(id);
        }
    }

    //! Bound the lowest departure that could support an exact destination pose.
    //! A cutoff or unknown floor that could lower the minimum withholds the bound.
    std::optional<double> returnLowerBound(const Limits& limits) noexcept
    {
        if (!goal)
        {
            report.status = Status::Invalid;
            return {};
        }
        const auto origin = index({0, 0, input.initialHeading});
        const auto departure = assess(0, 0, 0, 0);
        if (departure.limit == Limit::Unknown)
        {
            report.status = Status::Unknown;
            ++report.unknownLimits;
            return {};
        }
        const auto target = index(goal->node);
        labels[target].loss = labels[target].priority = goal->minimumArrivalHAE;
        push(target);
        double uncertain = infinity;
        while (queued)
        {
            if (expired(limits) || report.expanded >= limits.expansions)
            {
                report.status = Status::Incomplete;
                return {};
            }
            const auto id = pop();
            ++report.expanded;
            const auto needed = labels[id].loss;
            if (id == origin)
            {
                const auto lower = std::max(needed, departure.required);
                if (std::max(uncertain, departure.required) < lower)
                {
                    report.status = Status::Unknown;
                    return {};
                }
                return addLoss(lower, input.margins.altitudeErrorM, Rounding::Down);
            }
            const auto pose = nodeAt(id);
            expandBackward(pose, Step::Straight, origin, needed, uncertain);
            expandBackward(pose, Step::Left, origin, needed, uncertain);
            expandBackward(pose, Step::Right, origin, needed, uncertain);
        }
        report.status = std::isfinite(uncertain) ? Status::Unknown : Status::NoRoute;
        return {};
    }

    //! Recheck the forward-selected path with outward-rounded height requirements and the same swept floors.
    //! This only visits the retained predecessor chain and shares the search deadline.
    bool certifiesDeparture(const Limits& limits) noexcept
    {
        if (!goal || terminal == none) return false;
        auto needed = goal->minimumArrivalHAE;
        for (auto id = terminal; labels[id].parent != none; id = labels[id].parent)
        {
            if (expired(limits)) return false;
            const auto parent = labels[id].parent;
            const auto from = nodeAt(parent);
            const auto floor = floorFor(from, nodeAt(id));
            const auto& leg = legs[from.heading][static_cast<unsigned>(labels[id].step)];
            const auto entry = labels[parent].step == Step::Origin ? leg.originLoss : leg.entryLoss;
            const auto afterTransition = addLoss(std::max(needed, floor.required), leg.transitionLoss, Rounding::Up);
            const auto afterFlight = addLoss(afterTransition, leg.length * leg.sinkGradient, Rounding::Up);
            needed = addLoss(afterFlight, entry, Rounding::Up);
            if (needed > input.heightHAE) return false;
        }
        const auto required = addLoss(std::max(needed, originRequired), input.margins.altitudeErrorM, Rounding::Up);
        return required <= input.heightHAE;
    }

    //! Decode a settled label to a geographical pose and the minimum clearance on its incoming edge.
    Point sample(unsigned id) const noexcept
    {
        const auto& label = labels[id];
        const auto n = nodeAt(id);
        const auto east = (n.x * cosNorth + n.y * sinNorth) * input.spacingM;
        const auto north = (n.y * cosNorth - n.x * sinNorth) * input.spacingM;
        const auto parent = label.parent == none ? n : nodeAt(label.parent);
        const auto box = footprint(std::min(parent.x, n.x), std::min(parent.y, n.y),
            std::abs(n.x - parent.x), std::abs(n.y - parent.y));
        const auto& straight = speeds[n.heading];
        const double tas = straight ? straight->trueAirspeed : unknown;
        return {n, label.step, input.longitude + east * lonStep, input.latitude + north * latStep,
            startHeight - label.loss, label.margin,
            label.step == Step::Origin ? input.initialSpeed : tas, label.constraint, box, label.elapsed};
    }

    //! Do not expose partial work from cancelled, failed or superseded searches.
    bool available(Node node) const noexcept
    {
        if ((report.status != Status::RegionComplete && report.status != Status::RouteFound) ||
            !inside(node.x, node.y) || node.heading >= 4) return false;
        const auto id = index(node);
        return (report.status == Status::RegionComplete || terminal == id) && labels[id].settled;
    }
};

GlidePlanner::GlidePlanner(unsigned capacityCells)
{
    if (!capacityCells || capacityCells > 96) throw std::invalid_argument("Invalid glide lattice capacity");
    _impl = std::make_unique<Impl>(capacityCells);
}

GlidePlanner::~GlidePlanner() = default;

std::size_t GlidePlanner::reservedBytes() const noexcept
{
    return sizeof(*this) + sizeof(Impl) + _impl->cells * (sizeof(Impl::Cell) + 4 * (sizeof(Impl::Label) + sizeof(unsigned)));
}

GlidePlanner::Report GlidePlanner::solve(const Input& input, const Limits& limits, std::optional<Target> goal) noexcept
{
    const auto start = Clock::now();
    auto& p = *_impl;
    p.reset(input, goal);
    p.report.status = p.run(limits, start);
    p.finish(limits, start);
    return p.report;
}

GlidePlanner::ReturnReport GlidePlanner::solveReturnAltitude(const Input& input, const Limits& limits,
    Target goal, double toleranceM) noexcept
{
    const auto start = Clock::now();
    auto candidate = input;
    candidate.heightHAE = 0.0;
    auto& p = *_impl;
    p.reset(candidate, goal, Rounding::Down);
    ReturnReport result;
    result.revision = input.revision;
    if (input.scope == Scope::TerrainPreview && input.policy == Policy::Safety &&
        allowance(toleranceM) && toleranceM > 0.0)
    {
        if (const auto failure = p.unavailable(limits, start))
            p.report.status = *failure;
        else if (const auto lower = p.returnLowerBound(limits))
        {
            result.backwardExpansions = p.report.expanded;
            constexpr double modelHeightLimit = 30000.0;
            const auto minimum = std::max(-modelHeightLimit, *lower);
            if (p.expired(limits) || p.report.expanded == limits.expansions)
                p.report.status = Status::Incomplete;
            else if (minimum > modelHeightLimit)
                p.report.status = Status::NoRoute;
            else
            {
                auto remaining = limits;
                remaining.expansions -= result.backwardExpansions;
                candidate.heightHAE = std::min(modelHeightLimit, addLoss(minimum, toleranceM * 0.5, Rounding::Down));
                const auto forwardStart = Clock::now();
                p.reset(candidate, goal, Rounding::Up);
                p.report.status = p.run(remaining, forwardStart);
                const bool certified = p.report.status == Status::RouteFound && p.certifiesDeparture(remaining);
                result.forwardExpansions = p.report.expanded;
                if (certified)
                {
                    result.lowerBoundDepartureHeightHAE = minimum;
                    result.validatedDepartureHeightHAE = candidate.heightHAE;
                }
                else if (p.report.status == Status::RouteFound || p.report.status == Status::NoRoute)
                {
                    // This one forward attempt cannot disprove a route at a greater height.
                    p.report.status = p.expired(limits) ? Status::Incomplete : Status::Unknown;
                }
            }
        }
    }
    if (!result.backwardExpansions) result.backwardExpansions = p.report.expanded;
    p.finish(limits, start);
    if (p.report.status != Status::RouteFound)
    {
        result.lowerBoundDepartureHeightHAE = unknown;
        result.validatedDepartureHeightHAE = unknown;
    }
    result.status = p.report.status;
    result.elapsedNs = p.report.elapsedNs;
    return result;
}

std::optional<GlidePlanner::Point> GlidePlanner::point(Node node) const noexcept
{
    if (!_impl->available(node)) return std::nullopt;
    return _impl->sample(_impl->index(node));
}

std::optional<GlidePlanner::Point> GlidePlanner::best(int x, int y) const noexcept
{
    const auto& p = *_impl;
    if (p.report.status != Status::RegionComplete || !p.inside(x, y)) return std::nullopt;
    const auto base = p.index({x, y, 0});
    auto bestId = none;
    for (unsigned id = base; id < base + 4; ++id)
        if (p.labels[id].settled && (bestId == none || p.labels[id].loss < p.labels[bestId].loss))
            bestId = id;
    if (bestId == none) return std::nullopt;
    return p.sample(bestId);
}

std::optional<GlidePlanner::Evidence> GlidePlanner::evidence(int x, int y) const noexcept
{
    const auto& p = *_impl;
    if (p.report.status != Status::RegionComplete || !p.inside(x, y)) return {};
    return p.grid[p.index({x, y, 0}) / 4];
}

std::size_t GlidePlanner::path(Node node, Point* output, std::size_t capacity) const noexcept
{
    const auto& p = *_impl;
    if (!output || !p.available(node)) return 0;
    const auto end = p.index(node);
    std::size_t count = 0;
    for (auto id = end; id != none; id = p.labels[id].parent)
        if (++count > capacity || count > p.report.expanded) return 0;

    auto slot = count;
    for (auto id = end; id != none; id = p.labels[id].parent)
        output[--slot] = p.sample(id);
    return count;
}
