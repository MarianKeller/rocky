# Shared terrain for Rocky avionics

## Resident elevation

One aircraft position drives prefetch for an installed elevation pack. The map views and analysis
jobs share the cache instance. The default 100 MiB block arena admits windows up to half its capacity.
The worker reserves storage up front, retains overlap by block identity and copies only missing blocks.
The populated-byte counter includes unpinned reusable blocks. The operating system controls page residency.
GPU resources, mapped file pages and analysis work queues have separate budgets.

The worker makes a block-aligned geographic window with approximately equal ground width and
height near the aircraft. It keeps the current window through short movements and takes the newest
request when it can start a refill. A reader pins one immutable generation for its whole job.
The worker pins every retained block before selecting victims. It can publish up to eight distinct
live generations within the same arena. A descriptor or block shortage defers the newest request
without overwriting a reader's data. The render thread never waits for a refill. Bound each reader's
lease so obsolete generations retire promptly.

All consumers see the same full-resolution sample values, elevation reference and NoData. A terrain
tile reads from a covering snapshot or the mapped source when it misses. That choice should not
change any tile samples. Distant display tiles still use the visual DEM. Missing native samples
can use the visual layer in the renderer. Analysis uses the unfilled source and handles unknown
coverage explicitly. Warmed source samples reduce storage work. Visible geometry creation and GPU
upload have their own scheduling and readiness.

## Bounded source mappings and explicit lookahead

On POSIX, `TerrainGrid::open(path, bytes)` can cap file mappings for a large pack. The index stays mapped.
The remaining space admits a fixed set of stripes, each covering up to eight adjacent blocks of heights
and quality codes. One guard pins both planes while reading. No read holds a second stripe. A collision
replaces a pair after its final reader releases the guard. Bilinear samples inside a block take one pin.
Block selection snaps the same floating-point roundoff as the sampler, including exact seam coordinates.

A zero limit keeps whole-file mapping. A source exceeding a nonzero limit on an unsupported platform, an
unaligned package or a budget too small for the directory and one block fails to open. Mapping failure
during refill prevents publication. Direct source reads can still incur an OS page fault or wait for
another reader. Keep deadline-sensitive jobs on resident snapshots and account for I/O outside the
worker separately. The cap bounds the mapped address ranges of this file. Process RSS, kernel page cache,
other GDAL datasets and GPU allocations require independent measurement.

A first `prefetch` may specify a smaller initial byte limit. In the native evaluation, 16 MiB brings
up the local search footprint before the full window is ready. This first publication
has its own real extent and generation. The following full window reuses overlapping data. A newer fix
wins over the automatic expansion. No publication implies that a caller's entire query fits. Verify
the required footprint each time.

Use one position producer. For a known discontinuity, call `stage(lon, lat)` just before the transition.
The worker may prepare one future window in the existing arena. Until the matching `prefetch` call,
`snapshot()` and `gridFor()` continue to serve the actual position. A different target rectangle discards
the prediction. A pending fix takes precedence. An early arrival can still require an asynchronous refill.
Revoke location-specific output on every discontinuity, even when the new window is immediately available.
Ordinary motion uses the rolling aircraft window and does not depend on knowing a future flight path.

Use `dem_source` for the index, capacity, mapped bytes, hits, misses, evictions and mapping failures. Use
`dem` for the separate resident payload, metadata, copies, reuse, staged windows, promotions and discards.
A promotion consumes no new source blocks. A discarded preparation still contributes to preparation cost.
A pin keeps the old grid readable but confers no authority to display a result from it.

## Visual package edges

A map can set `terrain.nativeBoundaryLevel` to refine tiles that straddle the native package edge.
The screen-space policy and maximum level still apply. The setting is zero by default. A parent stays
drawable during child preparation. After subdivision, normal child visibility checks can cull the
uncovered strip beyond the horizon. Entirely outside tiles and internal voids receive no special treatment.
An uncovered visible area retains its original mask. Use the per-level footprint audit to size the
package around the workload and a separate pixel audit to inspect visible coverage.

## Glide computations

The [D07-R1 design](avionics/glide-performance.md) prioritizes a terrain-aware reachable region. A valley
detour can reach points beyond a blocked direct bearing. Share the native snapshot and uncertainty bounds
between the region search, selected route and return-altitude calculation. Keep path evidence for queries
from the inset and chart. The [bounded planner](avionics/glide-engine.md) now exercises direct
access to these snapshots on the RK3588. The older terrain-slice workload below only exercises shared access.

Each request captures the terrain generation and the aircraft state that applies to the result.
A* route search and the radial glide-range calculation can pin the same generation concurrently
and run independently on workers. Publish complete, timestamped results on the application thread.
Give each worker its own scratch space and a time budget. Workers should report unknown coverage
if an analysis rectangle or any relevant height falls outside the pinned window. If route
planning needs a wider area, acquire that coverage explicitly before evaluating the route.

