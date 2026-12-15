/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <rocky/GlideExchange.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#ifdef __linux__
#include <pthread.h>
#endif

namespace rocky_replay
{
    //! Exercise the CPU planner beside the display or provide a separately enabled terrain preview.
    class GlideReplay
    {
        using Planner = rocky::GlidePlanner;
        using Clock = Planner::Clock;
        using Json = nlohmann::json;

        //! One row per accepted request. Producer, worker and frame owner write disjoint fields until join.
        struct Trace
        {
            std::int64_t capture = 0, start = 0, returned = 0, checked = 0;
            bool handoff = false, samePose = false;
            std::int64_t priorUntilUs = 0;
            std::uint64_t priorState = 0;
            std::uint64_t snapshot = 0, generation = 0;
            Planner::Status status = Planner::Status::Invalid;
        };

        //! Same monotonic epoch as the frame and panel records.
        static std::int64_t micros(Clock::time_point when)
        {
            return std::chrono::duration_cast<std::chrono::microseconds>(when.time_since_epoch()).count();
        }

        struct Stationary
        {
            Clock::time_point until;
            rocky::TerrainGridCache::Ptr cache;
            double longitude, latitude, height, heading;
        };

        struct Summary
        {
            std::uint64_t complete = 0, incomplete = 0, unknown = 0, invalid = 0, noRoute = 0;
            std::uint64_t samples = 0, queries = 0, reused = 0, gaps = 0, elapsed = 0, peak = 0;
            std::uint64_t capturePeak = 0, motionPeak = 0, late = 0, motionLate = 0;

            //! Record end-to-end delay, including worker scheduling and queue latency.
            void add(const Planner::Report& r, std::uint64_t delay, std::uint64_t captureDelay,
                bool motion, bool pastDeadline)
            {
                if (r.status == Planner::Status::Invalid) ++invalid;
                else if (r.status == Planner::Status::Unknown) ++unknown;
                else if (r.status == Planner::Status::Incomplete) ++incomplete;
                else if (r.status == Planner::Status::NoRoute) ++noRoute;
                else ++complete;
                samples += r.reachedCells;
                queries += r.footprintQueries;
                reused += r.reusedQueries;
                gaps += r.unknownLimits;
                elapsed += delay;
                peak = std::max(peak, delay);
                capturePeak = std::max(capturePeak, captureDelay);
                if (motion) motionPeak = std::max(motionPeak, delay);
                if (pastDeadline) ++late;
                if (motion && pastDeadline) ++motionLate;
            }

            //! Export only after the worker finishes, without touching the frame path.
            Json json() const
            {
                return {{"complete", complete}, {"incomplete", incomplete}, {"unknown", unknown}, {"invalid", invalid},
                    {"no_route", noRoute}, {"reached_cells", samples}, {"queries", queries}, {"reused_queries", reused},
                    {"unknown_limits", gaps}, {"total_delay_ns", elapsed}, {"max_delay_ns", peak},
                    {"max_since_capture_ns", capturePeak}, {"max_motion_delay_ns", motionPeak},
                    {"past_deadline", late}, {"motion_past_deadline", motionLate}};
            }
        };

    public:
        struct Region
        {
            rocky::GlideExchange::Lease lease;
            unsigned radiusCells = 0;
            double spacingM = 0.0;
            const char* decision = "no_request";
            std::uint64_t requested = 0, prior = 0, published = 0, firstPublished = 0;
            std::int64_t acquireUs = 0;
        };

