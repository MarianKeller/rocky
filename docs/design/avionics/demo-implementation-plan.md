# GPT-6.2 Sol · Rocky flight demo implementation plan

**Work order for the next implementation session.** Reviewed against source at `26f8a972`.
Deliver an offline RK3588 evaluation demo with auditable display timing, validity, smooth chart motion
and fast shared terrain queries. Keep this repository responsible for geospatial services, render surfaces
and a repeatable harness. The actual GUI belongs in the **separate Qt 6 avionics application**.

Read [AGENTS.md][agents], the [requirements profile][profile], [StrictDoc register][reg],
[DS1](display-system.md) and [renderer audit](rendering-audit.md) before editing. The R3 HTML is an
interaction experiment. Do not port it to Qt or use its drawing as the engine acceptance reference.
Requirements are proposed. D01 safety allocations, D02 timing and transport, D06 installation and D07
operational values remain open. Record missing decisions. Use explicit bench fixtures only. No flight
reliance, certification credit, operational clearance, landability or database approval follows from a run.

The [execution report](demo-validation.md) records the current implementation and board evidence.
The sequence below remains the reference for the undelivered work.

## First delivery and sequence

Start with **01–02** in small reversible commits. Return a before/after trace, the delayed-glide
regression and one replay with the same completeness accounting in continuous and finite modes.
Keep an unmodified control binary. **The first rendering deliverable is Slughorn B612 text in motion.**
Do 03's frame and view contract, 05's text calibration and 06a–b next. Existing fixtures suffice for this
first slice. Return native crops and a slow-pan replay before expanding the migration. Then complete
04–05, 06c–d and 07–08. Run 09 throughout and finish with 10. The Qt team can use 03 immediately.
If hardware is unavailable continue CPU reference work and record the precise missing hardware gates.

| Step | Owning code | First acceptance evidence |
| --- | --- | --- |
| 01 | Benchmark and runner | Reproducible inputs and observed backend per view |
| 02 | Glide worker and frame reporting | Late jobs rejected and displayed intervals independently checked |
| 03 | Host-neutral interfaces, demo adapter | Same frame resolves drawing, masks and selection |
| 04 | Packager, TerrainGrid, package and cache services | Datum, masks, seams and simultaneous reads verified |
| 05 | FlightMapView, PlanChart, chart renderer | Stable labels, precise picks and native size evidence |
| 06 | Slughorn chart rendering | Calibrated B612 first, then all vector marks and migration evidence |
| 07 | Terrain, airspace and synthetic scene | Occlusion, coverage and missing data in valley replay |
| 08 | Separate glide analysis module | Scalar reference, valley detour and deadline evidence |
| 09 | Test suite, static analysis and fault runner | Requirement-linked evidence with uncovered paths |
| 10 | RK3588 and separate host integration | Cold, warm, soak, interruption and recovery report |

## 01 · Freeze the control and make runs comparable

- Follow the [repository build workflow][build]. Use the documented Windows wrappers for native builds.
  Use the existing Linux devcontainer, Radxa sysroot and documented Radxa configure, build and WSI scripts
  for deployment. Preserve the sysroot and caches. Record toolchain, optimization flags, SDK resolution,
  binary and asset hashes, kernel, board image, GPU driver, presentation path, storage and measured refresh.
  Keep credentials and licensed data outside Git. Run only one demo on the physical output.
- Confirm installed capabilities from the build cache, generated Version.h, package metadata and runtime
  diagnostics. Distinguish compiled, requested and effective backend, per draw category. First exercise
  [rocky_demo_slughorn][slugdemo] on a local fixture as a positive control. Capture actual curve/band
  bindings or nonzero produced resources and draw counts. Then compare [rocky_benchmark][bench].
  Include disabled and capacity-fallback fixtures. Never infer usage from a static library alone.
- Reconcile [run.py][runner] with the native argument parser. The Python choices currently omit
  `austria`, and the CLI exposes `--glide-inset` and `--cartography-cache-mib` beyond the runner.
  Test accepted and rejected combinations. `--site all` covers Berlin, Zürich and Innsbruck.
  `--site austria` covers eight sites. Neither alone drives a scripted interactive chart in the
  continuous valley loop. Add a deterministic time-indexed chart input stream independent of the
  aircraft track. Record requested and executed actions against pose IDs, including skipped updates.
