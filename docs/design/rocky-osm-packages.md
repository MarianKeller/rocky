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

## Offline regional prototype

The Python 3.9+ [package tool](../../build/rocky-benchmark/regional-package.py) stages immutable
analysis, visual, aviation and OSM components. Each build prints the SHA-256 of its versioned
manifest. Obtain these pins from a trusted release record before installation. The prototype
accepts explicit pins and uses a private, local store with one writer at a time. Signing and a
production trust catalogue require integration with the D05 installation process. The inputs and
outputs remain evaluation data.

On the preparation host, inspect the frozen EPSG:4979 RKDEM02 or RKDEM03 source and choose two
adjacent nonoverlapping block windows. Block coordinates are zero-based, with exclusive upper
bounds. A one-block apron is added to each side where the source has data. Use the same grid and
edition for both regions. The following shell commands use `$store` and `$work` as writable local
directories. Set `west_blocks` and `east_blocks` to four-element Bash arrays obtained from the inspection
and split at a common block boundary.

```bash
tool=build/rocky-benchmark/regional-package.py
python3 "$tool" inspect-dem "$dem" --bounds 10.1 47.05 11.7 47.55
raw=$(python3 "$tool" build-dem "$dem" "$work/west-raw" --region west --edition "$edition" \
    --blocks "${west_blocks[@]}" --encoding raw)
zip=$(python3 "$tool" build-dem "$dem" "$work/west-zlib" --region west --edition "$edition" \
    --blocks "${west_blocks[@]}" --encoding zlib)
east=$(python3 "$tool" build-dem "$dem" "$work/east" --region east --edition "$edition" \
    --blocks "${east_blocks[@]}" --encoding zlib)
python3 "$tool" verify "$work/west-zlib" --expect "$zip" --source "$dem" --audit-summaries
for entry in "west-raw=$raw" "west-zlib=$zip" "east=$east"; do
    python3 "$tool" install "$store" "$work/${entry%=*}" --expect "${entry#*=}"
done
python3 "$tool" activate "$store" --package "west:analysis=$raw" --package "east:analysis=$east"
python3 "$tool" activate "$store" --package "west:analysis=$zip" --package "east:analysis=$east"
python3 "$tool" status "$store" --verify
python3 "$tool" rollback "$store"
```

`build-dem` hashes the source before and after preparation. `--source-sha256` can enforce a trusted
source pin. The analysis component stores legacy sample bits, block and cell summaries and quality
codes in row-major order. The pinned manifest covers the index and whole payload. The index authenticates
each block's encoded and decoded bytes. Verification holds at most 16 MiB of index bytes per component.
A block read is bounded to 99,472 encoded bytes and at most 99,345 decoded bytes for RKDEM03, including the
extra byte used to detect oversize output. These are byte-buffer limits. Include the Python and codec
workspaces, file caches and process memory in platform measurements. The optional summary audit recomputes
counts, extrema and provenance flags from every decoded native post, including partial outer blocks.

Use `bench-dem` with both pins and the same block window. Its read count and bytes describe logical
application reads. The reported setup, read, codec and hash times support the storage comparison.
Targeted file eviction and device counters are separate from these process measurements. For the stock
runtime, extract either encoding into a new RKDEM file. Extraction defaults to the stored apron extent.
Repeat with a smaller `--blocks` window to isolate a common comparable footprint.

```bash
python3 "$tool" bench-dem "$work/west-raw" --expect "$raw" --repeat 3
python3 "$tool" bench-dem "$work/west-zlib" --expect "$zip" --repeat 3
python3 "$tool" extract "$work/west-zlib" "$work/west.dem" --expect "$zip"
```

Visual preparation also uses GDAL Python bindings and NumPy. It builds endpoint-registered Terrarium
elevation and RGBA relief with water on Rocky's global-geodetic tile grid. It records both source
digests and the per-level tile counts. The extracted `layers.json` contains stock Rocky MBTiles layer
configuration. The benchmark's relief setup still binds a GeoTIFF and performs its own registration
check. Compare the prepared tiles with that path before changing the scene integration.
The existing renderer continues to read the extracted native RKDEM. A direct block reader and selection
watcher in the scene are follow-up integration work.