        //! Read a local test profile and optional unverified inventory. Preview runs only the safety region.
        GlideReplay(const std::filesystem::path& path, const std::filesystem::path& landing, double reserve,
            bool showRegion = false, bool trace = false) : preview(showRegion)
        {
            if (trace && preview) history = std::make_unique<History>();
            std::ifstream file(path);
            if (!file || std::filesystem::file_size(path) > 16384) throw std::runtime_error("Invalid glide profile");
            const auto doc = Json::parse(file);
            if (doc.at("format") != "rocky-glide-evaluation-1") throw std::runtime_error("Unknown glide model");
            const auto& a = doc.at("aircraft");
            const auto& w = doc.at("wind");
            const auto& m = doc.at("margins");
            model.aircraft = {polar(a.at("straight")), polar(a.at("turn")), a.at("reference_mass_kg"), a.at("mass_kg"),
                a.at("reference_density_kg_m3"), a.at("density_kg_m3"), a.at("sink_multiplier"),
                a.at("minimum_ground_radius_m"), a.at("maximum_bank_deg"), a.at("transition_loss_m"), true};
            model.wind = {w.at("east_mps"), w.at("north_mps"), w.at("uncertainty_mps"), w.at("downward_mps"), true};
            model.margins = {reserve, m.at("obstacle_m"), m.at("terrain_error_m"), m.at("altitude_error_m"),
                m.at("half_width_m")};
            model.initialSpeed = doc.at("initial_tas_mps");
            model.safetyMC = doc.at("safety_mc_mps");
            model.scope = Planner::Scope::TerrainPreview;
            if (!preview) planner.emplace(regionCapacity);
            if (!landing.empty())
            {
                auto opened = rocky::GlideLandings::open(landing);
                if (opened.failed()) throw std::runtime_error(opened.error().message);
                inventory = opened.release();
                // Even a plausible record must fail closed without independently authorized evidence.
                for (std::size_t i = 0; i < inventory->fields().size(); ++i)
                {
                    if (inventory->assess(i, {}, {}, 0).status == rocky::GlideLandings::Status::Suitable)
                        throw std::runtime_error("Unverified landing record escaped preview scope");
                }
            }
            worker = std::thread([this] { run(); });
        }

#ifdef __linux__
        //! Select the worker's CPU set before the first offer. Failure leaves ownership with the caller.
        void assignWorkerCores(const cpu_set_t& cores)
        {
            if (pthread_setaffinity_np(worker.native_handle(), sizeof(cores), &cores) != 0)
                throw std::runtime_error("Cannot apply glide worker affinity");
        }
#endif

        //! Drain any accepted release before dropping the shared DEM snapshot.
        ~GlideReplay() { finish(); }

        //! Start the initial fixed-pose simulation interval before the viewer compiles its scene.
        //! Only the frame owner calls this, once. Phase is the replay epoch, never a sample timestamp.
        void startStationary(Clock::time_point phase, Clock::time_point until, const rocky::TerrainGridCache::Ptr& cache,
            double longitude, double latitude, double height, double heading)
        {
            if (!cache || until <= phase || startupWorker.joinable() || next != Clock::time_point{}) return;
            std::lock_guard lock(producerMutex);
            startup = Stationary{until, cache, longitude, latitude, height, heading};
            // The first moving frame must have a due release even if camera setup consumed part
            // of the first period. runStationary timestamps the actual fix when it samples the cache.
            next = phase;
            startupWorker = std::thread([this] { runStationary(); });
        }

        //! Dispatch at capture. The worker publishes the next complete result independently of chart recording.
        void follow(Clock::time_point now, std::shared_ptr<const rocky::TerrainGridCache::Snapshot> terrain,
            double longitude, double latitude, double height, double heading, bool motion)
        {
            std::unique_lock lock(producerMutex, std::defer_lock);
            if (startupWorker.joinable())
            {
                lock.lock();
                if (startup)
                {
                    if (now < startup->until && !motion && longitude == startup->longitude &&
                        latitude == startup->latitude && height == startup->height && heading == startup->heading)
                    {
                        if (preview) validatePreviewTerrain(terrain, longitude, latitude, height, heading);
                        return;
                    }
                    startup.reset();
                    producerReady.notify_one();
                    withdrawPreview();
                }
            }

            if (!preview)
                offer(now, std::move(terrain), longitude, latitude, height, heading, motion);
            else
            {
                // Invalidate bad inputs before any chart draw, even when no release is due.
                const bool hasPrior = validatePreviewTerrain(terrain, longitude, latitude, height, heading);
                if (now < next) return;
                offer(now, std::move(terrain), longitude, latitude, height, heading, motion, hasPrior);
            }
        }

