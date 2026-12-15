# Aircraft cache replay on RK3588

## Reproduce the workload

Run on a reserved board display with a matching Rocky build, local assets and a writable results
directory. Each invocation creates a new child directory and refuses to overwrite an existing one.
Replace the paths with the installed package, native DEM and a local [landing inventory](landing-data.md).
The [profile](../../../build/rocky-benchmark/glide-evaluation.json) is synthetic.

```sh
tool=build/rocky-benchmark
for policy in aircraft camera
do
    bash "$tool/cache-tour.sh" "$binary" "$package" "$dem" "results/$policy" "$policy" \
        --glide-profile "$tool/glide-evaluation.json" --landing-data "$inventory" --safety-height-m 150
done
python3 "$tool/summarize_cache.py" results/aircraft results/camera > results/comparison.json
ROCKY_CACHE_WORKLOAD=cruise bash "$tool/cache-tour.sh" "$binary" "$package" "$dem" results/cruise aircraft \
    --glide-profile "$tool/glide-evaluation.json" --landing-data "$swissInventory" --safety-height-m 200 --script-chart
python3 "$tool/summarize_cache.py" --workload cruise results/cruise > results/rhine.json
```

The [tour](../../../build/rocky-benchmark/cache-tour.json) stresses large inter-site relocations, sharp turns
and different amounts of visible terrain and airspace. It includes a major hub, a gliding site, regional airports,
mountain valleys and the lake shore. Most 12 s loops are deliberately faster than the motion
model accepts. Only the small Inn turn exercises steady velocity prediction on that tour. The
[90 s Rhine cruise](../../../build/rocky-benchmark/cache-cruise.json) exercises velocity forecasting with
independent chart movement. Keep the 5 s settlement at each location when comparing results. Inspect it
separately. A warm motion percentile says nothing about first-use latency. Regional changes here are jumps.

For a combined stress test, select the [five accelerated tracks](../../../build/rocky-benchmark/cache-stress.json).
The wrapper enables independent chart pan and a twofold zoom cycle during each flight. The native
panel launcher accepts the same selector. Set it for the process only, leaving the normal tour as
the service default. Reserve the panel first. For example, with the installed runtime on the board,

```sh
cd "$HOME/.local/share/rocky-panel"
ROCKY_CACHE_WORKLOAD=stress ROCKY_PANEL_REPORT="$HOME/stress-run" current/bin/rocky-panel-tour apron chart
```

With a copy of the complete capture in a new directory, run the following from the source tree.

```sh
python3 build/rocky-benchmark/summarize_cache.py --workload stress "$report" > "$report/summary.json"
python3 build/rocky-benchmark/analyze-panel.py "$report/frames.csv" "$report/flips.csv" \
    --supervised --kms-log "$report/kms.log" --verify-region --glide-trace "$report/cache.json" > "$report/scanout.json"
```

For captures predating the glide handoff trace, omit `--glide-trace`. A bounded replay with the preview
and cache report reserves 1,024 request records. Rows are indexed by scheduled state ID. A later
accepted request increments `trace_drops` instead of overwriting a row. The analyzer rejects a trace
with drops. Shorten diagnostic captures if needed. Continuous operation allocates no request history.

`capture_us`, `start_us` and `return_us` bracket dispatch and the worker's exchange call on the same
monotonic clock as the KMS report. The return is an upper bound on successful publication time.
`check_us` timestamps the end-of-preparation snapshot recheck when performed. A snapshot token changes
on object replacement even if the numeric generation repeats. It is local to the capture. The chart
records the final draw decision and the publication observed under the exchange lock. An empty region
is valid. Check the recorded state and age at the matching physical receipt separately. Neither the
request trace nor the receipt proves that every mark was visible.

The default trial uses a 256 MiB native DEM arena, 256 MiB decoded cartography cache and terrain/chart
retention targets of 1,400/400 tiles. Override the latter chart settings before launch with
`ROCKY_CACHE_CARTOGRAPHY_MIB` and `ROCKY_CACHE_CHART_TILES`. The pager targets are eviction thresholds.
Currently required tiles, complete sibling groups and work in flight can exceed them. Record actual peaks.
These settings leave the [platform budget](platform-budget.md) and RKY-RT-022 trial unchanged. The separate
`off` control suppresses tile prediction and neighboring reads. The DEM worker remains active in all policies.

## What stays resident

* [Prediction](../../../src/rocky/vsg/terrain/TerrainPrediction.h) uses the swept segment from a fix to a
  point up to 8 s and 2 km ahead, independent of eye direction. A discontinuity, a gap of at least one
  second or a speed over 250 m/s resets to the all-azimuth neighborhood. Mercator velocity tests use
  ground metres. With tile sphere radius R and configured margin M, the perspective test reaches
  3R + min(M, 3R). The flat chart uses R + min(M, 3R) at its usable scales plus a separate viewport
  margin during panning. A forecast is a paging hint. It has no authority over visible LOD or flight data.
* The [pager](../../../src/rocky/vsg/terrain/TerrainTilePager.cpp) serves visible requests first. Per pager,
  up to eight background quads enter per update, with at most 32 tracked jobs and 16 speculative reads.
  Offscreen candidates compete inside these limits. The score uses squared distance to the swept track
  times the square of the level, clamped to at least level one. Lower scores go first, favoring nearby
  tiles and coarser prerequisites. A visible request bypasses this speculative ranking.
  Two dedicated reader threads share the background pool. Image and elevation layers must opt in.
  A completed draw can bypass a second decoded-cache lookup. Interpret the two hit rates separately.
* The [native cache](../rocky-shared-terrain.md) reuses immutable blocks and holds at most eight live window
  descriptors. Window age alone never authorizes reuse of an old glide result. The
  [glide worker](glide-engine.md) shares each pinned snapshot across its safety, MC zero and route searches.
* [Terrain geometry](../../../src/rocky/vsg/terrain/GeometryPool.cpp) retains up to 2,048 shareable entries
  and 32 MiB of payload per pool. Compilation publishes immutable draws per device after transfer completion.
  Referenced objects can survive eviction until the scene and GPU release them. The 3D airspace package
  holds static geometry for walls, edges and horizontal faces with a 32 MiB payload cap. Visibility changes
  select meshes without rebuilding them. These resources live for the process or device lifetime.
* The chart caches a 160 px margin around airspace tints and boundary strokes. It reprojects the prefix
  by push constants only while the scale and dash phase error bound remains within 0.5 px. A change of
  selection, layer, zoom band, extent or device invalidates reuse. Dynamic labels, symbols, touch picking
  and the current frame retain priority. The cache limits one prefix to 8 MiB and tracked GPU allocations
  to 16 MiB including still-referenced replacements. Circular views, fast zoom and failed admissions fall
  back to current geometry. Use `ROCKY_NO_PLAN_GEOMETRY_CACHE=1` for the dynamic control.

## Read the evidence

`frames.csv` records separate drawn tile counts, waiting states, inherited heights and native coverage for
each view. A ready frame has drawn content and no pending child or data request. It can include inherited,
filled or lower quality samples. Count tile observations across frames separately from unique tiles.
`replay.log` records route order, completions and independent cartography checkpoints. The
[summary tool](../../../build/rocky-benchmark/summarize_cache.py) checks continuity, identity where present,
phase order, counter arithmetic, reported rates and selected pool bounds before aggregating. Percentiles use
nearest rank. Wall time includes pacing. Frame time measures the application loop.

`cache.json` includes the following groups. Unused rates are null. Times ending in `_ns` use nanoseconds.

| Group | Interpretation |
| --- | --- |
| `prediction`, `chart_prediction` | Fixes, nonzero extrapolations and discontinuities in each rendering SRS |
| `terrain`, `chart` | Ready first-use hits, useful speculative tiles, deferred work, retirement and geometry preparation |
| `dem` | Selector hits, mapped fallbacks, generations, copied/reused blocks, unpinned evictions and deferrals |
| `cartography` | Demand/speculative lookups, promotions, admission failures, evictions, preparation costs and charged bytes |
| `airspace`, `chart_airspace` | Static 3D package cost, chart reuse, builds, uploads, evictions and live allocations |
| `glide` | Workspaces, release and publication misses, unknowns, search outcomes and delay since scheduled release |
| `process_peak_rss_kib`, `process_end_kib` | Process high-water RSS and closing Linux memory counters including file mappings |
| `vsg_end` | VSG allocator counters at capture end for device and staging memory |

The terrain pool measures retained payload. The chart counts bound allocation sizes. The DEM reports
reserved, populated and metadata bytes separately. None of those counters measures exclusive physical
GPU residency. The RK3588 shares system memory. Adding process RSS, VSG counters and cache charges would
double count memory. Use the independent platform-wide accounting in the budget for qualification.

## RK3588 evaluation on 14 December 2026

The final trial used the production sources at e07cba5c and tests at f0afd2b3. The board executed native
AArch64 code on its Mali GPU in a reserved 1200 by 1920 X11 session with a dummy output. This isolates
the renderer from the production demo. It does not measure KMS presentation, touch-to-photon timing or
scanout. File-backed pages could remain warm between processes. These are development observations,
with no release or certification credit. Runs used the assets below and the same 60.07 Hz replay target.
The local result folders under `build/analysis/results` contain the full captures and remain untracked.

### Nine-site comparison

Each column pair reports application wall time in ms for active motion. Pending means either view
reported outstanding work. The native gap column gives the percentage of drawn terrain observations
without full native coverage under aircraft prediction. A gap does not necessarily mean a blank pixel.

| Site | Aircraft frames | Pending | p99 | Max | Camera frames | Pending | p99 | Max | Native gap |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Innsbruck LOWI | 718 | 9 | 25.43 | 27.54 | 718 | 4 | 25.91 | 28.89 | 11.6% |
| Grossglockner | 719 | 0 | 25.02 | 27.80 | 719 | 0 | 25.90 | 27.55 | 22.7% |
| Zurich LSZH | 719 | 0 | 25.15 | 26.23 | 719 | 0 | 25.79 | 27.00 | 23.7% |
| Amlikon LSPA | 720 | 0 | 25.44 | 27.03 | 719 | 0 | 26.12 | 29.34 | 15.4% |
| Konstanz | 719 | 0 | 25.47 | 28.01 | 719 | 0 | 26.98 | 31.75 | 15.9% |
| Friedrichshafen EDNY | 719 | 0 | 25.20 | 25.71 | 719 | 0 | 26.67 | 30.89 | 16.1% |
| Hohenems LOIH | 719 | 0 | 25.30 | 27.03 | 719 | 0 | 25.65 | 26.24 | 18.4% |
| Brenner | 720 | 0 | 24.10 | 26.53 | 719 | 0 | 24.46 | 25.72 | 25.3% |
| Inn turn | 720 | 0 | 24.12 | 26.14 | 720 | 0 | 25.11 | 30.08 | 14.2% |
| **Motion** | **6,473** | **9** | **25.18** | **28.01** | **6,471** | **4** | **25.95** | **31.75** | **18.1%** |

The captures are `campaign-g12a` and `campaign-g12c`. Both ran without a motion interval over 60 ms.
Aircraft prediction had a lower measured timing tail and five additional pending frames. Camera peak
RSS was 3,060 MiB. The control reported one incomplete region outside motion at 232.4 ms from scheduled
release. This pair does not establish a general timing advantage. On the aircraft run, 64,915 of
357,672 terrain observations lacked full native coverage and 26,356 used inherited elevations.
These groups may overlap. Retain the quality evidence even where timing looks satisfactory.

The nine pending frames were frames 17 through 25 after motion started at Innsbruck. The other eight
aircraft sites had no pending motion frames. Nothing failed to load. That result still leaves a
cold-start problem. Two settlement wall intervals exceeded 60 ms, the longest 1.759 s. No operational
system should mark the view valid solely because one frame draws or the cache reports a hit.

The aircraft run peaked at 3,115 MiB process RSS with zero reported swap at the end. VSG reported
776,707,656 device pool bytes reserved at the final sample. Geometry lookup reused 4,433 of 4,590
terrain meshes (96.58%). The 3D airspace package retained 168 meshes with 29,442,520 bytes of vertex
and index data. The DEM published five generations with 5,424 copied and 1,176 retained blocks, saving
17.8% of block copies relative to copying each entire window. It evicted 2,722 idle blocks, never
deferred a publication and took 128.7 ms at worst to build a window in the background.

The pager recorded 2,180 prefetched terrain tiles and 64 chart tiles ready at first use. The separate
decoded cache recorded only 8 foreground hits in 479 lookups, no speculative promotions and 2,296
evictions. The direct prepared-tile path skips repeat decoding. These results provide little evidence
for growing the decoded cache.

In the earlier wide chart prediction trial (`campaign-g11a`), 941 chart tiles were live at peak.
Restricting the flat chart to the actual swept disk plus viewport reduced the peak to 429. Including
dash-phase drift in the admission test reduced optional geometry uploads from 815.9 MB to 60.1 MB and
builds from 2,336 to 162. These changes ran together. The comparison cannot isolate their individual
effects on timing. The renderer reused a cached chart prefix on 4,919 of 9,053 frames.

### Concurrent glide workload

The tour used a 150 m terrain reserve. Of 613 scheduled ticks, six were skipped outside motion.
The worker received 607 inputs, published 605 complete safety regions and returned unknown twice.
An inter-site jump can temporarily leave the fix beyond the current terrain window. All 152 MC zero
calculations completed. A* found 110 routes and reported no modeled route for 42 selected targets.
The solver workspaces charged 11,145,720 bytes. Worst delays from scheduled release were 39.60 ms
for the safety region, 41.46 ms for MC zero and 41.87 ms for A*. No accepted job missed its deadline.
This does not satisfy a requirement to meet every release from startup. See
[model limits and field evidence](glide-engine.md) before interpreting reach.

### Normal-speed Rhine cruise

On `campaign-g12cr` at 550 m AGL, the independent pan/zoom sequence left both views ready on all
5,394 moving frames. The wall p99 was 24.88 ms and the maximum was 27.86 ms. Each view recorded
5,389 nonzero forecasts in 5,588 fixes. Peak RSS was 1,950 MiB. The chart reused the prefix on only
197 frames during this continuously changing zoom. The phase check reduced the earlier 1,451 builds
and 705.1 MB of optional uploads (`campaign-g9cr`) to three builds and 1.49 MB. Fallback drawing still
uploads dynamic geometry. The optional byte counter excludes those uploads.

With a 200 m terrain reserve, 375 safety regions were published and all 94 MC zero calculations finished.
Of 94 targets, 57 were reached and 37 had no modeled route. Five releases were skipped outside motion.
The maximum scheduled-to-result delay was 168.50 ms for the safety region, including startup, and
32.47 ms in motion. The maximum measured from input capture was 17.22 ms. The large difference shows
the cost of tying replay input delivery to the rendering loop. Keep sensor acquisition and independent
state withdrawal outside that loop on an installed system.

### Austrian chart workload

The paired chart-only runs (`campaign-plan12` and `campaign-dynamic12`) used the same executable,
`austria-plan.map.relief.json`, `--plan-replay`, `--site austria --replays 1 --frames-per-leg 120`,
a 400 tile retention target and a 256 MiB cartography cache. They visited Hohenems, Innsbruck, Salzburg,
Klagenfurt, Linz, Graz, Vienna and Neusiedl. Both had zero waiting frames during 2,880 frames of motion.
The cached run reused 1,897 prefixes and built 32 in 3,840 frames including settlement. It uploaded
3,078,200 optional bytes. The paired control disabled geometry caching.

| Motion statistic | Cached | Dynamic |
| --- | ---: | ---: |
| Mean command recording | 3.52 ms | 3.60 ms |
| p99 command recording | 6.01 ms | 6.54 ms |
| p99 wall | 20.71 ms | 20.93 ms |
| Max wall | 33.77 ms | 29.87 ms |
| Peak process RSS for the full run | 761.7 MiB | 761.0 MiB |

This sample shows a small recording benefit and a higher worst interval. The cached maximum exceeds one
30 Hz period. Assess presentation deadlines independently even when the 60 ms engineering screen passes.

For one Vienna view in `campaign-vis12`, two successive captures per mode were byte-stable in RGB.
Of 2,304,000 pixels, 472 differed between modes. The maximum absolute channel difference was 160.
All 41 pixels with differences greater than 16 levels were in the outer 10 px. The result is consistent
with clipping or rasterization at the guard edge. It does not show pixel equivalence, or verify every
scale, layer combination or animated transition.

### Verification scope