```bash
visual=$(python3 "$tool" build-visual "$work/west-visual" --region west --edition "$edition" \
    --elevation "$ellipsoid_tif" --relief "$relief_tif" --bounds 10.1 47.05 11.7 47.55 --zoom 7 11)
aviation=$(python3 "$tool" build-files "$work/west-aviation" --region west --edition "$aip_edition" \
    --kind aviation --coverage 10.1 47.05 11.7 47.55 --metadata "$aviation_provenance" \
    --file "airspace.json=$airspace" --file "landing.json=$inventory")
python3 "$tool" extract "$work/west-visual" "$work/visual-assets" --expect "$visual"
python3 "$tool" verify "$work/west-aviation" --expect "$aviation"
```

`build-files` retains existing indexed airspace, landing and obstacle inventories, OSM MBTiles or visual
derivatives byte for byte. Supply their source and uncertainty metadata, including original vertical
references and validity, through the provenance object. Aviation geometry comes from the supplied data.
Optional UTC start and expiry dates and explicit
`--requires REGION:KIND=SHA` dependencies constrain activation and rollback.
Installation verifies complete staged content. Activation checks adjoining analysis aprons and exchanges
the full selection through one state file. Each activation retains the previous still-testable selection.
Run `status --verify` to see which active components and their dependencies can still be read. Installed
digests remain available for cleanup by the experiment operator after all associated readers are closed.

### Prototype checks on 2026-12-15

Independent synthetic fixtures on Windows and in the RK3588 devcontainer reproduced RKDEM02 and
RKDEM03 samples, quality words, summaries and cropped headers byte for byte. The nine RKDEM03 fixture
blocks occupied 894,096 raw bytes or 34,240 zlib bytes before metadata. In two devcontainer passes, raw
read, verification and loop time totaled 0.56–0.71 ms. The two zlib passes took 1.29–1.39 ms.
These passes used generated data and the operating system file cache.

The tools rejected a shifted summary, truncated index, swapped blocks, invalid payload, oversize
decode, substituted manifest, mismatched adjacent editions and unequal shared aprons. Terminating
activation before its state rename retained the previous selection. Rollback rejected an expired
component, and verification propagated a damaged visual component to its dependent aviation component.

An independent GDAL read of the prepared MBTiles found 65 matching elevation posts at the shared visual
edge, an interior height error of 0.0078125 m against a linear source, and fully transparent relief pixels
outside the source. Native RK3588 presentation measurements and comparisons with current Rocky tile
outputs are pending.

### Exact prepared visual comparison

The optional [benchmark tile cache](../../src/apps/rocky_benchmark/PreparedVisual.h) provides a second
visual experiment using the same GDAL layer methods as the original scene. It prepares the two visual
rasters offline, keeping the bytes and image metadata returned by GDAL at each key. The normal layer
path still handles clipping, heightfield encoding, terrain materials and upload. The independent
native terrain path still supplies clearance and glide samples.

Choose a new directory on a local filesystem that supports hard links. Pass the trusted input
revision from the frozen source manifest and keep the inclusion and contents of the source GeoTIFFs
fixed while preparing and replaying. This example covers the Innsbruck first turn and the Arlberg
stress segment. Preparation requests keys intersecting the bounds at levels 0 through the selected
limit and stores the valid tiles returned by GDAL. A successful archive may have gaps. Use the
requested, verified and skipped counts for each layer to describe the prepared coverage.

```bash
"$binary" --map "$terrain/scene.json" --valley-dem "$dem" \
    --relief-material "$terrain/relief-v1.tif" --compact-relief \
    --prefetch-policy aircraft --loop --terrain-profile enhanced-depth \
    --prepared-visual "$visual_dir" "$revision" --prepare-visual 12 \
    --visual-bounds 9.4 46.95 12.7 48.16
```

Preparation reads back every staged payload and checks its checksum before publishing each file.
Wait for successful preparation of both `elevation.rkv` and `relief.rkv` before selecting the directory.
Use `--prepared-visual "$visual_dir" "$revision"` on the original benchmark replay, or
set `ROCKY_VISUAL_DIRECTORY` and `ROCKY_VISUAL_REVISION` for the native panel tour. Choose the identical
map, compact-relief setting and terrain profile in both runs. A valley tour or scripted gestures can
change the requested keys without changing the saved visual layer identity.