- Capture the existing finite controls first. Bind shell variables to a validated local run manifest.
  Use a separate output directory for each run. These are native CLI runs on the target, after setup.

```sh
rocky_benchmark --map "$at_map" --site austria --camera-pitch -90 --map-ranges 35 14 \
    --seconds-per-leg 4 --replays 1 --output "$out/austria.csv"

rocky_benchmark --map "$scene_map" --valley-dem "$dem" --airspace-pack "$walls" \
    --side-map "$chart" --glide-inset --dem-cache-mib 256 --cartography-cache-mib 512 \
    --width 1920 --height 1080 --seconds-per-leg 30 --output "$out/valley.csv"
```

For the current visual loop replace the output argument with `--loop`. Current loop mode rejects
CSV output and GPU profiling. It branches before readiness tracking is enabled. Add a **bounded**
100-lap option that shares telemetry with finite replay and terminates with a machine-readable verdict.
Do not pretend twenty finite replays equal a 100-lap continuous soak. Keep a separate unattended loop.

## 02 · Fix result age and measure visible progress

**First corrective change.** In [GlideInset.cpp][inset], Fix lacks a capture time, estimate records
completion, run publishes the result unconditionally and draw compares the clock with completion.
The relief is drawn outside the reach-age check. A delayed estimate can regain two seconds of apparent
freshness. Pass original monotonic capture time, release, state sequence, expiry and relevant dependency
revisions through the worker. Attach completion separately for cost analysis. Check at publication,
frame preparation and final host use. Reject reversed generations, invalid references, revoked dependencies
and expired work. Coalescing at 50 Hz must still allow a valid 4 Hz computation to finish. Define admissible
pose drift as an explicit trial input, withhold guidance if a valid bound is missing.

- Test at capture + 1999, 2000 and 2001 ms with an injected clock. Delay processing 2100 ms, stall the
  display, replace the package or model during a job, invalidate position, then release the older result.
  Expect no stale reach edge, fill, arrival or derived classification. Independent static terrain may
  remain only when its own validity is proved. Count the 200 ms publication miss separately.
- Share one instrumentation path for startup, finite, looping and resized views. Extend [BenchmarkTrace][trace]
  and the existing per-view terrain readiness. Record input sequence and timestamp, release, update,
  chart query/layout, terrain cache, upload, record, submit, GPU completion, present request and observed
  display ID. Timestamp coalescing and cancellations. Use bounded buffers and a low-priority drain.
  Count dropped trace events. Any lost required observation makes that run inconclusive.
- Prepare an independent expected-content inventory per pose before replay. Include required tile ID/LOD,
  inherited data, source masks, chart features, symbol classes, required labels, active leg, airspace
  geometry, inset and state revisions. A resident tile, successful submit or empty queue proves none of
  these. Compare at the final composite. Separate optional refinement, missing source and renderer miss.
- Emit a small opt-in frame/pose marker in a reserved test margin for synchronized external capture.
  Validate display instrumentation against physical output. Measure intervals between **distinct complete
  visible composites** throughout commanded motion. Include the start and end boundaries, repeats, partial
  frames and time without an initial complete frame. Do not round 59.94 Hz to 60. Report present timing
  separately from visibility. Measure the effect of tracing with matching uninstrumented runs.

## 03 · Separate the engine, analysis and host

Begin in [the benchmark][app]. Extract reusable C++17 types only after a second consumer exercises
them. Keep the existing application working through adapters. Suggested contracts below are new work,
not existing APIs. Avoid exposing Qt, ECS storage, VSG nodes, internal container addresses or the C++20 SDK.

| Immutable record | Fields and ownership |
| --- | --- |
| Aircraft sample | Host epoch, sequence, capture times per quantity, validity, source, pose and uncertainty |
| View request | Stable view ID, page and camera revisions, physical rectangle, masks, projection, layers, selection |
| Data snapshot | Pinned regional package versions, use permissions, sample grid, quality layers, cache lease |
| Rendered view | Image lease, synchronization, frame ID, view and source revisions, completeness and reason list |
| Pick snapshot | Same frame ID, transform, clip regions, placed boxes and feature IDs, queryable source geometry |
| Analysis result | Time interval, input revisions, model and safety policies, evidence, uncertainty and limiting reason |

