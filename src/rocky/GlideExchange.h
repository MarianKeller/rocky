/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <rocky/GlidePlanner.h>
#include <array>
#include <atomic>
#include <limits>
#include <mutex>

namespace ROCKY_NAMESPACE
{
    //! Three fixed workspaces for one product (safety region, comparison or route).
    //! One producer calls solve. Independent consumers may concurrently acquire immutable results.
    class ROCKY_EXPORT GlideExchange
    {
        struct Slot;

    public:
        //! A lease pins its workspace across replacements, even after the exchange shuts down.
        //! Keep it for one use, then reacquire against the latest state before presenting again.
        class ROCKY_EXPORT Lease
        {
        public:
            //! An empty lease never grants access to stale or incomplete output.
            Lease() = default;

            //! Transfer a pin without creating a second release obligation.
            Lease(Lease&&) noexcept = default;
            Lease& operator=(Lease&&) noexcept;
            Lease(const Lease&) = delete;
            Lease& operator=(const Lease&) = delete;

            //! Return the pin after all reads of the solution have finished.
            ~Lease();

            //! The returned object is read-only and lives for the lifetime of the lease.
            const GlidePlanner* planner() const noexcept;

            //! Return the associated identities, scope, validity interval and timing, or null if unavailable.
            const GlidePlanner::Report* report() const noexcept;

        private:
            friend class GlideExchange;
            std::shared_ptr<const Slot> _slot;
        };

        //! Reserve all three fixed-size planners with the same capacity and ownership model.
        explicit GlideExchange(unsigned capacityCells);

        //! Run on the owning worker. On exhaustion or failed search, withdraw publication and report the failure.
        //! No waiting for consumer leases, dynamic workspace growth or fallback to an old result.
        GlidePlanner::Report solve(const GlidePlanner::Input&, const GlidePlanner::Limits&,
            std::optional<GlidePlanner::Target> target = {});

        //! Nonblocking read. Requires matching revisions and the exact captured DEM and applicable obstacle objects.
        //! Tries to pin at most twice. Returns empty on repeated replacement, expiry or a mismatch.
        Lease acquire(const GlidePlanner::Input& latest, GlidePlanner::Clock::time_point now) const;

        //! Evidence from the immutable publication observed by the reader. A state ID alone never authorizes reuse.
        struct Observation
        {
            enum class Outcome { Busy, Unpublished, Mismatch, Expired, Accepted };
            Outcome outcome = Outcome::Busy;
            std::uint64_t publishedState = 0;
        };

        //! Same nonblocking admission as acquire, also reporting why the lease was unavailable.
        Lease acquire(const GlidePlanner::Input&, GlidePlanner::Clock::time_point, Observation&) const;

        //! Charge the solver, slot and publication storage, excluding shared ownership bookkeeping.
        std::size_t reservedBytes() const noexcept;

    private:
        static constexpr std::size_t noPublication = std::numeric_limits<std::size_t>::max();
        std::array<std::shared_ptr<Slot>, 3> _slots;
        std::mutex _mutex; // Producer serialization only.
        std::atomic<std::size_t> _publishedIndex{noPublication};
    };
}