The archive binds the caller's source revision, canonical GeoTIFF path, byte size and modification time
to the opened profile, layer settings and GDAL and Rocky versions. Use the same Rocky build for each
paired comparison. The per-record checksum includes coordinates, format, the image metadata and pixels.
Use the prototype in a trusted local installation. The checksums detect accidental damage and the
source manifest supplies the release identity. The loader accepts regular archive files. A failed
identity check disables that archive. A missing or damaged record falls through to the stock GDAL
read, without any interactive cache writes. Each archive keeps at most 8,192 records in a 384 KiB index.
Each lookup allocates one image, bounded to 528,392 pixel bytes. Linux workers use positioned reads on
one descriptor and can read concurrently. The portable stream fallback serializes seeking and reading
per archive, so a worker can wait for a competing read. Both paths still contend for storage and the
operating system file cache.

Record the `prepared_visual` hits, misses, bytes, errors and index size alongside physical reads, first
chart and composite timings, peak memory and fully detailed frame gaps. Include both archive files in
targeted cold eviction. Compare against a run with the cache option absent and confirm that the prepared
run reports hits and zero errors. Keep launch and motion results separate because the range of prepared
tiles can miss many later requests. Test one corrupt cache record to verify GDAL fallback and compare the
resulting tile with the control.

An ARM64 fixture under QEMU exercised both GDAL backend entry points before any rendering or upload.
Eight records per raster were prepared from synthetic GeoTIFFs. The cache hit, out-of-bounds miss and
damaged-record fallback produced the same bytes as stock GDAL for the tested requests. Wrong revision
and tile dimensions disabled each archive. A larger fixture requested 18 keys per raster, verified 11
and skipped seven. A FIFO was rejected at attachment. Four workers completed 80 concurrent reads per
archive, and staged payload verification rejected a modified record. Native presentation remains a
separate check.

### Compact offline chart overviews

The [chart compactor](../../build/rocky-benchmark/compact-chart.py) makes an evaluation copy of a
frozen PNG chart MBTiles using Python, GDAL and NumPy. The default trial resamples tiles larger than
256 pixels at zooms 6 through 10 to 256 pixels with Lanczos. It handles alpha in premultiplied form and
writes lossless PNGs with a Sub filter and zlib level 1. Input rasters are square 8-bit PNGs up to 1024
pixels per side. Resampling accepts truecolor RGB and RGBA with explicit alpha for transparency.

```sh
python3 build/rocky-benchmark/compact-chart.py "$chart/national.relief.mbtiles" "$compact" \
    --zoom 6 10 --source-sha256 "$chart_sha256"
```

The new directory contains the chart under its original filename and a `compact-chart.json` derivation
record. The compactor opens the original database read-only, writes output tiles in SQLite TMS key order
and verifies the exact key set, metadata, untouched tile bytes and decoded resized pixels on readback.
Use the report to bind the output to the trusted source digest before installation. Stage the derivative
with the same scene JSON, attribution and airport, airspace and label data in a separate replay
directory. Existing baked marks stay at their original coordinates and are resampled with their tile.
Use the original chart for the control. Compare the first visible chart and inspect text and symbols in
the compacted overview levels before drawing a conclusion about presentation.

The 2026-12-15 container check on the native panel's chart source reduced 124 of 8,138 tiles.
Zooms 6 and 7 already used 256-pixel tiles. It preserved all 8,014 other PNG payloads byte for byte,
including every tile at zooms 11 and 12 and the national hillshade. Database size went from
881,917,952 bytes to 845,594,624 bytes. Native panel decode and presentation timing are separate
measurements.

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

### Radxa regional block experiment

On the RK3588 the b402f712 tools processed the GLO-30 apron release of 2026-12-14.
The SHA-256 of the source terrain.dem was
`0f4be40f83e914829d8fd55710d09a5612fc3346e092ff0cd557a0da342c3d4e`.
The two adjacent half-open cores were [164,180) and [180,196) by [67,83).
Each added a one-block apron. The edition was `demo-apron-1214`.
Keep these measurements with the experimental method, separate from approved data releases.

