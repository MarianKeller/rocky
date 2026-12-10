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
