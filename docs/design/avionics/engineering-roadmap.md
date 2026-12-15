# Rocky avionics engineering roadmap

Updated 2026-12-15. **Resume with platform and data qualification.** All six engineering
phases have been exercised. The Radxa runs 01790278 on its native display. The results below
distinguish working prototypes from open verification evidence. The original plan follows so
each experiment can be repeated or extended.

1. **Glide publication.** The validated slot handoff removed reader mutex contention.
   A [late solve](glide-engine.md#first-moving-release-on-aefd137d) still caused a correct
   withdrawal at stock clocks. Keep the 33 ms scripted limit. Review aircraft continuity and
   withdrawal of queued frames before live use.
2. **Terrain.** [Track-margin ranking](../rocky-shared-terrain.md#forecast-admission-on-12954121)
   eliminated inherited moving geometry in the matched stress trials. Localize missing posts at
   package boundaries. Keep [clearance evidence](cache-tour.md#release-integration-through-07a6c834)
   independent of visual completion.
3. **Packages.** [Adjacent regions and rollback](../rocky-osm-packages.md#radxa-regional-block-experiment)
   worked offline. Retain raw RKDEM and the compact live visual base. The tested lossless tile
   archive did not justify its installation cost. Review direct multi-package access and coverage
   provenance before choosing a shipping format.
4. **Startup.** The [opening chart](startup-chart.md) survives scene startup failures. It lacks
   live position, activation and glide information. Review the essential inventory and repeat
   acquisition with representative concurrent SD writes.
5. **Gliding.** The [return-height solver and numerical checks](glide-engine.md#independent-numerical-checks)
   cover the model on the chosen lattice. Qualify aircraft and environmental inputs and obstacle,
   field and approach evidence before issuing operational advice.
6. **Display.** Keep [four imports and post-acquisition sampling](cache-tour.md#input-phase-and-supervised-scanout).
   Review the CPU operating point, residual acknowledgement delays, optical response and physical
   alert input separately.

The [display candidate aefd137d](cache-tour.md#integrated-display-measurements-on-aefd137d)
uses the original board clock policy. Its six stress runs included one 33.350 ms gap in
preview-bearing receipts and one cold composite at 5.042 s. The nine-site tour contained neither
failure. Use the [clock comparison](cache-tour.md#operating-point-comparison) to choose the next
platform trial. Repeat with representative power, thermal and storage loads including logger writes.
Measure the supported clock range and external event-to-light latency.

The [reduced visual retention settings](cache-tour.md#repeated-tour-graphics-allocation-on-9514d8bf)
kept sampled Mali allocations below 782 MiB on the [two-hour continuous tour](cache-tour.md#continuous-native-tour-on-9514d8bf).
The tour had five missed refreshes, with three intervals also affecting other planes.
The [stress pair](cache-tour.md#paging-checks-after-reducing-retention) still lost two warm
previews. A separate 1608 MHz warm comparison had none and a maximum 27.431 ms solve.
The original minimum was restored. Prioritize a bounded per-plane trace around misses
and the solver tail. The [allocation investigation](cache-tour.md#anonymous-memory-investigation-on-9514d8bf)
traced most reproduced worker heap extensions to visual GDAL raster reads. The
[fixed pools on 01790278](cache-tour.md#two-hour-comparison-on-01790278) reduced the observed
two-hour anonymous PSS increase from 41.53 to 4.20 MiB. The controller counted three missed
scene refreshes. Keep the 256 MiB cache profile and separate instrument and alert ownership.
Reconcile all reservations against D08-R1 and stress pinned image lifetimes across simultaneous
views before changing limits. Ten of 288 large image slots remained at peak occupancy.
Treat coverage gaps, inadequate terrain evidence and unavailable guidance as distinct states
even when the frame rate is nominal.

This is a working plan. The [requirements register](../../../requirements/README.md) owns obligations,
allocations and unresolved decisions. This plan changes no approved behavior or verification status.
The VFR glider and motor-glider display uses synthetic vision for situational awareness. The Qt 6 host
owns the flight display and gives PowerFLARM alerts priority. Keep these functions independent of map
availability.

## Starting point

Use the [Radxa measurements](cache-tour.md#paging-during-rapid-turns-and-cold-acquisition) for 56fbc65f,
recorded in 1f074479. Recheck the deployed version, data and settings before comparing later runs.

| Observation on the 1200 by 1920 native KMS display | Remaining question |
| --- | --- |
| 19 single-frame preview gaps in two stress runs, with no late solves | Which handoff lost availability? |
| 45 incomplete frames on the cold tour, zero on the warm tour | How can the first turn have full detail? |
| 306 cold and 307 warm stress frames with partial native DEM footprints | Which visible pixels need more data? |
| Cold chart buffer at 4.058 s and visible composite at 5.090 s | Can the host present a usable chart earlier? |
| Maximum moving frame 33.446 ms and state sample to flip 63.779 ms | Where does a frame wait after sampling? |

These are separate measurements. A timely flip can contain inherited terrain. A completed solve can
miss the frame that needs it. A tile extending outside coverage can still have valid visible pixels.

## 1. Make glide publication deterministic

The replay investigation reproduced 27 gaps while a newer solve was pending. The bounded handoff
had zero missing moving previews in four five-site stress runs. Retain the steps below for regression
work. Before use with live aircraft inputs, review motion discontinuities, changes in uncertainty and
host withdrawal of queued frames. Keep the 33 ms replay setting out of operational requirements.

Start with [GlideReplay](../../../src/apps/rocky_benchmark/GlideReplay.h),
[GlideExchange](../../../src/rocky/GlideExchange.cpp) and the [preview contract](glide-engine.md#supervised-panel-preview).
Review RKY-GL-003/004, the RKY-GL-024 trial and RKY-V-38. A stale region can overstate reach.
Blanking an applicable result unnecessarily interrupts the pilot's view.

1. Reproduce the five-site stress run with scripted chart gestures. Correlate state ID, input time,
   DEM identity and generation, solver start and finish, publication, acquisition, chart preparation,
   candidate adoption and display receipt. Use bounded tracing and count lost events.
2. Distinguish pending work, failed nonblocking acquisition, supersession, expiry, invalid input,
   changed data and a valid empty region. All 19 gaps fell between consecutive states on the same
   recorded generation. That observation alone cannot identify the cause or authorize reuse.
3. Exercise adverse ordering with a delayed worker, a busy exchange, a skipped chart draw, a site jump,
   a changed reserve and a replacement snapshot carrying the same generation number. Verify the
   first frame after invalidation independently of the renderer.
4. Evaluate publishing a completed, validated result in one step. Keep immutable request and result
   identities distinct. Reacquire on each draw without waiting. Preserve original timestamps and
   withdraw results that fail any applicable validity rule. Review changes to eligibility before use.

**Exit evidence**

Account for every absent preview. Demonstrate zero avoidable gaps in repeated
cold and warm stress runs, prompt withdrawal in negative cases and no blocking of the frame owner.

## 2. Establish terrain residency and integrity

Review RKY-DEM-007/008, RKY-V-33, the [shared terrain design](../rocky-shared-terrain.md) and
[platform budgets](platform-budget.md). Separate demand for nearby maximum detail, the reachable
analysis area, the full visual surroundings and the distant horizon. Define coverage, resolution,
eviction order and exhaustion behavior for each within fixed allocations.

Prefetch in all directions regardless of camera heading. Preserve the climb margin for speculative work and
the true horizon for drawing. Share immutable DEM snapshots across glide, route and map consumers.
Keep visual caches separate. Never substitute visual fallback data for missing clearance evidence.

**Exit evidence**

Compare visible pixel coverage with tile-level counters. Distinguish requested,
coarser, inherited, interpolated, unknown and off-screen data. Exercise cold turns, rapid climbs,
package seams, memory pressure and simultaneous views. Report the longest gaps between fully detailed
frames against the 30 Hz objective, alongside display cadence and any invalid coverage.

## 3. Prototype regional packages

Begin with [offline packaging](../rocky-osm-packages.md) and [data quality](data-quality.md).
Compare the existing files with a small, versioned regional prototype before selecting a format.

- Evaluate spatially ordered analysis blocks, visual elevation pyramids, GPU-ready relief and water
  masks, processed OSM tiles, indexed airspace meshes, selectable features and stable label anchors.
- Include obstacle heights and outlanding metadata with coverage, source revisions, vertical references,
  uncertainty and validity. Define installation, shared region edges, independent updates and rollback.
- Move repeatable conversions and geometry preparation offline. Compare raw and independently compressed
  blocks under identical cold and warm workloads. Measure reads, decode time, memory, first usable
  presentation and frame gaps. Previous compression trials found only small launch improvements.

**Exit evidence**

Verify decoded data against the source, reject damaged or mismatched packages,
exercise adjacent regions and demonstrate a repeatable end-to-end benefit within the memory budget.

## 4. Present the chart independently at startup

Review RKY-RT-017/018, RKY-V-26 and the [protected display design](failure-response.md#protected-display-proposal).
Prototype an independently initialized chart path while synthetic terrain loads. Preserve the host's
instrument and alert priorities, recovery interval, fault indications and watchdog behavior.

**Exit evidence**

Measure first visible chart with essential content and first complete composite
with a valid preview from process activation. For both cold and warm starts, compare the essential chart
with the proposed one-second target and the complete composite with the five-second target. Test
delayed and failed terrain startup and chart-only recovery.

## 5. Mature the gliding engine

Build on [glide performance](glide-performance.md), the [existing search](glide-engine.md) and
[landing data](landing-data.md). Review RKY-GL-001/002/027/028 and VER-SYS-GL-03 through VER-SYS-GL-06.

- Validate polars, ballast, degradation, MacCready, wind, uncertainty and the pilot-selected terrain
  reserve along the swept path, including the boundary. Keep safety reach distinct from performance reach.
- Compare A* for a destination and Dijkstra for reachable regions with hierarchical, incremental and
  multiresolution alternatives. Cover indirect paths around ridges, passes, unknown cells and obstacles.
- Assess field dimensions, slope, surface, wind, approach clearance and data currency. Keep the
  terrain-only preview distinct from operational outlanding recommendations.

**Exit evidence**

Compare with an independent numerical reference. Check that increasing the reserve
cannot enlarge the feasible region with other inputs fixed. Identify incomplete searches and unknown
coverage explicitly. Resolve missing operational inputs before claiming landing suitability.

## 6. Reduce presentation latency

Trace touch or state sampling through render submission, Vulkan synchronization, DMA-BUF handoff,
supervisor composition and KMS flip. Compare queue depth and input sampling phase during fast motion.

**Exit evidence**

Report median, tail and maximum latency, missed refreshes, tearing observations
and alert-path behavior. Measure optical response separately if needed. Preserve display isolation.

## Verification throughout

Follow [local CI](local-ci.md) and [static analysis](static-analysis.md). Prioritize engine tests for
pager transitions, cache exhaustion, concurrent ownership, malformed data, coordinate and datum
conversions, cancellation, sensor discontinuities and GPU resource lifetime. Include deterministic
fault injection and multi-hour memory tests. The emulated baseline covered only 24 of 619 instrumented
lines in TerrainTilePager.cpp. Retain the native Vulkan checks.

For each phase, record the tested commit, package identities, workload, limits, results, regressions
and remaining questions in the relevant evidence or design document. Update the resume point here
when priorities change. Keep proposals separate from verified results and certification claims.
