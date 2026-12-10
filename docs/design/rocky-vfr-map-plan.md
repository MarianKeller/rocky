# Offline aviation moving map on the RK3588

The first deliverable is a daylight VFR en-route moving map for Germany, Switzerland and Austria (DACH),
with a worldwide geographic overview. It should answer four questions while panning or rotating the map:
where am I, what airspace surrounds me, which aerodromes and reporting points are nearby, and what terrain
or obstacles are ahead? Treat terminal procedures, IFR navigation and operational synthetic vision as
separate products with their own source coverage and validation.

## Installed cartography

The demo loads a local OpenStreetMap Shortbread basemap from packaged vector MBTiles. The world overview
covers zooms 0–5, each of Germany, Switzerland and Austria supplies zooms 6–9, and the Innsbruck region
adds zooms 10–11. All five packages occupy about 49 MiB on the SD card. These are source zooms. The
renderer can magnify a parent tile when the user has installed less detail. openAIP and GEM-15 remain
separate aviation and terrain layers. [Package format, installation and RAM residency](rocky-osm-packages.md)

## Earlier baseline and aviation coverage

On 10 December 2026 one live `rocky_demo` process selected
`/home/rock/.local/rocky-benchmark/world-live-demo/world.map.json`.
All map source paths resolve inside that directory on the ext4 partition `/dev/mmcblk0p3`. Linux identifies the device as SD.
That baseline occupied 276 MiB, including 27 MiB of Natural Earth vector tiles, a 6.9 MiB openAIP GeoPackage,
a 230 MiB GEM-15 regional overview and three finer terrain patches around Berlin, Zürich and Innsbruck.
Terrain lighting is enabled. Close zooms elsewhere use the regional overview. The full DACH source-resolution
mosaic is a build input on the development machine. Natural Earth tiles end at zoom 6 and about ±85° latitude.

| openAIP feature | Germany | Switzerland | Austria | Current presentation |
| --- | ---: | ---: | ---: | --- |
| Airspaces | 769 | 202 | 265 | Uniform outline and fill from style zoom 8 |
| Airports | 1,369 | 162 | 197 | 100 m radius ground polygon from zoom 10 |
| Navaids | 86 | 13 | 16 | 70 m radius polygon from zoom 11 |
| Reporting points | 336 | 104 | 225 | 55 m radius polygon from zoom 12 |
| Obstacles | 5,869 | 34 | 253 | 25 m radius polygon from zoom 13 |
| Soaring hotspots | 205 | 100 | 199 | 40 m radius polygon from zoom 12 |

These are counts from the deployed database. Its 9,168 extra marker polygons duplicate the point records.
The selected style binds only the airspace and marker tables. It has no label or aviation-symbol pass.
The cached API snapshot includes runway records at 963 airports, radio frequencies at 1,087 airports,
both vertical limits on all 1,236 airspaces, and an airport association on all 665 reporting points.
The exporter retains seven descriptive fields per feature and drops those richer attributes. All 6,156 obstacle
records carry upstream OSM import metadata, and only 981 supply a separate height field. Those figures describe
this openAIP snapshot and illustrate why coverage, origin and unknown values need to be visible.
[Exporter](../../build/rocky-benchmark/openaip.py) · [Demo style](../../build/rocky-benchmark/prepare.py)

The physical-display openAIP benchmark measured 59.7 ms p95 motion frames at 3440×1396. In that run,
GeoPackage query/materialization took 114 ms p95 and the enclosing vector build took 194 ms p95.
In a separate 720p test of the world pack, local MVT reads took 0.2 ms p95, and the combined-layer replay
published zero vector updates before it ended. Fast frame counts can hide an empty map. The timings come from
different runs, overlap in scope and do not establish SD bandwidth as the bottleneck. Instrument time until
the requested content actually appears, including failed builds and retries.
[Trace results and Rocky code paths](rocky-realtime-terrain-and-map.md)

## Chart content and sources

