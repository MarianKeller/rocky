# Rocky flight demo implementation evidence

**2026-12-12 · Evaluation only.** This report records the executed portion of the
[implementation plan](demo-implementation-plan.md). The StrictDoc verification cases retain their planned
status until the corresponding evidence and installation requirements are reviewed.

## What runs

- The plan, inset scale, vector marks and flight chart borders use one Slughorn evaluator. The compiled
  B612 Regular library contains 592 glyph entries and five named shapes in 942,080 bytes of texture
  payload. The image hash is
  `71342c40e6e56d72f193759fd1aa56f2a9ffd362b148f218c67c94a8c533fb83`.
  The generator reproduced the same file byte for byte. All 728 Austria catalog features fit its
  codepoint repertoire. It rejects a missing glyph instead of changing an identifier.
- The benchmark can draw without the ImGui controls. Qt host composition and the airborne fault
  monitor remain integration work. The replay records paging and CPU timing. Independent present
  timing and the inventory of required visible content still need to accompany acceptance runs.
- The Inn Valley trial pack preserves a native Copernicus GLO-30 tile crop, the four quality masks
  and a separate ellipsoidal analysis pack. Geoid cross-checks at three points measured 48.70, 49.31
  and 50.20 m. Water is rendered using the WBM-derived coverage texture. The raw WBM had 45,421 lake
  and 11,208 river samples in the crop. Six 3D openAIP volumes were compiled from the same ellipsoidal
  DEM. Native masks remain available in the package. Analysis qualification and use of all quality
  masks at query time still need to be implemented.

## Reproduce

Build the Windows host tool using the repository wrappers. Open a shell with the staged dependencies.

```bat
build\configure.bat -DROCKY_BUILD_CHART_ATLAS_TOOL=ON
build\build.bat
call build\rocky_shell.bat
build\x64-windows\src\apps\rocky_benchmark\RelWithDebInfo\rocky_chart_atlas.exe ^
  data\fonts\b612\B612-Regular.ttf data\fonts\b612\B612-Regular.slugchart
```

The ARM build uses the bundled compiled atlas. For the board use matching installed PROJ and GDAL data
from the ARM build and the staged Mali X11 layer. The example uses paths to evaluation inputs.

```sh
python3 build/rocky-benchmark/prepare-copernicus.py source trial --pin pin.json \
  --bounds 11.08 47.05 11.94 47.64
python3 build/rocky-benchmark/run.py --install "$install" --map packs/austria-plan.map.json \
  --plan-replay --no-chart-ui --site austria --width 1920 --height 1080 \
  --seconds-per-leg 1 --replays 1 --map-ranges 35 14 --trace --mali-x11 --output "$out/austria"
python3 build/rocky-benchmark/run.py --install "$install" --map packs/trial/scene.json \
  --valley-dem packs/trial/terrain.dem --side-map packs/austria-plan.map.json \
  --airspace-pack packs/valley-walls.json --glide-inset --no-chart-ui --script-chart --shared-astar \
  --width 1920 --height 1080 --laps 100 --seconds-per-leg 1 \
  --dem-cache-mib 256 --cartography-cache-mib 512 --trace --mali-x11 --output "$out/soak"
```

The pin JSON includes `product`, `tile`, `tile_version` and `sha256` for `DEM.tif`, `WBM.tif`,
`EDM.tif`, `FLM.tif`, `HEM.tif`, `tile.xml` and `us_nga_egm08_25.tif`. The inputs were from the
[public GLO-30 tile][tile] and [PROJ EGM2008 grid][geoid]. The board has the validated output manifest.
The 24 km shared query region and the far synthetic view have different coverage needs. This single
tile is a controlled Inn Valley fixture. Regional seam and horizon coverage require larger packages.

## RK3588 results

Radxa CM5 IO, 16 GB, Mali-G610 proprietary driver release `g24p0-00eac0`, kernel `6.1.84-8-rk2410`,
resident local SD packages. The first attempted replay used the system PROJ database and was rejected.
The matching vcpkg database repaired that deployment. The session was initially locked. After unlock,
the X11 window manager placed the managed replay on DP-1. Window capture verified the scene, chart,
airspace and scale-only inset. The unmanaged window option supports an explicit 1920 × 1080 HDMI trial
at the primary origin, with its display mode restored after use.

