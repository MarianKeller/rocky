/**
 * rocky c++
 * MIT License
 */
#include "GlideExchange.h"
#include <utility>

using namespace ROCKY_NAMESPACE;

struct GlideExchange::Slot
{
    GlidePlanner planner;
    GlidePlanner::Report report{};
    std::weak_ptr<const TerrainGridCache::Snapshot> terrain;
    std::weak_ptr<const GlideLandings> hazards;
    mutable std::atomic<std::size_t> pins{0};

    //! Construct on the owner thread before the first release.
    explicit Slot(unsigned capacity) : planner(capacity) { }
};

GlideExchange::Lease& GlideExchange::Lease::operator=(Lease&& other) noexcept
{
    if (this != &other)
    {
        Lease previous(std::move(*this));
        _slot = std::move(other._slot);
    }
    return *this;
}

GlideExchange::Lease::~Lease()
{
    if (_slot) _slot->pins.fetch_sub(1, std::memory_order_release);
}

const GlidePlanner* GlideExchange::Lease::planner() const noexcept
{
    return _slot ? &_slot->planner : nullptr;
}

const GlidePlanner::Report* GlideExchange::Lease::report() const noexcept
{
    return _slot ? &_slot->report : nullptr;
}

GlideExchange::GlideExchange(unsigned capacityCells)
{
    for (auto& slot : _slots) slot = std::make_shared<Slot>(capacityCells);
}

std::size_t GlideExchange::reservedBytes() const noexcept
{
    return sizeof(*this) + _slots.size() * (sizeof(Slot) - sizeof(GlidePlanner) + _slots.front()->planner.reservedBytes());
}

GlidePlanner::Report GlideExchange::solve(const GlidePlanner::Input& input, const GlidePlanner::Limits& limits,
    std::optional<GlidePlanner::Target> target)
{
    std::shared_ptr<Slot> writer;
    {
        std::lock_guard lock(_mutex);
        // Acquisition increments the pin under this same lock. Only the producer can publish a different slot.
        for (const auto& slot : _slots)
        {
            if (slot != _published && slot->pins.load(std::memory_order_acquire) == 0)
            {
                writer = slot;
                break;
            }
        }
        if (!writer)
        {
            _published.reset();
            GlidePlanner::Report missing;
            missing.status = GlidePlanner::Status::Incomplete;
            missing.revision = input.revision;
            missing.safetyHeightM = input.margins.safetyHeightM;
            missing.scope = input.scope;
            missing.policy = input.policy;
            missing.generation = input.terrain ? input.terrain->generation : 0;
            return missing;
        }
    }

    auto& report = writer->report;
    report = writer->planner.solve(input, limits, target);
    // Compare exact dependencies at admission without keeping unneeded DEM or obstacle data resident.
    writer->terrain = input.terrain;
    writer->hazards = input.hazards;
    std::lock_guard lock(_mutex);
    _published.reset();
    const auto now = GlidePlanner::Clock::now();
    if (report.status == GlidePlanner::Status::RegionComplete || report.status == GlidePlanner::Status::RouteFound)
    {
        if (now < limits.deadline && report.current(input, now) &&
            (!limits.cancel || !limits.cancel->load(std::memory_order_relaxed)))
            _published = writer;
        else
        {
            report.status = GlidePlanner::Status::Incomplete;
            report.reachedCells = 0;
            report.arrivalMarginM = GlidePlanner::unknown;
            report.limiting.reset();
        }
    }
    return report;
}

GlideExchange::Lease GlideExchange::acquire(const GlidePlanner::Input& latest, GlidePlanner::Clock::time_point now) const
{
    Observation ignored;
    return acquire(latest, now, ignored);
}

GlideExchange::Lease GlideExchange::acquire(const GlidePlanner::Input& latest, GlidePlanner::Clock::time_point now,
    Observation& observed) const
{
    observed = {};
    std::unique_lock lock(_mutex, std::try_to_lock);
    if (!lock) return {};
    if (!_published)
    {
        observed.outcome = Observation::Outcome::Unpublished;
        return {};
    }
    observed.publishedState = _published->report.revision.state;
    if (!_published->report.current(latest, now) || _published->terrain.lock() != latest.terrain ||
        (latest.scope != GlidePlanner::Scope::TerrainPreview && _published->hazards.lock() != latest.hazards))
    {
        observed.outcome = now >= latest.revision.validUntil ?
            Observation::Outcome::Expired : Observation::Outcome::Mismatch;
        return {};
    }
    observed.outcome = Observation::Outcome::Accepted;
    _published->pins.fetch_add(1, std::memory_order_relaxed);
    Lease result;
    result._slot = _published;
    return result;
}
