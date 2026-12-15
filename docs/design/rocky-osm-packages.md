# Offline OSM packages and memory residency

Each user selection combines one global overview with any number of countries and smaller regions.
The same OpenStreetMap Shortbread planet supplies all scales. The current map draws ocean, forest, water,
transport and national boundaries. Aviation features come from openAIP and heights come from GEM-15.
The basemap source covers the Web Mercator latitude range. [Source tiles](https://download.versatiles.org/) ·
[OSM attribution and licence](https://www.openstreetmap.org/copyright)

## Package contract

Each immutable directory contains a standard vector `map.mbtiles` and `package.json`. The latter records
the schema version, stable area ID, scope (world, country or region), source snapshot, Shortbread version,
WGS84 bounds, complete XYZ rectangles at each zoom, compressed archive size, SHA-256, attribution and licence.
Directories are addressed by area ID and manifest digest. A new version can be staged alongside the active one.
The current extraction unit is a bounding box snapped outwards to whole tiles. Country packages therefore
include neighboring territory. Future polygonal coverage can use tile-row spans under a new manifest version.

Selection verifies checksums, requires a common edition and atomically publishes a map file. Open that map on
the next launch. To deselect a country, activate the remaining package directories. Reclaim unreferenced
versions after all readers of the old map have closed. The demo uses a CLI for these operations.
A future end-user installer can stage downloads, verify a signed catalogue, present coverage and byte sizes,
retain the previous selection for rollback and call the same activation step. Signing and an installer UI
are future work. The checksums today verify transferred archives against their accompanying manifests.

At any coordinate the reader chooses the finest installed level up to the requested source zoom. Overlaps at
the same zoom resolve in stable package-ID order. Each archive contains whole tiles from the same planet
snapshot, so either package supplies the border tile. Outside coverage, the reader walks to a covered parent
and clips it to the requested child's footprint. A missing row inside declared coverage denotes a valid
empty tile. A database or MVT decoding error propagates separately.

## Retrieval and RAM

Coverage rectangles and prepared SQLite statements are created when the map opens. An ordinary frame uses
the terrain render model's existing height, imagery and vector resources. On a cartographic cache miss, a
worker reads one indexed TMS row, releases the database lock, inflates the tile, and decodes the styled
source layers. Concurrent requests for the same archive and tile share a load. An in-memory hash index
and recency list give constant-time cache lookup, promotion and eviction per entry.

Each published vector surface holds strong references to its decoded archive tiles, including parent data
used by children or during replacement. Several surfaces can refer to the same allocation. Budget eviction
drops the cache's ownership; a weak index can still return a tile held by a surface. Once the last surface
and reuse-cache reference disappear, the data can be freed. The configured decoded-cache budget (128 MiB
by default per styled layer) bounds estimated reusable tile bytes. Peak memory also includes the active
working set, jobs in progress, SQLite pages, terrain data and Vulkan resources. On the RK3588 the CPU and
GPU share physical RAM. Count shared buffers once when budgeting. The operating system manages its own file cache.

On the RK3588 a zero-byte reuse-cache test held a published surface, rebuilt the same artwork, released the
surface and requested it again. The German country tile took nine archive lookups cold, the Innsbruck detail
tile took eight and a view outside DACH took one parent lookup. All three rebuilds took zero additional
archive reads while the surface was alive. Each requested data again after its last owner was released.
In an eight-second stationary sample, the running physical demo recorded zero additional block-read bytes and
about 871 MiB process RSS. RSS covers the whole application. These measurements exercise residency.
Time to first detail and frame pacing while panning need separate measurements.

For the future installer, OSM, aeronautical catalogues, terrain rendering and terrain analysis should be
separate component types with independent update schedules and coverage. The OSM package tooling currently
implements the basemap component. Preserve source-specific identifiers, validity, attribution and datum in
the corresponding components. The regional elevation overview and three fine terrain patches can already
be loaded independently of which OSM areas are selected.

## Proposed regional package experiment

Prepare two adjacent Alpine regions from frozen inputs. Cover the Innsbruck first turn in one region
and cross a shared edge near Arlberg in the stress replay. Start with an offline visual terrain pyramid
keyed by the runtime tile grid. Prebuild the elevation tiles and the relief and water texture payloads
that currently need resampling and assembly. Keep the existing OSM MBTiles, airspace, and native
analysis grid as controls. Package the visual and analysis components independently so either can
be updated and measured with the other held fixed. Use the same component model later for processed
OSM, indexed airspace meshes, selectable features, label anchors, obstacles and outlanding metadata.

On 56fbc65f, all 45 incomplete cold-tour moving frames occurred on the first turn and the longest gap
between fully paged latches was 133.2 ms. The warm tour had zero incomplete moving frames. In a separate
traced cold LOWI lap, synthetic demand waited 535.4 ms at p95 for a worker and took 79.8 ms at p95 to
assemble after dispatch. Measure both intervals to determine whether offline preparation helps.
The earlier Zstandard trial reduced analysis storage by 44.9% and reads near 5 s from 322.9 to
277.3 MiB. Its first visible flip moved from 5.896 to 5.809 s, an 87 ms difference within the
spread of single-site repeats. [Paging evidence](avionics/cache-tour.md#paging-during-rapid-turns-and-cold-acquisition)
· [Storage evidence](avionics/cache-tour.md#lossless-storage-trials)

1. Compare existing files with the prepared visual tiles using the same build, terrain profile, worker
   counts, memory limits and supervisor recovery gate. Then hold the visual representation fixed and
   compare raw and independently lossless-compressed native blocks with the same spatial order and
   integrity checks. Reuse the RKDEM 128 by 128 Float32 sample layout and 16 by 16 cell summaries.
   Use bounded worker scratch and publish verified blocks into the existing resident arena. Record the
   tested revision, source and component digests, encoded sizes and cold-cache procedure.
2. Alternate repeated cold and warm runs of the LOWI first turn and a seam-crossing scripted stress
   segment on native KMS. Measure device bytes and read counts, queue wait, verify and decode time,
   assembly and upload time, peak per-pool memory including scratch and kernel cache, first complete
   chart and visible composite, and longest gaps between fully detailed frames. Count visible inherited
   and unknown pixels in separate diagnostic runs. Advance a representation only if the paired runs
   show a repeatable presentation or frame-gap benefit within the existing memory budget.
3. Build from the same registered source grid with an overlap that covers the interpolation footprint.
   Compare decoded visual payloads with current tile outputs. Require bit-exact valid native samples
   and check masks, extrema and cross-edge queries against independent source scans. Preserve the
   EPSG:4979 height reference, original dates, coverage and uncertainty. RKDEM03 carries EDM and FLM
   codes and HEM availability.
   Preserve numeric HEM and WBM lineage separately. Treat missing native posts as unknown for analysis
   even where visual fill is available.

The OSM activation checksum is checked against its accompanying manifest. The prototype would use a
signed component manifest binding source revisions, grid and datum, coverage, validity, dependencies and
the ordered digests for block payloads and summaries. Verify those inputs before serving a block.
Exercise damaged payloads and indexes, swapped blocks, incompatible adjacent revisions, invalid signatures
and activation interruption. Expect affected analysis to become unavailable and unaffected regions to
continue. Test rollback before and after the prior set expires. Wrong block locations or extrema can
overstate terrain clearance.
This evaluation proposal leaves the requirements and verification status unchanged. It informs
RKY-DB-002/010/012, RKY-GEO-005 and RKY-DEM-003/004/006 under RKY-V-06/07 and
VER-SYS-DATA-01/02/05. [Data quality and integrity](avionics/data-quality.md)

## Build and activate

Use Python 3.9+, curl with `%header{etag}` support, and the VersaTiles CLI on the preparation machine.
Version 5.17.1 was used for the demo. Only Python and the selected files are needed for activation.
The board needs a Rocky build with GDAL, SQLite, zlib and Slughorn. For example:

```bash
tool=build/rocky-benchmark/osm-packages.py
python3 "$tool" build --output packages --id world --scope world --zoom 0 5
python3 "$tool" build --output packages --id de --scope country --zoom 6 9 --bounds 5.86 47.26 15.05 55.1
python3 "$tool" build --output packages --id ch --scope country --zoom 6 9 --bounds 5.95 45.81 10.50 47.82
python3 "$tool" build --output packages --id at --scope country --zoom 6 9 --bounds 9.50 46.36 17.17 49.03
python3 "$tool" build --output packages --id at-innsbruck --scope region --zoom 10 11 --bounds 11.18 47.16 11.60 47.40
```

Each build prints its immutable package directory. The source defaults to the OSM vector planet archive.
Pass `--source /path/to/frozen.versatiles` to reproduce an older edition. Copy selected package directories
onto the board and use their exact paths. For a world overview and Germany:

```bash
python3 osm-packages.py activate --package "$world_version" --package "$de_version" \
  --overlay ../openaip-routes/dach.map.json --regional-dem ../world-live-demo/gem15-dach-overview.tif \
  --output osm.map.json
```

The optional overlay refers to the existing DACH GEM-15/openAIP assets. Activation rebases their local paths
relative to the output file. After activation the renderer works offline. Retain the package metadata and
attribution with any distribution. [Implementation](../../build/rocky-benchmark/osm-packages.py) ·
[Rocky retrieval path](../../src/rocky/StyledFeatureLayer.cpp)