| Run at 1920 × 1080 framebuffer | Result |
| --- | --- |
| Austrian chart, eight sites | Completed all eight. Application average 58.1–59.2 FPS, worst frame loop 56.072 ms. |
| 100/100 MiB, 15 s valley lap | 57.5 application FPS, p95 24.555 ms, worst 44.020 ms. |
| 256/512 MiB, 100 accelerated valley laps | 17,391 moving frames, 58.0 application FPS, p95 24.585 ms, worst 44.048 ms. |
| Work during accelerated laps | 1,177 radial estimates, 302 shared-window fixed-height A* reads, no reported overruns or trace drops. |
| Primary HDMI, 90 s valley lap | 58.4 application FPS, p95 22.946 ms, worst 60.007 ms, 3,523 of 5,434 scene paging-ready frames. |
| Process memory during accelerated laps | Highest sampled HWM 867,552 KiB, process VmSwap 0. Driver and compositor allocations are separate. |

The accelerated loop moves the aircraft around the same 9.07 km track every three seconds. It checks
repeatability and pressure on paging, without representing the nominal flight-speed soak. The render loop
continued through 100 laps. Terrain paging reported 38 ready frames out of 1,045 in the 100/100 MiB run
and zero out of 17,578 in the accelerated run. Last-frame counters included requests for children and
initial payload, as well as inherited and no-data samples. These counters do not constitute an independent
inventory. Both the worst frame loop interval and paging evidence preclude claiming the complete-frame
30 Hz target.

### Relief mesh comparison

Two matched run pairs at 256/512 MiB used the same 15 s route, framebuffer and managed window
placement. The new mesh shares vertices across adjoining rows. It retains the relief grid resolution,
clipping and triangle order. A transient oracle compared all generated triangles across 1,000 strip
patterns, including gaps and changing widths.

| Paired run | Chart preparation p95 | Chart record p95 | Whole frame loop p95 |
| --- | ---: | ---: | ---: |
| 1, control → shared vertices | 4.480 → 3.964 ms | 1.085 → 0.776 ms | 24.478 → 24.872 ms |
| 2, control → shared vertices | 4.466 → 3.968 ms | 1.084 → 0.701 ms | 26.906 → 25.764 ms |

Preparation improved by about 11%. Recording improved by 29–35%. Whole frame p95 varied across pairs.
Keep the geometry reuse. It cuts CPU work while preserving cells, and further work is required to meet
the worst-case deadline. The unmanaged HDMI replay verified the 1920 × 1080 window at desktop origin.
Its application loop averaged 57.2 FPS with p95 25.147 ms and worst 48.351 ms.

Artifacts on the board are under `~/.cache/rocky-sol-demo/results`, in `candidate-hdmi2`,
`relief-ab` and `final-hdmi`. They include raw frame counts, timings, viewport information and X11 window captures.
The local nominal-run PNG is in `%TEMP%/rocky-copernicus/radxa-final-hdmi.png`.

### Portrait valley tour

The connected HDMI ultrawide remained in its 3440 × 1440 mode. The X11 session was unlocked and a
desktop transform fitted a native 1200 × 1920 swapchain onto the monitor without clipping. The
portrait layout uses 1200 × 960 viewports for synthetic vision and the ICAO-style chart. The
scale-only glide inset overlays the chart. The two display modes remain under evaluation.

The [tour fixture](../../../build/rocky-benchmark/valley-tour.json) starts at Innsbruck airport and continues through
Inn Valley, Zillertal, Ötztal, Brenner/Wipptal, Salzach and the Fusch Valley in the Großglockner region. The
horizontal camera holds 500 m above the local ellipsoidal surface. Startup checks all 2,049 route
sample positions in each valley. The scene, concurrent fixed-height A* load and glide inset share
one mapped analysis pack and one 256 MiB native DEM cache. The cartographic data cache is separate
at 512 MiB. The tour pauses for five seconds at each valley transition and invalidates the previous
glide estimate before requesting work for the new site.

A six-tile GLO-30 mosaic spans 10.51°–12.998° E and 46.80°–47.69° N. Package preparation verifies
input hashes, one shared geoid, native pixel alignment, and source coverage before publishing.
Thirty sample comparisons confirmed that copying the mosaic preserved its input heights, including
points adjoining tile boundaries. The package keeps WBM, EDM, FLM and HEM. The analysis pack uses
the native ellipsoidal grid. The render rasters have nearest-sample overviews for distant detail
and coarse tile reads. The openAIP 3D package prepared 38 volumes and records the 33 excluded
boundaries with reasons. Airspace activation and limits with unresolved references remain separate
qualification issues.

