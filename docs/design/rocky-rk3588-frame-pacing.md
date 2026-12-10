# RK3588 terrain and frame pacing

The physical-display demo uses a color cache compiled locally from the selected OSM packs and the
DACH openAIP GeoPackage. The 63 MiB MBTiles archive contains PNG colors for ground features, airspaces
and point markers. It includes a worldwide overview through zoom 5, country detail in DACH through zoom
9 and detail through zoom 14 around Innsbruck. The renderer still displaces and lights the terrain mesh
in 3D. Regenerate the color cache when the package selection, aviation snapshot or cache style changes.
The archive records the detail coverage for each package and zoom. Rocky uses that coverage to stop
requesting higher-resolution imagery in areas that only have the world or country overview.

## Terrain and presentation changes

- The terrain factory tries elevation layers from top to bottom. In the demo, fine local GEM-15
  samples take precedence, holes can use the lower-resolution regional layer, and completely empty
  tiles can continue to use an inherited surface.
- GDAL reads a bounded nearest-neighbor source window, selecting a suitable overview based on grid
  spacing. Adjacent tiles at the same level sample the same source grid at the edge. The precise
  and higher-order interpolation paths remain available. On the board, the worst traced DEM job
  fell from 2.34 seconds in the initial replay to about 50 ms in the first comparable replay.
- The terrain shader accounts for the reserved NoData value before bilinear interpolation.
  The visual COG preparation fills bounded source voids first, then rebuilds overviews. On the
  deployed regional COG it filled about 2.03 million cells and preserved every previously valid
  cell in that overview. Some larger voids remain. Use the original DTM and its validity data
  for terrain analysis, including synthetic-vision validation and clearance work.
- The Mali X11 FIFO backend releases its swapchain wait mutex while copying and pacing a frame. It
  wakes acquirers after recycling the image. Holding the mutex through presentation and notifying
  before recycle had produced long frame-advance stalls even in terrain-only replays.
  [Patch](../../build/patches/vulkan-wsi-layer-x11-recycle.patch)

## Physical-display replay

These are application frame intervals during the 15 seconds of camera motion following a five-second settle.
All runs used the terrain, ground features and aviation markings. The first series used the earlier
zoom-11 Innsbruck cache.

| Scene | Framebuffer | Average fps | p95 | Frames over 33.3 ms |
| --- | ---: | ---: | ---: | ---: |
| Innsbruck moving map | 1920 × 1080 | 59.1 | 20.3 ms | 0 / 890 |
| Zürich moving map | 1920 × 1080 | 58.9 | 20.6 ms | 0 / 888 |
| Innsbruck at −12° pitch | 1920 × 1080 | 57.4 | 23.6 ms | 3 / 865 |
| Innsbruck moving map | 3440 × 1396 | 52.1 | 23.4 ms | 1 / 786 |

With the same 1080p camera route, the analytic-vector path averaged 24.5 fps with corrected terrain.
The color cache raised average throughput to 59.1 fps. The FIFO fix brought motion p95 from 58.6 ms
to 20.3 ms with that cache and the same terrain shader. The low-angle and ultrawide runs still recorded
isolated missed frame budgets. Startup also has longer intervals while the first tiles are being prepared.

The deployed zoom-14 Innsbruck cache and coverage metadata produced these motion results.

| Scene | Framebuffer | Average fps | p95 | Frames over 33.3 ms |
| --- | ---: | ---: | ---: | ---: |
| Innsbruck moving map | 1920 × 1080 | 59.0 | 20.0 ms | 2 / 889 |
| Innsbruck at −12° pitch | 1920 × 1080 | 53.2 | 35.1 ms | 43 / 803 |
| Innsbruck moving map | 3440 × 1396 | 51.6 | 24.0 ms | 2 / 778 |

With the same detailed color tiles, bounding their coverage and capping terrain at level 16 reduced
terrain-and-imagery assembly jobs from 1,498 to 662 in the 1080p run. The low-angle view still has
more visible terrain, incurs more tile uploads, and misses the frame deadline more frequently.

## Build and replay

Build the ARM64 runtime and its pinned X11 WSI layer with the Radxa build scripts. Use the original
GEM-15 regional overview and the three fine DEM patches as inputs to the visual COG tool. The example
uses the local paths from the existing offline map pack. The color tool requires GDAL Python bindings
and Cairo (`python3-gdal` and `python3-cairo` on Debian).

```bash
mkdir -p visual-dem
tool=build/rocky-benchmark
python3 "$tool/prepare-render-dem.py" gem15-dach-overview.tif visual-dem/gem15-dach-render.tif
for site in berlin zurich innsbruck; do
  python3 "$tool/prepare-render-dem.py" "gem15-$site.tif" "visual-dem/gem15-$site-render.tif"
done
python3 "$tool/prepare-map-colors.py" osm.map.json osm-fast.map.json --render-dem visual-dem
```

Deploy the new JSON, derived MBTiles and visual COGs while preserving their relative paths. Run the
wall-clock replay on the physical display.

```bash
python3 run.py --install ~/.local/rocky-benchmark --map /path/to/osm-fast.map.json \
  --output /path/to/new-results --site innsbruck --width 1920 --height 1080 \
  --seconds-per-leg 5 --replays 1 --camera-pitch -70 --refresh 30 --trace --mali-x11 --inhibit-idle
```

The phases are settle, pan, zoom and return. Use `--camera-pitch -12` to exercise a low-angle terrain view.
Record motion p95, p99 and the count of frames over 33.3 ms. Include startup results separately.
The frame timer measures application-side cadence. For physical cadence and latency, add scanout timestamps
or an external display capture. The low-angle replay exercises terrain paging using the current demo content.
