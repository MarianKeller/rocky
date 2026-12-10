# Offline DACH performance benchmark

`rocky_benchmark` exercises Rocky's regular terrain paging, GDAL elevation and analytic vector paths.
Each site uses a fixed frame-indexed camera path in Berlin, Zürich, or Innsbruck. A pass starts with a
stationary view, pans east, zooms toward street level, and returns to the start. Replays use identical
poses in the same process, so a warm replay can reuse the engine's resident data. The first pass is
the first visit in that process. The operating system's file cache can already contain the data.

## Prepare the offline data

Run the preparation on a Linux host or in the devcontainer with Python 3.9+, `curl`, `gdal-bin`, and
the GDAL Python bindings installed. On Debian the bindings package is `python3-gdal`.
Set `OPENAIP_API_KEY` in the environment for the first download. The preparer reuses the saved
`openaip-dach.json` snapshot in the input cache. Use a fresh cache when updating the snapshot.

```bash
/usr/bin/python3 build/rocky-benchmark/prepare.py --scope routes \
  --cache "$HOME/.cache/rocky-benchmark-data/raw" \
  --output "$HOME/.cache/rocky-benchmark-data/routes"
```

Both scopes use the complete openAIP Core API snapshot for Germany, Switzerland, and Austria.
`routes` supplies elevation around the three camera routes. For regional elevation, replace `routes`
with `full` in both arguments. That downloads GEM-15 tiles over the DACH bounding rectangle,
including a margin beyond the country borders, and requires substantial download time and disk space.
Put `dach.map.json`, the COGs, `openaip.gpkg`, and `manifest.json` on the SD card.

The DEM starts with the bare-earth DTM band of GEM-15 v1.1 at its published 15 m sampling. Preparation
warps it to a common 0.00015° grid with overviews and explicitly converts EGM2008 orthometric heights
to WGS84 ellipsoidal heights. The indexed GeoPackage contains airspaces, airports, navaids, reporting
points, obstacles, and hotspots. The benchmark shows airspace fills and outlines and uses small
polygon glyphs for points through Rocky's regular fill renderer. The original points remain in their
own layers. The manifest records the vector snapshot timestamp, checksum, and record counts.