Use [D02][state] replay first. Keep Larus decoding and later Ethernet outside Rocky. Validate finite
values, timestamps, skew, restart and quaternion conventions before use. Inject stale and disordered samples.
Keep acquisition, presentation and wall clocks distinct. Keep engine updates free of blocking reads.
Tag queued work with revisions. Coalesce obsolete requests per view. Publish immutable snapshots once.
Pin resources through GPU completion and pending picks. Bound outstanding leases, report starvation and
retain a known valid page only while still valid. Test a stalled consumer, resizes and shutdown.

Move native chart recording out of the mandatory WindowImGuiHUD callback into a reusable view surface.
Keep ImGui as an optional bench input adapter. Dispatch record and pick against the same snapshot.
Add one-view, two independent plan views, split SV/chart, circular inset and disabled-inset cases.
Apply page, camera, label boxes, clip masks and hit routing together at a frame boundary. Reject stale
presses and releases across a change. Consume touches inside an inset without selecting the map below.

### Separate Qt 6 integration spike

The existing [Qt example][qt] embeds a vsgQt window in a QWidget. Use it as a lifecycle reference.
For a Qt Quick host, first test an offscreen Rocky color output and explicit frame lease with a single
presentation owner. In the **other repository**, evaluate [device setup][device], [Qt Quick lifecycle][window]
and [Vulkan texture wrapping][texture] against its pinned Qt minor. Do not make Qt Quick a Rocky dependency.

Specify physical device, instance, queue ownership and synchronization, format and transfer function,
alpha convention, image layout, sample count, origin, rotation and lifetime. Trial a bounded image ring.
Never sample while writing. Validate render-complete to readable transitions, consumer release before
reuse, resize, late frames and scene-graph invalidation. Do not block the GUI thread on a GPU wait.
Profile actual copies. Keep a diagnostic copy path for bring-up. If processes are isolated, prototype
explicit OS image and synchronization handle exchange separately. Raw Vulkan handles do not cross processes.
A shared GPU or compositor is a common failure mode. D01 must assess independent reversion. A live Qt
event loop alone cannot prove a displayed alert or an independent backup.

## 04 · Make the offline data path predictable

1. **Packages.** Extend [the packager][pack] and [regional activation][packages] with a manifest per
   country or region. Include stable feature IDs, build schema, source edition, transformation and style
   hashes, bounds and holes, declared empty tiles, prerequisites, coverage and permitted uses. Keep
   Copernicus GLO-30, OSM Shortbread and openAIP inputs independent. Resolve overlaps deterministically.
   Test AT alone, AT+DE+CH, duplicate seam features, mixed releases, revoked and expired layers, partial
   copy and rollback. Validate before atomic activation. Never mix revisions in a frame or query.
   Keep the [D05][quality] qualification record separate from integrity. A valid checksum grants no use.
2. **Heights.** Follow [Copernicus preparation][cop] and [D04][geo]. Preserve GLO-30 orthometric
   heights and WBM, EDM, FLM and HEM provenance. Use the specified geoid conversion for ellipsoidal
   geometry and analysis. Keep QNH distinct. Carry units and references through every conversion.
   Align quality grids at seams, include the bilinear apron and preserve absent versus valid zero.
   Store per-block valid counts and conservative extrema. Never interpolate across unknown samples
   for clearance. Rebuild visual pyramids separately. Retain the old GEM-15 run as a labeled comparator.
   Fix the current hard-coded Google window credit and input labels to follow the selected manifest.
3. **DEM access.** Extend [TerrainGrid and TerrainGridCache][grid] rather than building a parallel
   analysis cache. Compare source, RAM window and query results against an independent scalar oracle
   for exact cells, edge and corner interpolation, block seams, invalid samples and swept footprints.
   Allow two disjoint 128 MiB windows in the shared block arena. Include the requested 24 km square,
   quality masks, apron and refill movement.
   Verify the bytes before admission. Prioritize visible and near-flight blocks, fill ahead by measured
   speed and refill time, then fill opportunistically. Pin one coherent snapshot per query. Never
   repurpose a window with live readers. Record refill debt and explicitly unavailable footprints.
4. **Cartography.** Keep the independent 512 MiB budget for decoded and prepared tile content. Separate
   package pages and GPU residency. Key reuse by package revision, tile, scale, style and dependency hash.
   Share immutable geometry and glyph runs between views. Keep declutter state, clipping and selection
   per view. Model current, pending and pinned generations. Grant admission before decode, upload or
   eviction. Drop speculative work first. Verify the current visible set survives pan reversals.