| West component, 324 blocks | Raw | zlib |
| --- | ---: | ---: |
| Payload, bytes | 32,187,456 | 18,332,428 |
| Cold read / decode / hash, ms | 349.72 / 0.44 / 51.63 | 33.39 / 275.16 / 56.95 |
| Cold complete pass, ms | 416.66 | 378.94 |
| Warm read / decode / hash, ms | 9.29 / 0.06 / 25.92 | 6.46 / 172.85 / 35.87 |
| Warm complete pass, ms | 36.15 | 223.23 |
| Peak Python worker RSS, KiB | 19,544 | 19,620 |

These are separate medians of three first passes and six immediate repeats on the running board.
Each cold pass began with zero resident payload pages after file-specific advice. Kernel readahead
can overlap decoding and verification, so measured read time alone cannot estimate storage throughput.
Both representations extracted the same 32-bit height samples and provenance. The two western
RKDEM files compared equal byte for byte with SHA-256
`b4609b589ad055ed07f4c6458aba2c0e530fdf92b79812b044012290a52735d2`.
Installing both regions, switching the western encoding and rolling back restored the first manifest
selection while preserving the eastern digest. Corruption and interrupted publication checks used
synthetic inputs separately. The runtime keeps raw RKDEM. Evaluate compression for transfer or
installation separately from the warm path. This trial includes neither a live cross-package reader
nor a claim that the source is suitable for navigation.

### Bounded multi-scale visual apron

The optional profile in 8d515a54 changes the Copernicus visual base from 257 to 65 posts per side.
This is a distinct visual sampling rule. GDAL can select a different maximum level. Record
`base_posts`, `base_max_level` and `relief_max_level` in the prepared replay report.
Keep the 33 by 33 terrain mesh and the 129-post native and survey layers. Use a matching compact
control before attributing an improvement to the archive. An archive hit preserves the output of
its own GDAL configuration. There is no equivalence claim between 65 and 257 posts.

During preparation, `--visual-halo N` extends each edge of the requested tile rectangle by up to
N keys at **every** level, clipped at the geographic profile edges. It does not wrap at the
antimeridian. N defaults to zero and cannot exceed 16. The sum is limited to 8192 candidate
keys per raster before testing source availability. A wide region with a large halo can exceed
the budget even if many keys would be outside the data. A smaller area with a halo can cover
a local high-resolution working set and a wide low-resolution horizon in one index.

For the initial Inn Valley evaluation, first verify the terrain release against its trusted
manifest. Set `root` to the new, inactive panel release directory and use a clean destination.

```bash
revision=$(sha256sum < "$terrain/deploy.sha256" | cut -d' ' -f1)
base="$root/share/rocky/benchmarks/visual-65"
mkdir -p "$base"
"$root/bin/rocky_benchmark" --map "$terrain/scene.json" --valley-dem "$terrain/terrain.dem" \
    --valley-tour "$root/share/rocky/benchmarks/cache-tour.json" --loop --prefetch-policy aircraft \
    --relief-material "$terrain/relief-v1.tif" --compact-relief --compact-overview \
    --prepared-visual "$base/$revision" "$revision" --prepare-visual 13 \
    --visual-bounds 10.95 47.0 11.75 47.55 --visual-halo 8
(cd "$base/$revision" && sha256sum elevation.rkv relief.rkv > assets.sha256)
```

Include the archive digests in the installation checks before activating the release. The
tour launcher recognizes the pair by the installed terrain manifest digest. To select the same
compact profile without storing the archives, install just an empty file named `compact` in
`$base/$revision/` in the inactive release. This is the live GDAL option. Selecting an older
release also removes this selection. Setting `ROCKY_COMPACT_OVERVIEW=0` disables automatic
selection and keeps the original sampling. Setting it to 1 without a directory exercises the
compact control. For an explicit directory set that switch to 1 and pass the directory and
revision together. Retain the GDAL files for other regions, missing keys and failed reads.

On the trial board the first halo build requested 6291 keys per raster, verified 4908 and
skipped 1383 outside the available sources. The two archives occupied about 386 MiB in total.
An upgrade from ABI 78 to 79 correctly rejected an older pair, producing one error and zero
hits per layer. Those observations cannot support a comparison of prepared tiles. Regenerate
and check both layers on a new release. Verification of immutable source data remains an
installation responsibility.
