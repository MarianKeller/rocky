# Rocky avionics engineering roadmap

Updated 2026-12-15. **Resume with phase 2.** Separate visual terrain paging from native DEM integrity.
Start with the cold Innsbruck turn and the Arlberg child geometry delays. In parallel, evaluate the
[regional package experiment](../rocky-osm-packages.md#proposed-regional-package-experiment).
The [phase 1 results](cache-tour.md#bounded-handoff-on-fa0a6ea6) apply to the scripted replay only.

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
