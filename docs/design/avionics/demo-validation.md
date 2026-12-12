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

## Regression checks

- The existing suite passed all 146 cases on Windows and all 146 on the cross-built ARM binary through
  QEMU with its original shader sources and EGM96 grid. The initial physical-board suite run failed
  the EGM96 case and the two source-tree-only shader cases. The installed EGM96 grid restored the geoid
  case. All 144 portable cases passed on the physical board with the source-tree shader cases excluded.
  Board rendering exercised chart and terrain shaders through Mali separately.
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

## Remaining acceptance

Complete representative Copernicus regional packs and cross-border source-age and coverage trials.
Resolve visible essential paging at normal flight speed, then measure distinct complete scanout frames.
The full 8-inch panel evaluation, Qt integration, D03 independent failure injection, D07 route solver,
D08 total physical residency accounting and flight-use decisions remain open.

[geoid]: https://cdn.proj.org/us_nga_egm08_25.tif
[tile]: https://copernicus-dem-30m.s3.amazonaws.com/Copernicus_DSM_COG_10_N47_00_E011_00_DEM/Copernicus_DSM_COG_10_N47_00_E011_00_DEM.tif
