# Glide engine evaluation

The [D07 decision](glide-performance.md) describes the intended capability. This implementation is an
engineering model for numerical and workload evaluation. It has no approved aircraft data, wind service,
terrain error budget or operational obstacle release. The product obligations remain proposed. The
native panel now displays a discrete terrain-only preview. The separate comparison workload keeps
the older radial inset while measuring the search and selected routes.

## Components and ownership

* [GlidePlanner](../../../src/rocky/GlidePlanner.h) has one owner. Construct it with a fixed maximum radius.
  Each solve invalidates all previous views into that planner. A result reports the scope, input revisions,
  captured height selection, DEM generation, work, limits, duration and status.
* [GlideExchange](../../../src/rocky/GlideExchange.h) reserves three planners for one product. One producer
  writes a spare. A reader acquires an immutable lease against the current input and monotonic time. The
  producer serializes writes and publishes or withdraws with one atomic index store. A reader pins
  the indexed slot and confirms the index before reading any payload. A changed index permits one
  retry. Both tentative pins and held leases can exhaust the pool. The producer then withdraws
  the publication. It never rewrites live data or grows the pool. Use a separate exchange per product.
* The host supplies a coherent input, including a [pinned terrain snapshot](../rocky-shared-terrain.md).
  Its revision tokens identify the underlying data and model. The cache generation identifies the actual
  resident window. Presentations must reacquire against the latest applicable state on every frame.
  Retaining a lease keeps data alive even after it expires. The host must also withdraw invalid overlays when
  Rocky stops updating. Capture at the analysis rate, keep original source times, and set validity to
  the earliest input expiry. Never reuse a revision after a setting changes and changes back.
* [GlideLandings](../../../src/rocky/GlideLandings.h) owns an immutable index independent of the DEM.
  See [source selection, preparation and rights](landing-data.md). Loading a local file grants preview
  access only. The separate authenticated input API assumes host verification of those exact bytes.
  It performs no signature validation. An unverified package cannot grant clear obstacle coverage.
  Field assessment is a distinct decision with route, surface and approach preconditions.

## Search model and bounds

Positions use metres in a local affine grid at the captured WGS84 fix. The grid can be rotated to align
with the aircraft ground track. The search covers a disk with four arrival headings per cell. Each action
advances one grid interval along track or turns through 90 degrees at a ground radius of one interval.
A turn moves one cell forward and one to the side. The entire rectangle enclosing each segment or turn
square is expanded by the corridor allowance and transformed to a conservative geographic bounding box.
A footprint query includes every contributing bilinear sample. Missing coverage stops that branch.
An upper bound over the complete box can reject a narrow pass that a finer swept-arc test would admit.

Dijkstra enumerates the region. A* targets an exact cell and final heading. Its lower bound multiplies
Euclidean distance by the smallest modeled loss per metre. The indexed heap contains at most one entry
per pose. The region and route use the same transitions, floors and wind. Optimality applies only to
minimum modeled height loss on this lattice, with steady conditions, fixed per-heading speeds, no credit
for lift and the stated terminal constraints. It does not imply continuous-space or fastest routing.
Time limits apply to settled results. If any settled heading in a region exceeds the authorized obstacle
horizon or the 24-hour numerical limit, the entire region is incomplete. If the selected minimum-loss
route exceeds that horizon, its status is unknown. This preserves the ordering of complete results
under RKY-GL-028. Dropping time-expired branches during search could discard a faster, higher-loss
arrival at an intermediate pose and paradoxically add cells on raising the reserve. The solver does
not search for a faster alternative under a binding time constraint. Such a search needs multiple
labels per pose. An unknown result must never be treated as a blocked or verified clear route.

`best` returns the highest settled arrival at a reached cell. `path` reconstructs an exact heading state,
including each arc, elapsed time, lower height and binding clearance box. A route reports its limiting
footprint separately from arrival reserve. `evidence` distinguishes blocked and unassessed approaches.
A completed region means the finite search has drained its queue. Check its unknown, extent and
maneuver limits. Never fill gaps by connecting neighboring samples. A deadline, cancellation or expansion
limit makes the search incomplete and withholds its samples.

### Minimum departure height evaluation

`GlidePlanner::solveReturnAltitude` evaluates a selected destination and arrival heading on the same
terrain-only safety lattice. The query substitutes a hypothetical departure height and requires the caller's
performance and wind envelopes to cover that calculation. The allowed departure interval is −30,000 m to
+30,000 m HAE, the existing solver's numerical domain. It returns a separate result and exposes a path only
after a successful forward check. The result is a discrete-model evaluation, separate from the live glide
publication and from obstacle or landing clearance.