The earlier six-site bounded portrait workload used two complete tours, 12 seconds per lap with scripted chart
interaction, swapchain tracing and the concurrent DEM reader. The original 60.007 ms landscape
outlier spent 49.473 ms inside VSG frame advance. In the first portrait run the 63.817 ms outlier
spent 56.928 ms acquiring its swapchain image, 0.036 ms polling X11 events, 2.884 ms updating the
scene, and 3.760 ms recording. This isolates most of the delay to image availability. The
on-device timing summaries retain these subphases for the five slowest motion frames at each site.
A separate instrumented X11 run caught a 64.361 ms Zillertal frame. The Mali image-to-X11 shared
memory copy took 50.338 ms, overlapping the full 35.02 ms wait for a free swapchain image. In that
run the longest measured GPU completion wait was 12.361 ms. Rocky also spent 19.802 ms recording
that frame. The evidence identifies the CPU-side X11 copy as the source of the acquisition stall
on the instrumented outlier.

| 1200 × 1920 workload | Moving frames | Average FPS | p99 frame loop | Worst frame loop |
| --- | ---: | ---: | ---: | ---: |
| Native rasters alone | 8,020 | 55.7 | 33.029 ms | 63.817 ms |
| Render overviews | 8,152 | 56.7 | 30.600 ms | 54.915 ms |
| Render overviews and original 1,400-tile cache | 8,195 | 57.0 | 29.785 ms | 47.179 ms |
| Render overviews and corrected 1,400-tile cache | 8,157 | 56.7 | 30.861 ms | 68.817 ms |
| Corrected cache with four synthetic terrain workers | 8,114 | 56.4 | 32.227 ms | 69.914 ms |
| Nine-lap scene-update profile with six workers | 6,116 | 56.7 | 31.790 ms | 65.703 ms |

Overviews eliminated 309 reads through GDAL's elevation point-sampling path in the control run.
Maximum terrain tile read and assembly fell from 4,057 ms to 87 ms. These are worker intervals.
Frames reporting synthetic terrain paging complete increased from 323 to 386. More coverage work
is needed before every moving frame has its requested detail. The original larger cache reduced
tail latency but left old terrain nodes and load state attached after eviction. Only 57 moving
frames reached paging completion with that cache, all in the first tour. Quad eviction now removes
the whole detached subtree from the registry and lets the parent request new children. With the
fix, 589 moving frames reached paging completion, including 314 during the second tour. The one
frame above 60 ms spent 53.790 ms in scene update and 9.070 ms acquiring the swapchain image.
Chart preparation used 1.430 ms during that update. Terrain jobs were concurrent, and the trace
did not isolate the remaining update time. The first frame includes Vulkan and shader initialization.
It took about 1.25 seconds on the board and is outside the motion figures.
The four-worker run increased paging-complete moving frames to 744, with two motion intervals
above 60 ms. Six workers had lower p99 and fewer outliers in this workload. The finer update
trace attributed 43.749 ms of the 65.703 ms frame to releasing deferred objects in the VSG
context. Acquisition took 17.310 ms in that frame. Another Ötztal frame reached 49.637 ms
with 43.743 ms in terrain pager updates. The X11 copy and deferred release are distinct
sources of outliers. The six-worker configuration still has occasional motion intervals
above 60 ms.

Run the portrait benchmark on the prepared X11 desktop.

```sh
python3 build/rocky-benchmark/run.py --install "$install" --map packs/tour/scene.json \
  --valley-dem packs/tour/terrain.dem --valley-tour build/rocky-benchmark/valley-tour.json \
  --side-map packs/austria-plan.map.json --airspace-pack packs/tour/valley-walls.json \
  --glide-inset --script-chart --shared-astar --mali-x11 --trace --inhibit-idle \
  --unmanaged-window --width 1200 --height 1920 --window-x 1693 --window-y 0 \
  --chart-pixels-per-mm 11.14 --seconds-per-leg 4 --laps 12 \
  --dem-cache-mib 256 --cartography-cache-mib 512 --tile-cache 1400 --output "$out/portrait-tour"
```

