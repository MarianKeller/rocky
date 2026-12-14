# Glide engine evaluation

The [D07 decision](glide-performance.md) describes the intended capability. This implementation is an
engineering model for numerical and workload evaluation. It has no approved aircraft data, wind service,
terrain error budget or operational obstacle release. The product obligations remain proposed. The
evaluation renderer keeps the existing radial inset. The new worker measures a discrete reachable set
and selected routes separately, without presenting either as flight guidance.

## Components and ownership

* [GlidePlanner](../../../src/rocky/GlidePlanner.h) has one owner. Construct it with a fixed maximum radius.
  Each solve invalidates all previous views into that planner. A result reports the scope, input revisions,
  captured height selection, DEM generation, work, limits, duration and status.
* [GlideExchange](../../../src/rocky/GlideExchange.h) reserves three planners for one product. One producer
  writes a spare. A reader acquires an immutable lease against the current input and monotonic time. The
  publication lock covers a pointer change or pin, never the solve. Readers use a nonblocking lock and
  get an empty lease on contention. They can share a result and finish reading after replacement or
  shutdown. Held leases may exhaust the pool. In that case the producer reports incomplete and withdraws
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
inventory. The hardware replay is finite and requires `--cache-report`. A 48-cell radius and 250 m
spacing give a 12 km assessment radius. The worker releases a safety region at 4 Hz, with MC zero and a
selected target 3 km ahead every fourth release. The profile's chosen polar, reserves and flight conditions
are test stimuli. The displayed terrain-only direct inset also takes the selected height. Its unchanged
default is 100 m and 20:1. Record any other setting as a separate experiment.

Review all release counters. The replay schedules from the first input. The delay origin is the
scheduled 250 ms tick, including frame sampling lag, worker dispatch and query time. Each job also
records its maximum delay from actual capture. A skipped period retains the 1 Hz phase. A busy worker
drops the new offer. Motion counters refer to offers with positive replay progress. Missed schedules
during initial pipeline creation, unavailable generations after a regional jump and timed-out solves
are different outcomes. A successful numerical solve alone does not establish the D07 release deadline. Airspace legality and landing suitability are separate from
geometric reach. The [FAA Glider Flying Handbook](https://www.faa.gov/sites/faa.gov/files/Glider-Flying-Handbook.pdf#page=153)
discusses wind, field selection and approach considerations. No downloaded waypoint establishes them.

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

[Landing tests](../../../src/tests/tests_glide_landings.cpp) exercise missing obstacle metadata,
uncertainty-expanded geometry, validity intervals, slope, usable dimensions, wind, evidence revisions
and the maximum height over the landing footprint. The independent inputs are synthetic and
deliberately include conflicting and missing evidence. These tests do not qualify a real package.

## Remaining operational work

Validate measured aircraft polars, contamination, density, bank and mass ranges. Replace the instantaneous
curvature and speed transitions with validated finite maneuvers and bound projection and wind variation
over every action. Integrate current authorized terrain, obstacle, surface and approach evidence including
height transformations and UTC uncertainty. Add independent continuous trajectory comparisons,
per-input provenance and timing assurance, route-to-field integration, minimum return altitude and host
withdrawal tests. Assess arrival and landing separately. Close the hazard and data reviews before any
operational use.