        //! Recheck the snapshot at the end of preparation, including skipped and threaded chart traversals.
        //! Only the frame owner calls this. Completing a chart never promotes an unfinished solve.
        void releasePreview(const rocky::TerrainGridCache::Ptr& cache, bool prepared = false)
        {
            if (!staged) return;
            staged = false;
            if (prepared) ++preparedReleases;
            else ++fallbackReleases;
            const auto current = cache ? cache->snapshot() : nullptr;
            std::lock_guard lock(previewMutex);
            if (!latest || latest->terrain != current) clearPreview();
            else if (auto* row = traceFor(*latest)) row->checked = micros(Clock::now());
        }

        //! Withdraw the displayed solution across an explicit state discontinuity, even with a solve in flight.
        void revoke()
        {
            staged = false;
            {
                std::lock_guard lock(producerMutex);
                startup.reset();
                withdrawPreview();
            }
            producerReady.notify_one();
        }

        //! Reacquire on every draw. Publication replaces the prior result even for an empty region, and
        //! failure withdraws it. Never retain a lease across draws, including geometry fallback.
        //! The caller holds this read-only pin only while building the current frame.
        Region region(const std::shared_ptr<const rocky::TerrainGridCache::Snapshot>& terrain) const
        {
            Region result;
            if (!preview || !terrain) return result;
            std::unique_lock lock(previewMutex, std::try_to_lock);
            if (!lock) result.decision = "preview_busy";
            else if (!latest) result.decision = "no_request";
            else if (latest->terrain != terrain) result.decision = "changed_dem";
            else
            {
                const auto now = Clock::now();
                result.acquireUs = micros(now);
                result.requested = latest->revision.state;
                using Observation = rocky::GlideExchange::Observation;
                Observation observed;
                result.lease = regions.acquire(*latest, now, observed);
                result.firstPublished = observed.publishedState;
                if (prior && now < priorUntil && prior->terrain == terrain)
                {
                    result.prior = prior->revision.state;
                    if (observed.outcome == Observation::Outcome::Mismatch && observed.publishedState == result.prior)
                    {
                        // Only the still-published sample is eligible. A replacement can win between the reads.
                        result.lease = regions.acquire(*prior, now, observed);
                        if (observed.outcome == Observation::Outcome::Mismatch &&
                            observed.publishedState == result.requested)
                            result.lease = regions.acquire(*latest, Clock::now(), observed);
                    }
                }
                result.published = observed.publishedState;
                // Either the current or predecessor pin can be preempted during acquisition.
                // Keep the original capture and acquisition times, then check expiry once more on return.
                if (const auto* report = result.lease.report())
                {
                    const auto checked = Clock::now();
                    const bool previous = result.published != result.requested;
                    if (checked >= report->revision.validUntil || (previous && checked >= priorUntil))
                    {
                        result.lease = {};
                        result.decision = previous ? "handoff_expired" : "expired";
                        return result;
                    }
                }
                result.radiusCells = latest->radiusCells;
                result.spacingM = latest->spacingM;
                switch (observed.outcome)
                {
                case Observation::Outcome::Busy: result.decision = "exchange_busy"; break;
                case Observation::Outcome::Unpublished: result.decision = "unpublished"; break;
                case Observation::Outcome::Expired: result.decision = "expired"; break;
                case Observation::Outcome::Mismatch: result.decision = "mismatch"; break;
                case Observation::Outcome::Accepted:
                    result.decision = result.published == result.requested ? "accepted" : "prior";
                    break;
                }
            }
            return result;
        }