5. **Data structure trial.** Compare current GeoJSON load plus R-tree with prebuilt tile-local arrays,
   compact coordinate deltas, ID/attribute tables and a packed spatial index. Keep full-detail geometry
   for picking. Retain source IDs through clipping and simplify with a bounded screen error only at
   permitted scales. Compare load time, page faults, bytes per feature, query time, seam identity and
   storage. Do not adopt a custom format unless it beats the simpler control and has a versioned reader,
   defensive length checks and migration tests. Keep live weather, competition tasks and pilot choices
   as separately versioned overlays. No requirement to redraw a base tile to change a task.

## 05 · Calibrate type and stabilize chart placement

- Instrument [PlanChart.cpp][chart] by stage. Keep the existing R-tree as the first broad phase. Count
  candidates, sort work, anchor attempts, exact overlap tests, suppressed essentials and uploads. Reuse
  scratch storage and cached label runs. Replace the all-box scan with a uniform pixel grid only if
  timings justify it. Insert boxes into every intersected cell, deduplicate candidates and retain exact
  rectangle tests. Compare all accepted IDs and anchors against the old scan using identical order.
- Select by priority and stable package feature ID instead of incidental load order. Retain prior valid
  anchors and apply D06 scale hysteresis. Keep fractional transforms camera-relative in double until
  conversion to GPU vertices. Compare observed label motion to the projected anchor delta. Log residuals,
  label churn and reason for every slot change. Require zero stationary swaps and zero unreported essential
  losses. Distinguish frame pacing, snapping, colliding labels and atlas filtering in separate runs.
- Replace uncalibrated 11/14 layout constants with named D06 ink-height roles. Validate B612 coverage,
  actual glyph bounds, units, halo, casing and stroke widths in native captured pixels. Test mixed-case
  Alpine names, multiline limits, negative numbers, degrees and absent glyphs. Compare the national
  legend for Austrian, German and Swiss feature classes before claiming any conformity. Review civil,
  glider, military, closed and unverified sites, navaids, obstacles, flight restrictions and activation.
- Replace the fixed 14 px pick tolerance with the D06 calibrated 11 mm radius, including anisotropic pitch.
  Query the pressed frame, intersect all covering volumes and holes, sort ambiguities deterministically
  and expose all relevant IDs to the host. Include suppressed labels, hidden layers, overlapping boundaries,
  strokes, touch near tile seams and cancellation after a drag. A hit is never a navigation command.
- In [PlanChartRenderer.cpp][renderer], measure CPU geometry expansion, mapping and copied bytes.
  Trial prewarmed pipeline variants, immutable symbol templates, instancing and a fence-retired mapped
  buffer ring. Flush aligned dirty ranges on noncoherent memory. Cap all growth. Preserve scissor, order,
  alpha and frame ownership. Rebuild by device/render-pass compatibility and retire safely on resize.
  Compare current [flat-pager chart][plan] with a simple 2D tile-quad renderer only if profiling identifies
  a pager or traversal bottleneck. A 2D chart needs no elevation mesh, perspective or terrain lighting.

## 06 · Migrate the demo to Slughorn