The backward search starts at the independent terminal reserve. For each predecessor, it takes the greater
of the downstream requirement and the swept terrain floor, then adds the loss for the forward maneuver.
The first maneuver uses the captured initial speed. The origin terrain floor and aircraft height uncertainty
are accounted for once. An unknown floor contributes an optimistic bound. If that bound could improve the
minimum, the query returns unknown. The search rounds the terrain-floor and height additions downward to
establish a lower bound. It runs the forward route search with upward-rounded terrain floors at a height
within the requested tolerance and checks the resulting path with upward-rounded height arithmetic.
The numerical bracket applies to the represented terrain samples, modeled footprints and precomputed
floating-point performance terms. A route without a verified bracket returns unknown or incomplete.

Both searches reuse the planner's fixed label, heap and terrain storage. They share the expansion budget,
cancellation flag and absolute deadline. The forward-path check traverses only the retained predecessor chain
and checks the deadline. A final cutoff check covers success and exhaustion. The comparison and checks
inform RKY-GL-015/021/022/027/028, RKY-V-35/55 and
VER-SYS-GL-03/05. Aircraft data, dynamic wind, obstacle-aware return height and installed display verification
remain open.

## Performance, wind and terrain reserve

The [polar solver](../../../src/rocky/GlidePerformance.h) uses positive sink and SI units. The host selects
a validated unpowered configuration. The trial applies the declared mass and density similarity model,
including ballast in total mass, and a conservative sink multiplier. For straights, adverse tail and cross
components include wind uncertainty. The turn model uses the slowest ground speed over all headings and
a separate banked polar. At speed V and worst wind magnitude W the bound on required lateral acceleration
is (V + W)² / (R × sqrt(1 − (W/V)²)). Clip the allowable turn speeds to this bank envelope before optimizing.
Only the safety MC or the separate MC zero setting enters the speed objective. Integrate actual sink and
downward air motion. Include an energy cost for increasing speed, no recovery credit and a declared extra
turn loss. The wind vector points toward its destination. Missing or unbounded wind cannot imply calm air.

Apply the altitude error once to the starting height. Compare the lower height at each segment end to the
larger of the terrain upper bound plus the selected terrain reserve and the obstacle upper bound plus its
own clearance. The obstacle bound includes vertical uncertainty. A terminal floor is a separate constraint.
The pilot's reserve can reduce reach anywhere along a path. Equality at the reserved terrain height is
permitted. Increasing that selection alone cannot add reachable cells in the complete, steady model.
The affected obligations include SYS-GL-05/06, RKY-IF-015 and RKY-GL-025 through RKY-GL-032. RKY-V-55/56
and VER-SYS-GL-05/06 define planned verification. Passing the engine fixtures alone cannot verify the host.

## Replay

The [cache tour](../../../build/rocky-benchmark/cache-tour.sh) accepts additional benchmark options.
Use `--glide-profile glide-evaluation.json --safety-height-m 150 --landing-data landing.json` with
the [synthetic profile](../../../build/rocky-benchmark/glide-evaluation.json) and a locally prepared
inventory. The comparison replay is finite and requires `--cache-report`. A 48-cell radius and 250 m
spacing give a 12 km assessment radius. The worker releases a safety region at 4 Hz, with MC zero and a
selected target 3 km ahead every fourth release. The profile's chosen polar, reserves and flight conditions
are test stimuli. In comparison mode the radial inset uses the selected height. Its defaults
are 100 m and 20:1. Record any other setting as a separate experiment.

