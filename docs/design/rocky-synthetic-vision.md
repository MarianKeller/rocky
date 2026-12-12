# Rocky synthetic vision

See the [avionics requirements register](avionics/README.md) for the proposed aircraft interface, terrain
quality, rendering and failure response requirements.
The [D01 operating concept](avionics/intended-function.md) assigns synthetic vision to VFR situational
awareness and gives host-presented PowerFLARM alerts priority over the terrain scene.

## Planned terrain source

The [Copernicus terrain plan](rocky-vfr-map-plan.md#copernicus-terrain-plan) uses GLO-30 for the next
synthetic vision, 2D chart and glide packages. It covers water rendering, elevation quality and the
Radxa comparison required before switching the demo. Local high-resolution DEM fusion is a later project.

## Current GEM-15 implementation

The captured Innsbruck view showed terraces and rectangular relief patterns. In the
physical display replay, the same patterns appeared on a continuous Alpine COG when
Rocky sampled it with nearest-neighbor elevation reads. The patterns disappeared
from the repeated views with bilinear DEM sampling. The synthetic view uses the
DEM to draw terrain geometry, color and relief. It has no imagery texture to magnify
while a higher-resolution tile loads.

The DACH display uses one GEM-15 COG with internal averaged overviews in place of
three isolated detail patches. The prepared visual grid is approximately 23 m east
by 33 m north at Innsbruck. The builder rounds the visual heights to metres and fills
small voids within a bounded radius. Rocky keeps the displayed terrain and recent
tiles resident and can draw inherited elevation while finer tiles load. It shades
remaining uncovered areas gray. The OSM and openAIP moving map can use the same
visual DEM with an independently capped basemap.

The Inn Valley replay also draws nearby terrain from the native DEM with the shared analysis cache.
[Shared terrain cache and node readiness](rocky-shared-terrain.md)

The shader estimates slopes over the mesh scale using separate east and north
lengths. Complete height textures use hardware linear interpolation. Height
textures containing missing samples still use validity-aware interpolation.

The Inn Valley replay uses a 0.5 arcminute geographic grid to give the valley floor a
ground-speed and orientation cue. The grid stays tied to the terrain across tile levels.
Screen-space derivatives fade the lines where they become too dense to resolve. Replay
with `--synthetic-grid-minutes 0` for a no-grid baseline or `--synthetic-grid-minutes 1`
for the wider grid. The terrain setting `syntheticGridMinutes` controls geographic maps
that already enable `syntheticColor`.

## Analysis data

`TerrainGrid` reads GEM-15 height samples from a block-major, Float32 file in
WGS84 ellipsoidal metres. The existing GEM-15 preprocessor transforms the
published EGM2008 orthometric elevations to EPSG:4979 when it prepares the source
mosaic. The analysis pack starts from that unfilled mosaic and preserves all
missing samples. The display COG carries a rendering-only metadata tag and the
analysis packer rejects it.

- Use `sample(lon, lat)` for a continuous height query. An out-of-bounds sample
  or a missing contributing cell returns NaN.
- Use `extrema(bounds)` for exact extrema over sample centers. The result includes
  the valid count, total count and whether the rectangle was entirely inside the
  pack. It uses precomputed summaries for complete 128×128 blocks and complete
  16×16 cells, and checks individual samples along partial cells.
- Use `loadWindow(bounds, maxBytes)` on a worker before entering a new area of
  interest. It returns an immutable, independently owned RAM window containing
  the requested rectangle and its interpolation apron. Publish the entire new
  window when it is ready. Holding the previous shared pointer lets current
  queries finish safely. Budget the old and new windows if they must overlap.
  Loaded windows still rely on the operating system for physical memory retention.

Each package is a rectangular, pixel-aligned subset of the same source grid. The
prototype packages are Germany, Switzerland and Austria bounding rectangles
with overlaps. The same tool can build smaller regions. Consumers must account
for coverage when a computation crosses an installed package boundary.

The moving map and synthetic view can continue rendering while a worker prepares
the next analysis window. The application can share that window between radial
terrain queries for glide range and rectangular searches for outlanding
candidates. A missing sample or an incompletely covered search remains unknown
to the calculation. Render heights, including the visual void fill, stay out of
these calculations. Ground cover, obstacles and the aircraft model are separate
inputs to those features.

The file begins with a 64-byte little-endian header with magic `RKDEM02\0`,
width, height, block size, EPSG code, first longitude and latitude sample centers,
positive longitude and latitude spacing, and summary cell size. Row-major blocks
contain row-major Float32 samples, with NaN for padding and unavailable cells. Two
fixed-size index arrays precede the page-aligned sample data. Each record stores
a Float32 minimum and maximum, a 32-bit valid count and a reserved 32-bit field.
These arrays hold block and cell summaries respectively.

Google describes GEM-15 as experimental and identifies water, snow and other gaps
in the dataset. This work validates Rocky against the prepared source, including
source voids. Operational glide-range and outlanding calculations still need
terrain coverage checks, obstacle coverage and independent accuracy assessment.
[Google GEM-15 coverage and datum](https://developers.google.com/earth-engine/datasets/catalog/projects_climate-and-sustainability_assets_gem-15_v1_1)

## Reproduce the offline setup

These commands use the native-resolution, ellipsoidal DACH GEM-15 mosaic produced
by the existing offline benchmark preparer. Install the offline OSM/openAIP
basemap in the same directory as the map configurations for per-file cache
eviction measurements.

```sh
bench=build/rocky-benchmark
python3 "$bench/prepare-render-dem.py" "$source" "$data/gem15-dach-visual.tif" \
  --overview 0 --radius 32 --round-metres
python3 "$bench/prepare-terrain-maps.py" --dem "$data/gem15-dach-visual.tif" \
  --basemap "$basemap" --output "$data"
python3 "$bench/pack-dem.py" "$source" "$data/innsbruck.dem" \
  --bounds 10.1 46.75 12.35 47.85
python3 "$bench/run.py" --install "$install" --map "$data/synthetic.map.json" \
  --output "$results" --site all --flight --mali-x11 --seconds-per-leg 8 \
  --replays 2 --refresh 30 --evict-data --trace
"$install/bin/rocky_dem_benchmark" "$data/innsbruck.dem" \
  --replay 11.20 47.15 11.65 47.42
```

The flight replay uses an explicit eye altitude and true heading. The moving-map
replay uses the usual orbit camera. Compare the motion legs, initial settlement
and return to a previously viewed area separately. The frame timer measures
application frame intervals around record/submit/present on the physical X11
display, ending at the application's present call.

For a level flight 500 m above the DEM, run the Inn Valley route with the Austria
analysis pack. The roughly 9 km loop follows the valley east of Innsbruck and
turns at both ends. The camera follows the local horizontal
and samples terrain under the eye on every frame. A timed run settles for up to
five seconds before flying three equal-duration legs.

```sh
python3 "$bench/run.py" --install "$install" --map "$data/synthetic.map.json" \
  --output "$results/inn-valley" --valley-dem "$data/analysis/at.dem" \
  --mali-x11 --inhibit-idle --seconds-per-leg 45 --replays 1 --refresh 30 --trace
```

The 1920×1080 HDMI replay on the RK3588 averaged 58.1 fps during the 135-second
loop. The 95th-percentile frame time was 22.1 ms. Three of 7,844 motion frames
exceeded 33.3 ms, and the slowest motion frame was 33.8 ms.
The first frame took 881 ms. All five views sampled in a separate HDMI replay
showed continuous terrain. A few views showed a flat, stepped distant skyline.
[Airspace overlay design and replay](rocky-synthetic-airspace.md)

On the Rockchip board the KDE desktop can lock independently of X11 DPMS. Use
`run.py --inhibit-idle` for visible replays and set `ROCKY_INHIBIT_IDLE=1` for the
demo launcher in the signed-in KDE session. These inhibitors last for the
workload's lifetime.

Use `--alternate-sites --site all --tile-cache 64 --seconds-per-leg 1` for a
separate paging stress replay. Each replay switches to a distant region and the
smaller inactive cache increases tile turnover. The application logs each leg
before timing its frames so a process failure can be tied to a camera transition.

The board reproduced a crash in VulkanSceneGraph while a terrain worker was
compiling a descriptor set. Its core dump showed a recycled set with a cleared
pool pointer. The vcpkg overlay backports the upstream ownership fix to Rocky's
pinned VSG version. The build applies it to both the Rockchip and Windows
dependency packages. [VulkanSceneGraph recycling fix](https://github.com/vsg-dev/VulkanSceneGraph/pull/1748)