        //! Join before reporting. Inventory counts describe the whole package, independent of flight position.
        Json results()
        {
            finish();
            Json trace = Json::array();
            if (history)
            {
                for (std::size_t i = 0; i < history->size(); ++i)
                {
                    const auto& row = (*history)[i];
                    if (row.capture == 0) continue;
                    trace.push_back({{"state", i + 1}, {"snapshot", row.snapshot}, {"generation", row.generation},
                        {"capture_us", row.capture}, {"start_us", row.start}, {"return_us", row.returned},
                        {"check_us", row.checked}, {"handoff", row.handoff}, {"same_pose", row.samePose},
                        {"prior", row.priorState}, {"prior_until_us", row.priorUntilUs},
                        {"complete", row.status == Planner::Status::RegionComplete}});
                }
            }
            return {{"request_trace", std::move(trace)}, {"trace_drops", traceDrops},
                {"scope", "terrain-preview"}, {"safety_height_m", model.margins.safetyHeightM},
                {"workload", preview ? "live-region" : "measurement"}, {"safety_mc_mps", model.safetyMC},
                {"workspace_bytes", (planner ? planner->reservedBytes() : 0) + regions.reservedBytes()},
                {"startup_offered", startupOffered}, {"prepared_offers", preparedReleases},
                {"fallback_offers", fallbackReleases}, {"incomplete_with_cancel", cancelledIncomplete},
                {"last_incomplete_state", lastIncompleteState},
                {"region_publications", publications}, {"publication_misses", failedPublication},
                {"delay_origin", "scheduled_release"}, {"scheduled", released + skippedPeriods},
                {"offered", released}, {"missed", skippedPeriods + busyMisses}, {"busy", busyMisses},
                {"skipped_periods", skippedPeriods}, {"motion_misses", motionMisses}, {"missing_snapshot", unavailable},
                {"region", safety.json()}, {"mc_zero", zero.json()}, {"selected", route.json()},
                {"inventory_fields", inventory ? inventory->fields().size() : 0},
                {"inventory_obstacles", inventory ? inventory->previewObstacles().size() : 0},
                {"landing_advice_enabled", false}};
        }

    private:
        //! State IDs are monotonic within a run. Never wrap or overwrite a live row.
        Trace* traceFor(const Planner::Input& request)
        {
            const auto id = request.revision.state;
            return history && id && id <= history->size() ? &(*history)[id - 1] : nullptr;
        }

        //! Invalidate all display inputs under the preview lock.
        void clearPreview()
        {
            latest.reset();
            prior.reset();
            priorUntil = {};
            cancelPreview.store(true, std::memory_order_relaxed);
        }

        //! Withdraw before a discontinuity or shutdown, independently of solver completion.
        void withdrawPreview()
        {
            if (!preview) return;
            std::lock_guard lock(previewMutex);
            clearPreview();
        }

        //! Require finite, bounded pose values and a valid DEM sample at the captured position.
        static bool usable(const std::shared_ptr<const rocky::TerrainGridCache::Snapshot>& terrain,
            double longitude, double latitude, double height, double heading)
        {
            return std::abs(longitude) < 180.0 && std::abs(latitude) <= 80.0 &&
                std::abs(height) <= 30000.0 && std::abs(heading) <= 360.0 &&
                terrain && terrain->grid && terrain->generation && std::isfinite(terrain->grid->sample(longitude, latitude));
        }

        //! Withdraw a preview before drawing if the current capture is invalid or its DEM has changed.
        bool validatePreviewTerrain(const std::shared_ptr<const rocky::TerrainGridCache::Snapshot>& terrain,
            double longitude, double latitude, double height, double heading)
        {
            const bool valid = usable(terrain, longitude, latitude, height, heading);
            std::lock_guard lock(previewMutex);
            if (!valid || (latest && (latest->terrain != terrain ||
                latest->margins.safetyHeightM != model.margins.safetyHeightM))) clearPreview();
            return latest.has_value();
        }