Run the X11 transform in the active display session to fit the window on the connected monitor pair.

```sh
xrandr --output HDMI-1 --scale-from 4587x1920 --pos 0x0 --output DP-1 --pos 4587x0
```

After stopping the demo, restore the usual desktop coordinates if needed.

```sh
xrandr --output HDMI-1 --scale 1x1 --pos 0x0 --output DP-1 --pos 3440x0
```

The continuous demo uses `rocky-valley-tour.service` in the board's signed-in user session. It
holds KDE's screen and power inhibitors and reports frame progress to a 20 s systemd watchdog.
It uses the corrected 1,400-tile cache, six synthetic terrain workers and 60 s laps. The chart
accepts input during the automated tour. Raw files and summaries are in
`~/.cache/rocky-sol-demo/results/portrait-tour-*`.

## Regression checks

- The existing suite passed all 146 cases on Windows and all 146 on the cross-built ARM binary through
  QEMU with its original shader sources and EGM96 grid. The initial physical-board suite run failed
  the EGM96 case and the two source-tree-only shader cases. The installed EGM96 grid restored the geoid
  case. All 144 portable cases passed on the physical board with the source-tree shader cases excluded.
  The rerun after the quad eviction fix passed the 146 Windows and 144 portable board cases.
  The portable run excludes the source-tree shader checks and the opt-in TLS fixture. Board rendering
  exercised chart and terrain shaders through Mali separately.
- A timing probe checked the original-capture expiry at 1999, 2000 and 2001 ms, rejected a computation
  delayed beyond expiry and checked the 200 ms end-to-end publication cutoff.
- The scalar speed solver matched an independent dense search across 60 wind and MacCready cases.
  The physical loss check excluded MacCready from sink. The fixed-height A* load is a cache workload.
  The path checker validated the D07 prescribed valley detour at 336.44 m arrival and rejected the
  direct ridge crossing, cable, coverage hole, larger turn radius and full barrier. A bounded route
  search recovered that detour on a supplied heading-aware graph using static loss and terrain bounds.
  The live graph generator, height-dependent wind, reachable-area solver and aircraft configuration
  interface still require integration. The static route and speed probes also passed on the Radxa CPU.
- The offline visibility evaluator was exercised for capture gaps, missing content, timestamp uncertainty
  and a two-refresh gap at 59.94 Hz. It consumes independent evidence. The available X11 captures
  establish window content at individual instants. Physical scanout intervals remain unmeasured.

### Independent observation format

`evaluate-visible.py` accepts a JSON manifest with integer `motion_start_ns`, `motion_end_ns`,
`timestamp_uncertainty_ns`, `dropped_observations`, boolean `validated_scanout_clock` and a
`required_by_pose` object mapping pose IDs to arrays of content IDs. The CSV requires `observation`,
`visible_ns`, `frame`, `pose` and a JSON array in `visible_content`. Identify visible content and
pose from the capture. Reserve contiguous observation sequence numbers including repeated displays.
Bracket the motion interval. Use common monotonic time and independently verified uncertainty.
Do not pass process CSV or assume unobserved content was present.

### Innsbruck airport and relief chart trial

The seven-site replay starts near LOWI with a 2,900 by 900 m radius orbit at 500 m AGL. The
openAIP fixture places the center inside the horizontal footprints of CTR LOWI D, TMA LOWI C
and TMA LOWI 1 D. This is a scripted graphics exercise. It makes no determination of airspace
entry, activation or flight authorization.