Use exact source extrema to reject terrain cells where clearance is guaranteed. A corridor test
must include the contributing samples just outside its bounds. A glide result also needs a
validated aircraft performance model, wind assumptions, clearance margins and obstacle coverage.
The same input and policy should produce the same result regardless of whether terrain is cached.

`rocky_dem_benchmark --shared` runs radial height queries and an A* terrain-slice workload on
separate threads against one snapshot. The A* workload uses a fixed benchmark height and
rejects edges whose bilinear footprint is unknown. Its result measures terrain access and search
cost. A glide solver must account for available altitude, energy, wind and obstacle clearance.

## Multiple displays

The synthetic vision and plan views have independent cameras, projections, styles and tile demand.
Use a shared terrain service across different windows and across views within one window. A split
display has two viewport rectangles. A circular inset renders a plan view into a bounded offscreen
target and composites it through a screen-space mask. Its drawing and update budget can be smaller
than the main view's. Multiple views share source data and keep their scene and framebuffer
resources independent. The per-frame update queue gives pending terrain profiles alternating
turns. Within each profile, tile priority still selects which work publishes first.

Measure terrain readiness per view at its requested detail. Track tiles using parent data, render
fallback or unknown coverage, and time until the requested visible tiles are available. Measure
frame time and route latency during concurrent terrain prefetch, redraw and analysis. Airworthiness
work needs installation-specific intended functions, data quality and provenance requirements,
failure indication, and system-level verification.
[FAA synthetic vision system criteria](https://www.faa.gov/documentLibrary/media/Advisory_Circular/AC_20-185A.pdf#page=11)

## Rockchip replay

```sh
ROCKY_INHIBIT_IDLE=1 "$install/launch-rocky-demo.sh" --flythrough \
  --map "$data/synthetic.map.json" --valley-dem "$data/analysis/at.dem" \
  --airspace-pack "$data/inn-valley.json" --dem-cache-mib 100 \
  --inset-map "$data/moving-map.map.json"

"$install/bin/rocky_dem_benchmark" "$data/analysis/at.dem" --shared 11.475 47.275 11.525 47.291
```

Use `--side-map` in place of `--inset-map` for two adjacent views. Benchmark both modes with
`run.py --valley-dem … --trace`. The timing CSV records the resident DEM generation and bytes
and the drawn-surface status for both views. The loader's trace distinguishes native tile
reads served from RAM and reads from the mapped file. Use `--dem-cache-mib 0` to compare with
the same input and renderer with prefetch disabled.

The Inn Valley replay uses native samples for close terrain tiles inside a fixed 32 km square.
The visual overview layer covers distant terrain and tiles that cross the boundary. The fixed
footprint keeps the rendered terrain independent of the cache budget and refill timing.

A paging-ready frame has no drawn surface waiting for children or its initial payload. A frame
can be paging-ready while drawing inherited heights at a configured resolution limit or while
source heights remain missing. The counters for inherited heights, no elevation, and encoded
NoData are independent of paging readiness. Provenance for heights filled offline still needs
its own mask.

## Hardware validation

See the [RK3588 cache tour](avionics/cache-tour.md) for the shared block arena, nine-site comparison,
normal-speed cruise and measured gaps in native coverage. The following observations predate that change.

### Earlier control runs

A Rockchip cache check compared 100,000 samples bit-for-bit with the mapped source, including
missing-value agreement. It also checked bilinear footprint completeness, releasing a pinned
generation, replacing a pending request, and keeping a snapshot alive after cache shutdown.
A separate scheduler check verified group rotation, priority within a group, and one publication
per update.

In the 36-second single-view A/B replay at 1920 × 1080, the file-mapped and 100 MiB configurations
averaged 57.6 and 57.3 fps. Native tile sampling took 0.86 and 0.71 ms at p95 respectively.
Both used the same native-detail footprint. Each replay began after advising Linux to discard
cached pages for the analysis pack. The cached run populated 49.65 MiB and the background fill
took 923 ms. The two configurations had seven and three motion frames over 33.3 ms respectively.

During a warm shared analysis run, the radial worker evaluated 92,160 heights per batch in
9.92 ms at p95. The fixture A* search completed all 40 searches at 0.113 ms p95. Those workloads
used the same snapshot at the same time.

With the terrain publication queue rotating between maps, the secondary map first reached its
requested paging state 6.3 seconds after the first frame in the split view and 6.4 seconds in the
inset view. Before queue rotation those paired replays reached it at 19.8 and 22.1 seconds.
Every native detail tile in the final two-view runs was sampled from the resident window.

| HDMI layout at 1920 × 1080 | Motion FPS | p95 frame time | Frames over 33.3 ms |
| --- | ---: | ---: | ---: |
| Synthetic vision and side map | 57.7 | 23.2 ms | 6 of 2,081 |
| Synthetic vision with circular inset | 57.3 | 24.2 ms | 13 of 2,067 |

The synthetic view still requested more distant detail during parts of the moving replay.
The readiness results make that delay observable separately from frame pacing.

## Allocation and loss of detail during the panel trial

For RKY-DEM-007/008 and RKY-V-33, distinguish four simultaneous demands. These values apply to
the evaluation package and replay, independent of any later approved installation.

| Demand | Resolution and extent | Retention and exhaustion |
| --- | --- | --- |
| Immediate terrain | Native one-arcsecond posts with a bilinear apron around every query. A small first publication can cover less than the full arena. | Pin the exact snapshot for the consumer. Reuse shared blocks before filling new ones. Never reclaim a pinned block. Failed refills leave their new generation unavailable. |
| Glide and route | The swept protected envelope, including turns, the pilot reserve and uncertainty, must fit in the captured analysis evidence. | Use the same immutable snapshot and bounded search workspaces. Reject a branch that needs an unknown footprint. Expiry, budget exhaustion and incompatible revisions cannot authorize a recommendation. |
| Surrounding visual terrain | The aircraft-centered swept track protects all headings. During this trial the nearby geometry uses 33 vertices per side, 129 texture posts for the native layer and level 13 maximum. | Demand leads background work. Rank forecasts by range in tile radii. Bound queued geometry and reads. Leave an existing parent drawable while its children load and count the loss of requested detail. |
| Distant visual terrain | Use screen-space level selection out to the true drawing horizon. Forecast includes corner and climb margins. Boundary refinement can expose a supported subpatch. | Retire inactive quads in batches above the retention threshold. The threshold is a working target, not a byte ceiling. Mask unsupported fragments. The clearance solver never receives this texture. |

The RK3588 evaluation uses a fixed 256 MiB analysis arena, a 320 MiB mapping limit, 256 MiB
of cartography and terrain and chart retention targets of 1400 and 400 tiles. The
[allocation](avionics/platform-budget.md) covers additional live, graphics, staging and file-backed
bytes. Exceeding a component budget requires a failed run and investigation. There is no runtime
resizing rule based on available RAM. Compare the [native trials](avionics/cache-tour.md#surrounding-terrain-and-native-coverage-on-bb90db17)
with the counters for visible detail, physical cadence, footprint provenance and withheld guidance separately.

### Batching native visual samples

44e554c9 samples a visual heightfield one row at a time. Scalar and row operations share the
same interpolation, snapping and NoData rules. Reusing the lease over at most 32 outputs amortizes
the stripe lock while keeping a short critical section. Drop it before changing blocks or reading
individual posts across a seam, including a seam that maps to the very same stripe. The worker
holds the immutable grid for the full tile. The fixed scratch row occupies 4096 bytes per worker.
One failed mapping returns unknown heights. Cancellation is checked between rows, as before.

This is for drawing. Analysis keeps its positive-weight provenance and footprint tests. An exact
sample match says nothing about suitability of the posts for clearance. 1a3e5f7d records a visual
fill from unequal grids as resampled even at the same tile key. The flag is reported for a
contributing layer only. It does not localize the affected pixels.

The temporary row fixture passed 282,685 assertions on AArch64 under QEMU and on the Radxa.
It compared samples against the scalar path on a quality-tagged six-block grid with a void,
a spike, two stripe seams and out-of-bounds endpoints. It exercised full, detached and one-slot
mappings, row sizes from 2 through 1024, invalid arguments and concurrent collisions on the single
slot. The two cold stress runs on either side of the change recorded about 6.26 million versus
0.87 million mapped hits in the first pair. A hit now counts a mapping pin, which may serve
several samples. Treat reduced lock traffic and launch latency as different measurements.

### Forecast admission on 12954121

The RK3588 evaluation creates three terrain forecast workers after installing the loader affinity
hook. Four workers still serve demand. One existing cartography worker handles projected forecast
reads. Background chart warming yields to queued tile jobs and stops scheduling new reads after
four seconds during initialization. In-progress I/O can still outlast that deadline. A newly
visible forecast tile keeps its existing job and gets demand priority on its own queue.

At each sibling ping, subtract up to one radius of configured margin from distance to the finite
aircraft track and divide the remaining nonnegative distance by the tile radius. Use the same
score for quota admission and worker ordering. Earlier scoring penalized the outer child of
a fine quad relative to coarse siblings near the horizon. Neither the draw frustum nor analysis
coverage changes. The per-pager limits remain 16 speculative reads and 32 speculative quads.
The one-second recovery dwell and the five-second stationary replay intervals are unchanged.