**Decision.** Use Slughorn for all Rocky-owned flight-demo lettering and vector marks. Keep VSG/Vulkan
for rendering. The separate host project supplies Qt controls, independent instruments and alerts
under the [protected display proposal](failure-response.md#protected-display-proposal).
The [audit](rendering-audit.md) records the current path, measured asset sizes, CPU feasibility check
and [shared architecture](rendering-audit.md#target-architecture). The C++ API stays C++17.

### 06a · Compile the library on the host

- Extend [the SDK recipe][sdkrecipe] and source/package checks for the matched FreeType header.
  Choose a private C++20 generator target and package the generated read-only pages for ARM64.
  Keep FreeType and SDK implementation defines in the generator. Avoid a new target-side font loader.
- Start with pinned B612 Regular and a named symbol. Reproduce the audit charmap counts, spaces,
  minus, degree, accents and stable metrics. Test bad hashes, missing glyphs, repeated keys, malformed
  pages and capacity exhaustion. Include an independent coverage check against the actual DACH labels.
  Review the Bold face and license before enabling emphasis. Preserve glyph clusters and baseline offsets.

### 06b · Deliver text first

- In [PlanChartRenderer][renderer] separate label measurement and glyph-run storage from drawing.
  Preserve the existing cached placement and stable feature identity. Replace the atlas sampler and
  six-index-per-glyph expansion with shared Slughorn shape records and instanced screen-space quads.
  Use [the existing shader][slugshader] and its band addressing. Preserve derivative-based edge coverage,
  correct color blending, antialias padding and crisp counters. Never snap individual glyphs to pixels.
- Move feature names, airspace limits, identifiers, symbol letters and the [inset scale][inset] together.
  Prewarm the pipeline before the first timed interaction. Keep temporal placement in each view.
  Use an independent test strip for small punctuation, true minus, German names, digits and two-line
  limits over bright relief, forest and water. Test stationary and quarter-pixel motion at native scale.
- Capture the [calibrated comparison](rendering-audit.md#controlled-experiment). The old 14 px layout
  gives an estimated 10 px capital H in its atlas. Check D06 ink sizes on real pixels. Match actual cap
  height when isolating coverage differences. Log anchor motion separately from edge shimmer. Verify
  that an unavailable required glyph never becomes a plausible different identifier.

### 06c · Complete the vector migration

- Move [PlanChart][chart] point symbols, runway strokes, circles, paths, hatching, selected outlines,
  dashed boundaries and airspace teeth to the same shape library and evaluator. Include task lines,
  route marks, ownship, screen labels in the synthetic view and reach edges in the inset as implemented.
  Use per-instance transforms and style layers, shared static shapes and bounded dynamic updates.
  Keep the original geometric footprint and semantic IDs for selection.
- Audit regional packages for baked duplicates. Require the interactive plan catalog for editable
  aviation content. Leave imagery, sampled relief, terrain meshes and physical airspace walls on
  their surface paths. Keep unrelated non-avionics Rocky applications buildable without Slughorn.

### 06d · Prove coverage and remove the parallel paths

- Emit per-view counts for intended items, Slughorn instances, unavailable items, fallback attempts and
  any remaining legacy draws. Require the intended visible IDs to match the independent inventory.
  No SDF glyphs, ImGui map text, legacy analytic symbols or raster substitutes in the unified flight
  configuration. Reject unsupported mandatory styles explicitly. With Slughorn disabled, report the
  flight profile unavailable and exercise the generic build independently.
- Verify V-10–12 and V-15–17 with the common path. Record native captures, worst motion gaps, costs
  and pool peaks. The RK3588 acceptance gate applies to the whole view. If it misses, isolate the
  cause and optimize the shared implementation. Keep the old binary for comparison and rollback.
  After acceptance remove obsolete demo paths and assets only after checking other consumers.

## 07 · Validate the valley scene

Use the [synthetic scene][scene], [AirspaceWalls.cpp][walls] and [airspace plan][airspace].
Replay the 500 m AGL nominal Inn Valley track at a horizontal view direction. Show the real camera
height over the source and distinguish pose interpolation from substituted terrain. Test sharp turns,
near ridges, distant tiles, fractional LOD crossings, rapid reversals, water and overflight of a void.
Check silhouettes, near-plane clipping, depth precision, horizon, occluded labels, seams, water masks and
missing-data hatching. Preserve the last valid full-detail coverage only while it is valid for this pose.
Keep optional detail changes separate from essential coverage. No black patches masquerading as terrain.

Represent one airspace ID across plan, profile, inspection and 3D. Preserve source floor, ceiling, units,
reference, activation and uncertainty. Sample AGL boundaries along terrain, preserve holes and handle
crossing edges. Evaluate pressure surfaces under D04. Flag unresolved geometry explicitly. Trial sparse
walls and emphasized intersections, with limited transparent overdraw and no opaque blanket across terrain.
Time vertex expansion, depth cost and blend bandwidth separately. Never let a display toggle change
clearance inputs. Compare dense CTR crossings and overlapping restrictions with independent source fixtures.

## 08 · Separate the glide control from the new search

Keep the still-air 20:1 radial control with 100 m clearance and 12 km radius. Keep the existing standalone
[DEM search][demtest] as a memory comparator. Add a concurrent A* reader using the same snapshots as the
display. Neither existing algorithm is evidence of a flyable route. Build the [D07][glide] candidate in
a separate analysis module with a scalar reference and a cancellable bounded worker.

- Start with the approved bench polar envelope, loading, ballast and bugs, straight and turning sink,
  wind sign and interpolation, speed limits, independent cruise and safety MC and explicit arrival
  reserve. Never add MC to the physical sink. Sample wind at height and reject infeasible legs.
- Establish exact scalar direct-path and swept-turn checks. Use conservative block bounds to accept
  only proven-clear corridors, descend into ambiguous blocks and propagate unknowns. Include cables,
  footprint width, vertical uncertainty, glide losses and turn constraints. Compare every fast path
  with the scalar result. Keep return-altitude search valid under height-dependent wind.
- Trial a bounded heading-aware graph with predecessor evidence. For selected targets use A* with an
  admissible lower bound or zero until proved. For the region share a forward multi-target search.
  Maintain nondominated states where different headings, heights or winds change feasibility.
  Validate every reported route, simplified segment and reachable area interior. Preserve holes and
  incomplete frontiers. A time limit is never a physical range limit. Prohibit optimistic fill between
  rays. Render the safety region, direct reach and optional MC 0 distinctly. Keep the round inset free
  of text except scale. Preserve red/yellow/green relative height with separate unknown and hazard cues.
- Run the D07 valley detour, reference arrival near 336.44 m, then cable, missing arc, larger turn radius,
  full barrier, wind reversal and power-off motor-glider cases. Compare direct reach, region, route,
  limiting cause, reserves and minimum return altitude separately. Suppress unqualified outlanding advice.
- Keep scheduling measurable. Release speed to fly at 20 Hz with 1 ms budget, direct reach at 4 Hz
  with 50 ms, region at 4 Hz with 200 ms, selected route and site assessment each at 1 Hz with 500 ms,
  and return altitude at 0.5 Hz with 1000 ms. Measure from scheduled release, including queueing.
  Cancel obsolete jobs without blocking graphics. Count misses even if an unavailable result is on time.

## 09 · Quality and safety evidence

Run this work alongside each change. Keep one control, one change and one result per reviewable commit.
Follow repository instructions for tests. Keep bug reproductions transient. Ask before committing new
utility or fundamental-feature tests. Track executed checks separately from planned verification.

- **Build matrix.** Native MSVC and the supported Linux devcontainer toolchain, ARM64 Release on the
  actual board, generic Slughorn ON and OFF, and a Slughorn chart run without ImGui after step 03.
  Keep Rocky on C++17, document new functions and review ABI changes. Run existing `rocky_tests`
  from the documented location, including projection lifecycle, terrain anchors, terrain vectors,
  slug fallback, overlay lifecycle, units and content cache. Check the existing Slughorn package smoke
  fixture for installed consumers. Save toolchain logs, test counts and failures per configuration.
- **New focused oracles.** Test coordinate round trips, vertical reference and quality propagation,
  max/min bounds, seam identity, epoch comparisons, timing boundaries, cache equivalence, stable
  declutter, clip masks, UTF-8 coverage, pick order and route witnesses. Use malformed, truncated and
  conflicting packages plus randomized clearances and camera sequences with recorded seeds. Compare
  optimized paths to independent double-precision fixtures. Keep reference generation outside the
  code under evaluation. No false clearances, false complete frames or invalid command activations.
- **Analysis.** Run targeted clang-tidy and warnings on changed C++ translation units. Review conversions,
  lifetimes, integer overflow in tile sizes, nonfinite coordinates and implicit units. Use ASan/UBSan for
  CPU paths and separate TSan runs for caches, snapshots, worker cancellation and teardown on supported
  native builds. Use Vulkan validation and synchronization checks in diagnostic runs. Keep sanitized,
  validation and timing builds separate. Treat a skipped tool as missing evidence.
- **Coverage.** Record line and branch coverage by changed module and condition outcomes for validity,
  deadlines, containment and clearance. Proposed review gate for new deterministic CPU kernels is
  at least 90% line and 85% branch coverage plus an explained disposition for every uncovered branch.
  Exercise both outcomes and independent effects for each safety decision. Seed inverted comparisons,
  skipped invalidations and dropped mask checks to test fault detection. No percentage replaces an
  independent requirement test. D01 owns any formal assurance level and structural coverage objective.
- **Fault isolation.** Inject frozen Rocky update, lost GPU progress, repeated final frame with moving
  host overlay, lost monitor evidence, stale input, storage delay, corrupt mask, allocation refusal,
  package change, touch cancellation and alarm takeover. Monitor each view outside the failing loop.
  Apply [D03][faults] from its actual clock origins. Detect a stall within 100 ms of last confirmed
  progress, contain by 200 ms total, explicitly failed output or invalid guidance within 100 ms,
  required-layer indication within 250 ms and eligible PowerFLARM alerts visible within 100 ms.
  Apply the faster deadline to affected guidance. Check recovery and independent PowerFLARM timers.
  The historical [fence timeout and service restart][history] are recovery aids. They cannot establish
  these deadlines. A shared-display fault needs independent evidence outside that display.

### Evidence record

Keep a run manifest, append-only observation stream and separate evaluation report. Minimum join keys
are run, session epoch, input sequence, view, request revision, frame and presentation sequence. Include
monotonic timestamps with clock domain and uncertainty. Store per-case UID, parent requirement UIDs,
fixture revision, expected result, observed result, explicit tolerances, missing observations, reviewer
and artifact hashes. Retain the raw interval containing the worst event and enough preceding work to
replay it. Fail the evaluator on inconsistent joins. Do not silently drop unmatched or partial records.

### Verification ownership

Use each case's parents in StrictDoc as the authoritative requirement list. Expand ranges inclusively.
Record each case as planned, exercised with evidence, failed, blocked or outside this demo. Mark a host
or aircraft case pending even when an engine-side stimulus passed.

| RKY-V cases | Steps | Evidence owner |
| --- | --- | --- |
| 01–02, 19–20 | 02–03 | Engine replay and host sensor adapter |
| 03–04, 06–07, 28, 31–33 | 04 | Packager, data reviewer, geospatial service |
| 05, 10–12 | 05–06 | Chart renderer, independent legend and motion review |
| 08–09 | 07 | Terrain and synthetic scene |
| 13–14, 34–38 | 02, 08 | Analysis reference, display and shared load |
| 15–17, 26–27 | 01–02, 09–10 | Timing, independent capture and platform team |
| 18 | 04, 07–08 | Terrain and analysis teams, visual data independence and water exclusion |
| 21–25 | 03, 08–10 | Host, PowerFLARM and aircraft safety owners |
| 29 | 04 | Evaluate current regional profile now, repeat for future fused mountain coverage |
| 30 | 04, 10 | Fused mountain workload admission deferred beyond GLO-30 |
| 39–48 | 03, 05, 08–10 | Engine fixtures plus Qt, physical panel and pilot trials |

## 10 · Radxa decision run

**Hardware and workload.** Follow [D08][budget]. Start on the 16 GB RK3588 and Mali-G610 with local
SD at 1920 × 1080 HDMI, then repeat at native 1200 × 1920 and 1920 × 1200. Record actual refresh,
rotation, GPU queues, CPU topology, interrupts, governors, cooling, driver, storage latency, contention,
page faults, memory high-water marks and throttling. Test default scheduling against the proposed
A76 split of one host, two foreground and one glide core, with A55 background I/O, decode, prefetch
and A*. Verify placement from observed execution. No unbounded real-time priority or busy waits.

Profile CPU stages with sampled stacks and trace IDs. Use Vulkan timestamp queries where supported,
read asynchronously after fences, and report unavailable counters. Test one change at a time. Compare
scalar vs NEON block extrema only after checking invalid lanes, rounding and tails. Avoid fast-math
for validity and clearance. Compare bandwidth before adding threads. On the GPU measure render-target
traffic, transparency, draw calls, sampler cost and atlas working set before enabling another pass.
Preserve the current visual and timing control for every experiment.

**Replay matrix.** Use at least three matched cold and three warm runs per shortlisted configuration,
alternating order. Report each run. Define cold application, cold package cache and cold OS page cache
separately. Repeat after thermal stabilization. Run the full 100-lap soak on the candidate and matched
control. Record skipped cases. Replay Hohenems, Innsbruck, Salzburg, Klagenfurt, Linz, Graz, Vienna and
Neusiedl with the same chart poses and the new interactive script. Add DE/AT and CH/AT package seams.
Run the combined valley scene, plan chart and round glide inset with 50 Hz state, 4 Hz P1 radial work
and one shared A* request per second. Repeat separately with D07 analysis. Add rapid layer changes,
selection, task and landable inspection, both mounting masks, cache replacement, loss and recovery.

| Gate | Decision rule |
| --- | --- |
| Initial display | Essential chart ≤1 s and complete composite with valid glide ≤5 s from launch |
| Motion | Every distinct complete visible interval ≤1/30 s including window boundaries |
| Latency | Input measurement to visible primary, camera or ownship update ≤100 ms |
| Glide control | Publication ≤200 ms from scheduled release, expiry 2 s from original capture |
| Optional detail | Measure 95% area refinement per layer within 2 s after motion stops |
| Integrity | No silent substitution, false coverage, stale guidance, lost required symbol or wrong pick |
| Physical memory | Integrated ≤4096 MiB, each D08 pool within limit, no unaccounted residency or swap |
| Failure response | Independently observed D03 deadlines and recovery including under maximum load |

Compare **100/100 MiB** cache controls to **256/512 MiB** DEM/cartography. Charge the remaining
1024 graphics, 768 live CPU, 512 transient, 512 package pages and 512 host MiB once per physical page.
Account for old snapshots held by readers and overlapping uploads. Reject runs relying on RSS alone.
No automatic use of all 16 GB. Reduce optional relief, minor names, speculative work and excess
basemap detail first. Never trade away critical labels, coverage reporting or analysis resolution.

## Return package

Keep large traces and captures outside Git. Store a short indexed report under docs/design with the
revision, manifest hash, exact launch commands, run IDs and evidence paths. For each experiment include
the hypothesis, one changed variable, control and candidate, per-stage p50/p95/p99/worst, worst pose,
miss count, correctness deltas, thermal state, rollback flag and retain/reject decision. Include the
per-view backend inventory, capture uncertainty, independent coverage results, test logs, uncovered
branches, relevant requirements and unresolved hazards. Report host-only and missing board evidence
as pending. A fast average, a screenshot or a watchdog restart cannot close a failed gate.

[agents]: ../../../AGENTS.md
[profile]: README.md
[reg]: ../../../requirements/README.md
[build]: ../../../README.md
[app]: ../../../src/apps/rocky_benchmark/rocky_benchmark.cpp
[bench]: ../../../src/apps/rocky_benchmark/rocky_benchmark.cpp
[sdkrecipe]: ../../../vcpkg-ports/slughorn/CMakeLists.txt
[slugshader]: ../../../src/rocky/vsg/shaders/rocky.slug.glsl
[slugdemo]: ../../../src/apps/rocky_demo_slughorn/rocky_demo_slughorn.cpp
[runner]: ../../../build/rocky-benchmark/run.py
[inset]: ../../../src/apps/rocky_benchmark/GlideInset.cpp
[trace]: ../../../src/rocky/BenchmarkTrace.h
[state]: aircraft-state-interface.md
[qt]: ../../../src/apps/rocky_demo_qt/rocky_demo_qt.cpp
[device]: https://doc.qt.io/qt-6/qquickgraphicsdevice.html
[window]: https://doc.qt.io/qt-6/qquickwindow.html
[texture]: https://doc.qt.io/qt-6/qnativeinterface-qsgvulkantexture.html
[pack]: ../../../build/rocky-benchmark/pack-dem.py
[packages]: ../rocky-osm-packages.md
[quality]: data-quality.md
[cop]: ../rocky-vfr-map-plan.md#copernicus-terrain-plan
[geo]: geospatial-reference.md
[grid]: ../../../src/rocky/TerrainGrid.h
[chart]: ../../../src/apps/rocky_benchmark/PlanChart.cpp
[renderer]: ../../../src/apps/rocky_benchmark/PlanChartRenderer.cpp
[plan]: ../../../src/apps/rocky_benchmark/FlightMapView.cpp
[scene]: ../rocky-synthetic-vision.md
[walls]: ../../../src/apps/rocky_benchmark/AirspaceWalls.cpp
[airspace]: ../rocky-synthetic-airspace.md
[demtest]: ../../../src/apps/rocky_benchmark/rocky_dem_benchmark.cpp
[glide]: glide-performance.md
[faults]: failure-response.md
[history]: ../rocky-interactive-plan-map.md#combined-glide-demonstration-and-display-recovery
[budget]: platform-budget.md
