# Rocky flight demo implementation evidence

**2026-12-14 · Evaluation only.** This report records the executed portion of the
[implementation plan](demo-implementation-plan.md). The StrictDoc verification cases retain their planned
status until the corresponding evidence and installation requirements are reviewed.

## Native RK3588 panel

The current evaluation runs on a portrait 1200 by 1920 HDMI panel. The historical Xorg and XI2
instructions below describe earlier measurements. Do not start an X server, compositor or desktop
session for the native service. A desktop Vulkan layer remains available to other applications.

The launcher owns the lifetime of the four producers. The supervisor owns DRM master and the KMS
commit. The scene uses a headless Vulkan surface and renders into the supervised DMA-BUF pool.
Qt renders its controls offscreen. The chart and Qt read the same dedicated touchscreen through
separate libinput path contexts. Gesture ownership is resolved at contact start. Loss or overflow
cancels the gesture. A missing USB device at startup delays input and is retried once a second.
Display initialization continues while input is unavailable. No seat-wide input grant is needed. Indirect library
dependencies in the platform Vulkan or VSG build can still include X client libraries.

Use the [local CI](local-ci.md) release and display builds. The following two checked-in files are
specific to the RK3588 evaluation installation with the WCH USB2IIC touch interface.

* [82-rocky-touch.rules](../../../build/rocky-benchmark/supervisor/82-rocky-touch.rules) gives the
  `rocky-touch` group access to the matching touchscreen. Create the system group before installing
  the rule under `/etc/udev/rules.d/`. Check the vendor, product, input class, by-id symlink and device
  permissions. Reload the rules and apply them to the selected device. Do not add the user to the
  general input group.
* [95-native-panel.conf](../../../build/rocky-benchmark/supervisor/95-native-panel.conf) overrides
  the existing `rocky-demo.service` in `/etc/systemd/system/rocky-demo.service.d/`. It grants the
  supplementary group only to the service. The account also needs the normal board graphics access.
  Keep the original service as a rollback option. Test the drop-in under `/run` before persisting it.
  Reload the unit definitions after a change. Removing just this override restores the prior service.

Use `/home/rock/.local/share/rocky-panel/` with a `current` symlink to a versioned release. Include
`bin`, `lib`, `panel/share/vulkan`, `share/rocky` with its B612 and evaluation assets, and the matching
`share/proj` and `share/gdal` data. Keep `terrain` and `chart` as siblings of the release symlink.
The [tour launcher](../../../build/rocky-benchmark/supervisor/run-tour.sh) selects the panel layer,
unsets desktop environment variables and runs the nine-site loop. Verify the terrain and chart file
hashes before switching to a new release. These checks detect file changes, but cannot establish
the trustworthiness or currency of a dataset.

Set `ROCKY_PANEL_REPORT` to a new directory for a bounded nine-site recording. Analyze it from the repository root.

```sh
python3 build/rocky-benchmark/analyze-panel.py DIR/frames.csv DIR/flips.csv \
    --supervised --kms-log DIR/kms.log --verify-region
```

The analysis matches application records to kernel page-flip receipts and distinguishes hidden records
from visible frames. Confirm optical output and terrain completeness separately. Capture
terrain material tags in a separate diagnostic replay without the opaque 3D airspace package. That
readback changes timing. Inspect [the cache campaign](cache-tour.md) for measurements and limitations.

## Historical configurations and measurements