Use the official DACH VFR publications and their legends as the reference for a feature-by-feature coverage
matrix. For each country and feature class record the source, identifiers, geographic extent, publication and
effective dates, omissions, permitted use, and how the team will verify a rendered example. The current pack
records a noncommercial openAIP licence. Confirm rights for the intended distribution before shipping any pack.
Publication access and permission to redistribute derived features are separate entries in the matrix.
[DFS aviation information](https://www.dfs.de/homepage/de/services/allgemeine-luftfahrt/) ·
[National AIS directory including Austria](https://www.eurocontrol.int/articles/ais-online) ·
[Skyguide aeronautical information](https://www.skyguide.ch/services/aeronautical-information-management)

| Layer | En-route and close-scale presentation | Data work |
| --- | --- | --- |
| Aerodromes | Distinct symbols for aerodromes, heliports and glider sites. Show identifier or name, runway orientation when known, then designators and surface at closer scales. Selection opens elevation, runways, frequencies, units and operating remarks. | Retain openAIP airport children, frequency service and runway ends. Confirm surveyed thresholds before drawing a footprint. Use a schematic orientation symbol when only a bearing is available. |
| Airspace | Class/type boundary patterns, restrained fills and readable designator, floor and ceiling. Picking a stack lists all overlapping volumes. Support altitude and time filters with visible unknown status. | Preserve source geometry, class, special-use type, limit values, units and references (SFC, AGL, AMSL, FL, UNL), activation conditions, local schedules, exceptional limits and controlling service where supplied. Supplement gaps from licensed AIS data. |
| Navaids and VFR routes | Type-specific VOR/DME/NDB symbols, identifiers and frequency/channel. Show compulsory and optional reporting points, names, aerodrome associations and published route direction or altitude constraints. | Import point relationships from openAIP. Acquire actual published VFR routes, corridors and transit procedures where available. Connecting nearby points would invent a route. |
| Obstacles and hazards | Show significant obstacles with top elevation, height where known, lighting and grouping when supplied. Support linear hazards such as cables with their own geometry. Make gliding activity and thermal hotspots optional layers. | Reconcile openAIP with national obstacle and cable inventories. Record survey coverage, feature provenance and unknown heights. Resolve duplicates across sources and borders through explicit associations. |
| Ground references | Populated places, built-up areas, forests, watercourses, roads, rail, passes, peaks, spot elevations and selected landmarks. Grade features and names by scale and importance. | Use OSM worldwide and install finer OSM country and region packages. The current paint style draws geographic fills and lines. Named points and text need the symbol pass. |
| Terrain | Elevation tint, adjustable relief shading and selected contours with units. Add masks for missing terrain and optional altitude-relative shading. | Use GEM-15 DTM with a documented vertical transform. Record fallback source and actual resolution per tile. See terrain design below. |
| Changes and flight overlays | Show package coverage/date, stale or unknown activation, selected object details, scale, legend, north/track orientation and units. Draw ownship, track and planned route independently of background tile loading. | Stage validated AIS amendments and a separately timestamped temporary-restriction/NOTAM feed when licensed. Preserve cancellation, effective interval and textual notices lacking verified geometry. Show last synchronization offline. |

Package OSM by geographic intersection. Keep complete source tiles across national and regional borders.
An aircraft near Basel or Salzburg can see beyond the DACH boundary. For routes, define buffered corridor
regions and test label continuity when panning back across an installed package edge.
[Shortbread world tiles](https://docs.versatiles.org/basics/tilesets.html)

## Data structures and rendering

1. **Keep one queryable feature catalogue.** Preserve the raw, versioned source snapshot on the build machine.
   On the board, use SQLite/GeoPackage for exact geometry and typed attributes. Give each feature a stable key
   derived from provider and source ID. Store runways, frequencies, reporting-point associations, airspace volumes
   and activation intervals in related tables. Index bounds with an R-tree, IDs with a B-tree, and names,
   alternate names and identifiers for offline search. A tap first finds spatial candidates, then makes an exact
   geometry test and returns every relevant feature. A clipped symbol in two tiles should open the same record.
2. **Compile area and line geometry once per pack.** Generate buffered, zoom-generalized MVT on the build machine
   for topography, airspace boundaries and route lines. Preserve holes, shared edges, source IDs, altitude bands
   and separate label anchors. Compare loose XYZ MVT with the local VectorMBTiles source now used for OSM.
   The packaged source converts XYZ to TMS for indexed reads and pins decoded inputs to resident artwork.
   An archive can reduce SD metadata reads and simplify updates, while decoding and
   tessellation still cost CPU. Try prebuilt indexed triangles/lines with tile-local coordinates only if profiling
   shows geometry preparation still dominates. Measure extra bytes, vertex precision and style flexibility first.
   [MBTiles driver](../../src/rocky/MBTiles.cpp) · [Styled feature path](../../src/rocky/StyledFeatureLayer.cpp)
3. **Draw points and text independently of terrain tile completion.** Spatially bin a compact array of point
   anchors containing position, feature ID, symbol class, display rank, text reference and optional orientation.
   Start with Rocky's existing icon, label and declutter components for the visible subset. Batch instances by
   atlas/material and benchmark a packed instance buffer if per-entity update costs grow. Size symbols in screen
   pixels and choose layers by ground scale. Deduplicate anchors by ID across tiles, preserve placements between
   frames, and apply priority and collision testing per view. Give selected objects and route reporting points
   priority. At en-route scale show nearby airports and airspace limits before optional hotspots or town labels.
   [Label renderer](../../src/rocky/vsg/ecs/LabelSystem.cpp) ·
   [Existing screen-space R-tree](../../src/rocky/vsg/ecs/DeclutterSystem.cpp)
4. **Serve terrain according to the query.** Build a tiled render pyramid with aligned edge samples, error bounds
   and an explicit validity mask. Test precomputed normals for adjustable lighting. Keep native-resolution
   numerical blocks with source datum, transform, accuracy and coverage for terrain profiles and future analysis.
   Give each block a conservative min/max hierarchy and a flag for any unknown cells. Group sample requests by
   block. Keep obstacle tops and extents in a separate spatial index. Propagate unknown coverage through future
   synthetic-vision and glide calculations, including the observed GEM-15 void near Grossglockner. Validate
   vertical reference conversions against control points before using heights across layers. Flight levels need
   atmospheric context and AGL limits need local terrain. Averaged overviews cannot bound a ridge height.
   [GEM-15 coverage and datum](https://developers.google.com/earth-engine/datasets/catalog/projects_climate-and-sustainability_assets_gem-15_v1_1)
5. **Make loading progressive and bounded.** Keep the resident parent visible during child loads. Track a tile
   as queued, reading, building, GPU-ready, valid-empty, outside coverage or failed. Cache prepared geometry before
   repeated normalization and atlas assembly, keyed by pack revision, tile and geometry-affecting style values.
   Bound cache bytes and GPU upload work per frame. Prioritize visible coarse coverage and essential symbols,
   then refinements and look-ahead. Limit obsolete work after panning, retain recently completed tiles for a return
   pan, and expose readiness separately for terrain, ground features and aviation. Stage checksummed, versioned
   pack components, validate compatible IDs/revisions, then atomically switch manifests with rollback.
   [Terrain pager](../../src/rocky/vsg/terrain/TerrainTilePager.cpp) ·
   [Vector tile construction](../../src/rocky/vsg/terrain/TerrainVectorTexture.cpp)

## Implementation order and acceptance

| Order | Deliverable | How to accept it |
| --- | --- | --- |
| 1 | Instrument the current loader and build a reference scene for each country. Report requested, visible, published, empty and failed tiles per layer. Capture queue, SD read, decode, geometry, upload and presentation waits. | On the physical board, replay a fixed wall-clock path with a final dwell. Save screenshots and a visible-feature inventory at fixed camera poses. Account for each missing item as absent, filtered, waiting, failed or legitimately decluttered. |
| 2 | Deliver the aviation-symbol and catalogue slice from the existing snapshot. Start with airport icons, identifiers, airspace class/limits and reporting-point labels. | At Berlin EDDB select MIKE, at Zürich LSZH compare compulsory E and optional E1, and at Innsbruck LOWI select BRENNER. At each airport inspect runway and radio records against the pinned snapshot. Pan, rotate, zoom and cross tile edges without losing or duplicating the selected object. |
| 3 | Pre-tile areas and lines, add caching and independent symbol publication. Compare the current GeoPackage build, loose MVT and archived MVT with identical features and styles. | Require equal visible coverage and feature counts before ranking p95/p99 motion frame times. Check parent fallback, valid-empty areas, border crossings and return-pan cache reuse. Attribute DEM and X11 waits separately. |
| 4 | Add DACH topography, the remaining symbols, published routes, verified obstacles and coverage/freshness display. | Compare urban Berlin, the Zürich terminal area, an Alpine valley and a border crossing with the applicable country legend and publication. Record omitted features and reasons by scale. Exercise expired packs, missing regions and offline restart. |
| 5 | Add full-resolution terrain regions, datum-aware query tiles and separate analysis overlays. | Verify shared edges, conversions, ridge extrema, source voids, obstacle unknowns and memory limits. Compare profiles against independent elevation controls. Define aviation-use accuracy and integrity requirements before releasing operational guidance. |

Proposed initial engineering targets, to validate on the actual display: at least 95% of motion frames within
33.3 ms at 1080p, p99 within 50 ms, first recognizable coarse map within one second, and 95% of visible target
coverage within two seconds after a pan stops. Measure from camera change to presentation, weighted by visible
screen area per layer, plus explicit checks for priority features. Record cold and warm starts, CPU/GPU timings,
peak RAM, cache bytes and SD reads. Repeat at native ultrawide resolution and report it separately.
Require three comparable runs, no unexplained failed visible tiles, and matching visible content. If symbol
coverage improves while frame times worsen, both numbers belong in the result.
