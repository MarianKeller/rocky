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