RKY-RT-008 and SYS-RES-01 address independent cache limits. This exercise measures preparation,
admission and reuse under load. It cannot establish a full system resource bound. For RKY-V-17 and
RKY-V-27, retain the separate integrated trials and independent accounting described in D08. For terrain
and glide, retain the native post quality checks and verify clearances, deadlines and withdrawal under
the installed operating profile. The frequency and severity of cold starts warrant separate trials with
real sensor input and independent display supervision. Keep adverse outcomes in the trial record.

The separate Hohenems hardware gate used 1,800 m prefetch and two replays of 180 frames per leg.
It passed with 1,080 of 1,080 motion frames ready, 43.730 ms worst application frame, 43.750 ms worst
return interval, 6,886 peak live tiles and 3,083.8 MiB peak RSS. The gate checks 60 ms and 3,584 MiB.
It uses a different workload from the dual-view campaign and does not establish a 30 Hz guarantee.

Local full CI analyzed 134 compilation units with clang-sa, clang-tidy and Cppcheck. The comparison
against the empty blocking baseline reported zero High or Critical findings. Lower-severity reports remain.
Release and instrumented QEMU runs passed 178 cases with 321,956 assertions. The emulated run skips
the Vulkan NodePager traversal when no command buffer is available. The native run passed 178 cases
with 321,968 assertions. Emulated engine coverage measured 46.2% of lines, 54.1% of functions and
26.1% of branches. Line coverage was 98.7% in GlidePlanner.cpp, 93.3% in GlideExchange.cpp, 91.9% in
GlideLandings.cpp and 96.7% in TerrainGrid.cpp. These counts give no structural coverage or tool
qualification credit under an assurance standard.

## Reproduction inputs

The benchmark uses a local Bodensee scene with DACH coverage at mixed detail. Record the exact inputs
when rebuilding. These SHA-256 values identify the entry files and local inventories in this run.
A scene hash alone does not authenticate all dependencies. No input data is distributed with this evidence.

| Input | SHA-256 |
| --- | --- |
| scene.json | 57cb6ea824c774aa04d98a8d101949b4c47c6e626f60dc405761a3cc9db36832 |
| navigation.chart.json | e4d198c424d0e1cbba1cb8a3e6036f27fc447421ff10a232d26213e4aa265a47 |
| smooth-agl.json | 57210ec0242b7b706d060bf1b3fa9de0f73a7671f7fc246768102777c3595f97 |
| quality.dem | b6c146934c5b07c7e01056554cc3971f9314d375457f43580abb587cdf404cf3 |
| glide-evaluation.json | b39024d9f876fee810f36304fa8a2c04cfb0e67663073e8206e16101182f1f0e |
| DACH inventory | 095c7b4dea1c1c28da0c300c94246e6f3d311a74e76041e766dfe4ac4619b5ee |
| Rhine inventory | dc5b0b20307eee791588de50ee7e483c788bb682e864e8264d0c7ba2ef61afee |

The DACH build used the 10 December 2026 openAIP snapshot with 6,156 obstacle points and 936 aerodromes.
The regional Rhine build used seven openAIP obstacles and 12,159 parts from the 13 December FOCA release,
plus ten aerodromes. Its obstacles include 5,601 line features. A separate French Alps CUP import yielded
19 unassessed outlanding records. They were outside the cruise and tour workloads. The
[preparation notes](landing-data.md) describe rights, selection and unresolved datums. No package in these
runs grants clear obstacle coverage or landing advice.

## Native panel follow-up, 14 December 2026