        //! Offer one release under exclusive producer ownership, preserving phase across a handoff or a stall.
        void offer(Clock::time_point now, std::shared_ptr<const rocky::TerrainGridCache::Snapshot> terrain,
            double longitude, double latitude, double height, double heading, bool motion, bool checkAfterDraw = false)
        {
            bool previewInput = false;
            bool sameState = false;
            const bool usableTerrain = usable(terrain, longitude, latitude, height, heading);
            if (preview)
            {
                previewInput = usableTerrain;
                std::lock_guard lock(previewMutex);
                sameState = previewInput && latest && latest->terrain == terrain &&
                    latest->margins.safetyHeightM == model.margins.safetyHeightM && latest->longitude == longitude &&
                    latest->latitude == latitude && latest->heightHAE == height && latest->gridNorthDeg == heading;
                if (!previewInput || (latest && latest->terrain != terrain))
                {
                    clearPreview();
                    checkAfterDraw = false;
                }
                else if (now >= next && !sameState && !checkAfterDraw)
                    clearPreview();
            }
            if (now < next) return;
            constexpr auto period = std::chrono::milliseconds(250);
            if (next == Clock::time_point{}) next = now;
            const auto skipped = (now - next) / period;
            const auto scheduled = next + skipped * period;
            next = scheduled + period;
            const auto skippedCount = static_cast<std::uint64_t>(skipped);
            skippedPeriods += skippedCount;
            if (motion) motionMisses += skippedCount;
            const auto state = ++released + skippedPeriods;
            if (!usableTerrain)
            {
                ++unavailable;
                return;
            }

            std::unique_lock lock(mutex, std::try_to_lock);
            if (!lock || pending || busy)
            {
                withdrawPreview();
                ++busyMisses;
                if (motion) ++motionMisses;
                return;
            }
            pendingRelease = scheduled;
            pendingMotion = motion;
            auto& in = pending.emplace(model);
            in.longitude = longitude;
            in.latitude = latitude;
            in.heightHAE = height;
            in.gridNorthDeg = heading;
            in.terrain = std::move(terrain);
            in.revision = {state, 1, 1, 1, 1, 1, 1, 0, 0, now, now + std::chrono::milliseconds(500)};
            if (previewInput)
            {
                std::lock_guard previewLock(previewMutex);
                // Retain at most the immediately preceding publication under the fixed replay profile.
                // A skipped release or a site change breaks continuity. Never renew a sample's timestamps.
                constexpr auto handoff = std::chrono::milliseconds(33);
                const bool adjacent = latest && !skipped && latest->revision.state + 1 == state &&
                    latest->terrain == in.terrain && latest->margins.safetyHeightM == in.margins.safetyHeightM &&
                    now >= latest->revision.captured && now - latest->revision.captured <= period + handoff;
                prior = adjacent && (sameState || (checkAfterDraw && motion)) ? latest : std::nullopt;
                priorUntil = prior ? prior->revision.validUntil : Clock::time_point{};
                if (!sameState) priorUntil = std::min(priorUntil, now + handoff);
                if (auto* row = traceFor(in))
                {
                    if (lastSnapshot.lock() != in.terrain)
                    {
                        lastSnapshot = in.terrain;
                        ++snapshotId;
                    }
                    row->snapshot = snapshotId;
                    row->generation = in.terrain->generation;
                    row->capture = micros(now);
                    row->handoff = checkAfterDraw;
                    row->samePose = sameState;
                    row->priorState = prior ? prior->revision.state : 0;
                    row->priorUntilUs = micros(priorUntil);
                }
                else if (history) ++traceDrops;
                latest = in;
                if (checkAfterDraw) staged = true;
                cancelPreview.store(false, std::memory_order_relaxed);
            }
            lock.unlock();
            ready.notify_one();
        }

        //! Sample the known stationary pose with the current resident cache at 4 Hz on an independent clock.
        //! The producer lock makes expiry, early divergence and frame takeover a single handoff.
        void runStationary()
        {
            std::unique_lock lock(producerMutex);
            while (startup)
            {
                const auto now = Clock::now();
                // Leave the hold record for the frame owner to revoke before drawing the first moving frame.
                if (now >= startup->until) return;
                if (now < next)
                {
                    producerReady.wait_until(lock, std::min(next, startup->until));
                    continue;
                }
                offer(now, startup->cache->snapshot(), startup->longitude, startup->latitude,
                    startup->height, startup->heading, false);
                ++startupOffered;
            }
        }

        //! Read an ordered quadratic and speed interval. The engine validates all numeric model inputs.
        static rocky::QuadraticGlidePolar polar(const Json& values)
        {
            if (!values.is_array() || values.size() != 5) throw std::runtime_error("Expected five polar values");
            return {values.at(0), values.at(1), values.at(2), values.at(3), values.at(4)};
        }

        //! Only the owner calls this after its final offer.
        void finish()
        {
            revoke();
            if (startupWorker.joinable()) startupWorker.join();
            if (worker.joinable())
            {
                {
                    std::lock_guard lock(mutex);
                    stopping = true;
                }
                ready.notify_one();
                worker.join();
            }
        }

