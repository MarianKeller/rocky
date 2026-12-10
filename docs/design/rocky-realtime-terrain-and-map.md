# Realtime map and terrain on RK3588

## Current offline inputs

The board now uses OSM vector packages with a worldwide overview and optional country and regional detail.
See [OSM packages and RAM residency](rocky-osm-packages.md) for the active format and deployment.

## Earlier Natural Earth benchmark inputs

The earlier world demo drew Natural Earth land, lakes, rivers, major roads, and boundaries from local MVT.
It uses the 1:110m, 1:50m, and 1:10m map scales for progressively closer views. The runtime pack
includes XYZ zooms 0–6 and covers the Web Mercator latitude range. It retains the DACH openAIP
vectors and GEM-15 elevation pack. Natural Earth provides geographic context at aviation scales.
Higher-detail road networks and place labels need their own data and rendering budgets.
[Natural Earth](https://www.naturalearthdata.com/) · [Natural Earth terms](https://www.naturalearthdata.com/about/terms-of-use/)

```bash
root="$HOME/.cache/rocky-benchmark-data"
/usr/bin/python3 build/rocky-benchmark/prepare-world-demo.py --pack "$root/routes" \
  --cache "$root/natural-earth" --output "$root/world-live-demo" \
  --regional-terrain "$root/full/gem15-dach.tif"
```

The preparer copies the third GDAL overview from the optional native GEM-15 mosaic for regional
display. Copy the generated pack to the SD card and launch it using the
Radxa demo launcher and `--map /path/on/sd-card/world.map.json --viewpoint 10.2 48.8 460`.

## Terrain for rendering and analysis

- **Rendering.** Use level-of-detail heightfields with shared tile-edge samples. Shade with terrain
  normals and the selected light direction. Coarse visual overviews can use averaged heights.
  Rocky's vertex shader can substitute zero for missing elevation in its render texture.
- **Analysis.** Preserve original height precision, sample validity, source, resolution and vertical
  datum for each tile. Normalize the terrain and input altitude to the same vertical datum. Use a
  conservative maximum-height hierarchy to skip cells that cannot affect a terrain query. Refine
  cells near a clearance threshold against the original samples and keep obstacle data separate.
  Keep missing terrain and incomplete obstacle coverage explicit in results.
- **Coverage.** GEM-15 v1.1 uses EGM2008 orthometric heights. The current pack converts those heights
  to WGS84 ellipsoidal heights for Rocky. The source has geographic exclusions and internal voids.
  We observed a source void near Grossglockner in the DACH pack. A fallback needs its own datum,
  accuracy and provenance. [GEM-15 coverage and limitations](https://developers.google.com/earth-engine/datasets/catalog/projects_climate-and-sustainability_assets_gem-15_v1_1)

## Algorithm review and measurement priorities

The reference capture is the physical-display openAIP replay at 3440×1396. It used the indexed
GeoPackage and the route elevation pack. Motion-frame p95 was 59.7 ms. The stage timings below
are wall times whose scopes can overlap. They do not measure throughput of the new world pack.

| Path | Evidence | Candidate and verification |
| --- | --- | --- |
| Swapchain and frame pacing | Frame start p95 was 54.8 ms. Record and submit p95 was 7.1 ms. The frame-start interval includes VSG's advance call. The bundled X11 WSI can wait for a free image. | Time image acquisition, GPU fence waits and X11 shared-memory copy or recycling separately. Repeat at 1080p and ultrawide on the same display. Compare a supported direct presentation path if the copy or buffer wait dominates. [Frame loop](../../src/rocky/vsg/Application.cpp#L697) · [Radxa WSI build](../../build/build-radxa-wsi-layer.sh) |
| Vector preparation | GeoPackage query and materialization p95 was 114.1 ms. The combined vector-build scope p95 was 194.4 ms. Terrain vector creation calls the source and assembles geometry before the weak atlas cache lookup. Style zoom is already rounded to quarter steps. | Pre-tile openAIP. Measure decoding, clipping and atlas packing separately. Add a byte-bounded cache before geometry assembly keyed by source revision, tile and geometry-affecting style values. Reuse geometry across paint updates where possible. [Source query](../../src/rocky/StyledFeatureLayer.cpp#L896) · [Atlas cache](../../src/rocky/vsg/terrain/TerrainVectorTexture.cpp#L220) |
| GDAL DEM reads | DEM stage p95 was 42.5 ms. The RK3588 build uses GDAL 3.12. The driver uses per-thread datasets. A partially covered tile can call `InterpolateAtPoint` for each included sample. The interior fast path already uses a bulk read and precise edge samples. | Count partial and whole tiles and compare a single source-window read plus interpolation against the current partial-tile path. Preserve the edge-equality and NoData behaviour. An aligned render-height pyramid can also eliminate reprojection and most resampling. [GDAL heightfield](../../src/rocky/GDAL.cpp#L1313) · [Dataset lifetime](../../src/rocky/GDALElevationLayer.cpp#L106) |
| Tile scheduling and publication | Terrain and vector preparation share the worker pool. Vector requests leave the sharing table when they leave demand. Publication takes 0.3 ms at p95 and currently recomputes elevation bounds for vector-only changes. | Retain completed results across short visibility changes, prioritize terrain and bound concurrent vector builds. Verify that publication can reuse the existing bounds when elevation is identical. Compare frame times with visible tile readiness. [Terrain pager](../../src/rocky/vsg/terrain/TerrainTilePager.cpp#L525) |
| Terrain vertex shading | A displaced vertex samples its height, then samples four neighbors to compute a normal. The vertex shader also forms a normal matrix from the modelview. There is no isolated GPU timing for this path in the reference run. | Benchmark precomputed two-channel normals and a per-draw normal matrix. Check GPU bandwidth and seams before selecting a default. Keep the height data available separately. [Terrain vertex shader](../../src/rocky/vsg/shaders/rocky.terrain.vert#L89) |
| Repeated height queries | The sampling session transforms a batch together and remembers one active tile. The sampler also has a 64-entry LRU. A route or grid that alternates tiles repeatedly enters the tile-selection path. | Group points by tile after transformation, sample each loaded heightfield in one batch, then restore input order. For glide or visibility queries, time the max-height hierarchy and track how many fine cells it visits. [Elevation session](../../src/rocky/ElevationSampler.h#L235) · [Elevation cache](../../src/rocky/ElevationSampler.cpp#L9) |

Run the same route with terrain, basemap, and aviation enabled in stages. Record motion p95 and
p99, the share above 16.67 ms for a 60 Hz target, and time to visible detail. Record the actual
framebuffer size and keep the presentation path fixed when comparing asset formats and worker counts.

## Initial world-pack trace

The RK3588 completed two Innsbruck replays in each of terrain-only, Natural Earth basemap, and
basemap plus openAIP modes. Each private X11 run produced 720 frames at 1280×720. The data had
already been deployed and the display demo remained running during the private capture.

| Mode | Motion p95 | Published terrain updates | Published vector updates |
| --- | ---: | ---: | ---: |
| Terrain | 12.1 ms | 1 | — |
| Terrain and Natural Earth | 44.7 ms | 41 | 39 |
| Terrain, Natural Earth and openAIP | 12.6 ms | 1 | 0 |

Treat the frame times as diagnostics for different amounts of completed work. Use a fixed wall-clock
camera path and verify visible tile readiness before ranking configurations. Local MVT reads were
0.2 ms at p95 in both vector runs. MVT decoding was 8.5 ms at p95 with Natural Earth and 12.7 ms
with both vector sources. The combined build scope reached 333.5 ms at p95. Two DEM reads in the
combined run reached about two seconds. Instrument the partial-tile and bulk branches separately
to attribute those reads before changing interpolation. The basemap run also reported two terrain
tile compilation warnings.