The [supervised evaluation](demo-validation.md#native-rk3588-panel) now runs without Xorg. The display is
1200 by 1920. The terrain-only region is enabled in the loop. The synthetic performance profile and
the local Q0 obstacle and landing inventory confer no flight guidance authority. Display measurements
use KMS receipts. There was no optical sensor. The initial 5 s at each site are stationary, followed by a
12 s circuit. A site change is a discontinuous jump. The last track is a small turn at realistic speed.
The benchmark's `wall_us` and sample-to-flip times have different origins.

### Engineering comparisons

| Change | Observation |
| --- | --- |
| Full source mapped, 66 source tiles | 4,143 MiB peak process RSS on the nine-site replay |
| 320 MiB mapping cap, same pack | 2,969 MiB peak, zero mapping failures, no missed visible refresh |
| LOD 9 refinement at the package edge | Settled draws extending beyond the pack fell from 1,863 to 78 |
| Four base loaders | First visible composite in 4.68, 4.76 and 4.87 s at LOWI with warm files |
| Eight base loaders | 5.03 s on one LOWI run. This small sample does not establish a universal optimum |

The renderer previously checked whether a read had finished during record. It now rechecks in update
so work completed in the intervening time can be published. A visible child job can start as soon as
its parent descriptors are published. Offscreen quads retain the existing quotas. Cached coverage is
independent of the mutable render model. Partial footprints stay visible and diagnosable during refinement.

### Storage sensitivity

A first replay immediately after staging a 72-tile trial missed the first site. The display gate
rejected it. Full-file hashing can displace earlier file pages from the kernel cache. A paired test
then advised Linux to discard cached pages only for the test DEM and checked file residency with
`fincore`. Each run used the same 35 s LOWI test, a 150 m reserve and the same 44.30 degree southern
boundary. The final row also cooled the terrain layers, the survey, chart and airspace inputs.
These are process launches with selected file pages cold. They do not measure a power cycle.

| Trial | First latched composite with preview | DEM source mapping misses | Releases without snapshot |
| --- | ---: | ---: | ---: |
| `thaw01` original clipped queries | 16.993 s | 7,587 | 7 of 140 |
| `thaw02` indexed pruning | 4.951 s | 629 | 6 of 140 |
| `thaw03` plus 16 MiB initial publication | 4.743 s | 625 | 0 of 140 |
| `thaw04` plus cold visual inputs | 5.766 s | 633 | 0 of 140 |

For the first run the terrain traversal still drew one coarse surface at 4.76 s. Exact extrema
queries for the partial edges of large footprints forced scattered page faults. The revised path
first accumulates complete interior blocks. An intersecting partial block or cell can contribute
just its clipped count if all posts are valid, its complete extrema lie inside the extrema already
found and all its provenance bits are already present. Otherwise the worker refines or reads exact
posts. A mapping failure leaves the missing contribution uncredited. Native scan comparisons cover
single rows and columns, truncated cells, missing posts and mixed quality. The renderer and planner
use the same query implementation.

Cold visual I/O remains significant. Summed GDAL elevation spans grew from 3.14 to 6.16 s from
`thaw02` to `thaw04`. These spans overlap across workers. The combined trial did not meet the
five-second target. The chart also missed its separate one-second target. The supervisor retained
its normal recovery dwell. Neither timing requirement has been relaxed.


### Final native package

The southern limit at 44.30 degrees clipped a narrow strip of level 9 tiles reaching 44.296875 degrees.
The final pack includes that strip. The source set was 72 pinned Copernicus GLO-30 tiles from N44 through
N49 and E005 through E016. Use `prepare-copernicus.py` with the pinned sources, the complete tile list,
`--bounds 5 44.18 16.75 49.95 --native-boundary-level 9` and regenerate the matched relief material.
Keep the detailed national survey visual overlay separate from analysis. A full comparison of the native
pack to the ellipsoid raster and masks counted 878,718,673 elevation posts with none missing. Height
error information was available at 776,295,496 posts. This comparison checks conversion consistency.
It cannot detect common source errors or qualify a height for operational use.

| File | SHA-256 |
| --- | --- |
| terrain.dem | 0f4be40f83e914829d8fd55710d09a5612fc3346e092ff0cd557a0da342c3d4e |
| ellipsoid.tif | aa0cc2faece9e82f8e94a23414d29f21e7111ccba3132dd6e98dfabbdb550d09 |
| relief-v1.tif | 03c712b34a3674d36eb5a54cc38be5aa7a85e8dc244ead0f2e04da0837880cfe |
| water-material.tif | 82b555519486aa87b694e271f49097065c79d7fc1f9426840f63afada0f46dbe |
| scene.json | a9233d338eb6b4d13146a3a8b112971177ed39c5d3d18554bf42b99ec1ec900c |
| manifest.json | 0600914c23ec8554b0674c5bb11ba0e7d19f9a2fe6d19411a3d58bc341c8f97f |

### Nine-site panel runs

Release `77c17c8f` used 256 MiB each for resident terrain and decoded cartography, plus a 320 MiB
source mapping cap. The terrain-only preview used a 150 m reserve and the synthetic evaluation profile.
The cold run evicted selected map file pages with `POSIX_FADV_DONTNEED` while the service was stopped.
File residency checks covered the analysis DEM, ellipsoid, relief, survey and chart relief. This leaves
other system caches intact. The paired warm run immediately repeated the same workload.

| Metric | Cold | Warm |
| --- | ---: | ---: |
| Launch to first paged composite with preview | 7.342 s | 4.478 s |
| Visible flips / receipts | 8,888 / 9,102 | 8,974 / 9,126 |
| Missed visible refreshes / withdrawals | 0 / 0 | 0 / 0 |
| Maximum consecutive visible flip interval | 16.875 ms | 16.862 ms |
| Sample to flip p99 / maximum | 62.601 / 63.476 ms | 62.617 / 63.482 ms |
| Both views paged / moving frames | 6,314 / 6,487 | 6,469 / 6,488 |
| Longest interval between fully paged moving flips | 632.585 ms | 83.232 ms |
| Peak moving application wall time | 30.33 ms | 31.46 ms |
| Incomplete native footprints / moving tile observations | 10 / 399,455 | 9 / 399,570 |
| Glide regions within deadline / scheduled | 613 / 613 | 613 / 613 |
| Peak region age at flip | 323.839 ms | 326.271 ms |
| Peak process RSS | 3,036 MiB | 3,056 MiB |

Seven initial moving frames at LOWI were hidden in the cold run. Of the 6,480 visible moving frames,
6,307 had both views paged. Every moving frame was visible in the warm run.
The longest interval is between consecutive complete frames within a single moving phase.
The missing footprints occurred during pending refinement at Zurich, Hohenems and
Brenner. None occurred in the fully paged moving subset. These runs do not establish continuous complete
detail at 30 Hz. Scanout timing also excludes panel response time. Neither run satisfied the 1 s chart
goal. The cold run also exceeded the 5 s initial composite goal. Retain the timing failures for follow-up.

Both runs staged and promoted all eight inter-site transitions. Each loaded 6,810 DEM blocks and reused
5,235. Source mapping failures were zero. Worst DEM window construction fell from 1,934 ms to 114 ms
on the warm pass. Terrain geometry reuse was 96.6% in both. Decoded cartography foreground hits were
32 of 578 cold and 13 of 510 warm. These small ratios and 2,794 and 2,858 evictions warrant a separate
look at speculative work during large jumps. A memory cap does not guarantee effective admission.

The cold timeline put scene entry at 0.469 s, the first hidden buffer flip at 3.730 s, chart paging
at 5.644 s and synthetic paging at 6.310 s. The corresponding warm figures were 0.062 s, 1.914 s,
3.246 s and 3.446 s. Both runs retained the recovery dwell. At LOWI, the chart was ready in all 156
cold moving frames that lacked either view. The synthetic view reported inherited data in 152 of
these, compared with six on the warm run. Prioritize early reads of the visual elevation working
set and overlap graphics initialization before enlarging the analysis cache.

Three additional LOWI runs evicted cached pages for one file group at a time. File residency was zero for
each named group immediately before the launcher started. The visual group included ellipsoid, relief, water and
survey. The chart group included national relief, Swiss features and the airspace pack. The source
group contained only the analysis DEM. Other pages stayed under normal kernel management.

| Cold group | Chart first paged | Synthetic first paged | First visible composite | Missed glide releases |
| --- | ---: | ---: | ---: | ---: |
| Visual | 3.014 s | 3.796 s | 4.828 s | 0 |
| Chart | 3.593 s | 3.709 s | 4.725 s | 0 |
| Analysis DEM | 3.267 s | 3.817 s | 4.849 s | 0 |

No single group reproduced the full delay. Peak DEM preparation took 1,635 ms in the last trial
without delaying a scheduled release. The evidence supports studying concurrent storage demand across
layers and the time before the scene enters the application. It cannot apportion causality between
the OS file cache, library loading and the storage device. The individual trials are single samples.

### Terrain material audit

In a separate replay, the audit sampled 148 visible buffers. It tagged 82,022,398 direct terrain
pixels, 1,632,608 inherited pixels and zero unknown terrain pixels. All inherited hits were on four
unsettled buffers at Grossglockner, Kloten, Brenner and the Inn turn. All 107 moving samples were
paged. This is a sample of material provenance. It cannot verify all pixels in all frames, validate
heights against the ground or resolve missing height errors. This diagnostic omitted opaque airspace
fills to keep the tags readable. Its readback cost coincided with 98 missed visible refreshes.

### Glide comparison

A separate run used the 200 m reserve, 6,156 obstacle points and 936 landing records. The comparison
mode displays the older radial inset. The 4 Hz safety region completed all 613 releases. The second
region with MacCready zero completed 153 releases. Selected-route A* found 85 routes and reported
68 no-route outcomes. Maximum scheduled delays were 43.8, 51.6 and 57.6 ms respectively. There were
no missed releases, missing snapshots or deadline overruns. No route means that the solver could
not reach the test target on the configured lattice under its model. It says nothing about landing
suitability. The inventory was Q0 and landing advice remained disabled.

An earlier LOWI trial with a 500 m reserve at 500 m AGL completed 68 regions with zero reachable
cells and no marks. The aircraft cannot spend its reserve to gain distance. Pilot selection is a
launcher setting in this demonstration. It is not an airborne control or an approved aircraft model.
The preview can disappear briefly on motion or after a source change while a valid replacement is
computed. In the nine-site cold and warm runs, 193 and 191 visible records respectively lacked a
current region. All nine sites had moving records with marks.

### Rhine cruise

On a 90 s continuous circuit at 550 m AGL, the benchmark also moved the chart independently. Both
predictors recorded 5,403 nonzero forecasts. All 5,407 moving frames were visible, 5,404 were paged
and none of the 317,326 moving tile observations lacked a full native footprint. The longest interval
between paged moving flips was 66.557 ms. The longest observed application frame during motion took
30.96 ms. There were no missed visible refreshes or withdrawals. All 380 region releases finished
on time. The peak process RSS was 1,978 MiB.

In the Rhine run, 237 moving frames had relief but no current region. These formed 231 interruptions
of one or two frames. Each was bracketed by different capture timestamps. The longest interval from
the preceding valid flip to the following valid flip was 49.988 ms. In the cold and warm nine-site
runs the same test found 102 and 104 interruptions over 105 and 108 visible moving frames, respectively.
All had current relief and a change of capture. The preview retires the previous solution when a
changed input is accepted. Reusing the old solution through that transition would need a demonstrated
validity bound. This remains a visual continuity limitation even when every solver deadline passes.

### Independent hardware gate and local CI

The native Hohenems gate used the same engine build with its own single-view fixture and three KMS
planes. It recorded 1,440 flips, including 129 initially hidden and 1,311 visible. All visible records
and all 1,080 moving frames passed the paging check. The initial visible flip arrived at 2.930 s.
There were no withdrawals or missed visible refreshes. The longest moving application frame was
32.031 ms and the longest moving return interval was 32.036 ms. Peak benchmark process RSS was
3,033 MiB and peak resident tiles were 6,938. Sample-to-flip latency peaked at 60.747 ms. The
60 ms application threshold and the 3,584 MiB process threshold are separate from transport latency.

The Release and instrumented QEMU suites passed 182 cases with 323,542 assertions each. The native
suite passed 182 cases with 323,554 assertions including the Vulkan traversal. Engine coverage was
46.4% of lines, 54.2% of functions and 26.3% of branches. The three-analyzer scan over 137 translation
units passed with no blocking High or Critical findings. The earlier unconfigured comparison workspace
finding was corrected before this rerun. Lower-severity findings remain outside the blocking gate.
These are development checks. They grant no certification credit.

### Touch validation on the installed service

The timed replays above precede the Qt-only change in `7c8421e0`. One first expansion of the map
sheet took 37.194 ms to paint and 49.610 ms through confirmation. This exceeded the 45 ms event-loop
interruption check, which closed the sheet on the next poll. The Qt producer now paints the sheet on
its private staging buffer at initialization. The first closed-state paint clears it before publication.
The interruption and display expiry limits are unchanged. Incremental CI repeated the release suite,
display build and three analyzers for the affected translation unit.

With an injected Linux multitouch device the next first expansion took 8.320 ms to paint and 16.208 ms
through confirmation. The chart reported zoom factors of 1.250 and 1.000 after the two controls. After
a spread gesture and one zoom-out it reported 1.662. A drag and recenter returned zoom to 1.000.
Both readers canceled on device removal. The GUI reported a stale heartbeat once immediately after
removal. A second trial made the device path available 4.4 s after launch. Both clients acquired the
device, the same control sequence passed, and the stale report did not recur on removal. This is a
limited hotplug test. Measure device teardown latency under load before accepting it. Instrument and
alert acknowledgements also failed during deliberate service teardown. Exclude these from steady-state
statistics and retain the shutdown behavior for review.

The enabled service uses the dedicated physical touch interface and the four KMS planes. The Qt
and scene processes opened the WCH touch event device. The supervisor alone held the primary DRM node.
Check physical touch registration and optical output on the installed unit. Service restart testing
does not exercise the entire power-on sequence.

The persistent unit completed all nine sites and returned to LOWI. Its first circuit logged zero
late glide publications and no service restarts or KMS faults. All four planes were present at each
sample after the initial acquisition. This service log samples roughly twice per second. It cannot
replace the per-frame receipt files from the instrumented replays.

## Lossless storage trials

Run [prepare-storage.py](../../../build/rocky-benchmark/prepare-storage.py) on a copy or an immutable
source directory created by `prepare-copernicus.py`. Use a new destination. The source manifest and
its referenced hashes must match. This checks consistency within a package. An independent authorized
release process still needs to authenticate the source manifest, quality, geography and currency.

```sh
python3 build/rocky-benchmark/prepare-storage.py "$package" "$new_directory" --analysis-image
```

Python 3.11 and GDAL with GeoTIFF support suffice for the default visual derivative. The optional
analysis image additionally uses `mksquashfs` and `unsquashfs` from squashfs-tools with Zstandard.
On the host, allow temporary space for both derivatives. The script rechecks source hashes after
conversion. A conversion or verification failure prevents publishing the output directory.

* `ellipsoid.tif` uses the DEFLATE floating-point predictor and preserves the existing tiled pyramid.
  The converter compares raster geometry, projection, NoData, mask flags and all decoded Float32
  bytes at every resolution. A separate or alpha mask is unsupported. In the trial, an isolated scene
  directory used this raster with the matching original water, relief and native data.
* `terrain.squashfs` contains the exact RKDEM file in independently compressed 128 KiB filesystem
  blocks. The converter hashes the complete decoded stream. A target with SquashFS and Zstandard
  support can use the mounted `terrain.dem` through the unchanged grid reader. The test used a
  temporary read-only loop mount with `nodev,nosuid,noexec` and a verified image. The converter
  never mounts a filesystem. Account for the backing image cache, the decoded file cache and
  kernel workspaces in addition to the application's mapping and resident arena limits.
* `storage.json` identifies the original manifest, selected inputs, encoded sizes and hashes.
  Keep it with these derivatives. Replacing a file inside the original directory would invalidate
  that directory's manifest. A derived file cannot establish an improved source quality level.

For timing, stop competing workloads, measure the launch clock against the first complete visible
receipt, and check the application counters and all missed or incomplete releases. To test compressed
cold reads, close all users, unmount the test image, evict its backing pages and remount it. Check
residency inside the mount with adequate permissions. Linux can report all pages resident when
an unprivileged user checks a root-owned read-only file. Mount preparation time was outside the
launcher interval. No full-device page cache flush was used.


### RK3588 storage measurements on 2026-12-14

The original 878,718,673-post package remained installed throughout. These are engineering trials for
RKY-RT-001/002/007/008/012/013/017/018/019/021/022, RKY-DEM-003 through 009, RKY-GL-003/004/024/027
and RKY-UX-017. They inform RKY-V-07/13/15/17/24/26/27/54. Missing terrain or a stale glide preview
could misrepresent clearance. Excess preparation can delay the first valid presentation or cause
pending refinements in flight. These trials retain the source masks, original freshness limits, fixed
memory budgets and independent display recovery gate. No formal requirement or approval changes.

| Layer | On-disk input | Trial representation | Savings |
| --- | ---: | ---: | ---: |
| Ellipsoid GeoTIFF, already DEFLATE | 3,797,931,860 B | 2,781,661,540 B | 26.8% |
| Random-access RKDEM | 5,359,910,912 B | 2,954,272,768 B | 44.9% |

The visual comparison covered the base and six overviews. The analysis file decoded to SHA-256
`0f4be40f83e914829d8fd55710d09a5612fc3346e092ff0cd557a0da342c3d4e`. The board image preceded
normalization of the filesystem timestamps in the converter. The rebuilt image matched its byte count
and decoded digest. Corrupt samples, mismatched source hashes and an existing destination were rejected.

These two nine-site trials used the same executable, a 256 MiB DEM arena, 320 MiB mapping limit,
256 MiB cartography cache and four foreground workers. The first view was Innsbruck. The launcher
clock includes the first GPU frame, paging and the one-second continuous recovery interval. First
paged buffers are internal milestones. The visible time is measured by a matched KMS flip.

| Analysis file | Chart paged | Synthetic paged | First visible | Device reads near 5 s | Device busy |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original | 4.198 s | 4.864 s | 5.896 s | 322.9 MiB | 4.80 s |
| Zstandard | 4.178 s | 4.777 s | 5.809 s | 277.3 MiB | 4.49 s |

The counters cover all eMMC traffic. Sampling at 200 ms intervals limits timing precision. The 87 ms
improvement is smaller than the spread of single-site repeats. The chart and synthetic views still
page progressively with warm files. Compression helps storage and reduced device reads in this pair.
It cannot remove first-frame compilation, dependency ordering, texture preparation or the recovery
interval. Keep both encodings optional pending paired repeats on the target medium. Include mount time
and kernel memory accounting before considering a deployed image.

Individual LOWI controls gave 5.865 s with the visual predictor, 5.951 s with advisory local raster
read-ahead and 5.868 s with six workers. A 96 MiB arena reduced reads but the first visible flip
slipped to 11.832 s. The 128 and 160 MiB trials gave 6.032 and 5.884 s. None justifies changing the
fixed allocation. These individual controls include run-to-run variation and are separate from the
matched storage pair.

### Motion and clearance checks with build 9c9b2201

The final comparison used the original files on the native four-plane display. The tour visits
Innsbruck, Grossglockner, Zurich, Amlikon, Konstanz, Friedrichshafen, Hohenems, Brenner and the Inn
turn. Each accelerated 12 s leg follows a five-second stationary period. The Rhine case is a separate
90 s continuous circuit with an independent moving chart. Velocity resets for unrealistic jumps in
the accelerated tracks. The 360-degree neighborhood remains in effect.

| Measurement | Cold tour | Warm tour | Rhine |
| --- | ---: | ---: | ---: |
| First chart buffer paged | 4.041 s | 3.188 s | 3.277 s |
| First synthetic buffer paged | 4.557 s | 3.271 s | 3.343 s |
| First visible composite | 5.572 s | 4.303 s | 4.376 s |
| Fully paged / visible moving | 6,332 / 6,489 | 6,469 / 6,489 | 5,403 / 5,406 |
| Longest unpaged run in motion | 31 frames | 6 frames | 3 frames |
| Longest interval between paged flips in motion | 532.653 ms | 116.523 ms | 66.555 ms |
| Missing current region in motion | 5 | 4 | 11 |
| Earlier missing current region in motion | 105 | 108 | 237 |
| Region solves completed / scheduled | 610 / 613 | 612 / 613 | 380 / 380 |
| Incomplete solves with cancellation flag | 3 | 1 | 0 |
| Missed scheduled releases or late solves | 0 | 0 | 0 |
| Peak application frame in motion | 31.23 ms | 31.39 ms | 30.37 ms |
| Maximum sample to flip | 63.245 ms | 63.559 ms | 62.885 ms |
| Peak process RSS | 3,044 MiB | 3,065 MiB | 2,014 MiB |

No visible refreshes were missed and there were no post-start withdrawals. The hardware evidence
records KMS latches. It excludes optical response. The chart was paged throughout visible motion.
All incomplete moving records involved synthetic vision. LOWI accounted for 144 of 157 in the cold
trial and 10 of 20 warm. The original failed-load counters at Zurich, Hohenems and Brenner
are invalid. A later object-code check found inconsistent field offsets. The 10 cold and 8 warm
observations cannot be used as evidence of I/O failures. Among fully paged moving frames, all 389,832 cold,
398,337 warm and 317,097 Rhine tile observations had a complete native footprint and none reported
inherited elevation or a NoData marker. Source suitability remains a separate question.

Each preview interruption spanned one moving flip with relief. All 584 staged tour offers per run
and 359 in the Rhine case used the post-preparation handoff. The final incomplete release indices
341 and 137 coincide with the scheduled site changes at 85 and 34 seconds. The cancellation sample
does not prove causation. The independent terrain search completed 153 requests per tour with 152
paths, and 94 of 94 on the Rhine, without an overrun. Absence of a path is distinct from a timeout.

An isolated ARM test on CPU 5 made 178,176 comparisons against a scalar maximum on unaligned data,
including short tails, negatives, infinities and quiet and signaling NaNs. It also passed under QEMU.
For 30,000 finite boxes, the scalar kernel took 16.416 and 16.435 ms and the four-wide kernel 6.210
and 6.213 ms with matching sums. These are kernel timings only. The intermediate Rhine replay with
scalar scans and the earlier solver handoff had 45 missing moving records. Results include normal
scheduling variation. Do not infer worst-case bounds from a single run.

The proposed one-second chart goal remains open. On the combined display the first warm buffer itself
arrived after 1.9 s. The cold composite also exceeded five seconds. The measured intervals above do
not establish continuous, fully detailed 30 Hz motion. Trace first-frame compilation and subdivision
dependencies separately, and capture the tile keys and failure stage during refinement. A blanket
reduction of the dwell or retaining invalid guidance would change the safety behavior.

The separate Hohenems hardware gate passed all 1,080 moving frames. First visibility took 2.833 s,
the worst moving application frame took 31.266 ms and peak RSS was 2,967.5 MiB. All 1,314 visible
receipts were paged with no withdrawal or missed refresh. The native suite passed 183 cases with
324,347 assertions including Vulkan. Release and instrumented QEMU runs passed 183 cases with
324,335 assertions each, skipping traversal without a Vulkan command buffer. Instrumented engine
coverage was 46.5% of lines, 54.2% of functions and 26.4% of branches.

### Touch interruption checks with build 8b3c90ed

This follow-up concerns RKY-UX-005/006/010 and RKY-RT-004/005/006/016. It exercises part of
RKY-V-39/40. A blocking disconnect can interrupt otherwise valid indications. A multi-contact input
split across the independent producers can activate an unintended command. The existing display
supervisor, its thresholds and the proposed requirements are unchanged.

Each configured reader has one input worker with one fixed queue of 128 contacts. It owns libinput
dispatch, removal and reconnection. Each frame owner takes a batch without waiting for the worker,
releases the queue lock before dispatch and checks the cancellation generation and age before each
callback. The age includes the oldest Linux monotonic touch timestamp. The same 45 ms interruption
interval used by the cockpit rejects delayed batches. Buffer exhaustion triggers cancellation and
reconnection. With no touch path there is no worker. No DEM or cartography budgets changed. Include
both thread stacks and the input library in future whole-system memory measurements.

The Qt reader rejects a press older than its acknowledged capture rectangle. Another finger disarms
the control even if the second contact is outside the rectangle. On the scene side an upper-panel
contact cancels the chart gesture until all fingers lift. Chart-only two-finger gestures still reach
the pinch recognizer. These rules describe the current portrait demonstration with a fixed split.

* Before the change, 12 injected device removals on the native panel coincided with three stale GUI
  heartbeat reports. Each was within 30 ms of the disconnect log. This localizes the stalls to the
  device lifecycle without identifying a specific blocking system call.
* After offloading device handling the same 12 cycles gave no stale GUI reports. During a mixed
  two-finger gesture the cockpit correctly canceled but the chart selected an item. Both readers
  now account for contacts across the split.
* In the final test both readers observed all 15 simulated removals and reacquisitions including
  initial enumeration. Neither contact order selected an item or fired a command. The four intended
  operations returned zoom factors 1.250, 1.000, 1.662 after a spread and zoom-out, and 1.000 after
  drag and recenter. No stale heartbeat occurred. Acknowledgement errors at intentional service stops
  remain visible in the journal and are separate from steady-state measurements.
* A transient input fixture passed eight cases under AddressSanitizer and UndefinedBehaviorSanitizer,
  including an old timestamp, cancellation during a callback, delayed dispatch, queue overflow and
  device removal. The first sanitizer executable repeated a fatal signal at startup. The non-PIE
  rebuild passed with and without leak detection. The separate UndefinedBehaviorSanitizer run passed.
* The final isolated Hohenems gate passed 183 native test cases and 324,347 assertions. All 1,080
  moving frames were paged. The 1,321 visible latches had no missed refresh or withdrawal. The worst
  moving application frame was 31.578 ms and peak benchmark RSS was 2,984.6 MiB. The full motion
  comparison above predates the input-only change.

These tests used Linux input injection. They cannot establish physical USB behavior, optical
responsiveness, all alarm transitions, layout revisions with the same rectangle, or complete
impaired-input annunciation. Cancellation cannot recall a command already delivered to its owner.
The independent flight application still has to verify these behaviors.

The installed release used the original terrain files, the physical WCH interface and direct KMS.
The first complete circuit returned to Innsbruck without a service restart. The 303 sampled receipts
after initial acquisition showed all planes, with no reported late glide publications, missed flips
or KMS faults. Sampled service records have lower time resolution than the timed motion runs.

## Demanding motion and clean-build comparison

These engineering trials concern RKY-DEM-007/008, RKY-RT-007/008/011/017/018 and
RKY-GL-003/004/013/015/018/022/029/031. They inform RKY-V-04/07/13/15/17/24/26/27/54.
Unobserved terrain support, a late transition to detail or a stale indication can mislead a pilot.
Neither a frame timing nor a preview on a synthetic aircraft establishes operational validity.

### Build integrity

Record traversal in the prior library read the failed-load bit at byte 905, while the writer stored
it at 906. Byte 905 held the package-boundary flag. Compilation spanned a layout edit. The discrepancy
was visible in the ARM instructions even after an incremental build reported no work. The clean build
reads and writes byte 906 at this revision. These offsets are diagnostic observations specific to the
compiled layout. Discard conclusions about failed, requested, filled and resampled counts from the
mixed build. The native completeness flag at 904 was unaffected. The [local gates](local-ci.md)
now clean release objects and detect inputs changed during a run. A transient fixture accepted stable
inputs and rejected an added header.

### Display and calculation changes

* The planner prepares the fixed airspeed, elapsed-time and energy terms for each direction and leg
  once per solve. Four clearance pads cover points, both segment axes and turn squares. The original
  terrain post scans and the order of path-loss and clearance calculations remain in use. The workspace
  accounts for the tables. The new test independently projects corners of the clearance box and checks
  kinetic energy, sink and travel time for 24 first legs on alternating profiles.
* The preview producer starts work at capture. The chart finishes sampling its current input at the
  same boundary as before, including a redraw following a geometry cache miss. During preparation it
  tries the candidate first and reacquires the previous input only from the live exchange. An empty
  successful publication supersedes prior marks. Failure removes the exchange publication. The frame
  owner adopts the candidate even if pending after preparation or after a skipped or threaded pass.
  A changed DEM, invalid fix, discontinuity or busy drop withdraws the preview. No lease spans frames.
  The source clock, 4 Hz phase, 200 ms solve deadline and 500 ms maximum age remain in effect.
  This sampling convention is specific to the preview and needs independent review before use for
  guidance. The real-time application must establish input validity and supersession separately.
* The explicit RK3588 profile places the preview solver with the frame worker on CPUs 6 and 7.
  Bulk paging remains on CPUs 0 through 5. This leaves scheduling to Linux. No governor change or
  real-time priority was applied. A sampled CPU frequency does not establish a causal timing bound.
* During first viewer compilation, one existing cartography worker warms at most 29 Mercator keys per
  open, opted-in image layer. Reads use the speculative cache policy. Demand reads remain authoritative.
  Offscreen terrain prediction now includes horizon-visible tiles requiring extra subdivision at the
  package edge, subject to the same prediction quotas and configured depth. Visible LOD is unchanged.
* The analyzer checks monotonic preview state and capture time, including identity changes on redraw.
  It counts paged frames missing full native footprints independently of inherited textures and load
  failures. Pixel coverage requires a separate audit. Clipping can change the number of marks at a
  fixed publication. An end-of-frame DEM cache sample may also advance after geometry preparation.

### Route selection and experimental controls

All five stress routes use the 1200 by 1920 panel with the combined chart, synthetic view and
terrain-only glide preview. The scenario definitions are [here](../../../build/rocky-benchmark/cache-stress.json).
The radii below are horizontal semiaxes. The peak is reached halfway round the ellipse. These
accelerated camera motions are graphics workloads, not trajectories for evaluating flight technique.

| Route | Semiaxes (m) | Height AGL (m) | Main challenge |
| --- | ---: | ---: | --- |
| Innsbruck | 4,100 by 360 | 185 to 1,050 | Rapid reversal over a runway in a steep valley |
| Saentis | 3,200 by 700 | 250 to 1,650 | Sweeping ridgeline and valley transitions |
| Zurich | 3,950 by 1,350 | 225 to 1,200 | Crossing runways and terminal airspace |
| Lake Constance | 2,500 by 1,300 | 2,300 to 3,200 | Broad reachable region and long sight lines |
| Arlberg | 100 by 90 | 205 | Sustained low orbit with velocity forecasting |

Each cold control advised Linux to drop the selected map and terrain files from the file cache.
The first chart and synthetic times are internal buffer milestones. The composite includes the
unchanged one-second recovery period and a visible KMS receipt with a valid preview. Each row
describes one run. Small differences can arise from changing worker schedules. Comparisons involving
several simultaneous changes do not isolate the effect of each one.

| Five-site control | First composite (s) | Paged / visible moving | Hidden moving | Missing preview | Inherited frames | Partial footprints on paged frames |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| A, clean objects, cached leg terms, experimental read promotion | 6.037 | 3,363 / 3,600 | 6 | 121 | 167 | 249 |
| B, remove read promotion, overlap solving and prime chart | 5.381 | 3,364 / 3,605 | 0 | 51 | 171 | 252 |
| D, add horizon-aware prefetch and CPU placement | 5.491 | 3,502 / 3,604 | 0 | 16 | 81 | 305 |
| D with edge refinement level 11 | 5.475 | 3,498 / 3,606 | 0 | 11 | 82 | 107 |
| D with edge refinement level 12 | 5.695 | 3,468 / 3,605 | 0 | 9 | 107 | 108 |

Level 11 reduced the number of views where a paged tile straddled the package edge. An earlier
trial without the new predictive horizon test lost 70 paged frames at that level. In D the number
of predicted quads rose from 720 at level 9 to 828 at 11 and 916 at 12. The installed package
retains its level 9 setting. A larger coverage apron or a measured refinement policy still needs
evaluation at high altitude. No boundary switch converts an unsupported post into a valid one.

Delaying the outer DEM fill after the initial 16 MiB publication reduced device reads at 4.9 s
from 340 MiB to 225 and 223 MiB on the single-site Innsbruck control. First synthetic detail moved
from 4.328 s to 5.278 and 5.566 s. The moving scene then interrupted the supervisor's required
recovery period. First visible times were 12.553 and 12.641 s compared with 5.344 s. The trial
was discarded. The normal worker continues extending the initial publication immediately.

### Pixel audit

The final diagnostic run omitted the airspace pack to isolate tagged terrain fragments. Readback on
every 60th receipt changed the workload and missed 52 visible refreshes. Exclude its timings from
performance comparisons. Of 81 visible samples, none contained unknown pixels. Two showed inherited
elevation during the stationary interval after a site change. Zurich frame 6 had 247,836 inherited
and 287,342 direct terrain pixels. Lake Constance frame 14 had 875 inherited and 516,441 direct.
Both indicated incomplete paging. All 59 moving samples had only direct terrain tags. Sampling cannot
rule out defects between observations or establish source accuracy. Across all samples the audit
counted 46,302,726 direct and 248,711 inherited terrain pixels. These observations distinguish
fallback immediately after a jump from genuine source gaps.

### Final comparison

The measured Release code is e29ca9d0. The analyzer and workload validator include d93601a4.
The two cold cases were rerun with 2fb81930 through the staged native launcher. Its only binary
source change is a log counter correction. A foreground read can miss and subsequently find that
another worker published the tile. The demand-touch counter includes this reuse. The lookup-hit
counter excludes it. The initial cold runs recorded 51 versus 50 and 29 versus 28 respectively,
and failed the cache checkpoint check. Exclude both runs from this comparison. Both log and JSON
now report foreground lookup hits. The strict comparison remains in place. The other three traces
passed the same checks before the reporting correction. The library digest matched across runs.

All timings use the 1200 by 1920 supervised four-plane display. The first three measurements are
seconds since launcher start. Gap is the longest time in milliseconds between paged flips in one
continuous visible motion interval. Periods of stationary acquisition, site changes and hidden
frames break the interval. Partial counts fully paged moving frames lacking evidence for at least
one full native tile footprint. Peak frame is the maximum moving application loop time. Peak age is
the longest visible sample-to-latch interval across the whole run. Neither includes optical response.

| Route | Chart (s) | Synthetic (s) | Composite (s) | Paged / visible moving | Gap (ms) | Missing preview | Partial | Peak frame (ms) | Peak age (ms) | RSS (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Nine sites cold | 3.341 | 4.473 | 5.505 | 6,351 / 6,487 | 366.3 | 1 | 0 | 30.29 | 63.43 | 3,042 |
| Nine sites warm | 2.726 | 3.325 | 4.341 | 6,480 / 6,488 | 116.5 | 0 | 0 | 30.84 | 63.38 | 3,070 |
| Stress cold | 3.733 | 4.665 | 5.697 | 3,484 / 3,604 | 466.1 | 10 | 304 | 31.72 | 63.25 | 2,944 |
| Stress warm | 2.898 | 3.397 | 4.429 | 3,577 / 3,605 | 116.5 | 5 | 305 | 32.20 | 63.03 | 2,963 |
| Rhine | 2.830 | 3.297 | 4.312 | 5,403 / 5,406 | 66.6 | 0 | 0 | 29.35 | 62.82 | 2,020 |

There were 25,590 visible moving records, no hidden moving records, no missed visible refreshes,
no withdrawals and no reported moving tile load failures. All 295 unpaged records involved
synthetic vision. The chart remained paged. Innsbruck accounted for 132 of 136 on the cold tour
and 86 of 120 in cold stress. The stress case still had incomplete whole-tile evidence on the
Saentis ridge, high lake and Arlberg tracks. The sampled audit cannot establish which of those
records had unsupported visible pixels.

The tours completed 613 of 613 scheduled solves each and the Rhine completed 380 of 380.
Each stress run completed 340 of 341. The remaining solve in each case had the cancellation
flag sampled at state 137, coincident with the 34 s site change. No missing snapshots, late
solves, skipped releases or rejected publications were reported. Sixteen moving frames lacked
a preview, each lasting one flip. In cold stress these were six at Saentis, two at Zurich and
two over Lake Constance. These are first-frame availability failures despite the deadline result.
The measured workspace was 8,362,192 bytes for the three-slot exchange and its solvers.

The one-second chart goal, five-second cold composite, continuous fully detailed 30 Hz delivery
and uninterrupted preview availability remain open. The next measurement should distinguish time
for the initial viewer and pipeline build from file reads and child publication. For the cold
Innsbruck turn, compare first-demand latency on the newly exposed azimuth against earlier
speculative admissions. Preserve the recovery dwell and validity rules during these trials.

### Local and hardware checks

* Full local CI passed the requirements check and export, Release and coverage suites, and static
  analysis. Both emulated suites reported 184 cases and 324,522 assertions. The instrumented
  engine measured 46.5% line, 54.2% function and 26.4% branch coverage. GlidePlanner.cpp reached
  393 of 399 lines and TerrainGrid.cpp reached 720 of 757. QEMU skipped a Vulkan traversal path.
  An initial standalone CTest invocation lacked the CI projection data and shader paths. It failed
  the dependent tests. The configured rerun and both CI builds passed.
* The full run completed 411 analyzer jobs for 137 commands. The checkpoint fix passed quick CI
  and all three targeted analyzers. Neither comparison reported new High or Critical findings.
  These gates do not establish MISRA compliance or certification.
* The physical board passed 184 cases and 324,534 assertions. The isolated Hohenems three-plane
  run had 1,080 of 1,080 paged moving frames, 1,317 visible latches, no withdrawal and no missed
  visible refresh. Maximum moving frame time was 31.123 ms and peak benchmark RSS was 2,988.1 MiB.
  This single-view gate does not substitute for the combined trials above.

The native service was switched to release 2fb81930 with the original packages, touch configuration
and nine-site tour. All runtime hashes were checked. The service completed all nine sites and began
Innsbruck again. Across 316 sampled observations, no plane was missing, no late job or display fault
was reported and the missed-flip counter stayed at zero. There was no service restart. Service
sampling has lower temporal resolution than the benchmark. Release 8b3c90ed remains available for rollback.

## Paging during rapid turns and cold acquisition

The 2026-12-14 investigation covers RKY-DEM-007/008 and RKY-RT-007/008/011/013/017/018/019.
The traces support RKY-V-04/07/13/15/17/24/26/27/54. A late parent can leave an entire branch
at inherited detail. Speculation can delay other maps and the initial chart. Reusing the wrong
horizon can suppress work in another view. The trials retain the existing visibility, elevation
validity, coverage and supervisor rules. No requirement or safety decision changes here.

### Separating queue time from data preparation

Use `ROCKY_BENCHMARK_TRACE` with a writable CSV path on the benchmark process. The optional
milestones append the terrain update group, level, x and y to the existing trace. Correlate
`tile_demand` or `tile_predict` with `tile_start`, `tile_assembled`, `tile_merge` and
`tile_published`. Empty ancestors can resolve at merge without publishing a texture. Check
`tile_failure`, `tile_wait_data`, `tile_wait_children` and dropped events before interpreting
latency. An initially predicted request can become visible in the queue. A reused key after
eviction needs a new request interval. Do not equate any worker marker with a visible latch.

One traced cold LOWI lap per build compared b6e1b7c8, the strict horizon trial 98ac94b3
and the climb margin in 56fbc65f. No trace dropped events.
The table uses the first demand for each key before the first moving sample.
Times are milliseconds. The 95th percentile uses the nearest rank. Assembly includes source
reads and CPU work. Descriptor publication still goes through the metered update queue.

| View | Build | Demands | Queue median | Queue p95 | Queue max | Assembly median | Assembly p95 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Synthetic | Earlier | 125 | 54.4 | 907.0 | 1340.3 | 28.6 | 116.7 |
| Synthetic | Strict | 125 | 96.1 | 313.6 | 347.8 | 10.0 | 66.5 |
| Synthetic | Margin | 125 | 107.4 | 535.4 | 573.5 | 12.0 | 79.8 |
| Chart | Earlier | 37 | 7.7 | 57.8 | 142.3 | <0.1 | 86.9 |
| Chart | Strict | 37 | 54.2 | 308.2 | 540.4 | <0.1 | 230.8 |
| Chart | Margin | 37 | 66.7 | 527.8 | 528.0 | 0.1 | 290.4 |

For example, the synthetic key at level 7, column 138, row 31 waited 1332.4 ms for a worker
and spent 12.4 ms assembling. The final build took 15.7 and 60.2 ms respectively.
The three traces had 51, 17 and 25 distinct moving keys waiting for data. Synthetic paging
was incomplete on 148, 28 and 45 moving frames. Chart buffers became ready at 3.220, 4.020
and 4.198 s, with the first visible composite at 5.484, 5.085 and 5.264 s. The shared loader
reduced the worst terrain backlog while lengthening typical waits and delaying chart readiness.
A dedicated early chart presentation path still needs investigation.

### Selected implementation and controls

* Rank speculative candidates by distance to the predicted track in tile radii. Keep all
  azimuths. Pings maintain sibling residency and process completions even below the horizon,
  but only start new speculative work within the forecast horizon. A local reference prevents
  another view's state persisting across profile switches. Actual demand bypasses the filter.
* In forecast mode, order queued terrain dependencies by level then range. Use comparable
  priority for visible vector work. A visible parent only promotes its child creation job
  when subdivision is needed. New foreground loads can finish before the same update's merge
  pass. The update checks readiness without waiting. The original prediction quotas still apply.
* The native tour passes `--prime-view` with the aircraft policy. During graphics preparation
  the two existing speculative workers can visit up to 74 initial keys each for local visual
  elevation and relief. A starting chain at levels 0 through 5 is followed by 3 by 3 and
  5 by 5 neighborhoods at levels 6-7 and 8-9 respectively. Eligibility requires an open,
  opted-in GeoTIFF with matching profile. Images use the cartography cache. The visual
  elevation worker can temporarily pin up to 20 MiB of decoded payload against transient
  work. The frame owner releases the pins after the first paged synthetic frame or the first
  frame at or past the four-second warm-up deadline. In-flight reads may finish. The worker
  checks cancellation and time between keys. `startup.visual_pin_peak_bytes` excludes metadata and GDAL scratch.
* `--compact-relief` requests 128 by 128 visual tiles instead of 256 by 256. The RGB material
  includes shading and water. Narrow shorelines and fine relief can therefore look different.
  The source raster, mesh, height samples, survey layer, chart and glide inputs are unchanged.
  Removing the option restores the previous sampling size. Keep the 256 MiB native DEM arena,
  320 MiB source mapping limit, 256 MiB cartographic cache, four foreground workers and
  1400/400 terrain and chart tile thresholds.
* A four-worker forecast pool and an experiment postponing speculative reads during visible
  misses both took over 5.2 s to first visible output. The smaller 42-key warm-up reached
  5.353 s. Trials decoding the chart in parallel and reading a binary airspace pack reduced
  setup work but still took 5.017 and 5.005 s in two four-worker launches. The latter used the
  same 168 meshes and 29,442,520 bytes of geometry. Retain the original JSON package and
  existing thread counts. These exploratory trials do not isolate small timing differences.

### Why the forecast extends beyond the visible horizon

With a strict horizon, the nine-site cold run improved from 136 incomplete moving frames
to 44, but the warm run went from eight to 14. The same headings triggered late reads on
repeated climbs. A four-site trace placed Hohenems first, then Grossglockner, Innsbruck
and the Saentis ridge. It reproduced 24, four, zero and 40 incomplete moving frames
respectively. At Hohenems the parent of 8/269/63 split 1.628 s into the replay. The child
had to wait until visible demand at 5.156 s before entering the loader. Another sequence
opened levels 4 through 8 in order, causing 16 consecutive incomplete frames.

The final build passes the configured forecast margin to the horizon sphere test at both
speculative gates, including the additional boundary refinement. This is a radius around
the culling point or each fallback corner. Its ground footprint varies with eye height.
The installed profile uses 1,800 m. Draw culling retains radius zero. This can admit extra
work on a cold start. In the corresponding trace the parent split at 1.666 s, the child
was predicted at 1.715 s and published at 1.999 s. The repeat paged 2,884 of 2,884 moving
frames with no missed visible refresh. Four moving frames still lacked a glide preview.
The four-site trace used the normal chart without scripted gestures. The five-site stress
run below includes both scripted gestures and fast changes in height.

### Launch repeats

Three consecutive cold/warm pairs ran the same one-lap LOWI scenario using 56fbc65f with
tracing off. The cold procedure used targeted file eviction. It does not simulate a power
cycle or a kernel-wide cache flush. Times are seconds from panel launcher start. Gap is
the largest interval in milliseconds between fully paged latches in continuous visible
motion. The warm-up pins peaked at 9,775,252 bytes in all six runs.

| Run | Chart buffer | Synthetic buffer | Visible with preview | Paged / moving | Gap (ms) | Max frame (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 cold | 4.101 | 4.135 | 5.167 | 690 / 721 | 133.2 | 32.18 |
| 1 warm | 3.161 | 3.195 | 4.210 | 722 / 722 | 16.8 | 31.39 |
| 2 cold | 4.057 | 4.107 | 5.139 | 687 / 721 | 133.2 | 32.62 |
| 2 warm | 3.030 | 3.080 | 4.095 | 721 / 721 | 16.8 | 30.45 |
| 3 cold | 3.991 | 4.024 | 5.056 | 683 / 721 | 133.2 | 31.15 |
| 3 warm | 3.080 | 3.113 | 4.145 | 721 / 721 | 16.8 | 29.58 |

Each launch retained the one-second recovery period. All cold repeats missed the five-second
target. Even the earliest internal chart buffer exceeded one second. There were no hidden moving
frames, missing moving previews, display withdrawals or missed visible refreshes in these six runs.
The continuing display cadence does not establish 30 fully detailed frames per second.

### Combined trials on 56fbc65f

A clean Release build ran on native KMS at 1200 by 1920. The workloads and launch clock match
the earlier combined trials. The 150 m glide reserve applies to the evaluation preview.
The nine-site tour does not script chart gestures. The five stress tracks pan and zoom the
chart. The Rhine case is one 90-second continuous flight. All sample-to-flip values measure
the interval from state sampling to the associated KMS receipt, excluding optical response.

| Run | Chart (s) | Synthetic (s) | Visible with preview (s) | Paged / visible moving | Gap (ms) | Preview absent | Partial DEM | Max frame (ms) | Max sample to flip (ms) | Peak RSS (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Tour cold | 4.058 | 4.058 | 5.090 | 6,442 / 6,487 | 133.2 | 0 | 0 | 33.22 | 63.13 | 2,879 |
| Tour warm | 3.017 | 3.051 | 4.083 | 6,488 / 6,488 | 16.8 | 0 | 0 | 30.11 | 63.23 | 2,888 |
| Stress cold | 4.003 | 3.987 | 5.035 | 3,581 / 3,606 | 83.3 | 7 | 306 | 33.45 | 63.78 | 2,764 |
| Stress warm | 2.829 | 2.863 | 3.895 | 3,601 / 3,603 | 49.9 | 12 | 307 | 32.84 | 63.23 | 2,788 |
| Rhine | 2.987 | 3.020 | 4.036 | 5,404 / 5,407 | 66.5 | 0 | 0 | 29.46 | 63.13 | 1,671 |

The cold tour improved from 136 incomplete moving frames to 45. All 45 came from the
first turn at Innsbruck. The maximum continuous run dropped from 21 to seven frames.
The first chart buffer moved from 3.341 to 4.058 s, while the visible composite moved
from 5.505 to 5.090 s. The warm tour improved from eight incomplete moving frames
to zero. Every moving chart frame was paged in both runs.

The cold tour recorded 4,787 cartography preparations and 3,527 evictions, up from
3,440 and 2,832. A smaller requested image tile can open another source level in GDAL.
Summed preparation time across workers fell from 47.99 to 41.27 s. The slowest single
preparation increased from 240 to 392 ms. These are worker costs. They overlap with one
another and include speculative work. The RSS screen does not establish per-pool or
device memory compliance.

Cold stress improved from 120 incomplete moving frames to 25. Twenty-two frames waited
for data at Innsbruck and three for child geometry at Arlberg. Warm stress improved from
28 incomplete frames to two, both awaiting children at Arlberg. The longest interval
between paged flips in cold stress dropped from 466 to 83 ms. A paged frame can still
lack evidence for a whole tile at the package edge. In cold and warm stress respectively
this occurred on 306 and 307 moving frames at Saentis, Lake Constance and Arlberg.

Across the five normal runs, 25,516 of 25,591 moving frames were fully paged compared
with 25,295 of 25,590 previously. None was hidden. No moving tile load failures, missed
visible refreshes, chart paging gaps or display withdrawals were reported. The longest
moving frame was 33.446 ms. The longest state sample to flip interval was 63.779 ms.
The latter includes queued presentation. Neither value bounds future operation.

Both tours completed all 613 scheduled glide solves, the Rhine completed 380 of 380 and
warm stress completed 341 of 341. Cold stress completed 340 of 341 with state 273 cancelled
at a site change. No missing snapshots, missed releases or late solves were recorded. The
19 moving frames without a preview occurred in stress, compared with 15 in the prior stress
pair and one previously on the cold tour. All 19 were single-frame gaps between consecutive
preview states on the same recorded DEM generation. The trial adopts a staged input at the
end of chart preparation, even if the corresponding solution is pending. The traces cannot
distinguish a pending solve from a failed nonblocking acquire at that instant. Measure those
events directly before changing publication timing. Retain the age, terrain, discontinuity
and supersession checks. The one-second chart, five-second composite, sustained 30 Hz
fully detailed display and uninterrupted preview goals remain open.

### Pixel audit and integration checks

The separate stress audit sampled 81 visible frames. It recorded 45,716,844 direct terrain
pixels, 919,535 inherited pixels, zero unknown pixels and zero reported terrain load errors.
The inherited pixels occurred in two settling frames at Saentis and Zurich. Both reported
incomplete synthetic paging. The audit recorded 52 missed visible refreshes, so the five
normal runs above exclude it. Sampling cannot establish coverage outside those frames,
correctness of the DEM or validity of a flight solution.

* Both Release and instrumented QEMU suites passed 184 cases and 324,522 assertions.
  The emulator skipped the Vulkan NodePager traversal. Engine coverage was 46.5% lines,
  54.2% functions and 26.3% branches. Only 24 of 619 instrumented lines of TerrainTilePager.cpp
  were hit under emulation. The native runs supply separate workload evidence.
* The argument checks rejected compact relief without a material, initial priming without a
  loop and initial priming with either the camera or disabled prediction policy.
* The physical RK3588 passed 184 cases and 324,534 assertions including the traversal.
  The separate Hohenems three-plane gate at 1200 by 1920 fully paged 1,080 of 1,080 moving
  frames with 1,320 visible latches, no missed visible refresh and no withdrawal. Peak frame
  time was 29.517 ms and benchmark RSS reached 2,992.6 MiB against the 3,584 MiB screen.
* Full local CI passed the requirements policy check and export, both QEMU builds and the display build.
  The three static analyzers completed 411 jobs with no skipped inputs and no new High or
  Critical finding against the repository baseline. This is engineering evidence. It does
  not establish MISRA conformance or certification.

The installed service uses 56fbc65f, the existing regional data, touch configuration and
nine-site loop on native KMS. Release 2fb81930 remains available for rollback. The runtime
checksums matched and the service completed all nine sites and returned to Innsbruck.
In 316 service observations over 162.6 seconds there were no missing planes, reported late
jobs, faults or service restarts. The missed-flip counter stayed at zero. This lower-rate
service log does not verify each frame, visual appearance or panel response time.

## Glide publication investigation

The earlier two stress captures recorded 19 moving preview gaps without acquisition evidence. The
instrumented 1dbc2f3e build used the same five accelerated tracks, simultaneous chart gestures,
terrain and chart packages, 150 m reserve and supervised 1200 by 1920 KMS output. An initial run
used the existing page cache. Before the cold run, file-specific cache eviction and `fincore` showed
zero resident pages for terrain.dem, ellipsoid.tif, relief-v1.tif, national.relief.mbtiles and
survey.tif. Neither run flushed unrelated files or reset the hardware.

The initial run had 11 single-frame gaps in 3,606 visible moving frames and the cold run had 16 in
3,604. In all 27 the newly requested input had already replaced the display input at the end of chart
preparation. The exchange still held the immediately preceding publication under the same DEM object.
It rejected the new request on identity. The worker returned 132 to 6,101 microseconds after the
unsuccessful read. There was no exchange or preview lock miss on these frames. The new trace explains
the reproduced failures. It cannot retroactively classify the original 19.

Across both runs all 682 scheduled requests were traced. One search returned incomplete with
cancellation at a site transition. None missed its release or deadline. Each run also recorded 15
valid empty moving regions. Settling intervals included 66 visible frames without an accepted request
after discontinuities, three requests awaiting a result across different snapshot identities and
one frame without matching relief. These intervals are separate from the moving handoff problem.

### Bounded handoff on fa0a6ea6

The [replay handoff](glide-engine.md#timing-and-clearance-optimization) retains at most one applicable
predecessor while a replacement is pending. The 33 ms limit applies to a changed pose at acquisition.
The unchanged 500 ms maximum source age was also checked at each visible receipt. The two pairs used
the same files and cold procedure described above. Each warm run followed its cold run immediately.

| Stress | Visible moving | Absent | Empty | Prior after chart check | Max handoff (ms) | Max age at flip (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Cold 1 | 3,605 | 0 | 16 | 14 | 29.162 | 332.955 |
| Warm 1 | 3,604 | 0 | 17 | 8 | 28.779 | 337.330 |
| Cold 2 | 3,606 | 0 | 15 | 5 | 27.840 | 328.104 |
| Warm 2 | 3,604 | 0 | 16 | 20 | 29.259 | 338.415 |

All 14,419 moving receipts had a valid recorded preview, including 64 empty regions. On 47 draws
the previous publication remained eligible after the chart check. Both the requested and displayed
states were recorded. No moving frame was hidden. No visible refresh was missed and the supervisor
never withdrew the display. Maximum moving frame duration was 34.629 ms. Maximum state sample to
flip was 63.435 ms. The longest capture to worker return was 32.184 ms. Neither number guarantees
a future bound. Of 1,364 scheduled releases, 1,362 completed and two returned incomplete with
cancellation at site changes. There were no missed releases, late jobs or trace drops.

The trace classified the remaining 128 visible settling frames without previews. There were 120
without an accepted request after a reset, seven with a predecessor using a different snapshot
and one missing matching relief. Continuing the previous site's result would be misleading.
Terrain paging remains separate. The cold runs each missed full detail on 20 moving frames at
Innsbruck and three at Arlberg. Warm runs missed on three and two moving frames at Arlberg.

A temporary deterministic fixture passed 229 assertions under ARM emulation and on the Radxa.
It controlled worker ordering, including publication between reads, a changed fix during a skipped
chart draw, the exact handoff cutoff, an empty region, lock contention, a failed solve, a changed
reserve, a skipped release, an invalid fix, a site reset, same-generation snapshot replacement and
original expiry. Separate analyzer controls rejected five corrupted traces. These are engineering
tests. Live sensor continuity and host admission after queueing remain open.

The separate nine-site tour completed 613 of 613 requests. All 6,489 moving frames were paged
and had recorded previews. None was hidden. Visible scanout had no withdrawals or missed refreshes.
Maximum preview age at the latch was 311.758 ms. The longest sample to flip was 63.508 ms and
the longest moving frame was 34.197 ms. During settling, 80 visible frames waited for a new request
and one lacked matching relief. The tour used the existing page cache.

Local quick CI passed the requirements check and export, Release tests and display build. The initial
instrumentation raised an unchecked optional access warning. The revised handoff checks the input
explicitly. All 411 final analysis jobs completed with no new High or Critical findings. The ARM
emulator passed 184 cases and 324,522 assertions, skipping Vulkan NodePager traversal. The Radxa
passed 184 cases and 324,534 assertions including traversal against the instrumented engine.
The handoff adjustment touched the replay, leaving that engine unchanged. No new coverage run
or certification assessment was performed.

The native service now runs fa0a6ea6 with the existing data and normal nine-site loop. The benchmark
and library hashes matched the tested copies. The service reported all four planes active after
restart. Release 56fbc65f remains available for rollback.

### Matching the terrain audit to whole-tile evidence

For RKY-DEM-007/008 and RKY-V-33, distinguish an incomplete native tile footprint from missing
visual support on the same visible receipt. The analyzer groups audited receipts by motion and
whole-footprint coverage under `terrain_audit[site].by_footprint`. A partial group contains draws
where at least one patch lacks native support across its entire footprint. A direct visual texture
can be resampled. Direct tags do not establish native resolution or validate analysis data.

For a separate five-site diagnostic, set `ROCKY_TERRAIN_AUDIT=1`, include `--interactive-capture`
on the bounded supervised replay and omit `--airspace-pack` so walls cannot overwrite terrain tags.
Add `--terrain-audit` to the analyzer command above. The first attempt omitted interactive capture
and failed the missing-tag check. Only the corrected run is included below.

| Captured group | Samples | Direct pixels | Inherited pixels | Unknown pixels |
| --- | ---: | ---: | ---: | ---: |
| Moving with full tile footprints | 54 | 30,975,549 | 0 | 0 |
| Moving with partial tile footprints | 5 | 2,821,883 | 0 | 0 |
| Settling with full tile footprints | 22 | 12,207,763 | 777,006 | 0 |

The five moving partial samples covered Saentis once, Lake Constance twice and Arlberg twice.
The only inherited tags were on two settling receipts. Readback cost 57 missed visible refreshes,
so this capture is excluded from all normal timing comparisons. One read every 60 receipts cannot
rule out visible gaps between samples. Preserve the native coverage counter and clearance checks.
Target the first cold turn and the Arlberg subdivision delay next.

## Surrounding terrain and native coverage on bb90db17

These RK3588 trials address RKY-DEM-007/008 and RKY-V-33. Each used the 1200 by 1920
supervised native display and the 2026-12-14 GLO-30 apron, airspace, survey and chart packages.
The [regional trial](../rocky-osm-packages.md#radxa-regional-block-experiment) records the analysis source.
Cold means zero resident pages for the five input files listed above. Linux, the graphics driver
and other files can remain warm. The first three comparisons include bounded tile tracing.

Keep four foreground workers and two forecast workers. Admission and queued job priorities now use
distance to the forecast segment in tile radii for speculative work. A visible parent can traverse
a hidden child without entering that child's recursive forecast path. Refreshing sibling ranks
on ping covers this case. Visible jobs still favor coarse dependencies, actual demand bypasses
forecast quotas, and the extra climb margin affects speculative loading only. A conservative envelope
for the two side planes at a frustum corner includes the distant parent needed at Arlberg before
the turn. Retain the six-radius cap. Do not widen the drawing horizon.

| Stress trial | Visible moving | Hidden moving | Incomplete Innsbruck / Arlberg | Longest paged gap, ms | Peak RSS, MiB |
| --- | ---: | ---: | ---: | ---: | ---: |
| Normalized queue rank only, cold | 3605 | 0 | 17 / 2 | 83.251 | 2770 |
| Also four forecast workers, cold | 3407 | 199 | 0 / 3 | 49.983 | 2846 |
| Rank and corner forecast, cold | 3605 | 0 | 18 / 0 | 83.259 | 2809 |
| Rank and corner forecast under reduced budgets, warm | 3604 | 0 | 0 / 0 | 16.817 | 2182 |

Increasing forecast workers hid the initial turn until the first usable display at 9.159 s from
launcher entry. The zero for Innsbruck in that row is an artifact of excluding hidden frames.
The reduced-budget trial used 100 MiB each for analysis and cartography, thresholds of 700/200
tiles and the original source mapping limit. All four trials had zero missing visible moving previews
and zero missed visible refreshes. The separate warm nine-site tour on the new startup host showed
6487 fully paged moving receipts, no preview gaps and no missed refreshes. This establishes neither
a worst-case timing bound nor safety of a reduced analysis allocation.

The separate cold pixel audit used the original budget and no airspace walls. It tagged 30,898,491
direct terrain pixels on 54 moving samples with full tile footprints and 2,612,997 on five with partial
footprints. Neither group contained an inherited or unknown pixel. Two settling captures included
947,335 inherited pixels. The moving tile counters still detected 27 frames with inherited data
and 304 with a NoData footprint. All 3573 moving draws had at least one source interpolation flag.
The union of tile quality flags cannot localize interpolation to the visible surface. The diagnostic
sampled every sixtieth receipt, lost 39 visible refreshes and cannot rule out a short visible defect.
Keep exceptions outside the frustum, temporarily coarser geometry, ancestor textures, source edits,
visual fills and unsupported analysis cells separate in review. Only the exact native analysis
footprint can support the clearance calculation.

## Input phase and supervised scanout

9af77662 adds `--sample-after-acquire` for the continuous valley replay. The first stationary
frame still sets the camera before viewer realization. Later frames take the control and pose
sample after image acquisition and before event dispatch. The callback runs synchronously on
the frame owner. A sampling exception closes the viewer and propagates before submission.
The optional final acquisition submits the end pose before leaving the bounded replay.

The panel launcher defaults to `ROCKY_SCENE_BUFFERS=4 ROCKY_SAMPLE_AFTER_ACQUIRE=1`.
Set the second value to zero for the earlier sampling order or the first to three for the shorter
queue trial. The supervisor still owns four validated scene slots plus the independent instrument,
alert and Qt planes. Only the imported image count changes. The analysis command accepts
`--scene-buffers 3` or `--scene-buffers 4`, `--activation-marker start.us` and `--by-site` with
the supervised KMS log and region evidence. Match the count against the replay's import log.
Passing the four-slot trace as three correctly failed at receipt 4.

`monotonic_ns` retains the start of the entire loop iteration. `sample_ns` is the input clock
paired with the supervisor. For legacy data the analyzer uses the original frame clock. The
first table gives milliseconds from sample to KMS latch during visible motion. Misses count
skipped refreshes across all adjacent visible pairs, including settling.

| Stress replay | Visible moving | Median | p95 | p99 | Maximum | Missed refreshes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Early, four imports, cold startup chart control | 3603 | 58.975 | 61.649 | 62.227 | 62.699 | 0 |
| Early, three imports, warm | 3553 | 42.713 | 45.584 | 60.384 | 76.400 | 88 |
| Late, three imports, warm | 3544 | 32.943 | 33.248 | 49.421 | 49.904 | 91 |
| Late, four imports, cold unprepared control | 3606 | 49.585 | 49.843 | 49.884 | 49.964 | 0 |

In the late four-image trial with the first regional visual archive the median frame start
to input sample was 9.095 ms. From that sample, submission took 7.293 ms, the Vulkan signal
followed after 10.872 ms, and the FIFO consumed another 14.083 ms before ready. The median
handoff took 1 microsecond and the supervisor needed 16.360 ms to latch. In the late three-image
run the signal-to-ready median fell to 0.132 ms. The queue lost its reserve against uneven GPU
completion and vblank timing. There was no visible withdrawal in these four traces.

These comparisons cover simulated motion and chart gestures. They mix cache conditions, so
use repeated matched runs for the selected release. Timestamps end at the controller and exclude
sensor transport, touch-controller scanning and panel response. Flip continuity cannot establish
the absence of optical tearing. RKY-RT-002, RKY-DSP-013 and RKY-PFD-006 retain their independent
source, optical and alert-path checks.

## Release integration through 07a6c834

The clean C++ source revision is 12954121, built against ABI 79. The subsequent launcher-only
change selects the compact visual profile by release and verified terrain manifest. The local
`build/local-ci.sh full` run compared against 596fb3e9. Its requirements review checked 352
records. The clean AArch64 release and instrumented engine builds each passed 324,522 assertions
in 184 cases under QEMU. Both skipped the NodePager Vulkan traversal. The board passed all
324,534 assertions in those 184 cases, including Vulkan, against the same release library and
the local NGA EGM96 test grid. The display build succeeded. The local CodeChecker gate ran Clang
Static Analyzer, clang-tidy and Cppcheck on 137 units each with no failed analyses and no newly
gated High or Critical findings. The earlier unchecked optional in the return solver was fixed
in 58257327. This excludes hosted workflows, MISRA coverage claims and independent qualification.

The instrumented suite covered 13,014 of 28,117 lines (46.3%), 2266 of 4183 functions (54.2%)
and 12,642 of 48,178 branches (26.2%). It still covers only 24 of 620 lines in TerrainTilePager.
A separate temporary probe linked to the instrumented library exercised the actual pager ping,
retention table, sibling ranking in 360 directions, degenerate bounds, demand promotion,
subdivision priority, repeated first-use observations and queue release. The probe passed
1453 assertions and executed 68 pager lines on its own. Its counts were isolated with GCOV_PREFIX.
Neither the probe nor the hardware replay is included in the repository coverage percentage.
Future tests should drive a real worker and metered publication through cancellation, release
and resource retirement during a traversal. The separate DEM and glide numerical fixtures also
passed against the integrated release on QEMU and the board.

### Cold acquisition and storage sensitivity

The five-site stress run uses the installed `cache-stress.json` with SHA-256
`515a9c1e03bbf64e0d906edee1eb16a5313771459de3ff0fb5ff8b74dbc078d0`.
The nine-site tour digest is
`b18b28d6e85c1208e44e6d2b62d75ab9b97c911b41102cd9344503c970e36f33`.
The terrain manifest list has digest
`a9a02e6cb047736bd94e9f8d4baaad739e824ab50059d957049b3cf565532a84`.
All six files in it matched. The navigation configuration, relief MBTiles and local aviation
features matched the [opening chart inventory](startup-chart.md#release-pairing-and-alert-continuity-on-07a6c834).
The fixed budgets and [worker selection](../rocky-shared-terrain.md#forecast-admission-on-12954121)
are shared by both workloads.

A cold run drops clean file pages for terrain.dem, ellipsoid.tif, relief-v1.tif, the chart
MBTiles, survey.tif, startup chart and selected prepared tiles using file-specific advice.
The warm runs start a new process with those pages undisturbed. These are targeted file-cache
trials. Kernel, shader and program caches can survive. The activation marker precedes execution
of the native tour shell entry point. The composite column uses a visible KMS receipt with
both views paged and a valid glide result, including a valid empty result. It cannot certify
full-source coverage of every view.

On the first cold start after separating the projected queue, an earlier 65-post archive run
took 12.684 s. Chart reads exceeded four seconds and the DEM refill took 7.151 s. A cold
257-post control reproduced a 10.600 s start and hid 281 moving frames. With 50 ms samples
of the whole SD device, from 1.0 to 3.5 s it completed only 24 reads for about 3.2 MiB while
completing 260 writes. From 4.0 to 6.5 s it returned to about 75 MiB/s. The longest interval
with no read completions but outstanding I/O was about 857 ms. The DEM refill took 6.390 s.
This shows storage contention. Device counters cannot attribute writes to a process, identify
controller internals or explain every earlier delay. Subsequent isolated timing trials used
tmpfs for the traces and flushed pending filesystem writes before activation. Do not rely on
a quiet card in the aircraft. Repeat with representative logging and update activity on the
target storage before claiming a launch bound.

### Which change helped the first turn

The intermediate build before 12954121 isolated the projected cartography worker, used the
compact profile, read the checked halo archive and batched native DEM posts. On a cold stress
start, key 13/8713/1942 entered prediction at 4990 ms relative to frame zero. It first appeared
at 5025 ms, began loading at 5048 ms and published at 5073 ms. It caused three inherited frames.
After applying the bounded track margin to admission and worker priority, that key was forecast
at 4374 ms and ready at 4775 ms. On two cold compact GDAL controls it published at 4395 and
4463 ms. The precise timings depend on storage and scheduling. There is no route-specific
prefetch list in the pager.

| Intermediate cold stress comparison | First paged composite, s | Fully paged / visible moving | Peak RSS, MiB |
| --- | ---: | ---: | ---: |
| 65 posts, halo, batch, original score | 4.652 | 3603 / 3606 | 2487 |
| Same settings, repeat | 4.975 | 3605 / 3606 | 2463 |
| 65 posts, halo, batch, margin score | 4.930 | 3606 / 3606 | 2533 |
| Same settings, repeat | 4.662 | 3606 / 3606 | 2538 |
| 65 posts, live GDAL, margin score | 4.636 | 3606 / 3606 | 2611 |
| Same settings, repeat | 4.691 | 3606 / 3606 | 2561 |

The prepared pair served 483 and 479 elevation hits and 1430 relief hits per run with no
reported errors. The two trials read 593.5 and 594.2 MiB over the first 13 s from the SD
device. An earlier unprepared 65-post run read 556.7 MiB. Avoiding GDAL calls did not
reliably improve launch. Select compact live GDAL with the manifest-bound profile marker.
Keep both the lossless archives and resized cartography as offline experiments. The regional
startup chart, by contrast, removes the need to wait for the full terrain pipeline before
showing the initial plate. The prototype results apply to the installed sources and hardware.

### Repeated five-site measurements on 07a6c834

These runs used the original 408 MHz policy6 minimum, 60.07 Hz replay, the native portrait KMS
path and four imported images. The main engine, displayed assets and launcher were held fixed.
They include rapid climbs from 185 to 1050 m and 250 to 1650 m AGL, the Zurich terminal area,
the high lake view and a tight Arlberg turn. The control schedule also moves the chart independently.
A separate CPU 1 sampler read the policy6 clock every four milliseconds. Each pair began with a
targeted cold start and then restarted warm.

| Pair | Initial plate cold / warm, ms | Paged composite cold / warm, ms | Missing moving preview cold / warm |
| --- | ---: | ---: | ---: |
| 1 | 387 / 314 | 4782 / 4193 | 0 / 0 |
| 2 | 346 / 303 | 4691 / 4065 | 1 / 0 |
| 3 | 363 / 326 | 4758 / 4138 | 0 / 0 |

All 21,635 moving receipts were visible and fully paged. There was no inheritance, load failure,
moving refresh miss, lost request trace or display withdrawal. The longest interval between fully
paged moving frames was 16.856 ms. Of those receipts, 1800 included a tile without complete
native coverage. Full paging records completion of visual work only. The stock run peak RSS
was 2648.2 MiB and the maximum accepted preview age at scanout was 332.710 ms.

Moving state sample to flip took 49.565 ms median, 49.838 ms p95, 49.887 ms p99 and 50.017 ms
maximum. Stage medians were 9.170 ms before sampling, 7.198 ms to submission, 10.785 ms to Vulkan
signal, 14.141 ms to FIFO release, 1 microsecond to send and 16.332 ms to latch. The stage medians
are computed independently. Maximum moving loop wall time was 34.588 ms. One visible refresh was
lost on the third cold start while settling at Saentis. The producer observed the preceding
acknowledgement 15.080 ms after its flip. The next GPU signal was already available but its
handoff took place only 1.53 ms before the next nominal refresh. The next receipt came after
33.296 ms and the sample age reached 66.409 ms. This isolates late notification or consumption
in the presentation path. It cannot identify which thread was descheduled from these receipts.

One lake frame on the second cold run requested state 242 at capture plus 37.434 ms. State 241
was outside the allowed 33 ms and the worker returned state 242 at 38.438 ms. The preview
correctly disappeared. This is separate from the earlier exchange mutex race. Two intermediate
warm controls showed three similar Saentis receipts during 40.797 and 43.755 ms solves.
Retain the original validity checks. Timing headroom belongs in the platform and solver budgets.

### Repeat the service memory observation

Use the [read-only monitor](../../../build/rocky-benchmark/supervisor/monitor-service.py) on the
RK3588 cgroup v2 image. It needs the service UID, readable procfs proportional memory counters
including Pss_File, Pss_Anon and SwapPss, and the system unit `rocky-demo.service` with its standard
launcher, scene, two overlays, supervisor and Qt process. Run it outside that service's cgroup.
Use a fresh output path and retain the interval log with the tested binaries and source hashes.

```bash
tool=build/rocky-benchmark/supervisor/monitor-service.py
taskset -c 1 nice -n 10 python3 "$tool" capture soak.jsonl --seconds 7200 --interval 15 > summary.json
python3 "$tool" report soak.jsonl
```

A complete report requires every scheduled sample with the same process identities, including
process start ticks, and no systemd restarts for the successful exit code. A partial report can
still display metrics. The success code measures continuity of the sampled processes. It cannot
establish timing, visual quality or compliance with the memory allocation. Review the matching
journal by systemd invocation ID for faults, generation changes and controller progress. Check
the Mali driver allocation separately. The monitor never changes CPU policy or service state.

Metrics are in MiB except Celsius, counts and explicitly labelled clocks. The scene and group
proportional set sizes split shared pages between their mapped owners. Kernel cgroup charges
include cached files, can depend on the first reader and can outlive a mapping. The DMA-BUF
figure covers the system and can overlap driver and mapped storage. The optional group peak
can include activity before sampling started. Do not sum those numbers. For longer runs compare
median values in minutes 5 through 15 with the last ten minutes. Compare with the
[platform allocations](platform-budget.md), including file-backed and GPU allocations.

### Operating point comparison

On 07a6c834, repeat three cold and three warm stress runs at each temporary minimum for
policy6. This is the cluster containing CPUs 6 and 7, used for frame work and preview search.
Keep the ondemand governor, 2352 MHz maximum and other clusters unchanged. Restore the original
minimum at the end of each run. These experiments changed a shared cluster setting outside Rocky.
A higher minimum can also affect power, cooling and the scheduling of other services.

The solve intervals below run from release capture to return for completed requests seen during
motion. Durations are in milliseconds. The 33 ms column counts completions exceeding the scripted
handoff interval. This is independent of the worker deadline and of whether a draw actually
requested a preview before completion.

| Minimum MHz | Solves | Median | p95 | p99 | Maximum | Over 33 ms | Missing moving previews |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 408 | 1460 | 8.651 | 29.474 | 32.878 | 38.438 | 14 | 1 pending |
| 1200 | 1458 | 6.505 | 23.755 | 25.014 | 33.195 | 1 | 0 |
| 1608 | 1462 | 5.376 | 20.406 | 21.362 | 32.711 | 0 | 1 before release |

All 14 slow solves at the original minimum included a clock sample below 1008 MHz.
The four-millisecond sampler reads a shared frequency, without thread scheduling or cycle
counters. A faster minimum helped the distribution but cannot guarantee the observed tail.

| Minimum MHz | Visible moving | Paged | Maximum detail gap ms | Sample to flip median / p99 / max ms | All visible misses |
| ---: | ---: | ---: | ---: | --- | ---: |
| 408 | 21635 | 21635 | 16.856 | 49.565 / 49.887 / 50.017 | 1 |
| 1200 | 21634 | 21634 | 16.767 | 49.591 / 49.868 / 49.949 | 0 |
| 1608 | 21636 | 21636 | 16.767 | 49.633 / 49.867 / 49.926 | 0 |

No moving frames were hidden. The higher minimum mainly shifted time from command recording
to waiting in the FIFO. For the next power and thermal assessment compare 1200 and 1608 MHz
with representative logger and instrument load. The live board retains its original 408 MHz
minimum. No display watchdog or guidance validity interval was relaxed.

On stock clocks the separate nine-site tour on 07a6c834 presented the initial plate in 320 ms
cold and 301 ms warm, and the complete paged preview in 4.682 s and 4.096 s. All 12,980 moving
receipts were paged with complete native tile footprints. The maximum moving solve took 16.649 ms.
There were no moving preview gaps or missed visible refreshes. This workload does not expose
the same footprint or solver stress as the five-site trial.

### Pixel audit of the compact live profile

On 07a6c834 the diagnostic run omitted the airspace walls and read every sixtieth receipt.
The 3568 moving frames were paged and 297 had incomplete native tile footprints. The 54
samples of moving frames with full tile footprints had 30,937,678 direct terrain pixels.
The five sampled moving frames with incomplete tile footprints had another 2,601,038.
Neither group contained an inherited or unknown terrain tag. The 22 settling samples included
12,024,870 direct and 964,409 inherited pixels, with no unknown tags. Readback lost 48 visible
refreshes. This diagnostic cannot establish ordinary cadence, visibility between samples or
the adequacy of the source resolution. It reproduced the first moving frame without a request
described in the [replay handoff investigation](glide-engine.md#first-moving-release-on-aefd137d).

## Integrated display measurements on aefd137d

The RK3588 used the [same assets and targeted cold procedure](#cold-acquisition-and-storage-sensitivity)
as the preceding candidate. The launcher used the compact 65-post visual profile, GDAL reads,
four imported buffers, post-acquisition pose sampling and the native 1200 by 1920 supervised
display. CPU policy6 retained its 408 MHz minimum. These are engineering trials with local data
and simulated inputs. No operator observation of pixels or panel response accompanied the timing.

| Stress pair | Plate cold / warm, ms | Paged with preview cold / warm, ms | Moving previews absent cold / warm |
| --- | ---: | ---: | ---: |
| 1 | 381.001 / 276.149 | 5042.064 / 4021.641 | 0 / 1 |
| 2 | 374.645 / 325.388 | 4719.407 / 4037.594 | 0 / 0 |
| 3 | 384.796 / 308.736 | 4712.936 / 4237.335 | 0 / 0 |

The first cold acquisition exceeded five seconds by 42.064 ms. Device counters on mmcblk0
sampled at about 50 ms intervals around activation and the first paged presentation show
327.2, 319.1 and 318.0 MiB of reads and 4808, 4468 and 4460 ms of busy time over the three
cold acquisitions. Window endpoints were within 17 ms of the corresponding markers.
The first interval recorded no written sectors. Concurrent writes can still make earlier
storage stalls worse, but eliminating them alone cannot guarantee this timing. Device-wide
reads include other processes. The opening plate is static and lacks live guidance.

All 21,635 moving receipts had paged terrain and chart content. Zero inherited moving frames,
hidden frames, terrain load failures, withdrawals and skipped visible refreshes were recorded.
Peak reported scene RSS was 2643.9 MiB. The longest within-site interval between paged moving
receipts was 16.821 ms. There were 1801 receipts with incomplete native tile footprints.
The [glide check](glide-engine.md#first-moving-release-on-aefd137d) found one missing preview.
The surrounding valid receipts were **33.350 ms apart**, exceeding 1/30 s. The display kept
scanning out new frames throughout. A paged frame alone cannot verify full content continuity.

| Moving stage, ms | Median | p95 | p99 | Maximum |
| --- | ---: | ---: | ---: | ---: |
| Loop start to pose sample | 9.181 | 12.053 | 12.673 | 17.031 |
| Sample to submission | 7.209 | 15.301 | 18.761 | 25.611 |
| Submission to Vulkan signal | 10.810 | 15.851 | 19.800 | 28.717 |
| Signal to FIFO ready | 14.138 | 19.400 | 20.782 | 23.961 |
| Ready to supervisor send | 0.001 | 0.002 | 0.003 | 0.055 |
| Send to KMS latch | 16.340 | 16.555 | 16.604 | 16.759 |
| Sample to latch, measured directly | 49.574 | 49.842 | 49.888 | 49.987 |

Values use nearest ranks on pooled receipts after matching the frame sequence and sample
clock. Stage percentiles cannot be added. The maximum scene iteration was 37.005 ms.
The four-image queue absorbed this variability in these runs. Retain the independent
[queue-depth comparison](#input-phase-and-supervised-scanout).

The nine-site tour presented its opening plate in 359.430 ms cold and 324.735 ms warm.
The first paged scene with a preview followed at 4720.846 and 4186.784 ms from activation.
All 12,979 moving receipts were visible, paged, accompanied by a preview and had complete
native tile footprints. Maximum interval between paged receipts during motion was 16.854 ms.
No visible refreshes were missed. Sample to latch was 49.569 ms median, 49.837 ms p95,
49.891 ms p99 and 49.998 ms maximum. The 879 completed moving solves took at most 22.001 ms.
Maximum preview age was 299.513 ms. Peak scene RSS was 2726.9 MiB. The tour and stress
cases differ in solver workload and footprint coverage. Keep the results separate.

The final diagnostic used the same every-sixtieth receipt method with the airspace walls
removed. The 54 moving samples with complete tile footprints had 30,912,326 direct pixels.
The five moving samples with partial footprints had 2,596,636 direct pixels. Neither group
had any inherited or unknown terrain tags. The 22 settling samples had 11,731,626 direct and
1,240,509 inherited pixels, without unknown tags. All 3569 moving frames were paged and
297 had partial native footprints. Readback cost 43 visible refreshes. A lake preview
withdrawal coincided with state 229, acquired after 33.643 ms when the publication was
still pending. It returned at 34.906 ms. This separate diagnostic does not establish
unsampled pixel quality or source eligibility for glide clearance.

### Local verification of the display candidate

Full local CI run `full.iJmZAe5e` compared aefd137d with 596fb3e9. The review export checked
352 records. Both Release and instrumented AArch64 CTest under QEMU passed 324,522 assertions
in 184 cases, skipping the Vulkan NodePager traversal. The native run passed 324,534 assertions
in 184 cases including that traversal. The display build succeeded. Clang Static Analyzer,
clang-tidy and Cppcheck each processed 137 units with no new High or Critical findings under
the configured gate. No hosted job ran. Emulated suite coverage was 13,017 of 28,117 lines
(46.3%), 2266 of 4183 functions (54.2%) and 12,649 of 48,178 branches (26.3%). Temporary
numerical, concurrency, pager and replay probes remain separate from this coverage.

The installed ABI 79 release library had SHA-256
`cc465a580cfa9a779a87497a80fb2b8a0b92a40ff0f6b0b45a214f166ac3ba8c`
and the benchmark executable had SHA-256
`cbaaa9ed3dee5ef0faa8965a4bc8a5640275dbc3718c1caeaf7351a23bd1b261`.
The monitor from a493d0d9 runs outside this build. A temporary report fixture accepted the
complete series and rejected truncation, a skipped slot, a failed read, PID reuse, a changed
service invocation, a restart and a delayed sample. These checks cover sampled continuity.

### Repeated tour graphics allocation on 9514d8bf

The first service observation on aefd137d kept 1400 terrain and 400 chart tiles as retention
targets. After about three minutes the Mali driver reported 266,084 pages for the benchmark
context. At 4096 bytes per page this is **1039.39 MiB**, over the 1024 MiB graphics allocation
even before reconciling shared buffers. Four rockchipdrm exports were 9,216,000 bytes each.
Do not add them without proving which allocations overlap. Stopping this observation after
15 samples preserved the partial record. The display had no missed refreshes through the last
status check before replacement.

The failure concerns RKY-RT-013, RKY-RT-019, RKY-RT-020, SYS-RES-01, RKY-V-17 and RKY-V-27.
Unbounded graphics demand can interfere with other views and alert ownership. Earlier eviction
can expose terrain gaps, slower publication or a new storage bottleneck. Retain the existing
[pool limits](platform-budget.md) and repeat the service measurement and both paging workloads.
9514d8bf changes the supervised launcher's fixed visual retention targets to **1024 terrain
and 256 chart tiles**. The C++ binaries, map assets, visual grid, forecast workers, native DEM,
decoded cartography, source window, safety height and validity limits stay unchanged. These
are eviction thresholds. Active sibling groups, in-flight work, driver arenas and retained
Vulkan allocations can exceed the target. Treat the observed high water as evidence for one
workload. An enforceable reservation and independent resource accounting remain open.

The second full local run `full.55xn6BeN` checked 9514d8bf against 596fb3e9. The 352-record
review, emulated CTest results and static analysis gate matched the previous run. The same
Vulkan check remained unavailable under QEMU. The three analyzers each ran on 137 units.
There were no newly gated High or Critical findings. The instrumented run measured 13,014
of 28,117 lines, 2266 of 4183 functions and 12,642 of 48,178 branches. The installed launcher,
runtime binaries, font and workloads matched the build. The test binary and library matched
the hashes from the native 184-case run. The launcher change required new display measurements.

### Continuous native tour on 9514d8bf

The two-hour trial used the production service path for the demo, portrait panel, automatic
opening chart selection and original CPU policy. The unprivileged monitor started about
13 seconds after service launch. It completed all 481 scheduled observations 15 seconds
apart with the same six process identities, zero read errors, zero systemd restarts and
zero sampled proportional swap. Median probe duration was 123.45 ms, maximum 159.65 ms,
on a separate low-priority process pinned to CPU 1. Its overhead is part of the trial.

| MiB unless specified | Median minutes 5 to 15 | Median final 10 minutes | Highest observed |
| --- | ---: | ---: | ---: |
| Scene RSS | 2266.97 | 2311.24 | 2349.51 |
| Scene PSS | 1482.07 | 1527.17 | 1564.62 |
| Scene anonymous PSS | 1217.77 | 1259.30 | 1260.33 |
| Scene file PSS | 267.86 | 267.88 | 305.65 |
| Service PSS | 1576.40 | 1621.64 | 1659.09 |
| Service cgroup charge | 1335.38 | 1376.93 | 1378.21 |
| System DMA-BUF exports | 35.16 | 35.16 | 35.16 |
| SoC temperature in degrees Celsius | 44.38 | 44.38 | 48.08 |

The scene kernel RSS high water was 2355.64 MiB. The group charge peak was 1378.89 MiB.
The scene had 21 threads and 46 to 48 open descriptors. The four system DMA-BUF exports
were each 9,216,000 bytes. Across 247 Mali readings, nominally every 30 seconds with
additional spot checks, the largest benchmark allocation was 200,020 pages (781.33 MiB)
and the last was 774.78 MiB. The earlier overrun was absent in this sample. File pages
were already warm before activation. Page charging across cgroups, driver mappings and
buffer ownership preclude a verified total from these counters.

The early and final median anonymous PSS differed by 41.53 MiB in the scene. The other
five processes had stable ten-minute medians. From minutes 60 to 70 through the final
ten minutes the scene median increased by 1.78 MiB. The growth slowed but was not traced
to individual owners. Preserve a longer allocator and resource retirement investigation
before claiming bounded steady-state operation.

The matching service journal covered 7261.27 seconds including startup and a short period
after sampling. From the first all-visible status to the last it reported 435,948 scene
flips in 435,953 refresh intervals. All 14,064 periodic reports after availability retained
all four planes. There were no reported faults or scene replacements. All 9926 sampled
moving states reported both views paged. The 179 partial reports were stationary. The
journal samples every 0.5 seconds and does not track glide validity on each frame.

The cumulative missed-refresh count rose five times by one. In three of those reporting
intervals the GUI, instrument and alert flip counts also advanced one less than the vblank
count. In two, only the scene fell behind. One interval had moving samples at both ends.
These counts cannot identify a precise blocking stage or the time between complete frames.
The final increment occurred about 2213 seconds after the initial status. Future tracing
should retain the surrounding per-frame readiness, send, commit and latch times for each
plane without continuous readback. The run did not demonstrate uninterrupted 60 Hz
presentation, optical performance or formal compliance.

### Paging checks after reducing retention

The installed 9514d8bf release repeated a targeted cold and warm five-site stress pair after
the continuous tour. The plate appeared at 375.253 and 296.459 ms. The paged composite with
preview appeared at 4636.783 and 4158.477 ms. All 7212 moving receipts were visible and paged.
The longest within-site interval between paged receipts was 16.846 ms. There were 600 partial
native footprints, no inherited moving frames and no skipped moving refreshes. Sample to
latch measured 49.596 ms median, 49.849 ms p95, 49.887 ms p99 and 49.982 ms maximum.
Peak scene RSS was 2235.89 MiB. Maximum preview age at latch was 332.724 ms.

In the cold run, stationary lake record 3014 missed one refresh. The preceding receipt was
33.310 ms earlier. Pose sample to submission took 34.306 ms including 16.809 ms in the camera
step and 14.899 ms in command recording. Submission to signal took 13.996 ms and sample to
latch took 66.088 ms. The new snapshot's state 206 solve ran concurrently and returned after
30.258 ms. The trace cannot attribute waiting inside the camera step to one dependency.
One solve was cancelled during the Saentis to Zurich discontinuity.

Of 487 completed moving solves, six exceeded 33 ms and included clock samples below 1008 MHz.
Two warm receipts withdrew a pending preview. At Saentis state 121 was checked 40.858 ms
after capture and returned at 45.992 ms. At the lake state 241 was checked at 34.644 ms
and returned at 39.807 ms. In both cases the next draw used the new result. Intervals between
receipts carrying a valid preview across these gaps were 33.291 and 33.296 ms. The missing
previews remain availability failures despite the terrain and chart being paged.

The installed nine-site tour pair presented the opening plate at 362.685 and 333.746 ms.
The first paged scene with preview followed at 4674.146 and 4312.284 ms from activation.
All 12,980 moving receipts had paged terrain and chart, full native footprints and an
accepted preview. The longest interval between paged receipts during motion was 16.824 ms.
Neither run missed a visible refresh. Median sample to latch was 49.578 ms, p95 49.840 ms,
p99 49.892 ms and maximum 49.987 ms. All 880 completed moving solves returned within
22.428 ms. Maximum preview age at the latch was 299.590 ms and peak scene RSS 2282.81 MiB.
These shorter traces capture each frame. Keep the two-hour journal as separate evidence.

A final warm stress comparison used the same installed release with the temporary 1608 MHz
policy6 minimum. The initial plate and complete composite appeared at 325.114 and 4220.437 ms.
All 3606 moving receipts were paged with a preview. There were no missed visible refreshes.
The 244 completed moving solves took 5.494 ms median, 20.777 ms p95, 21.721 ms p99 and
27.431 ms maximum. Sample to latch was 49.647 ms median and 49.923 ms maximum. A single
warm comparison cannot establish a guaranteed bound or an acceptable power envelope.
The original 408 MHz minimum was restored and checked with the nine-site service active.

The local devcontainer retains the two-hour samples, GPU page counts, service journal,
runtime hashes, frame and receipt traces, release logs and summary scripts under
`~/.cache/rocky-radxa/ci/full.55xn6BeN/hardware`. Its `manifest.sha256` verified after collection.
The previous configuration and three-generation fault exercise are in
`~/.cache/rocky-radxa/ci/full.iJmZAe5e/hardware`. These directories are local, disposable
engineering evidence. Preserve them externally under configuration control before using them
for an independent review.

### Anonymous memory investigation on 9514d8bf

The [original two-hour observation](#continuous-native-tour-on-9514d8bf) recorded a
41.53 MiB difference in median scene anonymous PSS. Service anonymous memory increased
by 41.53 MiB over the same windows. File PSS changed by 0.02 MiB. The increase persisted
when comparing the same sites. Between minutes 56.75 and 57.75 the cgroup's anonymous
charge rose by about 24 MiB. Later decreases of 13 to 18 MiB and subsequent refills show
that a difference between two medians is not a continuous allocation rate. That trace has
no allocation stacks. Exact attribution of its individual pages is no longer possible.

On the running unmodified release, a further 4.75 MiB rise occurred between two process
mapping snapshots 97 seconds apart. One glibc worker heap gained 4 MiB of resident pages
without changing its mapped size. A second grew by 0.75 MiB. Other categories, including
the main heap, stacks and the large direct mappings, held constant in those samples.

#### Diagnostic method

Keep the same board, source packages, fixed launcher thresholds and nine-site workload.
Use a separate diagnostic executable with the CI release library and the existing supervisor.
These probes alter scheduling and are unsuitable for timing acceptance. They were temporary
and do not run in the installed service. The service and other producers retain their original
binaries. No change to SYS-RES-01, RKY-RT-013/019/020, RKY-V-17/27 or the D08 allocations follows.

- At the end of each 17 second leg, before changing site, record glibc 2.36 `mallinfo2`,
  per-arena `malloc_info`, process RssAnon, resident terrain and chart tiles, DEM residency,
  cartography charge and retained geometry. A separate reader samples anonymous pages in
  each `smaps` range after observing each leg marker. Range snapshots lag the boundary.
- Compare complete nine-leg cycles and the same leg in later cycles. The allocator's
  arena total splits into allocated and free bytes. Allocated bytes can include internal
  caching, bookkeeping and unused capacity inside objects. A large direct mapping counts
  separately from arenas. Only faulted pages appear in the resident measurements.
- For call-site attribution, sample ordinary and aligned allocation requests of at least
  64 KiB that advance the highest address observed within a 64 MiB heap range. Resolve the
  stacks using the matching AArch64 symbols. Intersect their page ranges with independently
  observed extensions of the non-main heap mappings. Count a page once. This identifies
  a request that used the extension, without establishing which object later occupied it.
  Reuse, decommitted pages inside a mapping and unsampled calls limit coverage.

#### A direct test of allocator retention

At leg 19 in a disposable diagnostic run, `malloc_trim(0)` reduced RssAnon from 1,254,340
to 930,112 KiB, a reduction of **316.63 MiB**. Bytes marked allocated in the arenas changed
by just 2768 bytes. The release covered free space accumulated since startup, including
space already present in the early window. The release alone cannot quantify a leak.
The call took 49.528 ms and the controller missed two refreshes around it. RssAnon was back
to 1,066,212 KiB by the next leg. Keep heap trimming out of the frame path.

#### Allocation paths

Across the ten-tour diagnostic using C and C++ allocation stacks, compare the Inn Valley
at the end of tours two and ten. Anonymous RSS rose by 24.31 MiB. Arena capacity grew by
16.36 MiB, of which 14.65 MiB was additional free space and 1.70 MiB was additional allocated
space. Of the 16.36 MiB extension observed in worker mappings, traces covered 12.61 MiB of
GDAL height reads and 3.00 MiB of decoded chart images, leaving 0.75 MiB unattributed.
An additional mapping of 16.004 MiB appeared with about 8 MiB resident. An independent
aligned allocation replay identified the same size and residency pattern in VSG.

- [GDAL elevation reads](../../../src/rocky/GDALElevationLayer.cpp) call
  `GDAL_detail::Driver::createHeightfield`. GeoTIFF RasterIO requests a locked raster block.
  `GDALRasterBlock::Internalize` obtains **256 KiB** through `VSIMallocAligned` on terrain
  workers. The [shared GDAL cache](../../../src/rocky/Context.cpp) limits active block data
  to 40 MiB. Blocks allocated on different threads can leave reusable space in several
  glibc arenas when evicted. The cache limit does not constrain that free space.
- The [MBTiles driver](../../../src/rocky/MBTiles.cpp) passes compressed data to the
  [VSG reader](../../../src/rocky/vsg/VSGContext.cpp). After decoding,
  [makeImageFromVSG](../../../src/rocky/vsg/VSGUtils.h) allocates and copies the pixels into
  a Rocky image. The cartography worker extended its heap with **1 MiB** image allocations.
  The decoded cache charge limits retained entries and excludes allocator slack.
- VSG's CPU-side `IntrusiveAllocator::MemoryBlock` requests **16 MiB** aligned blocks.
  Mapping and faulting pages are different operations. Several corresponding 16,388 KiB
  mappings reached about 8192 KiB resident. Callers included PNG decoding, projected texture
  setup and terrain geometry. These allocations are separate from Mali device accounting.

#### Repeated tour with aligned allocations traced

A separate 25-tour run took about 64 minutes. The probe recorded large aligned requests
from startup and collected ordinary allocation stacks after the first 125 seconds. The
scene watchdog rejected an expired sample during tracing and recovered about 1.13 seconds
later. There was no process replacement. The diagnostic timing includes stack collection
and cannot be used to assess the display deadline.

Use the end of legs 18 and 225, both Inn Valley, separated by 3521.66 seconds. Both
observations had 1082 terrain tiles and 253 chart tiles. A second comparison averages
four complete cycles per window, legs 19 through 54 and 190 through 225, so each site
has the same weight. These are measurements from a new run. The earlier 24 MiB step did
not repeat at minute 57.

| Metric, MiB | Leg 18 | Leg 225 | Mean legs 19 to 54 | Mean legs 190 to 225 |
| --- | ---: | ---: | ---: | ---: |
| Scene RssAnon | 1225.48 | 1252.20 | 1236.71 | 1250.71 |
| glibc arena bytes | 905.21 | 930.27 | 914.82 | 928.80 |
| Allocated within arenas | 580.71 | 583.12 | 575.98 | 576.67 |
| Free within arenas | 324.49 | 347.15 | 338.84 | 352.13 |
| Native DEM resident | 255.99 | 255.99 | 255.99 | 255.99 |
| Cartography charge | 255.99 | 255.98 | 255.63 | 255.70 |

At the two endpoints, **22.66 of the 25.06 MiB arena growth was free**. Across the two
four-cycle windows the mean arena difference was 13.98 MiB, of which 13.29 MiB was
free and 0.69 MiB was allocated. The GDAL raster cache used 39.78 to 39.99 MiB throughout
the endpoint interval. Free bytes need not all be resident or fragmented. The resident
native analysis DEM and retained geometry were stable.
Direct glibc mappings stayed at 367.68 MiB over the interval.

The mapping reader sampled 0.14 to 0.68 seconds after each marker. The worker heap ranges
grew by 23.06 MiB in total. **22.93 MiB of those new pages** overlapped recorded extensions
from 256 KiB GDAL raster blocks requested by terrain workers through
[createHeightfield](../../../src/rocky/GDALElevationLayer.cpp). The trace recorded 95
such requests advancing the observed address frontier in this interval. That is a count
of sampled extensions, excluding repeated reuse. Overall, worker heap residency rose by
24.94 MiB, including 2 MiB in an existing range. The main heap, large anonymous mappings,
stack and other mapping groups showed no net increase at the two mapping snapshots.
The process RssAnon difference was 26.73 MiB at the leg markers. Retain the discrepancy
between independently timed snapshots. Overlap with an allocation stack and membership
in the free list describe different properties of the same memory and cannot be added.

The strongest reproduced mechanism is retention of free space across worker heaps during
visual elevation reads. Chart decoding and VSG block allocation also changed residency
in other runs. These results explain a mechanism for growth without demonstrating that
every byte of the original 41.53 MiB had the same owner. They neither exclude a smaller
leak nor establish a worst-case memory bound.

For the next allocation trial, quantify per-worker demand for aligned raster blocks and
keep a separate budget for decoder scratch and image copies. Test bounded reuse under
concurrent foreground and forecast reads. Check the original terrain and chart readiness,
maximum frame time, ownership after eviction and fixed host reserve. Do not raise cache
limits or periodically trim worker heaps on the display path to address this observation.
The local devcontainer archive `~/.cache/rocky-radxa/ci/full.55xn6BeN/anon-review` holds
the diagnostic executables, measurements, analysis and checksums outside the source tree.

### Fixed visual raster storage on 01790278

The [Radxa panel launcher](../../../build/rocky-benchmark/supervisor/run-tour.sh) selects
`--fixed-raster-pools`. Set `ROCKY_FIXED_RASTER_POOLS=0` for the legacy control. The caller installs
one process-wide provider before opening datasets. The pinned GDAL overlay routes allocation,
destruction and eviction of raster block payloads to it. Same-size transfers within GDAL keep
their existing slot. A failed acquisition unlinks the block under GDAL's cache lock and reverses
the charge. Rocky checks the worker's failure count when sampling so a denied allocation cannot
silently publish a partial heightfield as ordinary nodata. The tested configuration uses synchronous
GDAL reads on each Rocky worker. Recheck error propagation before enabling nested GDAL parallelism.

The regular [MBTiles path](../../../src/rocky/MBTiles.cpp) copies a recognized PNG into a fixed
input slot while SQLite owns the source. It releases the statement and driver lock before
[decoding](../../../src/rocky/PooledPNG.h). Libpng and zlib draw scratch from a per-decode arena.
The transform writes straight-alpha RGBA8, sRGB-tagged, bottom row first, into the final slot.
This matches the default replay interpretation. Non-PNG formats, outer compression and custom
reader overrides are outside the evaluated profile. The profile does not apply custom color overrides.
Only the visual elevation and chart paths change. The native DEM, clearance, reachability and
route inputs are unchanged.

[Image](../../../src/rocky/Image.h) and [VSG](../../../src/rocky/vsg/VSGUtils.h) share the lease.
Cache eviction drops one reference. A view, VSG array or outstanding weak owner can still pin
the slot. A caller explicitly requesting raw ownership receives an independent copy. Rebuild all
consumers against ABI 80. The [provider](../../../src/rocky/RasterPools.cpp) uses preallocated
64-byte aligned backing, a LIFO index stack per size class and a short mutex per stack. It never
resizes. The shared owner occupies the same allocation as the slot. There is no global allocator
override, timed trim or fallback allocation for a rejected slot. The callback table and storage
remain valid through process teardown.

| Class | Payload per slot | Slots | Reserved payload, MiB |
| --- | ---: | ---: | ---: |
| Byte raster band | 64 KiB | 768 | 48 |
| Float raster band | 256 KiB | 192 | 48 |
| 256-square RGBA | 256 KiB | 1088 | 272 |
| 512-square RGBA | 1 MiB | 288 | 288 |
| Encoded PNG | 2 MiB | 12 | 24 |
| Decoder scratch | 2 MiB | 12 | 24 |

The AArch64 report contains 738,577,936 reserved bytes including slot padding, control space
and pool metadata. Allocator headers and mapping alignment are additional. Linux faults data
pages on first use. Peak occupancy bounds the distinct slots issued within each class. It does
not measure resident pages. The 40 MiB GDAL cache policy remains in effect. The two band
classes can independently accommodate the byte limit plus pinned and in-flight work.
Count GDAL same-size transfers separately from provider acquisitions when interpreting reuse.

The first 128 MiB small-tile class stalled at 512 homogeneous entries. A new tile must decode
before cache admission can evict the oldest entry. Each image class now covers the entire
256 MiB panel cache plus 64 small or 32 large slots. The benchmark rejects a larger cache with
this switch. This bound assumes one shared cache. Independent cache instances and arbitrary
retention by clients can exhaust it. The resulting failure is recorded and the tile withheld.
The replay summary rejects exhaustion, unsupported requests, PNG errors and invalid returns.

For [D08-R1](platform-budget.md#physical-memory) reserve 256 MiB for cache entries and up to
256 MiB for additional raster backing in the 512 MiB cartography allocation. The remaining
304 MiB of image capacity, 96 MiB of GDAL storage and 48 MiB of decoder workspaces leave
under 64 MiB in transient work after pool metadata. This conservative reservation includes the
possibility that the cache holds entirely different data. Count a shared retained page only
once when reconciling actual residency. Pinned evictions, other staging, GDAL window vectors,
SQLite, VSG allocations and driver backing still need integrated accounting. The trial does
not demonstrate RKY-RT-013, RKY-RT-019 or RKY-RT-020. Preserve the separate native DEM and
instrument reservations and revisit the allocation before increasing any limits.

#### Focused checks

Temporary AArch64 probes compared every decoded pixel against the pinned stb reader on
18 generated PNGs and 131 installed chart tiles. The generated inputs covered both tile
sizes, grayscale, alpha, palette transparency, RGB, 16-bit samples and Adam7. Truncation
and damaged header CRCs were rejected. VSG wrapping, ownership transfer, views, raw copies,
alignment, capacity plus one and 24,000 concurrent lease iterations passed. Separate 2,300-tile
traces evicted 1,279 small and 2,045 large entries through the real cartography cache.
With all 768 byte or 192 float blocks pinned and a concurrent flusher, 20 acquisitions
per class failed without changing GDAL's charge. Release and retry succeeded. Closing the
dataset cleared the charge and returned all slots. An unsupported block size failed cleanly.
These are developer checks for RKY-V-17 and RKY-V-27. They do not qualify arbitrary inputs,
asynchronous errors, every resampler or terrain completeness under RKY-V-33.

#### Physical display comparison

Release 01790278 ran on the RK3588 with its original clock policy, 1200 by 1920 native panel,
four scene buffers and the same compact overview, cache limits, opening plates and routes as
9514d8bf. Cold runs evicted the selected package files with file-specific advice. They were
not power cycles. The warm control used the same ABI 80 binary with the switch disabled.
Times start at activation. The composite column uses the first paged scene with a preview.

| Workload | Opening chart, ms | Composite, ms | Moving receipts | Scene peak RSS, MiB |
| --- | ---: | ---: | ---: | ---: |
| Stress cold | 423.365 | 4684.877 | 3605 | 2016.58 |
| Stress warm | 332.572 | 4128.006 | 3606 | 2039.74 |
| Nine-site tour cold | 369.076 | 4730.505 | 6489 | 2093.34 |
| Nine-site tour warm | 285.484 | 4264.034 | 6490 | 2113.06 |
| Nine-site tour warm, pools disabled | 326.341 | 4171.715 | 6490 | 2219.78 |

The warm matched difference was 106.72 MiB less peak RSS and 92.319 ms later composite
readiness with pools. A single pair cannot separate cache order and platform variation from
runtime changes. The preceding 9514d8bf stress peaks were 2204.98 and 2235.89 MiB. Its
tour peaks were 2248.66 and 2282.81 MiB. These historic controls used a different binary.

All four pooled captures had paged chart and visual terrain, no inherited geometry or failed
loads during motion, no withdrawals, no missing previews and no missed visible refreshes.
Maximum within-site intervals were 16.835 ms for stress and 16.825 ms for the tour. The
corresponding p99 sample-to-latch times were 49.885 and 49.889 ms. Native coverage was
incomplete on 600 of 7,211 stress receipts and complete on all 12,979 moving tour receipts.
Keep the 600 observations in coverage review even though visual paging completed.

All 879 completed moving tour solves returned within 17.857 ms. Of 487 stress solves, the
warm Saentis states 118 and 121 took 33.135 and 41.702 ms. Both windows included a 408 MHz
clock sample. The 33 ms handoff interval remains an open timing issue. The preview was
present at each observed latch. That observation does not guarantee future continuity.

Across the four captures, peaks by class were 450 byte blocks, 153 float blocks, 108 small
and 265 large decoded images and five simultaneous leases each for input and scratch.
No exhausted classes, unsupported sizes, invalid releases or failed decodes were reported.
The counters exclude GDAL transfers that need no new allocation. All five reports passed
the summary reader. Separate mutations of six failure or accounting fields were rejected.

#### Local checks and scope

The release and coverage suites each passed 184 cases and 324,522 assertions in QEMU.
Both skipped Vulkan traversal. The board passed 184 cases and 324,534 assertions including
that path. The default instrumented suite covered 45.8% of engine lines, 53.4% of functions
and 26.1% of branches. It runs with the profile disabled. The temporary probes above are
outside those counts. Clang Static Analyzer, clang-tidy and Cppcheck each processed 138
translation units with no new High or Critical finding against the existing baseline.
Review the lower-severity findings on pointer casts, index arithmetic and the libpng error
boundary before qualification. The custom libpng reader places the jump target inside the
decode function and all owning C++ objects in its caller.

The local full run started with the changes in the worktree on b4952979. Input checks matched
after the code was committed through 01790278. The installed library SHA-256 was
`d8830bcb2e924d1f5a07ee7f5904c340dd9030bd73504d541584e370c2557212`. The benchmark was
`a5a2a383b29e65f63f933ce52c6ba7298a0adde06ce8ff48a0231a92a9c8ffe6`.
The devcontainer retains local engineering reports in
`~/.cache/rocky-radxa/ci/full.Bbq9z0Gc/hardware`. These checks do not qualify the platform
or establish an operational memory bound.

#### Two-hour comparison on 01790278

The same native nine-site service ran with warm files and the original CPU policy.
The [earlier run](#continuous-native-tour-on-9514d8bf) used the same monitor and windows.
All 481 samples at 15-second intervals completed across 7,200 s, with the same six process
identities, zero sampling errors, no restart and zero observed proportional swap. The scene
had 21 threads and 45 to 48 descriptors. Two additional low-priority samplers collected
238 anonymous mapping snapshots about 30 s apart and 471 status readings 15 s apart.
The different measurement overhead and run-to-run variation limit causal comparisons.

| MiB | Median minutes 5 to 15 | Median final 10 minutes | Change |
| --- | ---: | ---: | ---: |
| Scene anonymous PSS on 9514d8bf | 1217.77 | 1259.30 | +41.53 |
| Scene anonymous PSS on 01790278 | 1050.36 | 1054.55 | +4.20 |
| Scene anonymous RSS from status | 1050.28 | 1054.23 | +3.96 |
| Scene anonymous pages from mappings | 1050.50 | 1054.55 | +4.05 |
| Scene RSS | 2097.22 | 2108.37 | +11.14 |
| Service PSS | 1413.71 | 1418.19 | +4.47 |
| Service cgroup charge | 1168.34 | 1172.34 | +4.00 |

Changes use unrounded samples. The anonymous PSS increase was 4.1953125 MiB, about 90% lower
than the prior observation. Several individual rollup readings were far below adjacent samples
in both runs. The independent anonymous RSS and mapping sums corroborate the median trend.
The kernel scene RSS high water was 2152.34 MiB, down from 2355.64 MiB. The cgroup charge peaked
at 1173.70 MiB. Four Mali spot readings reached 198,299 pages (774.61 MiB). Sparse GPU samples
cannot establish the graphics peak. Do not sum those pages and process RSS.

The mapping comparison locates **3,140 KiB** of the **4,144 KiB** difference in a single
unchanged 739,968 KiB virtual range. Its resident changes agree with first writes to reserved
slots. From the early median to the last window the byte-band peak rose from 451 to 456,
the float peak from 150 to 153 and large RGBA from 276 to 278. Five 64 KiB bands, three
256 KiB heights and two 1 MiB images account for 3,136 KiB of payload. These changes occurred
in matching increments near the corresponding leg reports. Adjacent allocations can share
a mapping, so the 4 KiB difference has no established owner. Worker arenas added 988 KiB
resident, the main heap 4 KiB and other large ranges 12 KiB. No further change in the
anonymous mapping totals appeared after the sample at about minute 85. This does not exclude
growth on longer or different routes.

The 425 leg checkpoints included 532,804 byte-band and 133,535 float acquisitions, with
2,887 small and 23,088 large RGBA leases. The final peaks were 456/768, 153/192, 108/1088
and 278/288 respectively. Peak input and scratch were each 5/12. The last new peak occurred
at leg 215. There were no denials, invalid releases or failed decodes. Only ten large image
slots remained at maximum occupancy. Recheck pinned lifetime before adding concurrent views.

The 7,237 s journal includes startup and a short period beyond the memory probe. From first
all-visible status to last, scene flips advanced 434,493 over 434,496 refreshes. The counter
rose once near 76.9 s and twice within one status interval near 6,131.1 s. The adjacent
instrument, alert and GUI counters kept pace. No cause can be assigned from half-second
status intervals. All 9,889 sampled motion states reported both views complete. Keep these
status observations distinct from per-frame evidence. The 82-file local hardware manifest
verified after collection. The previous ABI 79 release remains available for rollback.