The regional [Lake Constance, Zürich and Vorarlberg tour](#lake-constance-zürich-and-vorarlberg)
combines eleven western tracks with the original seven. The previous 22-track loop added a
[vertical crossing replay](#swiss-chart-styling-and-vertical-crossing-replay) and
[three landmark tracks](#chart-symbol-review-and-synthetic-landmarks). Use the
[regional build instructions](#reproducing-the-regional-chart-and-tour)
and the [survey overlay instructions](#survey-terrain-and-cockpit-labels) before the landmark build.
The earlier trials below document how the implementation evolved.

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

The original [tour fixture](../../../build/rocky-benchmark/valley-tour.json) starts at Innsbruck airport and continues through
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
north arrow and a ground scale. ACT? means activation unknown. Selecting a location queries all
enabled covering volumes, even when labels or scale filtering hide their geometry. The selection
panel still uses the demo controls. The legend, protected-item inventory, indication of every
suppressed essential, input timing and readability at pilot eye positions need separate validation.
This trial does not close RKY-MAP-002 through RKY-MAP-009 or RKY-MAP-013.

The Slughorn vertex shader now converts sRGB style values to linear light when Vulkan encodes the
target attachment. An X11 capture of opaque CTR lettering changed from RGB (108,136,183) to
(38,63,121), matching the day palette. This checks encoded values before physical display processing.

#### Reproducing the regional chart and tour

The baseline demo derives both hillshade and 1,000 ft contours from the same registered GLO-30
orthometric posts and water mask. Terrain rendering, airspace walls, glide and A* use the
corresponding ellipsoidal heights. No second elevation provider, PMTiles library or terrain HTTP
requests are needed to prepare relief. The two grids differ by the verified geoid conversion.
[Copernicus GLO-30](https://registry.opendata.aws/copernicus-dem/) is a surface model. This
trial contains no national survey replacement or independent obstacle assurance.

Use the 12 pinned [GLO-30 tiles][tile] N46–47, E008–013 with their auxiliary files and the same
[geoid][geoid]. The commands below assume a local tile directory per coordinate, the existing
world z0–5 and Austria z6–12 OSM packages, and one AT/CH/DE openAIP snapshot. Use the same
VersaTiles planet edition for all three OSM inputs. Only the OSM extraction needs network
access after the inputs have been staged. Run in Bash with GDAL, PROJ, Python, Cairo and uv.

```bash
b=build/rocky-benchmark
tiles=()
for lat in 46 47; do
    for lon in 008 009 010 011 012 013; do
        t="$sources/N${lat}_00_E${lon}_00"
        if [[ $lat == 46 && $lon == 008 ]]; then
            first=$t
        else
            tiles+=(--tile "$t/source" "$t/pin.json")
        fi
    done
done
python3 "$b/prepare-copernicus.py" "$first/source" mosaic --pin "$first/pin.json" \
    "${tiles[@]}" --bounds 8.04 46.60 13.26 47.99
python3 "$b/osm-packages.py" build --id west --scope region --zoom 6 12 \
    --bounds 7.98 46.5 9.55 48.2 --output osm
python3 "$b/osm-packages.py" activate --package "$world" --package "$austria" \
    --package osm/west/* --output vector.json
python3 "$b/prepare-map-colors.py" vector.json dach.json --interactive-plan --icao-snapshot "$snapshot"
python3 "$b/prepare-airspace.py" "$snapshot" mosaic/ellipsoid.tif "$first/source/us_nga_egm08_25.tif" \
    walls.json --bounds 8.06 46.62 13.23 47.98 --max-floor-m 3000
uv run "$b/prepare-chart-relief.py" dach.json mosaic --bounds 8.14 46.71 13.06 47.92 \
    --tour "$b/lake-constance.json" --tour "$b/valley-tour.json"
```

Use a fresh output directory for each build. Passing multiple tours concatenates their tracks
in order. The regional rectangle extends across the entire lake, Zürich and Vorarlberg. Without
`--bounds` only the default chart footprints around each orbit are processed. Each source read
includes the bilinear neighbours and a one-texel lighting apron. Missing coverage, invalid
elevation and unknown water codes stop preparation. Water is excluded from both derivatives.
The old, narrower six-tile crop is insufficient for the eastern edge of the Fusch chart.

For deployment put `scene.json`, `terrain.dem`, `ellipsoid.tif`, `water-material.tif` and
`manifest.json` from the mosaic alongside `dach.features.geojson`, `dach.relief.*` and
`walls.json` under `packs/bodensee`. Keep the native source files, quality masks and original
OSM archive on the preparation host. Launch the same portrait replay with these arguments.

```sh
p=packs/bodensee
rocky_benchmark --map "$p/scene.json" --valley-dem "$p/terrain.dem" \
    --valley-tour "$p/dach.relief.tour.json" --side-map "$p/dach.relief.json" \
    --airspace-pack "$p/walls.json" --glide-inset --width 1200 --height 1920 \
    --chart-pixels-per-mm 11.14 --dem-cache-mib 256 --cartography-cache-mib 512 \
    --shared-astar --tile-cache 1400 --seconds-per-leg 20 --loop
```

#### Superseded seven-site relief experiment

The following measurements and Mapterhorn source review describe the earlier build at
`de3f12cb`. The current chart generator has no Mapterhorn dependency.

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

#### Mapterhorn source and integrity review

The [attribution catalog](https://mapterhorn.com/attribution/) identifies candidate sources. The
[pinned at1 preparation](https://github.com/mapterhorn/mapterhorn/blob/eca1938781412c27ab67b7adfdec5f5c2bf21297/source-catalog/at1/Justfile)
slices and converts Austrian BEV airborne laser scanning terrain into cloud-optimized TIFFs. Its
[file list](https://github.com/mapterhorn/mapterhorn/blob/eca1938781412c27ab67b7adfdec5f5c2bf21297/source-catalog/at1/file_list.txt)
contains 55 files dated 2024-09-15. Catalog access year, edition date and actual flight date differ.
[BEV product information](https://www.bev.gv.at/Services/Produkte/Digitales-Gelaendehoehenmodell/ALS-Hoehenraster.html)
describes 1 m terrain posts, normally EVRF2000 Austria (EPSG:9274), with a separate 2021 edition
in EPSG:5778. BEV gives general height accuracy of ±0.50 m with potentially larger mountain errors.
These statements do not establish the reference or accuracy of each delivered Mapterhorn pixel.

At the reviewed revision the [pipeline](https://github.com/mapterhorn/mapterhorn/tree/eca1938781412c27ab67b7adfdec5f5c2bf21297/pipelines)
prioritizes source groups by maximum zoom and then name. The warp uses cubic splines into EPSG:3857.
It specifies no common verified vertical transformation for all inputs. Gaps can draw on another
source and the merge smooths seams with a Gaussian filter. Downsampling averages 2 × 2 children.
[Elevation rounding](https://github.com/mapterhorn/mapterhorn/blob/eca1938781412c27ab67b7adfdec5f5c2bf21297/pipelines/utils.py)
precedes lossless Terrarium WebP compression. Publication checks, ETags and local content hashes help
identify transferred bytes. They do not prove source lineage per cell, vertical conversions, survey
accuracy or a maintained obstacle inventory. The archive ETag pins the trial bytes independently of
the source-code review. No attestation linking the two revisions was available.

All 517,996,544 z14 trial posts had Terrarium blue values divisible by 32, confirming 0.125 m
increments. This exceeds the 0.1 m maximum increment in D04. The z15 encoding step of 0.0625 m
meets that one numerical criterion. To test whether lower levels preserve peaks, compare the z14
height to the maximum of its four z15 children in the same 6-34-22 archive revision. Each row
covers 262,144 parent posts. The largest absolute difference from the four-child **mean** was
0.0625 m in every tile.

| z14 tile | Largest child maximum minus parent | Parent posts more than 1 m below child maximum |
| --- | ---: | ---: |
| 8708/5745 near LOWI | 2.375 m | 259 |
| 8709/5741 north of LOWI | 25.750 m | 132,451 |
| 8775/5747 near Fusch | 11.375 m | 33,533 |

These are scale differences within a product, not errors against a surveyed reference. They rule
out treating the parent grid as an upper bound under RKY-DEM-005. Retain the Q0 visual-use limit.
A future Austrian analysis pack can start with pinned BEV originals. Verify each edition and
height reference, validate the transformation to the common ellipsoidal frame against independent
controls, retain native void and quality flags, then propagate maxima and invalidity through the
analysis pyramid. This still needs slope-stratified error evidence, source maintenance, independent
acceptance and separate obstacle coverage. P1 contour elevations remain EGM2008 under RKY-MAP-012.

#### Plan chart overlay revision

The [openAIP style](https://github.com/openAIP/openaip-map-resources/blob/d155b6166da47c1a4f57fadb88325dbb83c7b8c8/resources/layers/layers.js)
uses a rose-tinted CTR, patterned restriction borders and a rotated navaid rose. The trial adds
interior fills for class D and restricted, danger and prohibited areas as a project choice.
A restricted fill wins over CTR, then class D. Winding counts subtract holes and combine coincident
layers without accumulating opacity. Selection still queries the original volumes individually.
ACT? marks unknown activation. The chart keeps D06 capital sizes but reduces label backing and
the area used by optional context. The VOR-family rose uses 10° ticks, longer 30° and quadrant
marks, and source true alignment or declination. A missing orientation yields an ungraduated ring.
This convention is a visualization of the snapshot and does not qualify station calibration.
Rebuild the openAIP GeoJSON via `Chart.feature_collection()` for typed class, type and rose metadata.
The Austrian fixture retained 728 IDs and geometries and supplied seven oriented VOR/DME marks.

#### Offscreen preload and metered publication

The earlier 47/2,349 result counted only moving frames with neither pager waiting for subdivision
or initial data. The same test and criteria were used here. Every new location retains the same
five-second settle, then three two-second legs. Frames include synthetic vision, the independent
plan view, glide inset and concurrent terrain search. These are accelerated camera tests.

- The original traversal requested descendants only after entering the viewing frustum.
  A positive `terrain.prefetchMargin` now warms descendants around the camera, bounded by the
  configured LOD, projected size and a margin of at most three tile radii. Perspective demand
  anticipates heading changes. Orthographic demand extends the visible rectangle. Prefetch
  follows the existing sibling residency and parent publication rules. It emits no draw calls,
  vector styling demand or readiness samples for speculative surfaces. The general default is off.
- Preload alone overloaded the one-publication-per-frame queue. The demo now requests up to
  32 publications within a shared 1,800 µs soft budget, checked between operations. Priorities
  are sampled once per update and fairness groups rotate. A single slow operation can overrun.
  Other applications retain the default one-operation limit. Rebuild consumers for ABI 74.
- The planar chart has no terrain deformation. Beyond its last stored raster level, subdividing
  projected quads only repeated the same source. The single-layer chart package now caps the
  quadtree at z12. Median visible chart patches dropped from 120 to 12 in the portrait run.
- The trial scene groups four 17 × 17 terrain patches in a 33 × 33 patch one level earlier
  (max level 13). The split threshold doubles from 384 to 768 pixels. The native DEM adapter
  now samples 129 × 129 values on levels 10–13 for this layout. A 2 × 2 block of the previous
  65 × 65 grids has the same 129 unique posts per axis. This preserves finest mesh and DEM
  spacing. LOD boundaries and the exact set of displayed triangles can still change.

| Radxa run | Both pagers ready during motion | Mean fps | Moving p99 | Moving maximum |
| --- | ---: | ---: | ---: | ---: |
| Original six-second laps | 47 / 2,349 | 56.0 | 33.95 ms | 54.48 ms |
| A, preload only | 0 / 2,331 | 55.59 | 30.18 ms | 40.13 ms |
| B, publication batches | 1,631 / 2,207 | 52.59 | 38.18 ms | 72.35 ms |
| C, one priority snapshot per frame | 1,621 / 2,251 | 53.60 | 35.15 ms | 61.54 ms |
| D, native chart level and 1,250 m terrain margin | 2,228 / 2,310 | 55.06 | 32.40 ms | 75.30 ms |
| E, grouped patches and 3,000 m terrain margin | 2,360 / 2,364 | 56.28 | 28.77 ms | 37.62 ms |
| G, grouped patches and 1,800 m terrain margin | 2,363 / 2,364 | 56.38 | 28.10 ms | 39.93 ms |
| G repeat, same configuration | 2,375 / 2,377 | 56.67 | 28.68 ms | 37.45 ms |

Reproduce G at `de3f12cb` with the corresponding `prepare-copernicus.py` and `prepare-chart-relief.py` scenes,
`--tile-cache 1400 --dem-cache-mib 256 --cartography-cache-mib 512 --shared-astar`, the same
portrait split layout and the timed tour above. The chart preload margin defaults to 5,100
projected metres. On the board, the trial inputs are `packs/tour-overview/scene-local.json`
and `packs/airspace-native.map.json`. Results are in `results/page-G.csv` and
`results/page-G-repeat.csv` under `~/.cache/rocky-sol-demo`.

Both runs had zero moving frames awaiting subdivision and no planar waits, inherited imagery
or tile no-data flags in motion. Three of 4,741 moving frames awaited synthetic tile data,
all 0.13–0.22 s after motion began at LOWI. Both pagers first reported ready at 3.64 and
3.63 s from the initial sample. A single ready frame cannot predict continued readiness.
The longest settle frames were 1,262 and 1,242 ms on startup. Site changes reached 88.82 ms.
Each run had one unavailable concurrent A* release and no late glide publications.

All 4,741 moving frames still included inherited synthetic elevation and at least one tile
with a no-data flag. The counters cover whole tiles, including distant terrain. They cannot
establish which pixels are affected. These runs measure the time to obtain the requested LOD.
They leave native sample availability, source validity and complete physical frames unproven.

A normal-speed first lap at Innsbruck Airport (`--seconds-per-leg 20 --loop --laps 1`,
`results/page-G-airport.csv`) reported both pagers ready on all 3,409 moving frames. Mean
throughput was 56.85 fps, p99 was 27.02 ms and the slowest moving frame took 36.83 ms.
All 65 A* releases yielded paths without overruns and glide publication met its deadlines.
Synthetic inheritance and no-data flags persisted on every frame. The board passed 947
assertions across the 14 terrain vector, anchor, placement and node pager cases.

#### Lake Constance, Zürich and Vorarlberg

The [western replay](../../../build/rocky-benchmark/lake-constance.json) visits Bregenz, Altenrhein,
Friedrichshafen, Konstanz, Überlinger See, Untersee, Zürich Airport, Zürichsee, Hohenems, Bezau and
Schruns. The combined tour continues with the seven earlier sites. The deployed package occupies
about 1.6 GiB. SHA-256 checks verified each transfer. Inputs and measurements are evaluation fixtures.

- The 18,793 × 5,005 orthometric grid matched all 94,058,965 corresponding source samples exactly.
  Both grids had finite heights throughout this Alpine crop. Native values in `terrain.dem`
  matched the converted raster bit for bit. All 5,880 blocks and 376,320 subcells matched
  independently recomputed valid counts, minima and maxima, including padded edges.
  The water texture alpha matched the WBM for all native posts. The source water mask
  had 1,955,140 lake and 174,646 river posts. The conversion check uses the same geoid model as the
  converter. Independent survey controls are still required.
- The 1,197 z12 tiles form a continuous rectangle. All 443 changed parent tiles and all z12 outputs
  decoded and the changed addresses matched the expected set. The default 18.75 × 15 km viewport
  stayed inside the detailed region at 36,882 sampled orbit positions. Adjacent tile aprons matched
  at four checked pairs. Tests rejected a void, an unknown water code and an out-of-range request.
- The 2026-12-10 openAIP AT/CH/DE snapshot yielded 4,408 selectable records including 1,236
  airspaces. Wall compilation resolved 108 boundaries and excluded 128 with unsupported vertical
  references or units. A comparison of 2,512 block-reader samples against direct raster reads on
  the first regional crop, including block edges, had a maximum difference below 0.000001 m.
- HDMI captures included Bregenz, the Rhine delta, Konstanz, Zürich Airport, Hohenems and Schruns.
  The shader overlays a half-arcminute ground grid on land by default. To compare the imagery
  without this orientation cue, set `--synthetic-grid-minutes 0`. Chart checks do not verify
  synthetic surface continuity or the physical panel.

On the Radxa HDMI window, both runs used 18 laps with three two-second legs per lap and a
five-second settle at each new site. CSV files are in `~/.cache/rocky-sol-demo/results`.
The table covers motion only.

| Capture | Both pagers ready | Mean fps | p99 | Maximum | Over 60 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| `bodensee18.csv` with X11 captures | 6,026 / 6,034 | 55.90 | 30.07 ms | 383.33 ms | 3 |
| `bodensee-clean.csv` without captures | 6,051 / 6,060 | 56.13 | 28.68 ms | 53.09 ms | 0 |

All waits were for synthetic data on the first Bregenz lap. The chart reported no waits,
inherited tiles or no-data flags. The first run's Zürich outlier spent 362.07 ms in update.
Zürich peaked at 32.29 ms on repeat. Screen capture and cache state differed between runs.
The cause of the outlier remains unresolved. Startup reached 1.26 s and site transitions
reached 94.92 ms. Each run recorded two unavailable A* releases and no late glide publications.
In the repeat, 4,444 moving frames contained inherited synthetic elevation and every frame
flagged at least one tile for no-data. The full native grid check rules out holes inside the
pack itself. The recorded flags give no locations within tiles or visibility at pixel scale.

#### Survey terrain and cockpit labels

The evaluation adds national terrain to the synthetic surface from level 11 and to chart lighting.
The Copernicus base remains authoritative within this replay for AGL, glide, A*, airspace geometry
and contour values. The surface model and bare-earth terrain can differ, especially over trees and
buildings. A nominal 500 m AGL camera uses the surface model. Do not infer clearance from this view.

Stage the following local inputs under `survey/` before running the build. Retain the source editions
and rights information with the preparation inputs. The output manifest pins the normalized TIFFs.

- `ch/` contains 965 [swissALTI3D](https://www.swisstopo.admin.ch/en/height-model-swissalti3d)
  2026 tiles at 2 m (LV95, LN02), covering parts of Zürich, the southern shore and Rhine delta.
  Store the selected STAC assets as JSON dictionaries keyed by tile, each value an array of
  filename, source URL and SHA-256 hex digest from the multihash after the 1220 prefix.
- `bw/` contains 70 [LGL Baden-Württemberg](https://www.lglbw.de/Produkte/Open-Data/) DGM1 ZIPs
  for the lake, including Konstanz and Friedrichshafen. The decoder writes 246 one-kilometre
  rasters in `de/` at 1 m (UTM 32N, DHHN2016). Omit `--decode-lgl` for predecoded inputs.
- `at/visible4-*.tif` contains eight georeferenced extracts from the 4 m overview of
  [BEV ALS DTM](https://www.bev.gv.at/Services/Produkte/Digitales-Gelaendehoehenmodell/ALS-Hoehenraster.html)
  1 m COGs dated 20240915 (EPSG:3035, Austrian heights). Four western sheets cover Vorarlberg
  and approaches. Four cropped eastern sheets follow the other orbits.
- `geoid/` contains the three [PROJ grids](https://cdn.proj.org/) named in `PROFILES` in
  [prepare-survey.py](../../../build/rocky-benchmark/prepare-survey.py). The builder adds each
  national undulation once. ETRS89 to WGS84 is approximate, without an epoch adjustment.
  These conversions have no independent control-point or integrity qualification.

After the baseline build, run with Python 3.11+, GDAL and NumPy.

```bash
python3 "$b/prepare-survey.py" survey mosaic survey-pack --decode-lgl
cp dach.json national.json
uv run "$b/prepare-chart-relief.py" national.json mosaic --bounds 8.14 46.71 13.06 47.92 \
    --tour "$b/lake-constance.json" --tour "$b/valley-tour.json" --survey survey-pack/survey.tif
```

Add `survey-pack/{survey.tif,coverage.tif,survey.json}` and `national.relief.*` to the regional
deployment directory. Keep the existing feature file. Use `--survey-visual "$p/survey.tif"`,
`--side-map "$p/national.relief.json"` and `--valley-tour "$p/national.relief.tour.json"`.
The two relief inputs must come from the same build. Check the transferred hashes before launch.

The 0.25 arcsecond overlay samples about 5.2 × 7.7 m at 47° N. It excludes water and differences
above 120 m, and blends over eight posts at coverage edges. This cutoff is a plausibility filter.
The 33 × 33 level 13 mesh still samples about 52 × 76 m. The analysis packer rejected the visual TIFF.
Every track intersected a national source. The coverage raster records 18,858,588 Swiss posts (1),
4,314,792 German posts (2), 125,487,573 Austrian posts (3) and 696,745,767 fallback posts (0).
Blank areas use Copernicus. Comparing overlay post centres to nearest source and geoid samples
gave median absolute differences of 0.06, 0.03 and 0.53 m for 722 Swiss, 542 German and 187 Austrian
samples. This checks registration and sign against the inputs. Interpolation and blending affect
the differences. All 1,640 checked chart tiles decoded, with 220 detail and 132 parent images
changed from the baseline.

The [VFRnav map](https://forum.vfrnav.com/t/die-kartenansicht-verstehen/124?tl=de) and
[German ICAO chart guide](https://www.eisenschmidt.aero/wie-geht-icao-karte) inform the compact
class badge, stacked ceiling and floor, and boundary hierarchy. Badges follow fixed positions on
the original outer ring, approximately every 13 km for CTRs and 21 km otherwise. The rectangular
view clips a plate in place. Tap the visible part for details. After timing the 18-site trial,
a live capture showed that a cropped 5500 ft could look like 500 ft. That trial dimmed truncated
rows and marked horizontal cuts with an ellipsis. The Swiss-style build below replaces these cues.
After the timing run, the aircraft clearance check also gained a fade over one cap height.
Higher-priority collisions can still suppress a plate. Context labels depend on selection and zoom.
ACT? reports unknown activation across the offline layer. Synthetic walls emphasize vertical limits
and fade with distance. Unsupported limits remain excluded. Neither clipped limit interpretation
nor [Annex 4](https://www.icao.int/sites/default/files/postalhistory/annex_4_aeronautical_charts.htm)
conformity has been validated.

The 18-site Radxa replay in `results/national.csv` used the same short legs and settling period
as the preceding table at 1200 × 1920. Across 6,041 moving frames, mean throughput was 55.96 fps,
p99 was 31.46 ms and maximum was 59.17 ms (Zillertal, including 31.50 ms in update). Startup
reached 1,291 ms and site changes reached 135.75 ms. Both pagers were ready on 6,017 frames.
All 24 waits were synthetic data at Bregenz. Chart inheritance and no-data counts stayed zero.
Synthetic inheritance persisted on 4,431 frames and tile no-data flags on all moving frames.
Two concurrent A* releases were unavailable. No glide publication missed its deadline.
The board passed 947 assertions in the 14 terrain vector, anchor, placement and node pager cases.
These tests do not establish label legibility, frame presentation or absence of visible terrain holes.

#### Swiss chart styling and vertical crossing replay

The earlier 19-track demo starts with a synthetic St. Gallen climb and descent, followed by
the 18 tracks above. The chart uses the [Swiss ICAO legend, pages 2–4][icao-legend] convention
for vertical labels. A plain number is feet AMSL, declared once in the chart. FL, GND and AGL
retain their references. A metric source keeps explicit units. The [Swiss glider chart][gld-legend]
instead uses metres. Tapping the map retains the full source strings, including units and reference,
for RKY-MAP-005. A single frame surrounds both rows and clips at the viewport with the fixed badge.
Only aircraft clearance can fade the badge. Read the full value in the inspection panel if a frame
is cut. The ambiguity of truncated numerals remains an evaluation item.

Compare the Swiss [ICAO sheet][icao-sheet] around Winterthur and the [glider sheet][gld-sheet]
around Altenrhein. Controlled airspace uses blue borders, dashed CTRs and blue tints. Civil fields,
heliports, reporting points and navaids use violet. This version used an open ring alone for gliding sites. Red
restrictions and hazard marks follow the local gliding presentation. This is a mixed cockpit
design. It does not encode every runway surface, access or lighting distinction. Only openAIP
features from the pinned snapshot feed the display. Swiss raster sheets serve as references only.

Build the enhanced package from the earlier inputs. Keep the existing survey and regional relief.
The optional flag adds full source rings and a native EGM2008 window with a one-post apron.
Packs without it retain wall rendering without membership cues.

```bash
python3 "$b/prepare-airspace.py" "$snapshot" mosaic/ellipsoid.tif "$first/source/us_nga_egm08_25.tif" \
    vertical.json --bounds 8.06 46.62 13.23 47.98 --max-floor-m 3000 --vertical-cues
python3 - "$b/st-gallen-vertical.json" national.relief.tour.json >vertical.tour.json <<'PY'
import json, sys
tracks = []
for path in sys.argv[1:]:
    with open(path, encoding="utf-8") as file:
        tracks.extend(json.load(file)["tracks"])
json.dump({"tracks": tracks}, sys.stdout)
PY
```

Deploy both JSON outputs alongside the national pack. Replace the airspace and tour arguments with
`--airspace-pack "$p/vertical.json" --valley-tour "$p/vertical.tour.json"`. The split view supports
the cue with or without the glide inset. Teeth on the floor point up and those on the ceiling point down.
The readout is a simulated geometric relation at the aircraft. It uses the ground grid for AGL and
the EGM2008 conversion for AMSL, independently of mesh resolution. Initial or lateral membership
reads INSIDE. The crossing direction requires successive samples within the same lateral footprint.
Changing sites clears the previous relation. For overlaps the readout prefers membership, then
the nearest boundary. A plus count indicates additional resolved volumes. A blank readout gives
no assurance of clear airspace. Activation is unknown. The 128 earlier exclusions remain, including
pressure levels for which the replay has no pressure model.

The generated pack preserved all 108 baseline wall geometries and published limits. The 2,049 route
samples fell inside the original St. Gallen TMA polygon. Recomputing geoid offsets from the original
PROJ input agreed within 0.000001 m. In the 60-second HDMI replay the camera swept from 400 to
1,550 m AGL and back. The openAIP test limits were 3,500 and 5,500 ft AMSL. Captures confirmed
BELOW FLOOR, IN FROM BELOW, ABOVE CEILING and IN FROM ABOVE. The log returned to BELOW FLOOR.
This accelerated camera exercise does not model an aircraft climb rate or a live alert.

A separate 10 ms resampling of the orbit with approximate local metric distances, the native
terrain raster and the original geoid predicted crossings around 8.38, 18.63, 42.01 and 52.16 s
after motion began. This checks geometric replay behavior on the same inputs, without establishing
the validity of the snapshot or the terrain model for flight.

The 1200 × 1920 Radxa run in `results/swiss-vertical.csv` used the first eight sites through
Zürich Airport with three two-second legs per site. The replay averaged 55.47 fps over 2,660
moving frames, p99 33.59 ms. Frames 144 and 149 on the first climbing turn took 65.52 and
73.37 ms, before the first crossing. Frame 144 reported both pagers ready. Frame 149 waited
for one synthetic tile. The frame time outside events, update, record and present accounted for
about 39 and 49 ms respectively. The counters do not isolate the cause. The other seven sites
peaked at 43.85 ms. Chart paging was ready throughout motion, synthetic paging on 2,647 frames.
Startup reached 1.22 s and site transitions reached 83.89 ms. No A* release was unavailable
and no glide publication was late. The 14 existing regression cases passed all 947 assertions.

At normal pace, `results/swiss-normal.csv` recorded 3,361 moving frames at St. Gallen,
56.04 fps mean and 30.45 ms p99. Two frames exceeded 60 ms, at 0.04 and 1.11 seconds with
both pagers ready. The maximum was 69.33 ms. From 8 seconds onward, including all four crossings,
the maximum was 39.00 ms. The two pagers were ready together on 3,355 frames. Tile-level synthetic
no-data flags persisted throughout. The 60 ms moving-frame objective remains open.

[icao-legend]: https://api3.geo.admin.ch/static/images/legends/ch.bazl.luftfahrtkarten-icao_de_big.pdf
[gld-legend]: https://api3.geo.admin.ch/static/images/legends/ch.bazl.segelflugkarte_de_big.pdf
[icao-sheet]: https://www.bazl.admin.ch/de/luftfahrtkarte-icao
[gld-sheet]: https://opendata.swiss/en/dataset/segelflugkarte-schweiz-1-300000

#### Chart symbol review and synthetic landmarks

This evaluation uses the active Slughorn chart. The independent Cairo raster preview has different
drawing code and is outside this review. The references were the [Swiss ICAO legend][icao-legend],
the [Swiss glider legend][gld-legend], the Amlikon area of the [glider sheet][gld-sheet] and the
[CAA chart symbol tables][chart-tables] reproducing the Annex 4 numbering. These are comparison
references. Edition control, national differences, formal symbol dimensions, pilot interpretation
and approval of the installation remain open.

| Mark | Key | Review |
| --- | --- | --- |
| Civil, joint, military | 84, 86, 88, 95 | Rings, joint ticks and Swiss runway bars. IFR does not prove public access. |
| Glider | Swiss glider p. 2 and LSPA | Hollow grass or solid paved bar, green sailplane, winch only with evidence. |
| Heliport, water, closed | 94, 85, 91 | H, anchor and cross. Military heliport color is a local distinction. |
| Ultralight | openAIP 6 | UL prefix on a field. No outlanding objects or assessment in this pack. |
| Reporting point | Swiss p. 2 | Filled compulsory triangle. Hollow on request is a cockpit convention. |
| NDB, VOR, DME, VOR/DME | 100–103 | Stipple, hexagon, square, combined. DVOR variants share the VOR mark. |
| TACAN and VORTAC | 106–107 | Three hollow lobes or solid lobes around a hexagon. Removed the generic diamond. |
| Compass rose | 110 | Ticks and orientation from source. No cardinal numerals or full radio data boxes. |
| Obstacles and turbines | Swiss glider p. 2 | Red obstacle or rotor. No inferred lighting, groups or 150 m category. |
| Controlled airspace | Swiss ICAO p. 3 | Blue CTR dashes and fill, D tint. Class A and some line weights differ. |
| Restricted, danger, prohibited | Swiss glider p. 1 | Red edge, hatching and identification. Activation unknown. |
| TMZ, RMZ, ATZ, TRA, MTA, gliding | Swiss legends | Equipment zone dash-dot lines and green GLD are adaptations. |
| FIR, FIS, CTA, TMA, AWY, VFR | openAIP | Inspectable source identity. Generic sector strokes need national review. |
| Sport and other | openAIP | Sport no longer implies parachuting. Unknown labels need review. |

Checked all 4,408 GeoJSON identifiers, geometries and category mappings against the pinned raw records.
These comprised 1,728 aerodromes including heliports, 1,236 airspaces, 665 reporting points,
664 obstacles and 115 radio aids. All 229 glider sites had an active matching axis, 217 soft and
12 paved. Only 16 had winch-only evidence. All 63 VOR-family and TACAN marks had orientation data.
A temporary HDMI test sheet showed 20 representative marks, including military and civil heliports,
the two reporting-point types and all six beacon families. The chart at Winterthur and Amlikon
showed the separate gliding mark and hollow grass strip. This checks examples and input mapping,
not every glyph under every overlap, zoom and lighting condition.

##### Airspace and height presentation

[XCSoar][xc-near] exposes vertical distance directly and [LXNAV][lx-near] combines vertical and
horizontal distances with the published limits. [Garmin's vertical display][garmin-vsd] presents
airspace independently of the lateral map. The initial trial used a compact base readout in the
perspective view alongside the existing membership readout. A side profile remains a future option.

The package stores 115 class A–E footprints independently of wall availability. Within the lateral
footprint, BASE reports a nearby floor in feet relative to the simulated eye. Positive is above.
The number rounds down to a 10 ft increment. A crossed base with an unresolved ceiling can remain
visible with a negative difference and TOP ?. If only pressure floors are available, the lowest
published FL carries REL ?. Geometric comparisons cannot establish pressure altitude or activation.
Only one candidate is displayed per readout. The chart inspection list retains overlapping volumes.
The earlier 108 wall geometries and 128 exclusions were unchanged. At Winterthur the
Zürich TMA 3A base appeared above the aircraft while the aircraft was inside Zürich CTR.
For each start position a separate check used the unmodified openAIP polygon, source ground and geoid
grids. It compared the computed floor difference with the readout in the HDMI image.

| Track | Class C sector | Computed gap | Display |
| --- | --- | ---: | ---: |
| Winterthur | Zürich 3A | 1,954.08 ft | +1,950 ft |
| Kloten | Zürich 3A | 2,031.12 ft | +2,030 ft |
| Amlikon | Zürich 5A | 3,798.65 ft | +3,790 ft |

AGL is in metres relative to the native analysis grid. Signed metres beside an airport or reporting
point are the native ground height there minus eye height, rounded to 10 m. These are neither
assigned crossing altitudes nor predicted arrival heights. The neutral line on local land marks
approximately equal height. The warmer side is higher. The terrain shader uses camera-relative
geodetic up, subtracts a spherical curvature term, and fades the cue between 10 and 15 km. It
preserves the water and unknown masks. The visual surface and analysis grid can differ. These
are situational cues only. The contour is independent of the attitude horizon and glide model.

##### Data and replay

[OurAirports runway coordinates][oa-runways] supply physical ends missing from this openAIP
snapshot. For the trial the runway CSV SHA-256 was
`1098cf838e0a77e291f09f6ed7adcd6845d2b60d269ccd8f1b94a9fad8742879`.
The importer matches both active designators, checks location, dimensions, direction and
surface category, then samples the native DEM at both edges with up to 40 m between sections.
The rendering adds a 2 m visual offset to limit depth conflicts. Strips depict approximate
physical extent. Markings are stylized. Displaced thresholds, approach guidance and runway
availability are outside the trial. A runway passing these consistency checks can still be wrong.

The result included 24 strips at 22 fields, 16 paved and eight soft, plus 65 compulsory and
36 on-request reporting points. All signs and strips resolved to IDs in the chart snapshot.
Seven altered fixtures with closed status, incorrect designators, missing or displaced endpoints,
invalid length or invalid width were rejected. LSZR 10/28 failed the length check with roughly
1,320 m between reported ends against 1,455 m published length. The 2D chart retains that airport.
Landmark signs are projected through the VSG camera. Up to three are shown, with the airport list
first. DEM sightlines are sampled every 125 ms at up to 60 m spacing. This can miss narrow terrain,
trees and obstacles. The runway triangles use the scene depth buffer.

Rebuild the regional chart features with the updated [chart exporter][chart-export] and use the
same snapshot for the synthetic package. This example starts beside the earlier files.
Use both new terrain shaders from the matching build. The synthetic variant is enabled for valley
replays by `ROCKY_RELATIVE_TERRAIN`.

```bash
python3 "$b/prepare-airspace.py" "$snapshot" mosaic/ellipsoid.tif "$first/source/us_nga_egm08_25.tif" \
    navigation.json --bounds 8.06 46.62 13.23 47.98 --max-floor-m 3000 --vertical-cues --runways runways.csv
PYTHONPATH="$b" python3 - "$snapshot" "$b/landmark-tour.json" <<'PY'
from pathlib import Path
import json, sys
from icao_chart import Chart
features = Chart(Path(sys.argv[1]), None).feature_collection()
Path("swiss.features.geojson").write_text(json.dumps(features, separators=(",", ":")), encoding="utf-8")
chart = json.loads(Path("national.relief.json").read_text(encoding="utf-8"))
chart["planFeatures"][0]["uri"] = "swiss.features.geojson"
Path("navigation.chart.json").write_text(json.dumps(chart), encoding="utf-8")
tracks = json.loads(Path(sys.argv[2]).read_text(encoding="utf-8"))["tracks"]
tracks += json.loads(Path("vertical.tour.json").read_text(encoding="utf-8"))["tracks"]
Path("navigation.tour.json").write_text(json.dumps(dict(tracks=tracks)), encoding="utf-8")
PY
```

Deploy the four outputs alongside the registered survey and relief pack. Replace the three
corresponding launch arguments with `--airspace-pack "$p/navigation.json"`,
`--side-map "$p/navigation.chart.json"` and `--valley-tour "$p/navigation.tour.json"`.
The order adds Winterthur, Kloten and Amlikon before the earlier 19 tracks.

##### Board results

The 22-track 1200 × 1920 run in `results/nav-22.csv` used three two-second legs and five seconds
of settling per track. The 7,363 moving frames averaged 55.79 fps with p99 31.06 ms. One frame
exceeded 60 ms. Winterthur frame 172 took 74.87 ms about 0.72 s into motion with both pagers ready.
Recording accounted for 27.93 ms and update 0.86 ms. The uninstrumented remainder prevents causal
attribution. Other tracks peaked at 44.50 ms. Startup reached 1.26 s and site changes 89.29 ms.
All 14 paging waits were for synthetic data at Winterthur. The chart reported no waits or inheritance.
Synthetic inheritance affected 5,291 frames with tile-level no-data flags on every moving frame.
Two A* releases were unavailable. No glide publication was late. The 14 existing regression cases
passed all 947 assertions. Separate HDMI captures confirmed the sign at LOWI INDIA, a runway at
Innsbruck, three runway strips at Zürich and relative terrain shading in the Inn Valley.

[chart-export]: ../../../build/rocky-benchmark/icao_chart.py
[chart-tables]: https://www.caa.gov.om/upload/files/CAR177%20Aeronautical%20Charts%20%20Rev%204%20%20Applicable%2028%20Nov%202024.pdf#page=97
[xc-near]: https://download.xcsoar.org/releases/7.43/XCSoar-manual.pdf#page=142
[lx-near]: https://gliding.lxnav.com/wp-content/uploads/manuals/lx90xx-80xxUserManualEnglishVer900rev53.pdf#page=177
[garmin-vsd]: https://www8.garmin.com/manuals/webhelp/GUID-7317DC85-4516-4684-BBAF-FD7BE84D5E86/EN-US/GUID-66BFFF7D-C8A6-436F-98CF-09AFE6EC4BBE.html
[oa-runways]: https://ourairports.com/help/data-dictionary.html

#### Horizontal airspace faces

The [design rationale and evaluation tasks][faces] cover the alternative to reading a second
number. The default hides the BASE field. Add `--airspace-base-readout` to compare with the
numeric version above. The existing SIM panel still prioritizes resolved volumes and direction
of entry. When there is no such volume it can identify a nearby class A–E base within 1,250 m.
ABOVE BASE with TOP ? leaves containment unknown. Activation is always unknown in the snapshot.

For the surface trial, run the following after building `navigation.tour.json`. The host needs
GDAL with NumPy and Shapely 2.1 with GEOS 3.10 or later. A fresh Debian development image
includes `python3-gdal` and `python3-venv`. Keep Shapely in a host environment using the
system GDAL bindings. The Radxa has no Python dependency for rendering these faces.

```bash
env_dir="$HOME/.cache/rocky-airspace"
python3 -m venv --system-site-packages "$env_dir"
"$env_dir/bin/python3" -m pip install 'shapely==2.1.2'
"$env_dir/bin/python3" "$b/prepare-airspace.py" "$snapshot" mosaic/ellipsoid.tif "$first/source/us_nga_egm08_25.tif" \
    bisect.json --bounds 8.06 46.62 13.23 47.98 --max-floor-m 3000 --vertical-cues --runways runways.csv \
    --surface-tour navigation.tour.json
```

Use `--airspace-pack "$p/bisect.json"` for this tour. Keep `navigation.json` as the open-wall
comparison. Regenerate the faces if routes change. The mesh region includes an 8.5 km apron
around each flight ellipse and remains bounded by the package. Beyond that region the pack
has no horizontal coverage. No extra vertical walls are created at the cuts.

The mesh carries the source ID. Fixed heights use the replay EGM2008 assumption. Ground-relative
surfaces follow the analysis DEM. The importer omits ground floors and unavailable heights,
keeps known floors under unresolved pressure ceilings, and respects holes. The fragment depth
test clips faces behind terrain. A 400 m grid identifies nearby surfaces even where their
perimeter is out of frame. Solid lines indicate floors and dashed lines indicate ceilings.
The pattern fades as the projected grid gets small. Opacity falls to zero by 8 km slant range
or 1,250 m of eye-space vertical offset, and fades at the crossing to limit flicker. This
vertical fade assumes level replay. The CPU skips meshes beyond the visible range. The shader
and interpolated mesh have no role in the membership calculation.

##### Geometry checks

Two builds produced identical 13,992,287-byte files with SHA-256
`4bd9d5ad2841fdf20eeb058edb50558504c399a86822d486f37d57951f24b200`.
The original package fields matched. The new data contains 64 floor and 36 ceiling pieces,
155,968 vertices and 300,859 triangles. A feature can have several pieces. All triangle
centers fell within the respective openAIP footprints. At stored vertices the maximum height
difference on resampling was 0.006 m, including rounding. Temporary fixtures covered a
concavity, a hole, a steep ridge, missing grid data, ground intersections, reversed limits
and pressure references. These checks do not establish positional accuracy of the source.

Fixed surfaces use cells up to approximately 1,500 m across. Ground-relative surfaces start
at 220 m and bisect long edges across adjacent triangles until sampled edge midpoints and
centroids differ from the analysis grid plus the published offset by at most 10 m. Preparation
fails on nonconvergence. The first fixed 160 m grid had centroid errors up to 61.51 m.
On the refined package all 290,037 AGL centroids and 438,356 unique per-mesh edge midpoints
passed the 10 m check. In a separate sample of one random barycentric point per AGL triangle
(NumPy default generator, seed 42), p99 was 9.07 m and the worst difference was 20.21 m.
The check at specific points gives no bound between them. The comparison excludes errors
in the underlying DEM, datum, time of validity and rendering projection.

##### Radxa HDMI comparison

The runs used the same route order, 1200 × 1920 window, two-second legs and five-second settling
intervals. Values describe moving frames. This is a comparison of individual runs and cannot
establish a performance improvement or a worst-case bound.

| Capture | Horizontal geometry | Frames | Mean fps | p99 ms | Maximum ms | Over 60 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| `results/nav-22.csv` | Open | 7,363 | 55.79 | 31.06 | 74.87 | 1 |
| `results/caps.csv` | Fixed | 7,351 | 55.72 | 32.25 | 65.63 | 3 |
| `results/bisect.csv` | Adaptive | 7,368 | 55.85 | 30.55 | 59.64 | 0 |

All over-60 ms motion frames occurred in the first second at Winterthur. The three in the
fixed-grid trial had both pagers ready. In the adaptive trial the longest frame came 0.59 s
into motion with the synthetic pager waiting. Its update took 4.52 ms and recording 7.64 ms.
The remaining time is insufficiently instrumented to assign a cause. Settling peaked at 1.29 s
on startup and 105.35 ms on track changes. The two pagers were ready together in 7,359 motion
frames. Synthetic inheritance appeared in 5,305, with tile-level no-data flags in all 7,368.
The chart reported no inheritance or missing data. Two A* releases were unavailable. No glide
publication was late. The existing 14 regression cases passed all 947 assertions.

For the live review, `surface-review.tour.json` moves the fourth track to the front of the
same 22-track list. At normal speed, separate HDMI captures at St. Gallen showed BELOW FLOOR
at 438 m AGL, IN FROM BELOW at 995 m, ABOVE CEILING at 1,543 m and IN FROM ABOVE at 834 m.
These are the heights at the time of each image. The published limits use AMSL. Other
overlapping airspaces still contribute grids, particularly over the lake.

[faces]: ../rocky-synthetic-airspace.md#horizontal-boundary-trial

#### Single visible airspace surface and standard-atmosphere replay

The current demo uses the 22 tracks above and the same openAIP, analysis DEM, visual survey,
geoid and runway files. Rebuild the preceding surface example with `--standard-atmosphere`
and output `shelves.json`. Use `--airspace-pack "$p/shelves.json"` on the board. Omit that
switch at preparation time to leave pressure levels unresolved. This changes no live input
or operational pressure model.

The optional replay assumes [ICAO standard atmosphere][isa-manual] over the whole pack and
for the whole simulation. A flight level under this assumption is a geopotential height
`H = FL × 30.48 m`. Use `z = r H / (r − H)`, r = 6,356,766 m, before adding the EGM2008
offset. For the simulation query, invert the synthetic aircraft height with `H = r z / (r + z)`
and compare with the original pressure levels. No triangle supplies a membership decision.
Accept FL0 to FL600. The nine records with FL999 remain unresolved. The package and logs
identify the simulation model. By request the screen retains SIM and ACT? without a separate
estimate badge. This demonstration departs from RKY-SV-004 and cannot be used as evidence
of compliance with D04-R1. A measured atmospheric profile, uncertainty, independent aircraft
pressure input and explicit estimate indication are still required for the operational case.

##### Why the grids crossed or ended without walls

- The previous shader blended all horizontal faces into the scene. The original pack had
  17 pairs with overlapping area at the same published height. In the new pack, prepare one
  visual footprint per datum and height, giving restrictions priority, then ceilings, then
  source ID. This keeps individual source identities for chart inspection and comparison.
- A final Vulkan depth pass selects the closest visible horizontal boundary along each ray.
  The colour pass uses the same vertex and fragment shaders and an equal-depth comparison.
  From underneath, this shows the lowest overlapping sheet. When flying between sheets
  the pilot can still see the next surface above and below. Invisible surfaces discard before
  writing depth. Terrain and other depth-dependent world draws must precede these two passes.
- Of 100 previous pieces, 46 had a resolved floor with no side strips because the other
  limit was a flight level. The ISA example resolves those levels. Broad FIR and FIS regions
  stay on the plan chart. The SIM status gives background class E and equipment zones a
  600 m ranking penalty so they do not obscure a nearby TMA transition. This is a replay
  display choice and has no effect on activation, membership or alerts.
- A separate cut came from filtering each post against the maximum floor height. This now
  applies to the connected piece. Rejecting a triangle with three buried corners also lost
  exposed valleys. In the 7,500 ft CTA example the rejected region covered about 61.72 km².
  Of 9,743 DEM probes there, 124 were below the face, by up to 101.6 m. The revised mesh
  keeps triangles within exposed pieces and lets the terrain depth buffer hide buried portions.

The 12,410,218-byte package SHA-256 is
`4bcba4e1d0643b85047338868207e5ea493ac0cb933cfb6b384e76d40503266d`.
It has 189 volumes, 65 floor and 100 ceiling pieces, 124,709 vertices and 237,052 triangles.
All rendered pieces have a corresponding wall feature. Comparing triangle unions with the
clipped source polygons at 28 heights found no uncovered or double-covered area over
0.001 km² per height after a 0.00000005° rounding allowance. A separate inverse check of
51,766 pressure-referenced wall posts differed by less than 0.005 m after rounding.
These checks do not verify the actual height of any pressure surface.

##### Smoothing AGL surfaces in the panel demo

The [European rules of the air](https://eur-lex.europa.eu/eli/reg_impl/2012/923/oj/eng)
distinguish restricted areas (SERA.3145), airspace classes (SERA.6001) and transponder
zones (SERA.6005). The [Swiss TMZ Northeast decision][tmz-ne] gives an example of a
terrain-relative floor. These provisions supply no general vertical excursion allowance
for smoothing. Use the applicable current aeronautical publications for any real operation.

[tmz-ne]: https://www.bazl.admin.ch/dam/en/sd-web/QjjABf1W5-IW/verfuegung_betreffend_einfuehrung_der_transponder_mandatory_zone_northeast.pdf

For the display trial use the command above with `extended/ellipsoid.tif` as the DEM,
`--standard-atmosphere --smooth-agl` and output `smooth-agl.json`. Omitting `--smooth-agl`
reproduced the previous shelves mesh. All fields outside the surfaces and the smoothing
metadata matched between the two fresh builds. The smoothed file SHA-256 was
`57210ec0242b7b706d060bf1b3fa9de0f73a7671f7fc246768102777c3595f97`.

The offline filter performs six damped mean value iterations on interior posts. It pins
edges of holes and outer rings. Relative to the original triangles, floors can only move
down and ceilings up. This constrains the visual change relative to the old mesh alone.
The display can disagree with the independent aircraft position cue near a boundary.
The native terrain, wall strips, fixed and pressure heights, logical limits and queries
are unchanged. The existing 10 m approximation check applies at sample locations only.
It confers no operational margin and does not demonstrate compliance with RKY-SV-004.

- 54,235 of 113,049 vertices on 26 AGL pieces moved, by at most 9.98 m. Topology and all
  boundary vertices were unchanged. Median angle between adjacent triangle planes in a
  local metric approximation fell from 4.40 to 3.89 degrees. The 90th percentile fell
  from 19.96 to 17.65 degrees.
- Resampling the exported vertices, 333,505 unique per-piece edge midpoints and 220,483
  centroids against the analysis DEM plus the published offset gave errors within 10 m.
  One extra random point per triangle (NumPy default generator, seed 42, Dirichlet weights)
  gave p99 9.59 m and maximum 20.08 m. This excludes source uncertainty.
- The Radxa replay at 500 m AGL covered Ueberlinger See and Untersee. The shader limits
  the eye-height crossing fade to the near field and filters the two grid axes separately.
  Genuine occlusion by nearer folds and terrain remains visible at grazing angles.

##### Control zones on the plan chart

The current 2D replay uses a muted red tint, dashed edge and red limit plate for CTRs across
the region. The [DFS HX example][dfs-ctr] illustrates the red CTR cue. Applying the same style
in Switzerland and Austria is a deliberate cockpit adaptation to the earlier Swiss comparison.
Other class D sectors retain blue. Restrictions retain their hatching. This cartographic red
is static. Its distinction from a warning needs installed-display testing against D06-R1.

##### Radxa check with ISA

The 22-track `results/shelves.csv` HDMI replay used the previous timing protocol at 1200 × 1920.
The 7,307 moving frames averaged 55.39 fps, with p95 25.23 ms and p99 31.11 ms. Two frames
exceeded 60 ms, at Winterthur 0.03 and 0.63 seconds into motion, both with pagers ready.
The longest took 66.44 ms, including 4.00 ms updating and 11.03 ms recording. The longest
outside Winterthur took 45.36 ms. Initial settling peaked at 1.26 s and track changes at
84.30 ms. Sixteen motion frames waited for synthetic data. Synthetic inheritance appeared
on 5,260 frames and tile-level no-data flags on all 7,307. The chart reported neither.
No glide publication was late. Two A* releases were unavailable. At St. Gallen the status
retained the TMA through the climb and descent despite the overlapping TMZ.

Five temporary variants isolated the St. Gallen TMA at the same 400 m AGL starting pose.
They presented the floor alone, ceiling alone, both draw orders and an empty surface list.
In the HDMI crop x = [300, 855), y = [0, 380), 42,458 pixels differed from the empty
reference in both individual captures. Each combined result matched the nearer floor at all
210,900 pixels, irrespective of draw order. A separate Slughorn chart capture showed the red
CTR and blue non-CTR class D plates together. The 14 existing cases passed 947 assertions.

[isa-manual]: https://news.ncac.mn/uploads/bookSubject/2022-11/6369ec174ab34.pdf#page=8
[dfs-ctr]: https://dfs.de/homepage/de/medien/publikationen/sicherer-sichtflug.pdf?cid=ic0#page=9

#### Nearby runway and radio marks

In the openAIP snapshot the airport reference point for LSZH and the KLO VOR/DME are
about 212 m apart. This is the distance between two point features, not a measured offset
from a runway centerline. The former renderer admitted the airport and rejected the station
after drawing its compass rose. This left a ring with no station identity or touch target.

The Slughorn plan chart now admits one overlapping land aerodrome and one radio facility
as a pair. It compares projected core bounds at the current scale. The runway mark stays
at the aerodrome reference point. The compass rose stays centered on the radio coordinates
with its original orientation. The facility glyph appears as a key next to its identifier
in the lower label row. It does not indicate a second map location. The upper row identifies
the field. Selection retains the original records and radio details. Independent symbols
resume when their core bounds clear. A masked or rejected station no longer leaves a rose.

The label uses the airport's retained slot and checks the chart edge, other marks, ownship
and the inset mask. If a slot becomes obstructed the layout tries the remaining slots in
the same frame. If only a compact identifier fits, the field has priority. The joint label
does not assert that a navaid belongs to the field. Clusters of three or more marks still
use the usual priority rules for the other marks. This is a cockpit convention for review
against RKY-MAP-001/002/003/008/009. The small rows require physical touch evaluation.

On the Radxa a 50 m radius replay centered at 8.531° E, 47.445° N kept the pair near
the same screen position for pointer tests. Pressing the radio row and rose selected
KLO `62616d88abdcc7f0ccbc07a9`. Pressing the airport row and runway mark selected
LSZH `626151a75e9ded571045337f`. With a second center at 8.543° E, 47.455° N,
zooming in separated the marks and zooming out restored the pair. The normal tour uses
the original tracks with Zürich Airport, Kloten, St. Gallen and Winterthur first.

Separate HDMI captures on the moving Zürich track kept the paired label on the same side
as the aircraft passed the airport. When the glide mask excluded the airport core the
station could still appear independently. A four-track timing run (`results/radio.csv`)
recorded 1,321 motion frames at 55.08 fps and 31.95 ms p99. Three frames during the first
Zürich leg exceeded 60 ms, peaking at 69.61 ms. The two pagers were ready together in
1,313 motion frames. All 947 assertions in the 14 existing regression cases passed.

#### Runway numbers on the synthetic surface

The runway pass evaluates B612 outlines with Slughorn on the same triangles as the
strip. Each end reads in the direction of approach. Two digits preserve the leading
zero, with L, R or C farther along the strip when present. The centreline leaves the
marking clear. The paint fades when the projected footprint gets too small to resolve.
The stylized numbers start 15 m inside each physical end and stretch along the runway
for perspective. This placement also applies to soft surfaces. It does not represent
surveyed paint, displaced landing thresholds or a landing cue.

The extended DEM export reproduced all 24 strips and left 22 airport signs with just
the ICAO identifier before relative height. The 48 end midpoints matched the source
coordinates. Transient checks accepted all 36 unsuffixed directions and three valid
suffix pairs, and rejected 11 malformed or mismatched pairs. Missing or nonreciprocal
designators leave a strip unnumbered.

For the 1200 × 1920 Radxa HDMI check, start level at 110 m AGL, looking down the
runway axis from 465 m before LSZH 14 and 32, 495 m before LOWI 08, and 450 m
before LSZO 15R. All four captures showed the expected orientation and identifier.

A separate four-track timing pass (`results/runway.csv`) recorded 1,345 motion frames
at 56.07 fps with 28.95 ms p99. One LSZH 14 frame took 76.34 ms. Both pagers reported
ready in 1,334 frames, including that frame. Synthetic no-data counters remained nonzero
throughout, so this run does not establish full terrain coverage. The 14 existing
regression cases passed all 947 assertions.

#### Multiscale synthetic terrain and frame pacing

Run `prepare-relief.py` against the output of `prepare-copernicus.py` including the native DEM,
WBM and manifest. Keep the visual derivative alongside the package. The board trial used
the extended regional grid (18,793 × 5,005), with the national survey layer still active for geometry.

```bash
python3 "$b/prepare-relief.py" extended relief-v1.tif
```

Append these options to the valley replay using the corresponding scene and terrain pack.

```bash
--relief-material relief-v1.tif --terrain-profile enhanced-depth --fps-limit 0
```

The Python runner also accepts these options and `--survey-visual`. It hashes the extra inputs.
Without the new options the original water layer and shading remain active. With the new material,
`baseline` uses its water channel and the original shading. `enhanced` adds a new elevation palette,
fixed northwest lighting, signed openness and adaptive grid contrast. `enhanced-depth` also
desaturates distant terrain and blends it toward a cool tint from 2 km, capped at 50% contribution.
This is a graphic depth cue independent of visibility reports. Relative height and unknown terrain
are applied separately. The DEM for analysis, the glide calculation and the 2D chart are unchanged.

The generator verifies both input hashes and evaluates paired slopes in eight directions.
The red channel combines the 120 m and 450 m signed openness estimates. Green contains the
2,400 m estimate. Blue stores the water classes as coverage, so transparent land cannot erase the
relief channels. Directions without paired support contribute zero. Each 512-pixel processing
block includes a full neighbourhood on all sides. Metric spacing uses the central latitude of the
regional pack. Reassess that approximation for larger regions. Filtered overviews are visual only.
The runtime checks the material tag, bands, CRS, spacing and sample-centre bounds before use.

The extended texture used 192,417,346 bytes including six overview levels.
SHA-256 was `54f93e595fcb67a47e6ba7e204d1e23baac153d2f21a6099074eaa0df566455a`.
Transient tests checked a sloping plane with gaps, ridge and valley signs, independent block
boundaries and all 94,058,965 native water classifications. HDMI captures compared the three
profiles over the Inn Valley, Montafon, Konstanz, Kloten, Zell am See and the upper Fusch Valley.

##### Timing method

Use the four tracks `innsbruck`, `montafon`, `konstanz`, `kloten` in order with
`--loop --laps 4 --seconds-per-leg 2`. Keep the 1200 × 1920 split scene, glide inset,
shared search, survey DEM and airspaces active. Each site gets five seconds of settlement
then six seconds of motion. Exclude settlement and site changes from motion intervals.
The RK3588 HDMI output ran at 59.97 Hz. This trial sampled Mali devfreq load at 150 ms intervals.
For new cadence measurements, see [paired panel timing](#paired-panel-timing) before polling load.
The samples include other GPU clients and are only a rough indication of utilization.

The optional limiter waits on a monotonic clock before sampling camera state. After a late frame
it schedules from the actual start time. It never issues a burst to repay a missed deadline.
The default is zero (off). The runner reports frame start intervals, work duration (`wall_us`),
and the interval between returns from the application frame loop. The latter includes pacing
and differences in work duration. None of these measures actual panel scanout.

| Profile | Limit | Starts/s | Mean GPU load | Return p99 ms | Max ms | Gaps > 33.33 ms | Gaps > 60 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Original water and baseline | Off | 54.10 | 63.9% | 34.23 | 97.49 | 18/1295 | 2 |
| Enhanced | Off | 53.98 | 66.3% | 34.41 | 70.63 | 17/1291 | 2 |
| Enhanced depth | Off | 53.54 | 66.7% | 39.73 | 86.04 | 58/2561 | 7 |
| Enhanced depth | 50 | 48.04 | 61.0% | 38.63 | 77.94 | 79/2297 | 3 |
| Enhanced depth | 30 | 29.61 | 41.5% | 52.28 | 60.24 | 371/707 | 1 |

The depth runs with no cap and with 50 FPS each pool two passes, repeated in reverse order.
The other rows use one pass each. The 50 FPS cap lowered mean GPU load and the frequency
of very long stalls but increased the proportion of gaps exceeding 1/30 s. It also cannot
divide the current refresh rate evenly. Retain the uncapped option for normal replay on this
output. Re-evaluate against measured presentation times on the target panel.

Both pagers reported ready together on 2,538 of 2,569 uncapped enhanced-depth motion frames
and 2,267 of 2,305 with the 50 FPS cap. Synthetic no-data counts persisted. Neither run
demonstrates RKY-RT-001. A separate traced 50 FPS Inn Valley pass had a 71.49 ms motion
frame including 37.33 ms in VSG frame acquisition and 23.37 ms in terrain pager update.
The next two longest frames spent 45.54 and 46.34 ms acquiring a frame. This locates the
wait without distinguishing GPU backlog from compositor or display scheduling. The trace
reported zero dropped events.

The Radxa rejected a cropped relief raster and an ordinary water texture passed as a relief
material. All 947 assertions in the 14 existing regression cases passed.

## Ground texture and Radxa frame timing

For the DACH replay use `--terrain-profile enhanced-depth --relief-material relief-v1.tif`
with `--terrain-texture standard --metric-grid --rk3588-scheduling`. The two visual options
are independent. Texture defaults to off and requires an enhanced profile. Light, standard
and strong bound the linear-light modulation before aerial perspective to 1.5%, 3% and 6%.
The fragment shader combines deterministic 4, 16 and 64 m bands and suppresses unresolved
frequencies using screen derivatives. The 150 m visual grid has a stronger line every 750 m.
It replaces the angular grid when selected. Both use a regional linear approximation around
11° E, 47.3° N. Spacing varies with latitude. Do not use the grid to measure distance.
Neither effect changes the terrain geometry, analysis heights, water classification or missing-data mask.

The physical HDMI checks covered the same Montafon track at 100, 300, 500, 1,000 and 2,000 m AGL.
At 100 m the four strength captures differed only within the synthetic portion. The standard
capture had the same file hash in two runs, one before and one after the GDAL optimization.
These are visual engineering trials. Pilot distance and height judgments remain untested.

### Investigating stalls

* In a separate Inn Valley trace, Linux scheduler accounting sampled during a 15.8 ms pager
  update showed 15.66 ms of runnable wait. Other outliers included mutex waits. Counting all
  pager wall time as processing would substantially overstate the cost of the algorithm.
* Both views use one loader pool. They now agree on its size, even with a worker override.
  Queued loads already hold the tile alive. The scheduler reads the atomic range directly
  instead of locking a weak reference for every priority comparison.
* The optional Linux RK3588 profile lets presentation inherit CPUs 4–7 and limits terrain
  and cartography workers to CPUs 0–5. It requires all eight CPUs in the incoming affinity mask.
  The masks overlap on two big cores to keep loading responsive. The profile only affects
  replay threads. Restricting loaders to CPUs 0–3 left both views ready on just 149/305
  moving frames in one accelerated Inn Valley trial.
* The pinned X11 layer previously forced Debug. The Radxa build now honors Release.
  A persistent helper shares linear copies of at least 4 MiB with the presenter. Both finish
  before X11 gets the buffer. Startup failure falls back to one copy. Existing synchronization,
  non-contiguous copies and image counts are unchanged. Rebuild with `build/build-radxa-wsi-layer.sh`
  and use the matching implicit layer directory in the replay's XDG data home.
* The GDAL RGB(A) path checks validity for the 256 possible byte values per band and writes
  RGBA directly. With scheduling and the split copy active, median `gdal_imagery` wall time
  fell from 20.58 to 9.90 ms per call across two four-site passes. A transient board comparison
  of 96 requests at levels 6, 8, 10–13 returned the same 71 images, byte for byte, and identical
  availability flags. Failed reads now reject the tile.

### Comparable motion samples

Use the four-site procedure above, six loaders, no FPS cap, enhanced depth, standard texture,
metric grid and stage tracing. The reference already has both visual changes. The single-copy
row includes the Release and pager changes before the GDAL optimization. The last two four-site
rows differ only in CPU scheduling. Values are from individual passes and can vary with system load.
Return gaps exclude the five-second settlement and site transitions. Acquisition and pager
columns measure instrumented scopes during motion, with two pager invocations per frame.

| Four-site run | FPS | Return p99 / max ms | Gaps > 33.33 / 60 ms | Acquire max ms | Pager p99 / max ms | Both ready |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Reference | 54.08 | 39.14 / 74.35 | 23 / 2 | 54.64 | 6.70 / 23.45 | 1,278/1,299 |
| Single copy, RK3588 profile | 54.79 | 37.08 / 45.90 | 24 / 0 | 35.04 | 2.36 / 16.09 | 1,273/1,315 |
| Split copy, default scheduling | 54.95 | 40.55 / 71.41 | 29 / 2 | 52.90 | 6.20 / 16.05 | 1,303/1,317 |
| Split copy, RK3588 profile | 56.78 | 32.44 / 47.85 | 10 / 0 | 25.12 | 3.99 / 17.95 | 1,329/1,363 |

With the selected profile, the 34 incomplete moving frames were all in the initial accelerated
Inn Valley segment. The plan view was ready throughout motion. The synthetic view last reported
pending paging 6.65 seconds after launch. Unrestricted scheduling favored readiness at the cost
of longer frame gaps in this trial. The four-site replay logged 43 completed A* paths, one
unavailable release, no search overruns and no missed glide publication deadlines.

A 60-second Inn Valley lap at normal demo speed returned 3,449 moving frames at 57.51 FPS.
Return p99 was 30.42 ms. Of 3,448 intervals, 21 exceeded 33.33 ms and none exceeded
60 ms. The longest interval was 53.84 ms, including 45.94 ms in VSG record and submit.
Acquisition peaked at 23.29 ms. Individual pager updates had a p99 of 0.23 ms and a
22.33 ms peak, so the occasional pager stall remains. Both views reported paging ready
on every moving frame. Every one also reported at least one synthetic tile with no-data
samples. Paging readiness does not establish visible pixel coverage or complete scanout.
All 64 concurrent searches returned paths and the glide worker reported no deadline misses.

All 947 assertions in the 14 selected regression cases passed on the board. The replay rejected
an unsupported texture, texture without enhanced relief, conflicting grid options and an
insufficient CPU mask. No trace events were dropped in the tabulated runs.

## OpenSimplex2S ground texture and pager stall investigation

The initial procedural replay used [KdotJPG's OpenSimplex2S 2D](https://github.com/KdotJPG/OpenSimplex2/blob/master/java/OpenSimplex2S.java)
with seed zero, the reference gradient set and the standard triangular lattice. The fragment
shader calculates the 64-bit hash in two 32-bit words. This avoids requiring Vulkan shaderInt64.
An independent CPU check used the shader arithmetic translated to GLM and the reference
evaluator adapted to unsigned modular multiplication. For 100,000 signed points with the same
float skew, maximum absolute error was below 0.000001. This checks the arithmetic, independently
of driver compilation and framebuffer quantization.

The 4, 16 and 64 m bands have weights 0.30, 0.40 and 0.30. The middle octave is rotated
to reduce directional patterns. Screen derivatives attenuate each band before undersampling.
A common RGB multiplier limits modulation to ±55% and preserves tint on bright slopes.
The pattern is illustrative and carries no survey detail. Terrain analysis is unchanged.

At 100 m AGL, the comparison used a 1,200 × 350 strip of the Montafon foreground
starting at row 600. Green-channel RMS differences against the untextured capture were
1.11 levels for the original Strong, then 5.17, 12.40 and 18.58 levels for OpenSimplex2S
Light, Standard and Strong in 8-bit output. Differences for the new settings remained
inside the synthetic view. Standard was also inspected at 300, 500, 1,000 and 2,000 m AGL.
These measurements quantify the captured signal. Pilot distance and height judgments
remain untested.

### What stalled

On the RK3588, compare the stage CSV with monotonic samples of the benchmark tasks'
Linux scheduling counters, state, last CPU and wait channel. The sampler ran on CPUs 0–3.
Sampling is approximate and adds overhead. A task in state R can be waiting its turn.
Use the second schedstat field to distinguish runnable wait from execution time.

* A 16.5 ms prefetch update coincided with approximately 16.5 ms of runnable wait on CPU 5
  and a runnable cartography worker there. A 16.7 ms data submission coincided with about
  16.2 ms of wait on CPU 4 and terrain workers on that CPU. The system reported no CPU
  quota throttling. Several shorter waits showed futex or memory mapping contention. The
  samples cannot identify the exact lock owner.
* During site changes there was real retirement work. A 28.44 ms update included 27.29 ms
  in retirement. Separate runs showed 12–14 ms spent almost entirely on CPU. The old
  tracker walked from the most recent inactive item toward the oldest. It could also flush
  all expired tiles in one update. It now retires the oldest inactive entries first and
  budgets the larger of 32 entries and one quarter of excess residency per pass. Detaching
  a group still removes every descendant immediately. This is a soft budget.

### CPU placement and observed tails

The optional `--rk3588-scheduling` profile now starts presentation on CPUs 4–6,
keeps the terrain and cartography workers on 0–5, and moves the frame thread onto
6–7 after the first frame. The logical CPU numbers refer to the tested Radxa.
There is no exclusive CPU reservation or real-time scheduling policy. CPU 6 is
shared with presentation. CPU 7 remains available to other processes.

The four-site stress replay used the previous timing procedure with the scheduler sampler
enabled. The last exploratory run widened the frame mask from 7 to 6–7 during the first
settlement. The reference used value noise. The two exploratory runs used the interim Perlin shader.
The measurements are individual runs. The shader and scheduling changes overlap.

| Viewer CPU set | Moving pager p99 / max ms | Moving frame p99 / max ms | All pager calls above 10 ms |
| --- | ---: | ---: | ---: |
| 4–7, previous cache | 3.46 / 20.95 | 36.30 / 55.76 | 21 |
| 7, revised cache | 1.29 / 11.86 | 36.37 / 61.42 | 6 |
| 6–7, revised cache | 1.02 / 14.96 | 35.70 / 59.35 | 14 |

On CPU 7 alone, the longest frame included 34 ms of runnable wait after image acquisition
and before frame advance returned. Despite fewer slow pager calls, restricting the frame loop
to that single core left it vulnerable to scheduling delays. With two choices, the frame
loop still saw runnable waits on CPU 6. The 6–7 run had 34 incomplete moving frames out
of 1,358. Deferred resource release during site transitions remains a separate cost.

### Procedural OpenSimplex2S runs

The final runs kept stage tracing on and omitted the external scheduling sampler. The same
1200 × 1920 scene included the survey, chart, airspaces, glide view and concurrent terrain search.
In the four-site stress replay, 1,281 of 1,314 moving frames reported both pagers ready.
All 33 pending frames were in the first Inn Valley segment. The frame loop averaged 54.77 FPS
with 37.17 ms p99 and 50.55 ms maximum between returns. Moving pager updates measured
0.60 ms p99 and 6.65 ms maximum. Including settlement, a Kloten transition took 21.40 ms
in paging with 18.4 ms in the load submission phase. The longest retirement phase was 4.47 ms.
The concurrent solver returned 43 paths with one unavailable release and no overruns.

At normal speed in the Inn Valley the frame loop averaged 54.88 FPS over 60 seconds,
with 33.17 ms p99, 47.26 ms maximum and 31 of 3,291 intervals above 33.33 ms. The interim
Perlin run with the same masks averaged 57.46 FPS. The difference includes run-to-run
variation. Pager updates in motion had a p99 of 0.23 ms and an 8.40 ms maximum. Both views
reported ready for all 3,292 moving frames. Every frame still had at least one tile with
no-data samples. These counters do not establish complete visible coverage or scanout timing.
All 64 concurrent searches returned paths and no glide publication deadline was missed.

The board passed 947 assertions across 14 regression cases and 13 additional transient checks
on tracker order, reactivation, protected entries, cache size and bounded flushes.

## Filtered terrain and refresh pacing on Radxa

The grain variants now bake a periodic, seed-zero OpenSimplex2S field once per process.
One 512 × 512 R8 image covers 64 skewed lattice cells per axis. The base image is 256 KiB,
about 341 KiB with mip levels before allocation padding. Each terrain state uses one global
sampler. The three world-space bands, slope tint, contrast controls and footprint fades remain.
The wrap and filtering change individual pixels from the procedural reference above. With
`--terrain-texture off`, the terrain pipeline omits this image even if the grid is enabled.
Deploy the terrain shaders, shared defines, library and benchmark together.

The old X11 SHM path copied directly into the window and slept on a local timer. Its fence
did not measure display refresh. On this desktop KWin used llvmpipe and consumed about three
CPU cores. The primary output scaled 4587 × 1920 logical pixels to 3440 × 1440 at 59.97 Hz.
The demo window remained 1200 × 1920. These timings apply to this desktop configuration.

- Rebuild with `build/build-radxa-wsi-layer.sh` and install the matching X11 layer.
  Set `ROCKY_X11_PRESENT=1` for the demo process only. It requires X Present and MIT-SHM
  shared Z pixmaps. Leave the variable unset to use the previous timer path.
- The presentation worker copies into alternating SHM-backed pixmaps and requests synchronized
  copies. The initial version allowed one pending frame. The revised queue is described below.
  It waits for completion and idle before reuse and reports
  surface loss after a 500 ms timeout. `ROCKY_PRESENT_TRACE=1` reports cumulative frame,
  missed refresh and skipped copy counts every 300 completions. A missed refresh is a gap
  in X Present media stream counters. These counters include initial loading and do not prove
  physical scanout is tear-free.
- The test service on this dedicated KDE desktop suspends software composition on start and
  resumes it on stop via `ExecStartPre` and `ExecStopPost` running
  `qdbus org.kde.KWin /Compositor org.kde.kwin.Compositing.suspend` and the matching
  `.resume` call. This affects both displays while the service runs. No desktop settings change.
- Use `--loop --replay-hz 59.97` only for a replay synchronized to this output, without a
  separate FPS limit. This advances the simulated camera by a nominal refresh interval plus
  one twelfth of the accumulated time error. It resets at track changes and follows wall time
  again after more than three intervals of drift. The default replay, sensor timing, workload
  deadlines and frame measurements are unchanged. Each new track has a five-second still phase.

### Inn Valley measurements

The controls used one 60-second moving lap, stage tracing, standard texture, the metric grid,
RK3588 scheduling, chart, glide inset and terrain search. Intervals below are between application
frame returns. The five-second settlement is excluded.

| Noise and display path | FPS | p99 ms | Max ms | Over 33.33 ms |
| --- | ---: | ---: | ---: | ---: |
| Procedural, timer, KWin | 55.18 | 32.08 | 47.43 | 26 |
| Baked, timer, KWin | 57.58 | 30.64 | 43.73 | 19 |
| Baked, Present, compositor suspended | 59.69 | 29.52 | 48.06 | 13 |
| Baked, Present, compositor suspended, replay clock | 59.74 | 29.31 | 52.76 | 10 |

The replay clock reduced the standard deviation of simulated motion steps from 3.978 to
0.354 ms. The p99 absolute deviation from a 59.97 Hz step fell from 12.841 to 1.372 ms.
The 52.76 ms frame included 36.45 ms in acquire and 15.53 ms in record/submit. All 3,585
moving frames reported both pagers ready. There were 73 missed refreshes by completion 300
and 13 more by completion 3600, with zero skipped copies. This still leaves occasional holds.

In the unfiltered Present run the 48.06 ms peak included 30.86 ms in acquire and 16.32 ms
in record/submit. The terrain pager update peaked at 1.69 ms. From completion 300 to 3600
there were 16 missed refreshes and zero skips. With software composition active a separate
36-second Present trial missed 61 refreshes between completions 300 and 2100 and reached
91.96 ms early in motion. A 36-second noise-off control with composition suspended reached
59.89 FPS with two missed refreshes between completions 300 and 2100. These are individual
runs with different loading patterns. They do not measure isolated GPU kernel execution time.

An accelerated four-site run without camera filtering covered Innsbruck, Montafon, Konstanz
and Kloten. It averaged 59.58 FPS, p99 27.83 ms and maximum 54.13 ms. Both pagers reported
ready in 1,412 of 1,430 moving frames. All 18 exceptions occurred at Innsbruck. The concurrent
solver reported one unavailable release and no overruns. No glide publication deadline was
missed. All sites still reported tiles with no-data samples. The Radxa passed 947 assertions
in 14 terrain and pager test cases.

## Fast turns, presentation jitter and tearing

All runs below used the same 1200 × 1920 window and X11 output configuration described above.
For a reproducible 60-second run use the single Ötztal track (10.968° E, 47.081° N, 24° axis,
1650 m and 230 m radii, 500 m AGL) with `--loop --laps 1 --seconds-per-leg 20 --replay-hz 59.97`.
Keep the original constant-distance replay as the high-speed control. Add `--turn-rate 20` to
the continuous tour for a less abrupt demo. The five-second stationary phase between sites remains.

The tight end of the ellipse turns at approximately 202°/s at constant speed. One original
lap had 148 steps over 0.5° with no missed refreshes during those steps, yet moved up to 3.45°
in one frame. This alone produces visible stepping. The new option assigns segment times
using the Euclidean norm of travel time and heading change divided by the target rate. Preflight
solves for the straight-line pace that preserves the lap duration. The straights get faster.
The target applies to the scheduled route, not a hard bound on individual rendered steps.
Terrain following remains unchanged. In the revised Ötztal replay the camera changed altitude
by up to 3.58 m between frames to maintain AGL. This can still produce vertical motion over
steep slopes. The scheduling option never filters measurements from sensors or the terrain service.

### Timing capture and interpretation

Set `ROCKY_PRESENT_CSV` to a new writable file path together with `ROCKY_X11_PRESENT=1`.
The first presenter reserves up to 16,384 samples and writes at teardown. Use a single window
and one swapchain. Match serial to benchmark `record_sequence + 1` after verifying the sequence
and frame counts. Teardown can leave the last frame unpaired. The sample contains the X11 mode,
refresh counter (MSC), presentation timestamp (UST), host copy boundaries, submission time and
event read time. Compare host times and UST only on a verified common monotonic clock. For this
Linux target the tables use microseconds and exclude still phases and the first moving sample
of each track when forming differences. Frame age is measured from benchmark frame start to UST.
It excludes scanout and panel response. A long application frame can be absorbed by the queue.

On the one-request path all 14 missed refreshes in the instrumented Ötztal control had late
submissions. In 11 cases the next shared image was already copied by the preceding refresh.
A first experiment with two outstanding requests skipped four moving frames. The revised
presenter schedules consecutive MSCs, checks Xorg acknowledgement before scheduling ahead,
and reverts to a single request on late acknowledgement or stale timing. It retains each
pixmap through both completion and idle events and reduces the Vulkan minimum from four
images to three for this opt-in path. Rebuild and install the patched WSI layer before testing.

| Ötztal, one moving lap | FPS | Missed refreshes | Skipped copies | Age p50 / p99 ms | Max heading step |
| --- | ---: | ---: | ---: | ---: | ---: |
| Previous queue, original speed | 59.73 | 14 | 0 | 85.57 / 102.10 | 3.45° |
| Revised queue, original speed | 59.95 | 3 | 0 | 86.30 / 88.91 | 3.40° |
| Revised queue, turn pacing | 59.91 | 4 | 0 | 86.26 / 88.97 | 0.40° |

Both pagers reported ready throughout these moving laps. This does not resolve source no-data.
The terrain search workload completed with no paths on this track. The turn-paced run included
a partial scheduler capture. Across three missed-refresh windows of 30–33 ms Xorg ran for
14–19 ms. The two busiest presentation threads spent at most 0.3 ms each waiting runnable.
This points to delays in display processing rather than starvation of those threads in these samples.

### Stress and physical output limits

The four-site stress replay used six seconds per lap with `--script-chart`, no turn pacing
and simultaneous independent chart pan and zoom. The previous presenter missed six refreshes
over 1,428 paired moving intervals. The revised path missed five over 1,430, then four over
1,435 on a profiled repeat. No copies were skipped. One revised run hit an 84.09 ms application
interval at Innsbruck with 72.70 ms in image acquisition. The next image was copied before the
preceding refresh, but the worker read that refresh's completion 52.3 ms after UST. Three
refreshes were lost together. The repeat peaked at 50.64 ms. This leaves the 60 ms tail goal
open. Sampling showed 7.2 ms runnable wait on the viewer and 6.4 ms on a copy worker at one
Innsbruck miss, and 21.4 ms Xorg CPU in a 32.1 ms Kloten window. The precise cause of the
84 ms outlier remains unresolved. The profiled repeat had 16 moving frames with pending paging.

The [X Present protocol](https://sources.debian.org/src/xorgproto/2025.1-1/presentproto.txt)
distinguishes copies from flips. The active WSI requests copies, and all 3,744 events in the
revised full-speed Ötztal trial reported copy mode. The HDMI controller showed framebuffer
369 in all 165 read-only DRM samples taken about 9 ms apart, both before and after the change.
Xorg on this board uses glamor with `FlipFB` set to `none`. Timed copies still leave a risk
of updating the buffer during scanout. A window capture cannot verify what the panel displayed.

A separate controlled display test should compare the installed configuration with
[Rockchip's example using FlipFB always](https://github.com/JeffyCN/meta-rockchip/blob/master/recipes-graphics/xorg-xserver/files/20-modesetting.conf).
It requires a display-server restart and can cost throughput. No system Xorg configuration
was changed. Verify scanout with a high-speed camera and a moving vertical reference edge.
Repeat on the native portrait output before setting a presentation latency budget.

### Native portrait scanout and high-contrast labels

A horizontal discontinuity on moving runway and waypoint labels was reported on the physical
1200 x 1920 panel. Window captures and the X Present completion rate cannot exclude a scanout
fault. The WSI layer uses `XCB_PRESENT_OPTION_COPY`. With the vendor glamor configuration
and `FlipFB` set to `none`, the active video port showed the same buffer address in all 999
samples over three seconds despite advancing X Present completions.

For the comparison, use Kloten, Innsbruck and Friedrichshafen in that order, six seconds
per leg, 60.07 Hz replay and no turn-rate cap. Sample the active video port's buffer address
in the kernel DRM summary every few milliseconds and count address transitions. These figures
measure buffer changes, not unique content or the instant at which the panel showed a frame.

| Rockchip glamor configuration | Changes in 6 s | Changes/s | Median interval ms |
| --- | ---: | ---: | ---: |
| FlipFB always, X Present | 175 | 29.3 | 33.8 |
| FlipFB always, MaxFlipRate 60, X Present | 176 | 29.5 | 33.9 |
| FlipFB always, timer-paced SHM | 178 | 29.7 | 33.6 |

All three used two alternating scanout addresses. None sustained the panel refresh rate.
In a separate fullscreen XCB trial without forced copying, both regular pixmaps and DRI3
imports from the system DMA heap returned 85 copies and zero flips at 60.07 Hz on glamor.
Do not infer page flipping from the absence of the copy flag. The EXA trial failed to
initialize the X Present swapchain and subsequently lost remote access during testing.
Keep experimental Xorg settings out of the boot path. Use a temporary runtime override
with automatic rollback for any further driver trials.

### Touch drag on the native portrait panel

The Radxa runs the 1200 x 1920 demo on a dedicated Xorg server at 60.07 Hz. The chart used to
sample XI2 before Vulkan image acquisition, consume drag in the HUD after the chart was drawn
and apply the new offset on the following frame. The chart viewer now samples XI2 after acquisition.
ImGui still decides whether a press belongs to the chart. The viewer update applies the latest
pointer position or pinch to both raster and vector layers before recording. There is no extrapolation.

Rebuild the ARM64 benchmark and run `build/build-radxa-wsi-layer.sh` to rebuild its X11 layer.
The layer build selects a cached worktree by upstream revision and patch digest.
Set both `ROCKY_X11_PRESENT=1` and `ROCKY_PRESENT_LOW_LATENCY=1` in the panel client.
The benchmark requests two Vulkan images. After scheduling a second X Present request, the worker
waits for the older copy to complete and become idle before releasing the newly submitted Vulkan image.
This preserves synchronized consecutive submissions. Unset the second variable to restore the previous
three-image path with up to two outstanding requests.

A temporary Linux uinput device dragged horizontally at y=1270, stepping five pixels every
8 ms nominally between x=300 and x=900. A 720 x 80 XGetImage sample around y=1440 tracked
the centroid of the aircraft ink. For each changed position, subtract the initial centroid bias
and interpolate the input timestamp for that x on the same sweep. Measure to readback completion.
Exclude the first 23 samples after each reversal and use the three full sweeps. The readback itself
adds delay and load. Heading changes can shift the centroid by several pixels. These estimates
exclude the physical touch controller, display scanout and panel response.

| Configuration | Changed positions | Median / p95 delay ms | Median trailing distance px | Readback gaps over 26 ms |
| --- | ---: | ---: | ---: | ---: |
| Original | 143 | 115.7 / 123.9 | 65.1 | 3 |
| Late input and same-frame update | 145 | 90.1 / 96.2 | 50.0 | 0 |
| Trial waiting for every copy before recycling | 108 | 55.6 / 63.9 | 29.9 | 36 |
| Deployed low latency | 146 | 57.0 / 64.2 | 30.0 | 0 |
| Deployed repeat | 144 | 55.3 / 62.5 | 29.6 | 0 |

The trial that waited for every copy missed too many refreshes and was discarded. On the deployed
build, a synthetic pinch changed the scale to 500 m and Center restored 2 km. During the Inn Valley
run from completion 300 to 3600, including interaction and window captures, the presenter counted
33 missed refreshes and zero skipped copies. The loop advanced to Montafon / Schruns. Repeat with
physical touch and high-speed video before using these figures as a touch-to-display budget.

### Dedicated portrait panel and fast label replay

To isolate a turn, use `--loop --lap-window FIRST LAST` with lap fractions in [0,1] and FIRST < LAST.
The window is relative to the **scheduled lap time**, including any turn-rate shaping. A partial window
omits the five-second stationary start and repeats at the original speed. The jump at the clip boundary
is deliberate. Omit the option for the normal tour. The Radxa rejected reversed, empty, negative and
out-of-range windows with exit code 2.

For the comparison, select only the `friedrichshafen` entry in `build/rocky-benchmark/lake-constance.json`.
Keep the existing survey, chart, airspace, glide inset and terrain search arguments. Remove the tour's
`--turn-rate` cap and replace the tour and timing arguments with the following.

```sh
jq '{tracks: [.tracks[] | select(.id == "friedrichshafen")]}' build/rocky-benchmark/lake-constance.json > edny.json
# Arguments for rocky_benchmark
# --valley-tour edny.json --loop --seconds-per-leg 12 --lap-window 0.723 0.759 --replay-hz 60.07
```

This replays 1.296 s of a 36 s lap, about 27 to 46 degrees/s, with EDNY WHISKEY or EDNY NOVEMBER
in view. Select a different window if the survey, landmark pack, camera or label layout changes.

For a continuous 360-degree turn, use `--valley-tour build/rocky-benchmark/innsbruck-orbit.json`
with `--loop --seconds-per-leg 4 --replay-hz 60.07`. Omit both `--lap-window` and `--turn-rate`.
The camera circles above the Inn valley at 500 m AGL, turning about 30 degrees/s. It returns
to the airport heading every 12 seconds without a cut. After warm-up, the panel buffer showed
LOWI and LOWI GOLF together over runway 26 with mountain ridges behind them. Labels leave the
view as the camera turns towards the mountains. This is a rendering exercise only.

The optional KMS path is for one dedicated HDMI-A output, a fixed-size BGRA FIFO swapchain and a
single demo process. Rebuild both the benchmark and the WSI layer with the Radxa build scripts.
Keep the installed layer isolated with the demo's XDG_DATA_HOME. The board trial uses Xorg for
the window and XI2 input only. Use `build/rocky-benchmark/rocky-panel-input.conf` with the Xorg
dummy driver, `-layout RockyPanel -nocursor` and the normal Xauthority. In the runtime service
override, mask the board's automatic modesetting device section with
`BindReadOnlyPaths=/dev/null:/usr/share/X11/xorg.conf.d/20-modesetting.conf`.
Scope this to the demo service. Do not edit the system Xorg configuration. The trial used the
Debian arm64 xserver-xorg-video-dummy module in a private module path.

In the unprivileged panel client, disable the X screensaver, omit the dummy server's DPMS command
and pass a dedicated open primary node to the benchmark. Confirm the card number on the target.
Opening it before Vulkan device probes gives the presenter exclusive display control. The presenter
takes ownership of that descriptor and closes it on teardown. A busy card, extra connected display,
unsupported mode or second swapchain fails initialization. Restart the process to change modes.

```sh
unset ROCKY_X11_PRESENT
export ROCKY_PANEL_FD=8 ROCKY_PRESENT_LOW_LATENCY=1 ROCKY_PRESENT_TRACE=1
exec 8<>/dev/dri/card0
exec "$benchmark" "$@"
```

The two Vulkan images feed three XRGB scanout buffers. The copy workers fill the spare while the
previous buffer awaits a [DRM page flip](https://www.kernel.org/doc/html/latest/gpu/drm-kms.html).
Only a completion event releases the former front buffer. A missing event fails presentation after
500 ms. X11 screen captures cannot verify this path. Check the physical panel, active DRM buffer
and vblank sequence numbers instead. X Present remains available without ROCKY_PANEL_FD.

| Same EDNY clip, 1200 x 1920 | Scanout address samples in 6 s | Distinct addresses | Address changes |
| --- | ---: | ---: | ---: |
| X Present, glamor, FlipFB none | 2074 | 1 | 0 |
| Direct KMS FIFO | 2120 | 3 | 360 |

The controller summary was polled with a nominal 2.5 ms sleep. Polling has scheduling jitter.
In the final KMS run five refreshes were missed in the first 300 flips. From flip 300 to 3000,
the sequence advanced from 59900 to 62600 without additional misses. By flip 5100 the sequence
reached 64701, with one more missed refresh. Active-buffer readback
showed EDNY NOVEMBER. A background-color check found a label-sized dark band near the horizon
in all 251 sampled buffers. Optical verification of the panel remains open.
A synthetic two-contact pinch on the initial KMS trial changed the chart scale from 2 km to 500 m.
The demo service override lives under /run. Reboot restores the original X Present tour.
On the trial board, `sudo /bin/bash /run/rocky-flip-test/restore` restores it without rebooting.
The dedicated path does not support desktop compositing, a second window or hotplug recovery.

### DMA-BUF panel trial

The initial three-image trial below used `ROCKY_PRESENT_LOW_LATENCY=1`. For the later four-image
profile, follow [Paired panel timing](#paired-panel-timing).

Build the pinned WSI layer with `build/build-radxa-wsi-layer.sh`. In the dedicated panel client above,
set `ROCKY_PANEL_DMABUF=1` before launching the benchmark. Leave ROCKY_PANEL_FD and the trace flag set.
Unset ROCKY_PANEL_DMABUF and restart the process for the copy control. The option is scoped to the
dedicated panel. An unsupported import fails initialization so a trial cannot silently time the copy path.

On the RK3588 with Mali-G610 g24p0, the probe rejected plain linear tiling with a DMA-BUF handle.
The explicit DRM linear modifier reported import support only for the probed BGRA8 UNORM usage.
Allocate three XRGB8888 buffers on the display device. Export each as a DMA-BUF and import it as a
dedicated single-plane Vulkan image. Each slot had pitch 4800, offset 0, size 9216000 bytes and memory
type 1 at 1200 x 1920. The direct presenter bypasses both CPU mapping of the display buffers and the
WSI pixel copy. It waits for the existing GPU completion check and latches the replacement before
returning the former front image to Vulkan. The control uses two Vulkan images and three scanout buffers.

Run the 12 s Innsbruck orbit above with the same chart, terrain, glide and A* workload. In one run per
path, subtract the cumulative KMS counters at flip 600 from those at flip 4800. Read process user plus
system CPU ticks over two separate 36 s windows per path, divided by ticks per second and elapsed time.
CPU samples and the flip interval have different endpoints. Leave clock governors at board defaults.

| Path | Missed counter at 600 / 4800 | Missed refreshes | Flips/s at 60.07 Hz | CPU core equivalents |
| --- | ---: | ---: | ---: | ---: |
| Panel copy | 13 / 219 | 206 | 57.3 | 1.108, 1.094 |
| DMA-BUF | 34 / 322 | 288 | 56.2 | 0.602, 0.612 |

The direct run used about 45% less process CPU in these samples. It missed more refreshes.
Retain the copy control as the panel default. These are exploratory counters. They establish neither
complete-frame cadence nor physical latency. Separate short trials with a 1560 MHz memory floor and
a 900 MHz GPU floor still missed refreshes. Both minima were restored. The effect of frequency scaling
needs repeated controlled runs before changing the board policy.

A finite direct lap produced 817 sample rows and exited. A new process then imported three buffers
and resumed the orbit. An early full-frame readback showed a partial inset. Copying an entire active
buffer took 31 to 35 ms in a diagnostic probe and can cross buffer reuse. Smaller inset samples that
retained the same active ID before and after the read showed the expected color coverage in all 480
observations across three buffers. Physical verification of the direct path remains open.

This single-process trial does not demonstrate enforced exclusion of a faulty producer, a complete
absence of internal driver copies, automatic fallback, or independent alert presentation. Review the
[shared image contract](failure-response.md#shared-image-transport) before extending it across processes.

### Paired panel timing

Use the dedicated KMS launcher above. In the **panel client**, before the final `exec`, choose
a fresh output directory and set the variables below. Keep the 1200 x 1920 scene, standard terrain
texture, relief, chart, airspaces, glide inset, A* and `--rk3588-scheduling` identical between runs.
Use the Innsbruck orbit for repeated turns. The example uses four direct images. For three direct
images change `ROCKY_PRESENT_LOW_LATENCY` to `1`. For the two-image copy control keep that value at
`1` and unset `ROCKY_PANEL_DMABUF`.

```sh
out=$(mktemp -d)
echo "Recording in $out"
export ROCKY_PANEL_DMABUF=1 ROCKY_PRESENT_LOW_LATENCY=0 ROCKY_KMS_CSV="$out/flips.csv"
# Append these arguments to the benchmark command, with the orbit as the only track.
# --loop --laps 5 --seconds-per-leg 4 --replay-hz 60.07 --output "$out/frames.csv"
```

After orderly exit run the following from the repository root with the collected files.

```sh
python3 build/rocky-benchmark/analyze-panel.py "$out/frames.csv" "$out/flips.csv" \
    --by-site --direct-buffers 4 --orbit-seconds 12
```

- The trace requires a new file, holds up to 131072 completed flips in RAM and writes at shutdown.
  Leave `ROCKY_KMS_CSV` unset for an indefinite demo. The periodic `ROCKY_PRESENT_TRACE` counters
  work independently. A missing final flip, extra application frame or truncated capture invalidates the pair.
- The initial modeset has no flip event. Subsequent FIFO events pair in order. The first interval needs
  two flip events. Use `--refresh-hz` for another mode. The analyzer checks timestamps, buffer changes
  and wrapping 32-bit vblank sequences. Count each skipped refresh, including multiple skips in a gap.
  Classify intervals by the ending frame and report stationary setup misses separately.
- Set `--direct-buffers` to the actual import count. Omit it for the copy control, where a Vulkan
  slot and a display slot represent different storage. The direct check requires the whole ring to
  circulate. It tracks when each replacement flip was read and rejects an observed reuse before that
  event. The initial modeset has no recorded slot. Wall time minus record and present durations gives
  an upper bound on the next record start, capped at the queue timestamp. The minimum of these
  upper bounds cannot guarantee a positive safety margin or detect every premature device write.
- For a single repeated, unclipped track, set `--orbit-seconds` to three times `--seconds-per-leg`.
  Include at least two laps. Omit this option for multiple sites or `--lap-window`. The analyzer
  checks record sequence continuity, repeated positions and the amount of simulated time advanced
  across each turn boundary. These measures describe the sampled camera. They cannot establish
  pixel-level changes or rule out optical tearing.
- Kernel fence timestamps are optional. Queue to signal includes driver and queue delay. The first
  observed stage past a nominal deadline can be downstream of the cause. A flip can also miss the
  controller's submission cutoff before the nominal vblank. Frame start to vblank excludes sensor
  sampling, panel scan and pixel response. Count delays strictly above 60 ms separately from missed
  refreshes. Paging readiness alone does not establish source validity.
- Process CPU seconds per second include all renderer threads during the measured event intervals.
  They exclude Xorg and separate kernel workers. This metric cannot establish energy consumption.
- Bounded loop samples also time the work before the viewer frame. `loop_transition_us` includes
  lap reporting and track changes. `loop_camera_us` covers camera, ownship and overlay preparation,
  including periodic worker requests. Other benchmark modes leave these fields at zero.

Avoid reading the Mali devfreq `load` node during frame timing. On g24p0, alternating 24 s windows
in the same replay showed 8.76% and 12.19% missed refreshes with a nominal 61 ms load poll, against
1.96% between them with frequency reads only. The copy path showed 3.43% and 4.34% against 0.07%.
Minimum observed GPU frequency fell from 1000 to 300 MHz in the load windows. Collect load in a
separate diagnostic run. Earlier trials that polled load should be treated as instrumented workloads.

#### Slow diagnostic output

During a stationary Konstanz load on the copy control one display gap reached 233.12 ms.
Both the preceding flip event and the new image were ready. The next ioctl began 224.01 ms
later, precisely at the 2100-flip progress print. The largest equivalent delays in that capture
also occurred on 300-flip boundaries. Another test spent 66.15 ms outside the viewer on a lap
change. The traces isolate these intervals but cannot identify which storage operation stalled.

The KMS presenter and the continuous replay now enqueue progress on separate bounded queues.
Each producer can drop a diagnostic on contention, oversize or overflow. Each worker reports
loss at shutdown. Workers own copies of the messages and never touch display or scene state.
The frame CSV, flip CSV and watchdog are independent. Shutdown can wait for output to drain.

On the Radxa, after the first 300 flips, a test reader filled the benchmark's 65536-byte stderr
pipe and paused for 11 s. Across the lap change, 659 flips arrived in 660 refreshes, the largest
gap was 33.26 ms and the lap transition took 65 microseconds. The reader then drained queued
messages. This tests progress logging, not arbitrary blocking inside drivers or third-party code.

#### Buffer count and CPU scheduling

With `ROCKY_PANEL_DMABUF=1`, set `ROCKY_PRESENT_LOW_LATENCY=1` for three shared images.
Unset the latency flag or set it to `0` for four. Restart the client between configurations.
The startup log must show `path=direct`, the selected buffer count and one import per slot.
The fourth image adds 9,216,000 bytes of color storage at this resolution, excluding auxiliary
driver and depth allocations. It absorbs a short scheduling delay at the cost of roughly one
additional refresh of queueing. Both modes keep the current front image until a confirmed flip.
Retain the latency flag for the original two-image Vulkan copy control.

The board's default `ondemand` policy sampled CPUs 6 and 7 every 10 ms, shorter than the
16.65 ms display period. A sample during the wait for the next image could leave the following
command recording at a low clock. To separate CPU and memory effects, alternate the following
minimum frequencies in the same 17-turn run. Use 24 s per interval with a 0.25 s guard at
either end, skip setup, and repeat each combination twice in different order.

| CPU 6/7 minimum, MHz | Memory minimum, MHz | Misses across both intervals |
| ---: | ---: | ---: |
| 408 | 528 | 75 |
| 408 | 1560 | 79 |
| 1200 | 528 | 0 |
| 1200 | 1560 | 1 |

The two intervals with the stock limits included a partial first turn. Further runs tested
`schedutil`, longer sampling and a smaller CPU minimum. No trial required a GPU clock override.
A temporary 16 x 16 AFBC path reached the active plane but missed 7 of 4,327 moving refreshes
versus 9 and 10 in the linear controls under `schedutil`. CPU use was similar. These runs
provided little reason to carry a second pixel format and modifier through the presenter.
Only the linear path ships.

#### Startup work

The primary terrain exists before the benchmark selects its shader variants. Build its final layout
before the first viewer compilation. When a shared atlas changes, compile the replacement bindings
and retain the published pipeline if its bind command is identical. A pipeline replacement still
compiles the whole group. Publish the commands and consume the revision after success, then retire
the previous commands through the existing deferred disposal queue.

To investigate startup, set `ROCKY_BENCHMARK_TRACE` to a separate file for a single instrumented
turn and inspect `terrain_descriptor_refresh`. Keep the initial five seconds and the same CPU settings.
The table shows the first two binding updates together, with a 1008 MHz CPU minimum, both views
visible and no delay added to startup. The earlier cases used temporary timing scopes.

| Final layout before first compile | Reuse unchanged pipeline | Binding updates, ms | Motion flips with paging pending |
| --- | --- | ---: | ---: |
| No | No | 1172.59 | 25 |
| No | Yes | 882.43 | 18 |
| Yes | No | 625.09 | 13 |
| Yes | Yes | 1.29 | 0 |

One run per combination isolates the warm-up mechanism. These are CPU wall times inside the
two refresh scopes. They exclude the initial viewer compile and do not measure launch time.
Separate one-shot reads of latched buffers showed the LOWI terrain, runway 26, LOWI GOLF, chart
and glide inset before and after the change, and the four-image path at Kloten. Readback stalls
the FIFO worker, so these captures are excluded from timing. The board passed 947 assertions in
14 terrain and pager cases plus 310,673 in 23 Slughorn, overlay depth and fallback cases.

### DMA-BUF release comparison on the connected panel

The Radxa drove HDMI at 1200 x 1920, 60.072 Hz, with the CPU governor set to `ondemand`.
No GPU or memory minimum was raised in these comparisons. No framebuffer reads or GPU load
polls ran during the timed trials. The table uses the [paired panel timing](#paired-panel-timing)
method and includes motion from the first turn. Parentheses show the second independent run.
CPU figures are process core equivalents. Latency is frame start to vblank, in milliseconds.

| CPUs 6/7 | Path | LOWI turns per run | Missed / refreshes | CPU | Median latency | p99 latency |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Stock | Copy | 10 | 3 / 7212 | 1.165 | 59.4 | 61.6 |
| Stock | Three direct | 10 | 209 / 7214 | 0.627 | 42.3 | 74.6 |
| Stock | Four direct | 10 | 0 / 7212 (0 / 7215) | 0.648 (0.647) | 58.8 (58.9) | 61.9 (61.9) |
| Sample every 50 ms | Copy | 15 | 2 / 10815 | 1.085 | 59.2 | 60.1 |
| Sample every 50 ms | Three direct | 15 | 1 / 10815 (0 / 10815) | 0.519 (0.519) | 42.7 (42.7) | 43.7 (43.4) |
| 1008 MHz minimum | Copy | 15 | 0 / 10815 | 1.088 | 59.4 | 61.1 |
| 1008 MHz minimum | Three direct | 15 | 1 / 10815 (0 / 10815) | 0.497 (0.491) | 42.7 (42.9) | 44.7 (44.5) |

With stock settings the four-image runs used about 44% less CPU than copy. With a 50 ms
sampling interval the three-image runs used about 52% less CPU than their copy control.
The 99th percentile of `record_us` dropped from 17.29 ms on three stock images to 7.25 and
7.27 ms with longer sampling. Four images absorb much of the same jitter by queueing further
ahead. The measurements do not establish a worst-case execution time.

These are separate board profiles. The renderer never changes the CPU policy. Check
`/sys/devices/system/cpu/cpufreq/policy6/affected_cpus` for exactly CPUs 6 and 7 before
reproducing the trials on this board. With the 408000 kHz minimum unchanged, the longer sample
trial changed only `policy6/ondemand/sampling_rate` from 10000 to 50000 microseconds. The
minimum-frequency trial kept the original sampling rate and changed only `scaling_min_freq`
from 408000 to 1008000 kHz. Both affect other work on that cluster. Restore the initial
values when the trial ends. Keep the four-image option available for an unmodified host.

#### Full tour and accelerated motion

Use the 22 tracks from the installed Bodensee contrast tour, `--loop --laps 22`,
`--seconds-per-leg 20 --turn-rate 20 --replay-hz 60.07` and the same 1400-tile, 256 MiB DEM
and 512 MiB cartography budgets. For the accelerated tour use four seconds per leg without
the turn-rate cap. For the continuous orbit use 100 laps of the Innsbruck orbit above.

The 22-site normal-speed run took 1433 s. Four direct buffers with the stock CPU policy
delivered 79,294 moving flips with no missed refreshes. The longest moving interval was
16.88 ms. Two refreshes were missed during initial settlement. The analyzer checked 85,798
slot reuses including setup. Process CPU averaged 0.697 cores during motion. The median
and p99 frame-start-to-vblank delays were 58.79 and 61.93 ms.

Both pagers reported ready on every moving frame. No drawn synthetic tile lacked an elevation
binding. However, 57,195 moving frames included inherited elevation and all 79,294 included
a tile containing at least one no-data sample. The analyzer counts these frames separately.
Whole-tile flags cannot identify affected pixels. Of 1,425 completed fixed-height A* trials,
1,350 returned a path. Four releases lacked a covering snapshot. No search overran its release
interval and no glide update exceeded its publication deadline.

Fifty repetitions of the 1.296 s Friedrichshafen turn clip yielded 3,834 moving intervals,
no misses and a maximum interval of 16.80 ms. The clipped replay has no warm-up. It reported
107 moving frames awaiting terrain data, confined to its first two measured repeats.

#### Endurance, display delay and camera continuity

The four-image profile uses the stock CPU settings. The three-image profile uses 50 ms
sampling on CPUs 6 and 7. Both use linear DMA-BUF imports. The timing runs below preceded
the orbit clock correction. Columns after setup count only motion. The gap is the longest
time between consecutive displayed buffers. Delay measures frame start to vblank.

| Replay | Images | Setup misses | Flips | Missed | Max gap, ms | Median delay, ms | p99, ms | Max, ms | Above 60 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 22 tracks | 4 | 2 | 79,294 | 0 | 16.880 | 58.785 | 61.931 | 62.765 | 18,962 |
| 22 accelerated | 4 | 0 | 15,857 | 0 | 16.849 | 58.687 | 61.849 | 62.675 | 3,885 |
| 22 accelerated | 3 | 20 | 15,860 | 2 | 33.274 | 42.660 | 43.930 | 59.993 | 0 |
| LOWI, 100 turns | 4 | 0 | 72,152 | 0 | 16.871 | 58.890 | 62.006 | 62.579 | 18,734 |
| LOWI, 100 turns | 3 | 0 | 72,094 | 6 | 33.319 | 42.609 | 43.545 | 61.127 | 2 |

Four images delivered 167,303 measured moving intervals across the three workloads at
60.072 Hz with no skipped refreshes. The extra queue depth has a cost. Across these runs,
41,581 frames exceeded 60 ms of delay before including input sampling or panel response.
Use the four-image profile for smooth replay on an unmodified board. Neither profile
demonstrates a 60 ms upper bound for interaction.

The accelerated three-image misses were at Amlikon and Friedrichshafen. In the 100-turn
three-image run, the process used 0.520 CPU cores versus 0.643 for four images. Of six misses,
one GPU fence signalled 1.26 ms after the nominal vblank. The other five flip requests entered
the ioctl 0.174 to 0.349 ms before the deadline and returned 0.075 to 0.260 ms before it.
Each latched one refresh later. Submission before nominal vblank alone cannot guarantee
the controller accepts the update in time.

Both chart and terrain pagers reported ready throughout the two accelerated tours. One moving
frame awaited terrain data in the first turn of the four-image orbit. No frame awaited data
in the three-image orbit. All five runs still had whole-tile no-data flags. Both orbits had
no late glide jobs or A* release overruns.

**Camera rollover.** The original four-image orbit repeated a camera position at 11 of
99 lap boundaries. The panel still received new buffers. Resetting elapsed time to zero at
each crossing discarded the residual fraction of a frame, and the previous lap could have
already reached its clamped endpoint. Closed single-track orbits now advance on one continuous
filtered clock and keep the remainder. Route changes and clips retain their explicit resets.
The change applies only to simulated motion. Wall times and physical flip timestamps are unchanged.

The revised clock ran for 25 turns on the connected panel, on four images with stock settings.
There were 18,022 moving intervals at 60.072 Hz with no missed refreshes during setup or motion,
no repeated positions and no record sequence gaps. All 24 crossings advanced the simulation by
16.287 to 17.379 ms. The longest physical gap was 16.860 ms. Median, p99 and maximum delays were
58.848, 61.978 and 62.578 ms, including 4,483 delays above 60 ms. The process averaged 0.642 cores.

Both pagers reported ready on every moving frame. Of these, 13,748 included inherited elevation
and all included a tile with no-data samples. All 302 benchmark A* runs returned paths. There
were no unavailable releases, overruns or missed glide publication deadlines. Check visible
elevation coverage separately before drawing conclusions about terrain quality.

### Independent display supervisor

**Phase 1 bench, 2026-12-13.** For current operation see
[Phase 2](#interactive-qt-cockpit-and-producer-recovery). See the [protected display proposal](failure-response.md#protected-display-proposal)
and RKY-V-49 through RKY-V-53. This is a feasibility demonstration on the portrait panel. All readings,
warning inputs and page commands are simulated. The instrument generator has its own clock and does
not represent the replay aircraft. Use the existing single-process DMA-BUF path as the control.

#### Build and launch

In the configured RK3588 devcontainer, build the benchmark as above. For three planes set
`ROCKY_BUILD_PANEL_SUPERVISOR=1` for the WSI build. For the fourth plane also provide matching Qt 6
target headers. The test used the board's Debian arm64 Qt 6.4.2 libraries, offscreen platform plugin
and the headers extracted from the corresponding arm64 `qt6-base-dev` package. Use the directory
containing `QtCore` and `QtGui` as the include root. The sysroot must include libdrm, FreeType,
and for the four-plane test both Qt runtime libraries. No global installation of a display layer is needed.

```sh
export ROCKY_BUILD_PANEL_SUPERVISOR=1
export ROCKY_PANEL_QT_INCLUDE="$qt_stage/usr/include/aarch64-linux-gnu/qt6"
bash build/build-radxa-wsi-layer.sh
```

Deploy the installed binaries, Python launcher and matching WSI layer together with the existing demo
assets and B612 Regular. In the dedicated X input session, keep the same chart, environment and Vulkan
layer search paths. Remove the shell's DRM open and descriptor exports. The launcher opens the primary
node once and passes its file description only to the supervisor. Specify a fresh optional PID filename in
a private directory. Omit `--qt-page` for the three-plane trial.

```sh
# Use the existing Rocky command with all its arguments as "$@".
unset ROCKY_PANEL_FD ROCKY_X11_PRESENT ROCKY_KMS_CSV ROCKY_BENCHMARK_TRACE
exec python3 "$prefix/bin/rocky-panel.py" --device /dev/dri/card0 \
    --font "$font" --qt-page --pid-file "$private/session-$$.json" -- "$@"
```

For preflight on an unoccupied dedicated display, pass an open DRM master in `ROCKY_PANEL_FD` to
`rocky_panel_supervisor --test-four-planes` or `--test-only` for three. Both check an atomic test-only
request without changing the mode. Startup repeats the test before the actual modeset. An unsupported
combination fails startup. It cannot silently use software composition. The original dummy X server
still supplies window and touch input. The supervisor owns DRM scanout.

#### Connected hardware and process boundaries

The RK3588 drove HDMI-A-1 at 1200 x 1920 and 60.072 Hz on CRTC 88. The four-plane assignment below
was tested together. A separate three-plane run used 56, 136 and 152 for scene, instruments and alerts.
Plane IDs are observations from this kernel. The supervisor selects capabilities at startup.

| z | Plane | Pixel layout | Top-left | Size | Process |
| ---: | --- | --- | --- | --- | --- |
| 0 | 56, Cluster0 | XR24 | 0, 0 | 1200 x 1920 | Rocky with four imported DMA-BUFs |
| 1 | 136, Cluster1 | AR24 | 0, 0 | 1200 x 1920 | Qt 6 offscreen test page |
| 2 | 152, Cluster3 | AR24 | 0, 0 | 1200 x 144 | Simulated flight instruments |
| 3 | 168, Esmart1 | AR24 | 122, 172 | 956 x 98 | Simulated traffic or service status |

The launcher creates private sequenced Unix socket pairs. Each endpoint identifies one producer
session. The supervisor controls geometry, allocation and stacking. It offers buffers after modeset
so the first updates do not age while the panel initializes. Rocky imports four distinct linear
buffers with 4,800-byte pitch. Only the WSI worker waits on the render fence. It submits a ready
slot once the fence check succeeds and releases the previous slot only after a matching display
completion. The supervisor never waits for a client to render. A snapshot of the displayed content
and its sensor timestamp is outside this transport.

Instruments and alerts render through CPU FreeType using prepared B612 glyphs. Each receives only
a size-sealed staging file. The supervisor copies into private back buffers. Its fixed unavailable
labels require no client or font service. The separate Qt process paints one full-screen opaque
test page. The supervisor caches the page and switches between it and a transparent buffer on
request. The page extends under both protected regions. This exercises the boundary with a static
Qt surface. A production interactive Qt renderer and GPU-backed Qt buffer pool remain future work.


#### Scheduling and failure tests

The supervisor accepts one ready record per producer and allows one atomic commit in flight. It
commits when all connected producers are ready or at a cutoff 2.2 ms before the predicted refresh.
This leaves time for independently scheduled peers. Submitting on the first alert transition in an
early build cost 13 instrument updates during 20 toggles. A late peer cannot extend the cutoff.
Only a matching page flip returns ownership. Invalid sequences disconnect that producer. A ready
record aged 45 ms or more is retired while hidden. In this initial trial, loss of confirmed progress
for 45 ms withdrew the surface. The later [scene timer trial](#scene-timeout-selection) revises only that role.
A returning scene must show a second of fresh progress while hidden before redisplay.
These are transport timers. They do not measure sensor freshness.

For a controlled bench replay, resolve roles from the current launcher's PID file and bind to the
corresponding live processes with pidfds. Toggle the simulated warning with SIGUSR1 on the alert
producer. Use SIGUSR1 separately on the GUI producer for the opaque page. Check each transition
in the KMS slot log before issuing another. Suspend one producer at a time with SIGSTOP, confirm
unavailability and continued progress by the other producers, then resume with SIGCONT. Exercise
scene termination last. A disconnected producer stays withdrawn until the session is restarted.

The final four-plane injection run measured elapsed monotonic time from the test signal to the
kernel page-flip timestamp. All times are milliseconds. Recovery starts at resume.

| Stimulus | Withdrawal | Recovery | Separate traffic activation during fault |
| --- | ---: | ---: | ---: |
| Scene suspended | 50.272 | 1047.439 | 16.897 |
| Instrument producer suspended | 64.240 | 13.971 | - |
| Alert producer suspended | 61.885 | 12.166 | unavailable |
| Qt suspended with opaque page selected | 59.631 | 7.536 | 26.308 |
| Scene terminated | 56.327 | restart required | 21.694 |

With the opaque page running, an alert latched in 27.640 ms. The kernel reported both protected
planes above the page. Across the five withdrawals, the time from the affected producer's last
confirmed update to replacement was 49.866 to 49.951 ms. An earlier 80 ms watchdog missed the
100 ms **bench withdrawal** target at 100.626 ms after process termination. Socket closure can lag
process termination during graphics cleanup. With the shorter timer, three successive four-plane
tests measured 54.847, 66.005 and 56.327 ms from termination request to withdrawal.

A separate relay held scene record 160 for 221.529 ms **after** GPU completion. The scene was
withdrawn, the old record retired while hidden and record 223 displayed after requalification.
An alert latched in 21.555 ms during the delay. Duplicating record 329 disconnected the scene and
withdrew it 15.676 ms after detection. This exercised transport delay and protocol rejection.
It did not induce a GPU hang.

#### Cadence and resource use

Compare differences of periodic KMS counters after scene qualification. Count scene flips separately
from instrument and alert updates and the Qt heartbeat. A heartbeat can reuse an unchanged page.
A flip does not guarantee distinct pixels, fresh input or complete terrain.

* In the 30 fps capped trial, 1,605 scene flips in 53.669 s accompanied 3,224 refreshes, with
  3,224 updates on each CPU plane and 3,224 GUI heartbeats. Fourteen simulated alert activations
  took at most 32.651 ms.
* In the final Innsbruck replay, 6,851 refresh intervals in 114.046 s matched 6,851 scene flips,
  instrument and alert updates and GUI heartbeats apiece. Thirty warning activations took
  16.194 to 31.566 ms with a median of 23.868 ms. Clearing took at most 32.898 ms.
* In the accelerated 22-route tour, all four counters advanced by 22,320 in 22,320 refreshes
  over 371.552 s. This spans the first periodic sample with a visible scene through the first
  sample after lap 22, including transitions. No producer fault was logged. Four simulated traffic
  activations took 17.682 to 32.955 ms.
* In an 85.338 s sample, Rocky averaged 0.6472 CPU cores. The supervisor used 0.0527, instruments
  0.0499, alerts 0.0060 and Qt 0.0080, together adding 0.1166 cores. These process times exclude
  the launcher and other system work.

These are engineering observations. D03 requires measurement from the final input byte through
visible light. The trial had no live PowerFLARM input, optical sensor or independent reversion.
It cannot establish worst-case latency, isolation from a late DMA-BUF writer, system-wide resource
bounds or tolerance of a shared GPU, kernel, controller, supervisor or panel failure. The private
sockets separate sessions within one user account. They provide no OS-level privilege separation.

### Interactive Qt cockpit and producer recovery

**Phase 2 bench, 2026-12-13.** Implementation commits `f74db4aa` and `52c76cd9` supersede the
static page and manual restart behavior of [Phase 1](#independent-display-supervisor). The portrait
demo now uses the following controls. The flight instruments and warning input remain simulations.

| Action | Effect |
| --- | --- |
| Tap **Map** at upper right | Open the sheet over synthetic vision. The lower chart and inset remain accessible. |
| **Zoom in**, **Zoom out**, **Recenter** | Change chart scale or reset the scale and pan to ownship. |
| **Layers** | Switch airspaces, airfields, heliports, reporting points, obstacles and navaids on the chart. |
| **Replay** | Hold or resume the camera pose. Rendering, input and supervision continue. |
| **Status** | Check the current track, playback state and chart zoom. |
| Tap a chart feature, then **Map** and **Inspect** | Read the selected item and up to three details. **Clear** deselects. |
| **Close** | Return to the small Map target. Filtered and Paused remain visible when applicable. |

Use the [Phase 1 build commands](#build-and-launch) with a fresh benchmark install, matching launcher,
WSI layer and supervisor clients. Enable `--qt-page` and use a continuous `--loop` with `--side-map`
and chart interaction enabled. The native input server must expose XI 2.2 at 1200 x 1920. The Qt target
also needs the XCB and XCB XInput headers in the target dependency tree and the corresponding board
libraries. The launcher creates the cockpit session identifier. Do not set it by hand. Keep each PID
filename unique, and confirm the current launcher and live process identities before any fault injection.
An unclean X session shutdown can leave an obsolete PID file. Set `ROCKY_COCKPIT_TRACE=1` for diagnostic
paint and latch logging. Without the Qt launcher, the existing standalone replay toolbar is unchanged.

#### Interaction and isolation

* Qt uses B612 and the DS1 day palette. A single X input-only window follows the acknowledged
  controls. The closed target is 246 px square. The open sheet occupies x 12 through 1187 and
  y 288 through 947. Cells are 246 px square with 56 px gaps. The chart retains native pan, pinch
  and picking. Verify dimensions and reach on installed equipment separately.
* A matching release is required. Leaving the original control cancels it. Additional contacts
  in the Qt region cancel the command. The supervisor reports the committed scene and alert state
  in the GUI acknowledgement. A warning or loss of the alert surface dismisses the sheet and
  inhibits Qt actions. No cockpit command can clear a traffic warning.
* The supervisor copies changed Qt frames only within its assigned 660-row band, alternating two
  private buffers. This bounds a changed frame to 3,168,000 copied bytes instead of 9,216,000.
  The rest stays transparent. Unchanged refreshes acknowledge the cached surface without copying.
* A local nonblocking sequenced socket links Qt and Rocky. Commands are handled between frames.
  Rocky returns effective visibility, selection and replay state. The peers exchange idle updates
  at 10 Hz, reject records older than 250 ms and drop quiet sessions after 500 ms. A connection
  loss after chart commands resumes the demonstration and enables its six categories so a vanished
  UI cannot silently leave the scene paused or filtered. No commands are replayed on reconnect.
* The inspector is a short preview. It omits longer properties and does not enumerate every
  overlapping volume. Layer names match the six categories of the installed openAIP package.
  Filtering the chart does not alter synthetic airspace geometry or the protected planes.

#### Independent restart policy

The supervisor retains DRM ownership. The launcher monitors progress and reaps only the failed
producer. It hands off a new, generation-tagged session on a private sequenced socket. Replacement
waits until the old front and any submitted image retire. An allocation worker prepares a fresh
Rocky DMA-BUF pool. CPU producers get fresh sealed staging memory. A new scene stays masked during
one second of continuous confirmed progress. Short interruptions can recover in the same session.

The initial 45 ms transport watchdog masked stale surfaces. After two seconds without confirmed
progress, the launcher requests termination and escalates after 250 ms. Initial startup allowances
are 30 s for Rocky and 5 s for each overlay. After exit the launcher delays retries from 250 ms
up to 2 s and allows three retries per role per rolling minute. The launcher publishes current PIDs
by atomic file replacement. A restarted warning simulator inherits its last committed toggle. The
unavailable indicator occupies its plane during replacement. A future real feed requires independent
input freshness and validity checks.

#### Connected panel measurements

Innsbruck / LOWI used the Phase 1 four-plane assignment at 60.072 Hz. The tests below used the
connected Radxa and XTEST pointer events through the input-only X server. Times start at injected
input or signal and end at the kernel flip timestamp. These exclude touchscreen acquisition,
panel scan position and optical response.

An early build repeated all four layers on 65 of 2,790 refreshes. The launcher's 200 ms health
pulse could submit an empty commit just after the twelfth refresh and take the next one from
producers. Moving the idle commit to the normal cutoff yielded 3,162 consecutive updates on every
layer in 52.637 s. A full-size Qt copy still coincided with one repeated refresh during interaction.
After bounding the copy, the following checks passed on the final build.

* The control sequence delivered the expected 18 scene commands, including toggling each of six
  categories off and on, selecting a heliport and clearing the selection. Leaving a held key
  and returning canceled it. Traffic interrupted a held zoom and prevented another press.
  All four counters advanced by 682 over 682 intervals. Across 29 accepted control presses,
  observed feedback was 17.538 to 33.317 ms with a 25.054 ms median.
* An approximately 450 ms Rocky suspension recovered without replacement. The scene reappeared
  1,020.654 ms after resume. Termination and sustained suspension were then tested separately on
  every producer. All unaffected process identities, including the supervisor, stayed unchanged.
  The alert simulator recovered active in both tests. A paused replay with hidden airspaces
  returned to playing with all categories enabled after GUI loss.
* The final post-recovery sample showed 5,514 scene updates in 5,518 intervals over 91.856 s.
  Instruments, alerts and Qt each advanced 5,518 times. Subsequent zoom and recenter commands
  were accepted by the replacement scene. These counters do not prove unique or complete imagery.

| Producer | Exit to mask, ms | Exit to return, ms | Freeze to mask, ms | Freeze to return, ms |
| --- | ---: | ---: | ---: | ---: |
| Qt | 17.862 | 350.794 | 51.117 | 2964.237 |
| Instruments | 19.979 | 319.617 | 59.766 | 2889.633 |
| Simulated alerts | 20.474 | 320.090 | 62.676 | 2875.955 |
| Rocky | 58.421 | 4569.658 | 53.544 | 7261.491 |

Exit starts at SIGKILL and freeze at SIGSTOP. Return means the first available surface from the
replacement, including the restart delay and any qualification period. During Rocky or Qt loss,
four separate traffic activations latched in 19.150 to 28.881 ms. The two fault runs also recorded
three missed scene intervals outside deliberate scene masking. No service restart occurred.

Transient ARM64 Qt tests covered 19 valid taps, cancellation and unavailable states, and seven
raster masks. Mock tests exercised generation rejection, restart budgets, descriptor ownership
and retirement order. Shared GPU or kernel failure, uninterruptible tasks, loss of display
supervision, hardware reversion, optical deadlines and actual flight inputs remain outside this
bench. No D03 or D06 acceptance decision follows from this work.

#### Scene failure indication and rapid zoom

For a lost Rocky scene the portrait demo replaces the stale image with a dark field and a red X
below the 144 px instrument strip. The supervisor prepares the image at startup and switches to it
independently of Rocky. The chart, inset and synthetic vision share one scene buffer and fail together.
The instrument, traffic and Qt planes remain independent and retain their own failure indications.
The affected area identifies the failed scene in this trial. This is a demo exception to the named
indication in [D03](failure-response.md). The formal timing and requalification criteria are unchanged.

The observed zoom interruption on 2026-12-13 was a scene progress timeout, without a producer restart.
The controller withdrew the scene 49.959 ms after its last confirmed flip and restored it 1.032 s
later. The last accepted command was a zoom in to 0.134 times nominal after zooming out.

Native and ARM64 tests produced identical fallback pixels and checked opacity, width, symmetry,
row padding and the protected top band. On the panel, a 450 ms scene suspension selected the fallback
50.053 ms after the last confirmed flip and restored the scene 1.025 s after resume. To exercise zoom,
open Map and alternate 11 zoom-out and 11 zoom-in presses three times at about seven presses per second.
The trial reproduced one withdrawal during the return from a wide view. Rocky accepted 60 of 66 presses.
Qt, instrument and alert counters advanced on all 1,271 measured refreshes. The controller timestamps
do not identify which part of scene processing delayed the frame. The instrumented follow-up below examines that delay.

### Rapid chart zoom and scene progress on the 60.07 Hz portrait panel

The earlier withdrawal is reproducible. A separate instrumented occurrence exposed a 99.873 ms
gap between scene flip receipts. The first receipt after the gap was already hidden. Frame 991
took 109.878 ms on the CPU timeline, including 21.992 ms in acquire, 11.479 ms in update
(10.685 ms in deferred release) and 76.135 ms in record and submit. The pager update took
0.324 ms and chart preparation 3.747 ms. These are nested timings. During that frame 99 tile
resource preparations began. Five ran for 67 to 77 ms, overlapping the long submission. The GPU
completion signal arrived 91.693 ms after the preceding flip, before the next scene could be sent.
A longer watchdog alone would still have withdrawn this scene. The traces show concurrent graphics
resource work but do not isolate an internal driver lock.

The 512 MiB cartography cache retains source data. The primary map's `--tile-cache 1400` does
not control the secondary map's render resources. The packaged chart requested retention of 64
tiles, which evicted zoom levels being revisited. Use `--chart-tile-cache 1280` for this panel
and workload. This overrides only the side or inset pager, preserving the pack, DEM and other
profiles. The target is a count, not a byte limit or hard cap on the active set.

In each run, start a new renderer, open Map, recenter and press zoom out 11 times then in 11
times at 145 ms intervals. Repeat five times during two Innsbruck turns. The OS page cache was
not cleared. Count from the first burst through 3.6 s after the start of the final burst. Exclude
startup and intentional replay exit. A miss is an intervening refresh without another Rocky
receipt. Hidden acknowledgements are counted separately from visible output.

| Chart retention and trial | Tile preparations | Frames awaiting chart paging | Misses | Longest gap | Hidden receipts |
| --- | ---: | ---: | ---: | ---: | ---: |
| 64, original | 4,222 | 151 | 66 | 99.873 ms | 56 |
| 64, two workers | 4,133 | 188 | 64 | 49.949 ms | 0 |
| 1,600 | 643 | 33 | 36 | 33.347 ms | 0 |
| 1,024, original 45 ms timer | 643 | 36 | 35 | 33.391 ms | 0 |
| 1,024, 65 ms trial | 643 | 38 | 34 | 33.378 ms | 0 |
| 1,024, 60 ms trial | 643 | 34 | 34 | 33.370 ms | 0 |
| 1,280, selected 60 ms profile | 643 | 33 | 31 | 33.377 ms | 0 |
| 1,024, recenter only | 4 | 0 | 0 | 16.792 ms | 0 |

The selected profile accepted 110 of 110 zoom presses versus 101 of 110 originally. A second
test reached minimum scale by pressing out 16 times and back in 16 times, at 130 ms intervals,
four times. Over the bursts through 4.5 s after the start of the last burst, 1,024 retained tiles
still caused repeated work (1,627 preparations, 85 frames awaiting chart paging, 49.930 ms maximum
gap). With 1,280, the peak resident chart count reached 1,201. Preparations fell to 761, with
57 frames awaiting paging, all in the first burst. All 128 zoom commands arrived, the longest
gap was 33.405 ms and there were no hidden receipts in either wide test. A renderer RSS sample
of about 3.2 GiB and zero process swap does not close the D08 physical memory accounting.

At 1,024 and 60 ms, hiding only chart airspaces reduced missed refreshes from 34 to 2, the
same count as hiding all six chart overlays. Preparations stayed at 643. The 95th percentile
of chart preparation fell from 9.424 to 5.757 ms. With airspace enabled the tint and path
phases took 2.426 and 2.200 ms at their individual 95th percentiles, versus 0.252 ms for labels.
These CPU percentiles are not additive or measures of GPU time. Profile the fill and multi-stroke
boundary passes next, retaining the original geometry for picking. The demo keeps airspaces on.
These are short trials, not a worst-case bound or proof of complete 30 Hz output.

For a diagnostic run, pass `--loop --laps 2 --output <frames.csv> --interactive-capture` to
the supervised Qt side-map scene. Set `ROCKY_BENCHMARK_TRACE` and `ROCKY_KMS_CSV` to fresh
stage and receipt CSV paths inside a one-shot scene wrapper after the launcher environment
filter. Have the wrapper retain its session descriptor and wait for the renderer to exit so
the CSV writers finish before a replacement is requested. Disable capture for the replacement.
Check the row counts and sequence continuity, match each queue timestamp to its frame interval
on the monotonic clock and check for dropped scopes. Repeat without tracing for normal operation.

### Scene timeout selection

The 45 ms silence threshold used above also trips on a gap of three 60.07 Hz refreshes.
The trial uses **60 ms for scene progress only**. A 65 ms trial crossed the fourth refresh's
normal commit cutoff (about 64.4 ms including the 2.2 ms lead). Other producers kept submitting,
so the fallback could only be latched on the fifth refresh. An explicit disconnect or protocol
failure still bypasses this timer. A killed renderer may hold its socket during teardown.

| Test on Rocky scene | 65 ms timer | 60 ms timer |
| --- | ---: | ---: |
| 450 ms pause | 83.305 ms | 66.651 ms |
| Kill | 83.232 ms | 66.576 ms |
| Sustained stop | 83.318 ms | 66.701 ms |

Values run from the last confirmed scene flip to the fallback flip. From fault injection instead,
the 60 ms runs measured 71.967, 82.970 and 77.600 ms respectively. The short pause recovered
without replacement. Kill and sustained stop each replaced only the scene. Simulated alert
activation during these latter faults took 22.119 and 20.536 ms from test signal to flip.
These are controller timings, excluding physical pixel response and input processing upstream
of the injected signals. The transport test does not qualify content validity or prove D03.

### Phase 3 recorded scene supervision and chart performance

**2026-12-13, RK3588 portrait bench.** The next step after producer recovery addresses
RKY-RT-003 through RKY-RT-006 and RKY-DSP-009. This is a monitored replay. It uses no real
aircraft timestamps. Deploy the benchmark, panel layer, launcher and all producers as a set.
The protocol version changed. Only scene Ready messages carry the 40-byte evidence extension.
The supervisor requires a valley `--loop` scene. Standalone presentation needs no host callback.

The viewer samples the replay clock before updating the camera. During synchronous Vulkan
presentation the WSI layer consumes that frame's submission context once, after record traversal.
It puts the VSG frame number plus one, sample time, separate camera fingerprints, requested
views, deliberate hold and paging status on the swapchain image. Both requested terrain traversals
must have drawn tiles. A configured chart overlay must also prepare and record new indexed geometry.
The FIFO worker sends the evidence for that slot after GPU completion. The session socket separates
generations. The supervisor confirms progress on a matching display event.

The display owner compares both camera fingerprints and its own flip timestamps independently
of transport serials. Pausing the replay and the deliberate initial hold allow static cameras
but still require fresh samples and new records. A repeated moving camera has a 60 ms allowance.
Reject missing, reordered or future evidence, changes in requested views, and samples aged 80 ms
at admission. The 100 ms sample limit also applies at latch. A pending atomic commit cannot extend
detection past 100 ms from the last observed motion. The previous sample may age beyond 100 ms while
the controller finishes a pending replacement. This path cannot interrupt scanout. A late front stays pinned through the corrective flip.

The red X covers the shared scene. The protected surfaces continue independently. A recovered
scene must show one second of fresh progress with both requested pagers settled. A partial frame
resets this dwell. In normal motion the bench records partial paging without blanking the scene.
Settled means that requested tile geometry and initial payloads are present. It does not certify
data quality, pixel coverage, glide readiness, source integrity or independent writer containment.
The producer reports poses and intentional holds. These are not measurements of actual pixels.

Use the [interactive capture procedure](#rapid-chart-zoom-and-scene-progress-on-the-6007-hz-portrait-panel)
and run the following command after the renderer exits.

```sh
python3 build/rocky-benchmark/analyze-panel.py --supervised frames.csv flips.csv
```

The analyzer checks the paired viewer record, sampling clock, pager bits, slot alternation,
fences when timestamped, display sequence, and visible pose progress. It excludes hidden
acknowledgements from cadence and latency. It counts a return to the mask separately. There is
no initial modeset offset in this transport. In these captures, the first 144 receipts in each
Innsbruck trial were behind the startup mask. All subsequent receipts were visible. Shutdown
after each bounded replay deliberately causes a loss of scene progress outside the trace.

| 1,280 retained chart tiles | Normal zoom | Zoom to limit |
| --- | ---: | ---: |
| Accepted zoom presses | 110 / 110 | 128 / 128 |
| Matched records | 1,615 | 1,595 |
| Visible receipts | 1,471 | 1,451 |
| Both pagers settled while visible | 1,436 | 1,397 |
| Missed refreshes, prior / current | 31 / 25 | 44 / 36 |
| Longest visible interval | 33.393 ms | 33.373 ms |
| Sample to flip p99 | 75.487 ms | 75.315 ms |
| Sample to flip maximum | 77.640 ms | 82.563 ms |

The chart now accumulates offscreen winding before sorting crossings, combines identical
scanline spans, reuses projected endpoints and avoids evaluating fully covered box interiors.
Boundaries and chart picking use the original geometry. In the five normal zoom bursts, p95
chart preparation fell from 9.406 to 7.464 ms. The fill phase fell from 2.450 to 1.384 ms and
paths from 2.205 to 1.506 ms. The comparison includes the new monitoring work and is one run
per configuration. These results still include missed 60 Hz refreshes and partial frames.

The three-track replay used `fast-flip.tour.json`, four seconds per leg and three laps.
Kloten, the Inn Valley and Friedrichshafen produced 2,957 matching receipts. From the first
visible scene there were 2,806 consecutive visible receipts, zero missed refreshes, zero
withdrawals and a maximum interval of 17.672 ms. The sample-to-flip maximum was 63.276 ms.
The pagers reported settled on 763/763, 978/1,021 and 995/1,022 visible frames respectively.
This includes the intentional holds. In particular, 70 visible frames were still paging.

#### Failure and recovery evidence

Transient C++17 tests exercised the supervisor and scene client with real local sockets and
simulated display events. All 30 cases passed, including repeated cameras with advancing sample
times, static holds, interrupted recovery, reset across generations and a late pending flip.
Twelve altered trace checks rejected malformed fields or a frozen moving camera. Chart checks
covered 230,000 generated fill rows, 400,000 clips and shader compilation and SPIR-V validation.

On the board a transient relay passed the real DMA-BUF descriptors, slots and receipts and
changed only scene evidence. Freezing the synthetic camera key for 14 frames with the chart
advancing selected the red X 65.988 ms after injection. Freezing only the chart key took
65.868 ms. These are control-plane fault injections, not frozen pixels. A repeated viewer record
and a backdated, out-of-order sample were masked in 15.873 and 16.162 ms. Healthy progress
restored the scene after the qualification dwell. Twelve partial records during normal display
did not blank the scene. The Qt pause and resume controls also worked without withdrawal.
A real scene stop, resume and process termination exercised replacement independently of Qt.

One early test measured **184.133 ms** from the request timestamp to simulated alert activation
during Rocky teardown. It logged and flushed before sending the signal. No timestamp after that
write was available. The next toggle followed after 479 ms instead of the planned 320 ms.
The [timing investigation](#simulated-alert-timing-and-the-184-ms-outlier) below reproduces
the logging delay. Subsequent runs timestamped immediately before and after the signal.
In one burst test 180 signals gave only 179 transitions. At a batch boundary signals
were less than 2 ms apart and ordinary SIGUSR1 notifications can coalesce. A toggle signal
is unsuitable as a real alarm transport.

With the burst boundary corrected, 180 spaced changes over three Rocky kills produced 180
matching alert transitions. The 90 activations took 16.691 to 33.043 ms from immediately
before signal delivery to KMS latch. Signal calls took 11 to 86 microseconds. The three
replacement scenes became visible 5.78 to 6.39 seconds after withdrawal. The independent
alert path remained active during recovery. The original recording is retained for comparison.
No optical, PowerFLARM input, kernel failure, worst-case latency or flight acceptance claim
follows from these controller measurements.

#### Simulated alert timing and the 184 ms outlier

The original injector timestamped the request, synchronously flushed a line to the SD card,
then sent SIGUSR1. A stalled output delayed the stimulus and charged the wait to display latency.
The board's original monotonic timestamps separate the following intervals.

| Event | Time in microseconds |
| --- | ---: |
| Injector timestamp before logging | 59,248,714,525 |
| First active alert sample after reading the signal | 59,248,882,091 |
| First active KMS flip | 59,248,898,658 |
| Next request, following a 320 ms sleep | 59,249,193,729 |

The 184.133 ms comprises 167.566 ms before the active sample and 16.567 ms from sample to latch.
In the surrounding 31 refreshes the alert plane received 31 updates. The previous alert sample
was inactive. The two request timestamps were 479.204 ms apart, leaving 159.204 ms beyond the
programmed sleep. Journal receipt of independent KMS and Qt messages lagged their event times
by 205.276 and 189.105 ms. The original trace lacks a signal boundary. Its exact pre-send delay
and the particular kernel wait on that occasion cannot be reconstructed.

During reproduction on the same board, a buffered log append took 224.558 ms while a separate
temporary file on the same SD card was being synchronized. The writer was sampled sleeping in
[Linux JBD2 do_get_write_access](https://github.com/torvalds/linux/blob/v6.1/fs/jbd2/transaction.c#L902).
This reproduces storage blocking in the injector. A separate controlled trial delayed only a
pipe reader to isolate the effect of output backpressure. All times below end at KMS latch.

| Consumer delay | Old request to flip | Old send to flip | Corrected request to flip |
| ---: | ---: | ---: | ---: |
| 0 ms | 23.589 ms | 23.124 ms | 25.622 ms |
| 160 ms | 190.386 ms | 28.931 ms | 28.841 ms |
| 225 ms | 257.842 ms | 31.292 ms | 18.016 ms |
| 450 ms | 479.423 ms | 28.090 ms | 27.388 ms |

The installed `measure_alerts.py` opens the simulator pidfd before the burst, records monotonic
times immediately around the send, and writes the trace after the final clear. The mixed fault
exercise uses the same pulse helper and defers logging. With Rocky killed three times, simulated
activations 105 ms after each termination request took 17.571, 19.696 and 25.857 ms from send
to latch. A separate session with concurrent SD writes matched all 180 spaced transitions.
The maxima were 0.534 ms for scheduler lateness, 0.118 ms for the signal call, 32.864 ms
from just before send to latch, and 32.985 ms from scheduled request to latch. These are
independent maxima. No storage or panel settings and no watchdog deadlines changed.

Use the active demo's PID file and matching installed tools. Start with the simulated alert
inactive, with no other alert injector. Collect only this session's events. For example, on
the bench with `bin` and `pidfile` set to the install's bin directory and current session file,

```sh
start=$(date +%T)
python3 "$bin/measure_alerts.py" capture --pid-file "$pidfile" --pairs 90 --interval-ms 135 >requests.csv
sudo journalctl -b -u rocky-demo.service --since "$start" -o cat --no-pager -g 'KMS slot role=Alert' >flips.log
python3 "$bin/measure_alerts.py" report requests.csv flips.log >alert-timing.csv
```

Check the output for any missing or coalesced transitions. The report rejects mismatched counts,
state order, sequences, clocks and mixed captured process IDs. If a journal write is delayed, read
the same time window again after it drains. Use the embedded monotonic times for analysis. Retain
both scheduled-to-flip and send-to-flip results. Neither covers a real PowerFLARM message or optical
response. The original outlier is evidence of a flawed stimulus path and cannot establish a display
deadline failure or a pass.

### Phase 3 terrain integrity on the Radxa

#### What a frame establishes

A pager can finish while a child still uses parent imagery, a post is missing, or a distant tile
extends beyond the regional pack. Keep the supervisor's scene freshness and paging tests separate
from RKY-DEM-003 through RKY-DEM-009. The scene watchdog cannot assess a DEM.

- `*_requested` counts resolved patches at requested geometry and texture level, including masked
  textures. `*_inherited` counts parent textures. `*_failed` counts explicit elevation read and model
  preparation errors. A driver reporting unavailable data gives no proof of an I/O failure.
  `*_filled` and `*_resampled` identify visual composites with a lower layer and a coarser donor.
- `*_native_covered` and `*_native_attributed` count whole tile footprints with complete native heights
  and with complete heights plus source masks, respectively. `*_edm` and `*_flm` contain the union of
  code bits for intersecting posts, including the interpolation border. The edited, infilled,
  interpolated and HEM columns describe that source. No native evidence is available on an
  imagery-only view. Zero flags there give no assurance about data quality.
- The synthetic shader tests every positive-weight contributor on masked elevation textures.
  It checks mesh support and the texture footprint at the fragment, using the published scale and bias.
  A second check applies the regional native bounds and a 32 by 32 bit mask built at tile creation.
  The latter conservatively covers each cell intersecting a missing or rejected native contributor.
  This can expand small gaps at coarse LOD. Inherited geometry, a national survey and an averaged
  overview cannot remove that hatch. The mask never writes heights into the analysis grid.
- Source holes stop the glide footprint query even when the displayed terrain has alternative data.
  Quality rejection happens when packing. Explicit `--reject-edm` and `--reject-flm` policies turn
  the chosen classes into missing heights before extrema generation. The regional demo rejects voids
  and retains other classified heights. This is an evaluation policy pending acceptance of sources.

#### Native pack and replay

`prepare-copernicus.py` supplies the three aligned source masks to `pack-dem.py`.
RKDEM03 retains the RKDEM02 Float32 block layout and appends two bytes per post, block ordered.
Bits 0 through 3 store EDM, 4 through 7 store FLM and bit 8 indicates available HEM.
The final word of each block and cell index combines EDM bits 0 through 13, FLM bits 14 through 29
and HEM missing/present bits 30 and 31. See the [Copernicus DEM Product Handbook][dem-handbook],
sections 1.2.5.1 through 1.2.5.3. The HEM flag conveys availability only.
RKDEM02 remains readable with unknown provenance. Use the same version of the library, shader
directory and application. The cache budget covers both height and quality storage in each window.

```sh
python3 build/rocky-benchmark/pack-dem.py "$p/ellipsoid.tif" quality.dem --copernicus-quality "$p"
```

For the 1200 by 1920 supervised benchmark use the normal paired bounded interactive capture and
`--valley-dem quality.dem`. For a separate diagnostic capture set `ROCKY_TERRAIN_AUDIT=1`
in the benchmark environment and omit the 3D airspace overlay. The diagnostic palette distinguishes
direct texture, inherited texture and unknown terrain in the upper 1200 by 960 scene. For serials divisible by 60, a
visible scene gets a synchronized DMA-BUF read after the latch and before slot reuse.
Only intact signatures count. Translucent walls can overwrite all tags. Such a sample fails the
audit. Counts exclude sky, overwritten pixels and separate display planes. Diagnostic captures
include CPU readback costs and do not measure normal cadence or optical output.

```sh
python3 build/rocky-benchmark/analyze-panel.py --supervised --terrain-audit frames.csv gpu.csv
```

#### Radxa observations on 13 December 2026

The 18,793 by 5,005 regional grid retained all 5,880 height blocks byte for byte. The 584,142,848-byte
RKDEM03 file had SHA-256 `b6c146934c5b07c7e01056554cc3971f9314d375457f43580abb587cdf404cf3`
on both machines. Verify the input hashes against the original manifest and keep a separate
manifest for a derived deployment. The legacy file remains in place. A shifted quality mask failed
packaging. The 256 MiB cache retained its two-slot budget.

The board passed 317,174 assertions across 146 cases. Transient checks compared 168,300 point
queries between mapped and resident grids, cross-checked height against RKDEM02, exercised EDM 2
and 3 rejection and verified 501 rectangles against independent NumPy reductions. A cropped LOWI
fixture with a 107 by 90 post gap east of the orbit and a single missing post to the west produced
an unknown mask even with the original survey and base layers. The largest of 25 audited samples
had 377,900 unknown pixels. This count includes the cropped pack boundary. The last glide report
clipped 40 sectors. A separate aligned visual and analysis gap control also produced a hatch.

| Regional scene | Visible receipts | Receipts using parent textures | Sampled scenes | Direct terrain pixels |
| --- | ---: | ---: | ---: | ---: |
| Kloten | 763 | 387 | 13 | 6,610,230 |
| Innsbruck | 1,010 | 444 | 17 | 9,685,157 |
| Friedrichshafen | 1,017 | 645 | 17 | 8,529,558 |

Every visible receipt included a texture marked for NoData and at least one patch without full
native coverage. Across 47 sampled scenes, no surviving terrain signature indicated an inherited
texture or a gap. Sampling cannot rule out brief substitutions. A preliminary overlay-on diagnostic
caught 2,856 inherited pixels during the Friedrichshafen transition and lost all signatures in
eight other samples. The analyzer rejected that run. Use the isolated audit for coverage and the
full scene for cadence. Edited, externally filled and interpolated source posts occurred in regional
tile footprints. Direct texture counts do not imply unmodified source heights.

With the full chart, survey, enhanced relief, airspaces, glide inset and shared search, the normal
three-site run had 2,951 matched receipts. Of 2,797 visible receipts, 2,730 had both pagers settled.
There were zero active withdrawals, missed visible refreshes, explicit elevation failures and
glide publication deadline misses. Maximum visible flip interval was 16.832 ms. The camera sample
to flip median, p99 and maximum were 58.713, 61.899 and 62.244 ms. After the last bounded receipt
the scene expired while the recorder exited and the supervisor replaced it.

At the restored 0.396 chart zoom and layer mask 27, missed refreshes recurred around one part of
the Innsbruck turn. The previous live scene delivered 3,530 flips in 59.86 s with 66 misses.
The revised scene delivered 3,497 flips in 59.35 s with 68 misses and no scene withdrawal.
These two journal samples are about 59 flips/s each. The uninterrupted scripted run does not
establish uninterrupted delivery during this orbit.

[dem-handbook]:
  https://dataspace.copernicus.eu/sites/default/files/media/files/2026-10/geo1988-copernicusdem-spe-002_producthandbook_i6.1.pdf

## Remaining acceptance

Check cross-border source ages, national datum control points, rejection policy and uncovered areas.
Extend the sampled scene audit to cover all frames, including transitions and translucent overlays.
Measure distinct complete scanout frames under representative input, weather, traffic and system loads.
The full 8-inch panel evaluation, production Qt integration, D03 failure coverage, D07 route solver,
D08 total physical residency accounting and flight-use decisions remain open.

[geoid]: https://cdn.proj.org/us_nga_egm08_25.tif
[tile]: https://copernicus-dem-30m.s3.amazonaws.com/Copernicus_DSM_COG_10_N47_00_E011_00_DEM/Copernicus_DSM_COG_10_N47_00_E011_00_DEM.tif