The [openAIP map reference](https://www.openaip.net/map#9.19/47.8085/9.7384) informed the restrained
outlines, runway axes, symbol casings and legibility over relief. Retain the D06 text angles and
ceiling-over-floor presentation. At 11.14 px/mm the target capitals are 39 px for ordinary names and
47 px for limits. The plan view uses the aircraft's true orbit tangent and geographic position, a
north arrow and a ground scale. ACT ? means activation unknown. Selecting a location queries all
enabled covering volumes, even when labels or scale filtering hide their geometry. The selection
panel still uses the demo controls. The legend, protected-item inventory, indication of every
suppressed essential, input timing and readability at pilot eye positions need separate validation.
This trial does not close RKY-MAP-002 through RKY-MAP-009 or RKY-MAP-013.

The Slughorn vertex shader now converts sRGB style values to linear light when Vulkan encodes the
target attachment. An X11 capture of opaque CTR lettering changed from RGB (108,136,183) to
(38,63,121), matching the day palette. This checks encoded values before physical display processing.

#### Reproducing the offline chart

Use the interactive OSM chart, its openAIP GeoJSON and the existing P1 native mosaic directory
containing DEM.tif, WBM.tif and manifest.json. The script uses inline Python dependencies.

```sh
uv run build/rocky-benchmark/prepare-chart-relief.py packs/austria-plan.map.json \
  copernicus-tour/mosaic --cache "$HOME/.cache/rocky-mapterhorn"
```

Select `--side-map packs/austria-plan.map.relief.json` with the matching MBTiles file and original
feature catalog. Keep the adjacent relief manifest with the pack. Preparation needs HTTP range
access even with cached terrain because it checks the archive revisions. Rendering is offline.
The original OSM package stays available. This derivative covers the seven replay corridors at
default range. Zooming or panning outside the prepared area can show the original flat base.
The interval legend describes pack coverage, independently of live pager completion.

- [Mapterhorn area extracts](https://mapterhorn.com/data-access/) supplied 1,976 z14 Terrarium
  tiles from 6-33-22 and 6-34-22, approximately 3.24 m grid spacing at 47.26° N. This is sample
  spacing in the delivered product. See [source credits](https://mapterhorn.com/attribution/).
  The script records archive ETags and tile SHA-256 values, averages 4 × 4 heights per chart
  texel and shades with a border before cropping. The board receives the shaded imagery.
- RKY-MAP-012 uses the manifest-checked Copernicus GLO-30 EGM2008 orthometric grid for 1,000 ft
  contours at 0.3048 m/ft. Contour interpolation excludes water and incomplete cells. The relief
  texture never supplies elevations to AGL, glide, A* or synthetic vision (RKY-DEM-009).
- Spacing alone cannot satisfy RKY-GEO-008 or RKY-GEO-009. The trial lacks independent source
  and datum checks, post-processing accuracy evidence, integrity assurance and maintenance evidence
  for a D04/D05 qualified mountain package. Do not assign operational terrain quality to the relief.
- All 14,343 sampled default viewport footprints were inside the 105 prepared z12 tiles. An
  initial transition to Fusch exposed flat parent tiles. The revised pack propagates matching
  quadrants into 64 z8–11 parents. A database comparison verified exactly the expected changed
  addresses and decoded the 169 output images. Remaining tile payloads matched the base.

#### Radxa replay with overview tiles

The HDMI window ran at 1200 × 1920 on Mali-G610 with one process. The accelerated run used
`--loop --laps 7 --seconds-per-leg 2` and the standard 5 s settle at each new location, with
chart UI, glide inset and concurrent A* enabled. The interactive loop resumed at 60 s per lap.
The accelerated run saved `~/.cache/rocky-sol-demo/results/chart-seven-final.csv` on the board.

| Measurement | Moving portion |
| --- | ---: |
| Samples | 2,349 of 4,218 |
| Mean process throughput | 56.0 fps |
| Frame wall time p99 / maximum | 33.95 / 54.475 ms |
| Chart paging complete | 2,148 frames |
| Both pagers complete | 47 frames |

The slowest moving frame occurred in Ötztal with 40.309 ms in update. Waiting for chart data
affected 156 frames and chart subdivision affected 163, with overlap. Every moving synthetic view
included some inherited elevation and at least one tile flagged for no-data. The flags describe
tiles and do not locate holes at the aircraft. Paging completion excludes those quality checks.
The accelerated lap test establishes neither 30 fully resolved frames per second nor physical
scanout timing. One concurrent search release was unavailable. The glide worker reported no
publication deadline misses.

## Remaining acceptance

Extend Copernicus coverage beyond the six-valley trial and run cross-border source-age trials.
Resolve visible essential paging at normal flight speed, then measure distinct complete scanout frames.
The full 8-inch panel evaluation, Qt integration, D03 independent failure injection, D07 route solver,
D08 total physical residency accounting and flight-use decisions remain open.

[geoid]: https://cdn.proj.org/us_nga_egm08_25.tif
[tile]: https://copernicus-dem-30m.s3.amazonaws.com/Copernicus_DSM_COG_10_N47_00_E011_00_DEM/Copernicus_DSM_COG_10_N47_00_E011_00_DEM.tif