This dataset is produced by Google (CC BY 4.0). Aeronautical data by openAIP (CC BY-NC 4.0). The
benchmark styles the records to exercise Rocky's rendering path. [GEM-15 catalog](https://developers.google.com/earth-engine/datasets/catalog/projects_climate-and-sustainability_assets_gem-15_v1_1)
· [openAIP](https://www.openaip.net/) · [openAIP API schema](https://api.core.openaip.net/api/system/specs/v1/schema.json)

## Prepare the interactive VFR chart demo

The chart demo reads raster charts with their own base map, relief, symbols, and labels. It uses
the combined open flightmaps VFR charts for Germany and Austria, and the official Swiss 2026 ICAO
chart. The openAIP layer is available in the demo's **Map** panel for inspecting it independently.
The optional DACH overview uses the third GDAL overview of the GEM-15 mosaic for regional terrain
and keeps the full-resolution route DEMs for close views.

```bash
root="$HOME/.cache/rocky-benchmark-data"
/usr/bin/python3 build/rocky-benchmark/prepare-chart-demo.py --pack "$root/routes" \
  --cache "$root/charts" --output "$root/dach-chart" --airac 2612 \
  --germany-airac 2611 --regional-dem "$root/full/gem15-dach.tif"
```

The German 2612 archive omits higher-detail tiles in several areas. The demo uses the 2611
German archive, and the preparer checks for tiles at representative locations before publishing.

Copy the chart pack to the board. Open it using the regular demo launcher and start over the region.

```bash
./launch-rocky-demo.sh --map /path/on/sd-card/dach-chart.map.json --viewpoint 10.2 48.8 460
```

The German and Austrian charts are open flightmaps products for demonstration. The publisher of
the official German DFS chart requires permission to use it in a digital product. Austro Control
publishes the official Austrian chart as a PDF. [Open flightmaps downloads](https://openflightmaps.org/downloads/)
· [Open flightmaps licence](https://www.openflightmaps.org/live/downloads/20150306-GUL.pdf)
· [Swiss official chart](https://www.bazl.admin.ch/de/luftfahrtkarte-icao)
· [DFS chart distributor](https://www.eisenschmidt.aero/faq-icao-karte/)
· [Austro Control official chart](https://www.austrocontrol.at/icao_chart)

## Run on the board

Build using the normal Radxa configure, build, and Vulkan WSI scripts. Deploy the staged install,
including PROJ and GDAL data, as for the demo. From the board's signed-in X11 desktop run:

```bash
python3 run.py --install ~/.local/rocky-benchmark \
  --map /path/on/sd-card/dach.map.json --output /dev/shm/rocky-1080-full \
  --width 1920 --height 1080 --mali-x11
```

Copy `build/rocky-benchmark/run.py` to the board or run it from a checkout there. Results go to a new
directory. `/dev/shm` keeps benchmark output off the SD card during capture. Copy results to persistent
storage afterwards. When launching over SSH, use the signed-in desktop's `DISPLAY` and `XAUTHORITY`.
On KDE, use `--inhibit-idle` to keep the screen awake for an observed run. It uses the desktop session
bus and Python D-Bus bindings (`python3-dbus` on Debian). From SSH, set `DBUS_SESSION_BUS_ADDRESS` to
`unix:path=/run/user/$(id -u)/bus` if the session bus address is absent.

Run the same map at 3440×1440, and run both resolutions with `--terrain-only` to isolate the styled
vector path. Use `--workers 2`, `--workers 4`, and `--workers 6` with a fixed tile cache, then vary
`--tile-cache` separately. `--site` isolates one city. Use a fresh output directory for each run.
For startup comparisons, record the exact cache preparation and boot state. For sustained comparisons,
keep the desktop configuration, GPU driver, and temperature comparable. Close other rendering apps
when collecting performance numbers.

On Linux, `--evict-data` asks the kernel to evict the pack's COG and GeoPackage pages before launch.
It is a per-file advisory request. Use `storage.csv` to verify whether a run actually read the SD card.

## Read the results

- `frames.csv` records the actual framebuffer dimensions, CPU wall and phase timings, resident tiles,
  and cumulative vector work. `summary.json` groups p50, p95, p99, worst-case, and over-budget frames
  by site, phase, and replay. At 60 Hz the budget is 16.67 ms. The over-budget count uses CPU wall time,
  since it does not observe display vblank or scanout.
- The derived `frame_start_us` in `summary.json` subtracts event handling, update, record and submit,
  and present from `frame_us`. This covers frame setup and VSG's advance call, including any wait to
  acquire a swapchain image. Use Vulkan call timing to attribute a long wait inside that interval.
- Compare the cumulative styled tile and feature counts when changing workers or cache size. A
  frame-indexed replay that runs faster gives workers less wall time at each part of the route.
  Check time to visible tile publication and visual coverage before accepting a frame-time gain.
- `--trace` adds `stages.csv` with opt-in timings for GDAL reads and resampling, vector query and
  materialization, atlas building, resource preparation, and main-thread publication. Timings are
  inclusive and worker scopes can overlap. Preparation can include waits and does not measure DMA time.
  The trace reports dropped events if its bounded buffer fills.
- `--gpu-profile` adds the VSG CPU and Vulkan timestamp report `frames.csv.vsg.txt`. Its log is bounded
  and timestamps depend on the driver's support. Collect a separate pass for diagnosis because GPU
  instrumentation can perturb the baseline. The `present_us` column measures the CPU call only.
- `storage.csv` on Linux samples cumulative kernel counters for the block partition holding the map.
  Its disk counters include other processes using that partition. `run.json` records the resolved
  device, arguments, and host. Linux frame, stage, and storage CSVs use monotonic nanoseconds.
