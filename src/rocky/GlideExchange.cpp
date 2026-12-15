/**
 * rocky c++
 * MIT License
 */
#include "GlideExchange.h"
#include <utility>

using namespace ROCKY_NAMESPACE;

// The index and pin counts cannot use an implementation's internal atomic lock on the frame owner.
static_assert(std::atomic<std::size_t>::is_always_lock_free, "GlideExchange requires lock-free atomic indices and pins");

namespace
{
    //! Compare ownership before taking a strong reference so the reader cannot become the last owner of stale data.
    //! Also check the stored address because one control block may own aliased objects.
    template<class T>
    bool sameDependency(const std::weak_ptr<const T>& stored, const std::shared_ptr<const T>& latest) noexcept
    {
        return !stored.owner_before(latest) && !latest.owner_before(stored) && stored.lock() == latest;
    }
}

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
    if (_slot) _slot->pins.fetch_sub(1, std::memory_order_seq_cst);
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
    return sizeof(*this) +
        _slots.size() * (sizeof(Slot) - sizeof(GlidePlanner) + _slots.front()->planner.reservedBytes());
}

GlidePlanner::Report GlideExchange::solve(const GlidePlanner::Input& input, const GlidePlanner::Limits& limits,
    std::optional<GlidePlanner::Target> target)
{
    std::lock_guard lock(_mutex);
    const auto published = _publishedIndex.load(std::memory_order_seq_cst);
    auto selected = noPublication;
    for (std::size_t i = 0; i < _slots.size(); ++i)
    {
        if (i != published && _slots[i]->pins.load(std::memory_order_seq_cst) == 0)
        {
            selected = i;
            break;
        }
    }
    if (selected == noPublication)
    {
        _publishedIndex.store(noPublication, std::memory_order_seq_cst);
        GlidePlanner::Report missing;
        missing.status = GlidePlanner::Status::Incomplete;
        missing.revision = input.revision;
        missing.safetyHeightM = input.margins.safetyHeightM;
        missing.scope = input.scope;
        missing.policy = input.policy;
        missing.generation = input.terrain ? input.terrain->generation : 0;
        return missing;
    }

    auto& writer = *_slots[selected];
    auto& report = writer.report;
    report = writer.planner.solve(input, limits, target);
    // Compare exact dependencies at admission without keeping unneeded DEM or obstacle data resident.
    writer.terrain = input.terrain;
    writer.hazards = input.hazards;
    auto replacement = noPublication;
    const auto now = GlidePlanner::Clock::now();
    if (report.status == GlidePlanner::Status::RegionComplete || report.status == GlidePlanner::Status::RouteFound)
    {
        if (now < limits.deadline && report.current(input, now) &&
            (!limits.cancel || !limits.cancel->load(std::memory_order_relaxed)))
            replacement = selected;
        else
        {
            report.status = GlidePlanner::Status::Incomplete;
            report.reachedCells = 0;
            report.arrivalMarginM = GlidePlanner::unknown;
            report.limiting.reset();
        }
    }
    _publishedIndex.store(replacement, std::memory_order_seq_cst);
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
    for (unsigned attempt = 0; attempt < 2; ++attempt)
    {
        const auto index = _publishedIndex.load(std::memory_order_seq_cst);
        if (index == noPublication)
        {
            observed.outcome = Observation::Outcome::Unpublished;
            return {};
        }
        const auto& slot = _slots[index];
        slot->pins.fetch_add(1, std::memory_order_seq_cst);
        // The sequentially consistent order covers both the index and the pins. A confirmed pin
        // precedes a later producer's zero-pin check for the recycled slot. A speculative pin
        // may overlap a writer but does not read its payload before this recheck. If the index
        // returned to this slot, the acquiring load observes its completed replacement.
        if (_publishedIndex.load(std::memory_order_seq_cst) != index)
        {
            slot->pins.fetch_sub(1, std::memory_order_seq_cst);
            continue;
        }

        Lease result;
        result._slot = slot;
        observed.publishedState = slot->report.revision.state;
        if (!slot->report.current(latest, now) || !sameDependency(slot->terrain, latest.terrain) ||
            (latest.scope != GlidePlanner::Scope::TerrainPreview && !sameDependency(slot->hazards, latest.hazards)))
        {
            observed.outcome = now >= latest.revision.validUntil ?
                Observation::Outcome::Expired : Observation::Outcome::Mismatch;
            return {};
        }
        observed.outcome = Observation::Outcome::Accepted;
        return result;
    }
    return {};
}