        //! Publish safety regions and reuse one separate comparison/route workspace on the same captured DEM.
        void measure(Summary& summary, const Planner::Input& request, int milliseconds,
            Clock::time_point start, bool motion, std::optional<Planner::Target> target = {})
        {
            const Planner::Limits limits{start + std::chrono::milliseconds(milliseconds), 40000,
                preview ? &cancelPreview : nullptr};
            const bool region = request.policy == Planner::Policy::Safety && !target;
            // Preview mode reserves no comparison workspace. Unexpected requests must count as invalid.
            Planner::Report r;
            if (region)
            {
                auto* row = traceFor(request);
                if (row) row->start = micros(Clock::now());
                r = regions.solve(request, limits);
                if (row)
                {
                    row->returned = micros(Clock::now());
                    row->status = r.status;
                }
            }
            else if (planner) r = planner->solve(request, limits, target);
            // Observation only. A concurrent revocation can race the status return, so report the flag
            // separately without changing or reclassifying the planner outcome.
            if (region && r.status == Planner::Status::Incomplete)
            {
                lastIncompleteState = request.revision.state;
                if (cancelPreview.load(std::memory_order_relaxed)) ++cancelledIncomplete;
            }
            if (region && r.status == Planner::Status::RegionComplete)
            {
                const auto lease = regions.acquire(request, Clock::now());
                if (lease.planner() && (r.reachedCells == 0 || lease.planner()->best(0, 0))) ++publications;
                else ++failedPublication;
            }
            const auto end = Clock::now();
            using Ns = std::chrono::nanoseconds;
            const auto delay = std::chrono::duration_cast<Ns>(end - start).count();
            const auto captureDelay = std::chrono::duration_cast<Ns>(end - request.revision.captured).count();
            summary.add(r, static_cast<std::uint64_t>(delay), static_cast<std::uint64_t>(captureDelay),
                motion, end > limits.deadline);
        }

        //! Use a trial target 3 km ahead. Neither the target nor the atmospheric model represents real guidance.
        void run()
        {
            for (;;)
            {
                std::unique_lock lock(mutex);
                ready.wait(lock, [&] { return pending.has_value() || stopping; });
                if (!pending) return;
                const auto release = pendingRelease;
                const bool motion = pendingMotion;
                auto in = std::move(*pending);
                pending.reset();
                busy = true;
                lock.unlock();

                measure(safety, in, 200, release, motion);
                if (planner && in.revision.state % 4 == 0)
                {
                    in.policy = Planner::Policy::MCZero;
                    measure(zero, in, 200, release, motion);
                    in.policy = Planner::Policy::Safety;
                    in.revision.destination = in.revision.state;
                    measure(route, in, 500, release, motion, Planner::Target{{0, 12, 0}, in.heightHAE - 400.0});
                }
                lock.lock();
                busy = false;
            }
        }

        static constexpr unsigned regionCapacity = 48;
        using History = std::array<Trace, 1024>;
        std::unique_ptr<History> history;
        std::weak_ptr<const rocky::TerrainGridCache::Snapshot> lastSnapshot;
        std::uint64_t snapshotId = 0, traceDrops = 0;
        const bool preview;
        rocky::GlideExchange regions{regionCapacity};
        std::optional<Planner> planner;
        mutable std::mutex previewMutex;
        std::optional<Planner::Input> latest, prior;
        Clock::time_point priorUntil{};
        std::atomic<bool> cancelPreview{false};
        std::uint64_t publications = 0, failedPublication = 0;
        Planner::Input model;
        rocky::GlideLandings::Ptr inventory;
        Summary safety, zero, route;
        Clock::time_point next{}, pendingRelease{};
        std::uint64_t released = 0, skippedPeriods = 0, busyMisses = 0, motionMisses = 0, unavailable = 0;
        std::uint64_t startupOffered = 0, preparedReleases = 0, fallbackReleases = 0;
        std::uint64_t cancelledIncomplete = 0, lastIncompleteState = 0;
        std::mutex producerMutex;
        std::condition_variable producerReady;
        std::optional<Stationary> startup;
        bool staged = false;
        bool pendingMotion = false;
        std::mutex mutex;
        std::condition_variable ready;
        std::optional<Planner::Input> pending;
        bool stopping = false, busy = false;
        std::thread worker;
        std::thread startupWorker;
    };
}