Review all release counters. The replay schedules from the first input. The delay origin is the
scheduled 250 ms tick, including frame sampling lag, worker dispatch and query time. Each job also
records its maximum delay from actual capture. A skipped period retains the 1 Hz phase. A busy worker
drops the new offer. Motion counters refer to offers with positive replay progress. Missed schedules
during initial pipeline creation, unavailable generations after a regional jump and timed-out solves
are different outcomes. A successful numerical solve alone does not establish the D07 release deadline.
Airspace legality and landing suitability are separate from geometric reach.
The [FAA Glider Flying Handbook](https://www.faa.gov/sites/faa.gov/files/Glider-Flying-Handbook.pdf#page=153)
discusses wind, field selection and approach considerations. No downloaded waypoint establishes them.

### Supervised panel preview

The native panel tour uses `--glide-region glide-evaluation.json` with a 150 m residual terrain height.
Set `ROCKY_SAFETY_HEIGHT_M` before launch to evaluate another selection. The reserve applies along
the entire swept path. The cyan marks are reachable samples of a finite terrain-only search. A gap
between marks carries no clearance assertion. The status sits outside the disk and the scale is its only
text. The overlay uses the current fix to project each sample. It cannot grant an outlanding recommendation.

The worker starts with the known stationary replay pose and runs through viewer compilation. This is
valid only while that same pose is known to hold. The frame producer takes ownership at motion, expiry
or early divergence. Jobs use the same release phase and original timestamps across this handoff.
A scheduled site change revokes the old preview. The tour requests the next DEM window four seconds
before a jump. Publication requires the next real replay fix and leaves old readers pinned independently.

Every draw reacquires a lease with matching immutable inputs. An equal generation number on a different
DEM object or a replacement obstacle object cannot authorize an old solution. A repeated stationary fix
may retain an unexpired equivalent result during recomputation. The bounded moving replay handoff
below is an evaluation policy. A transport flip alone does not demonstrate a valid overlay.
Inspect `glide_state`, the result age, relief identity, and the number of frames without a region.
Use `--verify-region` with the panel analyzer for this mode. Keep the synthetic fixture separate from any
aircraft model or obstacle release intended for flight.

### Timing and clearance optimization

The display follows an accepted 4 Hz guidance sample. The frame owner checks invalidation before
it draws, including loss of terrain coverage and changes of snapshot identity. A changed input is
never accepted as equivalent to an earlier one. When a prior input exists the owner stages at most
one due fix, preserving its actual capture time and original scheduled deadline.
The frame owner offers the new fix at capture. Finishing chart geometry rechecks the DEM snapshot.
A missing or threaded traversal performs that check after the frame. Neither event publishes a
solution. Only the worker replaces the publication, after validation. A failed search withdraws it.

For the scripted terrain preview only, the previous sample may still be read during the first 33 ms
of a changed moving request. This experimental interval covers roughly two refresh periods on the
target panel and bounds the wait for replacement without blocking drawing. It applies at acquisition.
The previous result keeps its original state ID, positions, capture and exclusive 500 ms expiry.
Its age at acquisition is less than 316 ms for changed poses. The separate latency to scanout still
counts toward the 500 ms age check on supervised receipts.

* The preview profile and wind are fixed for the life of the replay. Only adjacent releases with
  the same DEM object and reserve, at most 283 ms apart, qualify. For unchanged poses the original
  expiry applies. There is no chain of older results and no saved geometry for a later draw.
* The replay owner revokes on site changes and discontinuous wraps. A missing or invalid fix, failed
  dispatch or changed terrain withdraws the input. This assumes a continuous scripted track between
  resets. It cannot establish continuity of aircraft sensor inputs. The host would need an independently
  reviewed motion and uncertainty policy before applying such a rule to flight guidance.
* Check the requested state first. Only if the exchange actually reports the eligible predecessor
  can a second read pin that exact input. If publication wins between the reads, make one final attempt
  against the new input. A contended read fails closed. An empty successful region replaces old marks.
  All reads use the normal engine checks. The production exchange accepts one exact input per read.

This trial informs RKY-GL-003/004, RKY-GL-024 and RKY-V-13/38/56. The replay guard cannot recall a
batch already queued for presentation. The host still owns withdrawal of invalid displayed content.

For terrain preview only, the planner can query a maximum over the native contributors to a swept box.
The query uses the same coordinate snapping and interpolation apron as the full summary. It checks
at most 32 by 32 posts directly in resident memory, split at block seams. An invalid contributor,
an out-of-bounds query or a failed block access returns unknown. Wider windows and mapped files
retain the indexed summary.
On AArch64 with NEON, resident spans of four or more columns
use unsigned integer ranks for IEEE binary32. The sign transformation reverses negative magnitudes and
puts nonnegative values above them. A separate reduction rejects any infinity or NaN. Overlapping the
last vector never reads past either edge. Other builds and shorter spans use the scalar scan.
The preview does not qualify source provenance. The obstacle-aware path
retains the full summary and its existing requirements for accepted inputs. See RKY-DEM-003/004
and RKY-V-07 for the remaining quality and verification obligations.

The runtime report separates the staged handoff paths (`prepared_offers` and `fallback_offers`).
These count attempts, excluding immediate offers. `incomplete_with_cancel` samples the cancellation
flag when the solver returns incomplete. The flag may race a revocation. Check the last affected
release index and discontinuity times before interpreting it. Keep every incomplete outcome in the
total. The raw sample records no overlay if the chart pass lacks matching frame evidence.

## Independent numerical checks

The [planner tests](../../../src/tests/tests_glide_planner.cpp) encode a synthetic RKDEM03 terrain
source and hold its immutable window after closing the source. The valley case checks the full path
against the D07 analytic result, including the 250 m quarter-circle and the limiting box. Other cases
cover a transverse barrier, a missing interior post and a cable between sampled endpoints.
A separate pull-based Bellman-Ford calculation on a flat disk predicts arrival heights for all 196
positions and heading combinations under steady crosswind, tailwind, headwind and descending air.
The oracle derives wind speeds directly on a grid rotated by 90 degrees. Both region and selected
route results must agree on reachability and within 1e-8 m for reachable poses. This is a numerical
tolerance for a synthetic discrete model. It says nothing about real terrain or aircraft accuracy.

The return-altitude trial used a separate forward relaxation and bracketed the first reachable altitude
without using the engine's turn optimizer or reverse search. It checked the analytic ridge detour and
synthetic flat-terrain cases with headwind, tailwind, crosswind and descending air. A loaded straight-flight
case independently integrated the corrected speed, increased sink and adverse wind components. Increasing
the terrain reserve could only increase or preserve the return minimum. At 100, 350 and 445 m reserves,
the complete region had 93, 84 and 18 locations on the ridge fixture and 93, 80 and 18 with the qualified
synthetic cable. Each higher-reserve set was a subset of the preceding set.

The trial also forced cancellation after reverse queue exhaustion and checked the shared expansion budget,
an unassessed turn with a known higher-altitude detour, unbounded wind, expired inputs, unsupported profiles
and the departure domain. A terrain error of 1e-15 m over the exact 100 m origin floor withheld the result
at a 1e-17 m tolerance and returned a bracket with an attainable upper bound at a 1e-11 m tolerance.

The paired lattices below covered the same 3 km radius and destination, 1 km east and 1 km north of
the start. Both minima matched the independent calculation to within 1e-8 m. The 500 m lattice used less
storage and fewer expansions, but its larger-radius turn raised the required height by 3.562 m. The
comparison measures a change in resolution and modeled maneuver radius together on flat terrain. It leaves
the fine-grid route as the reference for clearance through narrow terrain corridors.

| Grid spacing | Minimum departure (m HAE) | Backward expansions | Forward expansions | Reserved planner bytes |
| ---: | ---: | ---: | ---: | ---: |
| 250 m | 203.5619449 | 136 | 26 | 186,936 |
| 500 m | 207.1238898 | 14 | 7 | 51,960 |

Using the coarse result as a hierarchical height hint took 21 expansions on the coarse lattice and
26 to check a route at that height on the fine lattice. The 47-expansion result supplied a feasible
upper height, 3.562 m above the exact fine minimum. For incremental reuse, increasing the reserve from
100 m to 110 m kept the old bracket after a 26-expansion forward recheck against 162 expansions for a
fresh bracket. Raising the reserve to 160 m invalidated the previous upper height and increased the
minimum by 40 m. These are evaluation comparisons. The solver currently runs a fresh search on each call.

[Landing tests](../../../src/tests/tests_glide_landings.cpp) exercise missing obstacle metadata,
uncertainty-expanded geometry, validity intervals, slope, usable dimensions, wind, evidence revisions
and the maximum height over the landing footprint. The independent inputs are synthetic and
deliberately include conflicting and missing evidence. A reachable point or a forward-checked departure
height supplies no authorized field or approach evidence. The landing assessment remains independent and
the unverified replay inventory remains inspection-only.

## Remaining operational work

Validate measured aircraft polars, contamination, density, bank and mass ranges. Replace the instantaneous
curvature and speed transitions with validated finite maneuvers and bound projection and wind variation
over every action. Integrate current authorized terrain, obstacle, surface and approach evidence including
height transformations and UTC uncertainty. Add independent continuous trajectory comparisons,
per-input provenance and timing assurance, route-to-field integration, obstacle-aware return altitude and host
withdrawal tests. Assess arrival and landing separately. Close the hazard and data reviews before any
operational use.

### Native return-height comparison on 04e091c8

A separately linked AArch64 fixture exercised the release library on the RK3588. All 25 cases and
2427 assertions passed. The native solver reproduced both minimum departure heights and work counts
in the preceding table. Increasing the pilot reserve from 100 to 350 to 445 m reduced reachable
cells from 93 to 84 to 18 on the ridge and from 93 to 80 to 18 with the cable. The assertions checked
set inclusion, so replacing a lost cell with an equally sized unsafe area would fail. Cases also
covered an unknown intermediate footprint with a known detour, directed rounding below one floating
point unit, and loaded performance with density, degradation, ballast, wind and downdraft.

The isolated instrumented build added a deterministic cancellation at final queue exhaustion and
passed 26 cases with 2434 assertions under QEMU. The uninstrumented native comparison omitted that
seam. The fixture was temporary. These counts are separate from the repository's engine suite and
cannot establish whole-product timing, data qualification or landing suitability.

### Publication race on the cold stress replay

At Lake Constance, frame 570 of the reduced overview trial lost one moving preview with
`exchange_busy`. The draw at 20.574 ms after the request overlapped publication. The previous
draw used state 242 and the next used 243. A second cold start reproduced the same failure class.
The reader now takes no producer mutex. Keep sequential consistency across index and pin operations.
A recycled index seen twice can name a different completed state. Always revalidate that pinned
state, the request, expiry, reserve and exact terrain and applicable hazard identities. Test control
block ownership before locking a weak reference to avoid retiring stale DEM storage on the reader.
A clock recheck after admission also bounds use of the predecessor. No additional hold is permitted.

The layout change requires rebuilding consumers against ABI 79. Index and pin atomics must be
lock-free. C++17 shared-pointer operations provide no general worst-case latency guarantee.
A second interference, exhausted pool, changed data or missed deadline still withholds output.
The host remains responsible for withdrawing queued imagery when required.

An isolated AArch64 exchange fixture under QEMU passed 17 cases with 1838 assertions including
replacement before pin confirmation, rapid index reuse, aliasing in both dependency classes,
cancellation and expiry. A host ThreadSanitizer run with a yielding stub planner completed
22,308 publications and 59,631 pinned reads with zero mismatches or reported races. The first
sanitizer invocation could not initialize its address space. The same binary ran on retry.
The concurrency fixture is separate from the numerical reference and the native display trial.

### First moving release on aefd137d

On the last 1608 MHz run with 07a6c834, the first moving sample followed the stationary hold
by 20 microseconds. The worker's original phase began after camera setup. Its next release was
still about 400 microseconds away when the owner withdrew the old stationary input. That left
one frame without a request. The independent terrain audit reproduced it at 72 microseconds
into motion. Neither failure involved an overdue solve or a lost publication.

2f00854a aligns the four-hertz schedule to the replay epoch. The worker keeps real capture time
when offering a stationary fix. aefd137d passes the pose sample time into glide processing so
camera setup cannot consume a release for an earlier pose when it crosses the deadline. The
five-second initial interval is an integer number of periods. The first moving sample can
therefore offer the next fix immediately without moving its scheduled time or prolonging the old
publication. An earlier divergence, invalid fix or incompatible snapshot still withdraws.
This addresses a synthetic clock handoff. No new aircraft continuity assumption follows.

A temporary fixture exercised twenty releases with 400 microseconds of capture delay, a final
stationary pose one microsecond before handoff and a moving fix 20 microseconds after it. The
fixture used a fixed interval already in the past and parked the consumer to check release
ordering without scheduling nondeterminism. It checked the scheduled time, original capture,
unchanged expiry, request number, absence of the old predecessor and next due time. All 77
assertions passed in emulation and against the release library on the Radxa.

In the [six integrated stress runs](cache-tour.md#integrated-display-measurements-on-aefd137d)
no first moving frame lacked a request. From capture to return, 1459 completed moving solves
took 8.465 ms median, 29.228 ms p95, 32.501 ms p99 and 42.782 ms maximum. Twelve exceeded
the scripted 33 ms handoff interval. Every one included a sampled cluster clock below 1008 MHz.
There were five cancellations. Four accompanied the change from Saentis to Zurich and one
the change from the lake to Arlberg. None lost a moving preview. No trace entries were dropped,
no region passed its worker deadline and maximum accepted preview age at the latch was 332.695 ms.

In the first warm trial, state 121 on the third Saentis leg arrived at the solver 151 microseconds
after capture. The cluster fell from 2016 to 600 MHz during the solve and recovered to 2352 MHz.
At capture plus 40.042 ms, the display found state 120 and rejected the mismatch. Its 33 ms
allowance had elapsed. The new solve returned at 42.782 ms and the next frame used it.
The gap reflects the pending calculation. Preserve withdrawal and investigate CPU scheduling
and compute time under controlled loads. The sampled frequency trace cannot allocate delay
between competing work, clock speed and memory access.
