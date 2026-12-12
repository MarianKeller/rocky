# Offline aviation moving map on the RK3588

The [avionics requirements register](avionics/README.md) tracks proposed obligations, open installation
decisions and verification cases for the combined chart, synthetic vision and glide display.

The first deliverable is a daylight VFR en-route moving map for Germany, Switzerland and Austria (DACH),
with a worldwide geographic overview. It should answer four questions while panning or rotating the map:
where am I, what airspace surrounds me, which aerodromes and reporting points are nearby, and what terrain
or obstacles are ahead? Treat terminal procedures, IFR navigation and operational synthetic vision as
separate products with their own source coverage and validation.

## Copernicus terrain plan

Use [Copernicus GLO-30][copdem] as the sole elevation input for this phase, starting with Austria and expanding to
DACH and worldwide regional packages. Derive the 2D chart, synthetic vision, glide range and A* terrain queries
from the same pinned release. Keep GEM-15 as the comparison baseline until the Radxa replay validates the switch.
Use [D04-R1](avionics/geospatial-reference.md) for conversion and accuracy. Preserve source, grid, datum and
quality metadata for the [future mountain DEM](#future-mountain-dem).

### Package and consumers

1. Fetch each elevation tile with its matching [auxiliary layers][copmasks]. Check the release, grid alignment,
   coverage and checksums before activation. Retain the water body (WBM), editing (EDM), filling (FLM) and height
   error (HEM) masks. Track missing data, external infill and interpolation separately, including in completeness
   reports. A loaded tile can contain all three. Keep an absent mask distinguishable from a valid zero class.
2. Keep EGM2008 orthometric heights for chart contours and spot elevations. Apply the documented geoid conversion
   once during preparation for the WGS84 ellipsoidal heights used by the flight replay, renderer and analysis.
   Verify control points and shared tile edges. Activate matching visual and analysis revisions together.
3. Generate the 2D relief offline in the [cartography cache workflow](rocky-interactive-plan-map.md). Use WBM
   to suppress relief on water. OSM supplies names and finer shoreline and stream detail for the chart.
4. In [synthetic vision](rocky-synthetic-vision.md), sample the water class alongside the terrain height. Give
   ocean, lake and river surfaces muted blue materials with subdued shading and suppress the terrain grid there.
   Preserve lake elevations and downstream river gradients. Use categorical sampling for classes and filtered
   coverage for distant shorelines. Check transitions between tile levels for flicker and disappearing rivers.
5. Serve native samples, extrema and quality flags from the [shared terrain cache](rocky-shared-terrain.md)
   to simultaneous glide and A* readers. Keep separate DEM and cartography pools under [D08-R1](avionics/platform-budget.md).
   Use conservative bounds for analysis and propagate unknown coverage. Keep display smoothing out of queries.
   GLO-30 represents the surface, including vegetation and buildings. Maintain a separate obstacle inventory.
   Use water to exclude outlanding candidates. Field suitability still requires independent ground and obstacle data.

### Evidence and migration checks

The initial [public GLO-30 tile][coptile] probe covered approximately 24.5 km square around 11.50° E, 47.282° N.
All 926,224 samples had finite heights. EDM identified 108,335 externally filled and 3,015 interpolated samples.
WBM identified 3,484 river and 137 lake samples. The [earlier GEM-15 probe](rocky-interactive-plan-map.md)
found 10.29% missing samples in a comparable area. These counts describe coverage. Check elevation accuracy
independently, particularly on steep ridges and filled cells.

Before changing the default, repeat the probe on the pinned release. Replay identical recorded aircraft positions
and ellipsoidal heights with each source on the Radxa. Compare ridge and pass profiles against independent surveyed
controls, inspect the Inn and lake shorelines, and trace changes in glide boundaries and A* results to their source
samples. Inject missing tiles and masks to check unknown handling. Run the combined display and frame pacing
checks below. Record discrepancies, pack size, memory use and query latency. Retain the previous manifest for rollback.

### Future mountain DEM

Build a separate offline pipeline to fuse high-resolution elevation surveys from national mapping agencies
across mountain ranges. Start with a cross-border Alpine test area. Keep P1 on Copernicus while qualifying
each new coverage polygon against the [Area 4 terrain targets](avionics/geospatial-reference.md#future-terrain-quality-targets).

1. Inventory source rights, acquisition dates, survey accuracy, horizontal and vertical datums, grid registration,
   ground or surface semantics, water and void masks. Keep buildings, vegetation and obstacle layers distinct.
2. Transform into a common reference before comparing overlaps. Use a shared grid origin and deterministic
   source precedence across independently installed country packages. Retain per-cell lineage and flag conflicts.
   Inspect ridges and passes before accepting a seam. Keep conservative native maxima for corridor queries.
3. Check independent survey points, steep slopes, gaps, shorelines and both sides of national borders. Publish
   verified coverage and explicit exceptions. Keep any Copernicus fallback at its own quality level. Test both
   country installation orders, single-country coverage and rollback without changing the query contract.
4. Recheck [D08 memory and timing](avionics/platform-budget.md) before enabling a mountain package. Moving
   from 1 to 0.3 arcsecond in both axes gives about 11.1 times as many posts for the same angular footprint.
   Measure the padded glide window, pinned replacements, A* reads, SD refill and combined display deadlines.
   Retain independent visual detail levels. A smaller analysis footprint needs explicit D07 approval.

### Alpine obstacle and cable database

Develop this alongside the fused mountain DEM. Apply [D05-R1](avionics/data-quality.md) independently to
ground, surface and obstacle products. Start with the Inn Valley and a cross-border corridor. The historical
openAIP snapshot below is a development fixture. [Austria AIP ENR 5.4 §1.6][obs] describes inventory limits
and distinguishes support elevations from maximum cable height above ground. Check each applicable edition.

1. Compare national obstacle releases, specialist inventories and independent surveys. Record collection
   thresholds, omissions, acquisition date, publication rights and known coverage by obstacle class.
2. Model supports and spans separately. Preserve endpoints, vertical reference, extent, effective dates
   and uncertainty. Use a validated conservative envelope for a span, including position and height variation.
   Never infer clearance between towers from the two support elevations or a raster surface alone.
3. Package an independent spatial index with stable IDs across national boundaries. Check original geometry,
   unresolved spans and duplicate handling with both countries installed and each country alone. Verify a
   suspended cable crossing a valley where neither support lies within the glide corridor.
4. Test expired inventory, missing heights, an empty tile and conflicting surveys. Unsupported clearance
   remains unknown. Review each authoritative update and conduct the D05 monthly review. Keep PowerFLARM
   alert generation independent of the Rocky inventory.

[obs]: https://eaip.austrocontrol.at/lo/251127/PART_2/LO_ENR_5_4_en.pdf#page=2

## Next iteration of the interactive 2D chart

Start with the north-up Austrian split view. A pilot following the Inn valley should be able to identify the next valley
branch, read the limits of the airspace ahead, and select a nearby field without losing the aircraft or active route.
Use these tasks to compare styles. Keep the circular glide view scale-only. The earlier prototypes and implementation
sequence below provide historical context. The [interactive chart](rocky-interactive-plan-map.md) describes the live path.

### First fix what competes for space

1. Audit the symbols emitted by the [catalog compiler](../../build/rocky-benchmark/icao_chart.py) against the
   [live VSG chart](../../src/apps/rocky_benchmark/PlanChart.cpp). Closed, glider, water and field records share a
   generic circle today. TACAN can reach that same fallback and VORTAC resembles VOR. Give each supported type a
   reviewed silhouette. Explicitly identify closed sites even at the smallest supported size. For an unmapped type,
   expose the source type in details and report the gap in the build inventory. Never infer an aerodrome from it.
2. Replace the point-first placement passes with one ranked queue for point, line and area labels. Reserve the actual
   footprints of ownship, scale, controls, glide circle and selected object first. Then place relevant airspace limits,
   route fixes and significant obstacles ahead of ordinary points, followed by ground names. Preserve essential marks
   when names collide. If essential information cannot fit, use a keyed edge callout or a visible stack count with
   the complete list on selection. Track how often each fallback occurs. Keep each view's placement history separate.
3. Keep the current fractional positions and persistent label slots. Use stable provider plus feature IDs for ties.
   When a large polygon's anchor leaves the screen, try precomputed interior candidates in the visible component,
   excluding holes. If needed, attach a leader to the visible boundary. Keep a valid anchor until it loses clearance.
   Use one set of measured glyph and symbol bounds for placement, clipping and picking. Exclude the inset from input.
4. Export typed airspace limits, references, class, activation conditions and source validity alongside legacy details.
   Draw the designator/class with the ceiling above the floor, retaining SFC, AGL, AMSL, FL and UNL where supplied.
   Preserve conditional status such as BY NOTAM. Unknown activation stays explicit. A tap lists all volumes at the
   location, including ones whose labels lost a collision. Keep the original source geometry for this query.

Use [ICAO Annex 4 chapter 20 and Appendix 2][annex] for essential versus optional content and symbol geometry.
For each type, record the reference figure, applicable [Austrian chart legend][aip], source fields, smallest legible
size, missing-data behavior and a captured live example. Check the applicable edition before claiming conformity.
Start with closed versus open sites, glider versus outlanding field, filled versus open reporting triangles,
VOR/DME versus VORTAC, and controlled versus restricted boundaries. Pair patterns with readable type identifiers.
[Volpe's pilot study][lines] found poor recognition of several patterns shown in isolation.

### Scale and topography

Use the ground width across the chart at its center for content decisions. Keep source tile zoom independent.
These are prototype breakpoints for the 960 × 1080 right pane. Start with a 10% dead band around each transition
to avoid repeated changes. Retain the current band inside that dead band. Recalculate density after a resize.

| Ground width | Geographic references | Aviation detail above the basic display |
| --- | --- | --- |
| Above 80 km | Broad relief, large lakes, major rivers, cities and borders | Major aerodromes and strategic airspace names |
| 25–80 km | Towns, main roads, rail, passes and peaks | Field IDs, navaids and reporting points along the route |
| 8–25 km | Villages, tributaries, forest edges and index contours | Reporting names, known runway axes and obstacle labels |
| Below 8 km | Landmarks, spot heights and finer contours | Verified runway outlines and local details on selection |

Define the basic display per intended use before enabling layer switches. Start with ownship, orientation, scale,
active leg, relevant airspace boundaries and limits, significant obstacles and data coverage status. Keep these
independent of background tile arrival. Group optional content into geography, additional aviation, weather,
competition tasks and outlanding candidates. Use a distinct outlined field mark for candidates and show provenance
on selection. Keep the pilot's selection through scale transitions and label suppression. Clear it on explicit
deselection or removal of its source. Give time-sensitive overlays a visible observation time and expiry state.

The [split camera](../../src/apps/rocky_benchmark/FlightMapView.cpp) opens at 15 km vertically. At 1080 pixels this
is 13.9 m per pixel and about 13.3 km across the half-screen. Near Innsbruck a 256-pixel Web Mercator z12 tile
provides 25.9 m per texel, so a z12 raster is already enlarged about 1.87 times. Test z13 (13.0 m per texel)
in the valley first. Use fresh z13 Shortbread geometry for linework. Upsampling z12 artwork adds no source detail.
Compare z14 only for close regional packs. Record additional SD bytes, tile reads and decoded memory per variant.
Keep aviation and ground text in VSG at display resolution throughout.

### Build a reproducible relief comparison

1. Freeze the [Shortbread][shortbread] edition, openAIP snapshot, viewport, route and label policy. Use the existing
   [interactive compiler](../../build/rocky-benchmark/prepare-map-colors.py) to make a control with today's flat
   background. Make a second flat control with roads ranked by class, quieter forest shading, built-up areas and
   water. Extract named places and water labels as ranked candidates. Verify available attributes for peaks and
   passes in the pinned tiles and supplement missing classes from the matching OSM extract.
2. Add low-contrast multidirectional relief from the pinned Copernicus grid to the second control.
   Smooth the surface to the target ground scale before computing slopes in metric units. Compute with a border
   wider than the filter and derivative kernels, crop to tile bounds, and use the same tone curve across tiles.
   Examine valley floors, ridgelines, water, shadows and border seams. [USGS relief example][usgs]
3. Test 1,000 ft index contours, adding 500 ft intervals only where legible at close scale. Omit crowded minor
   lines before heavier index lines. Derive contours and elevation tint from the same datum-checked grid and break
   lines at voids. Display the elevation unit. Use neutral ground where relief is missing and expose its coverage.
   The contour and tint discussion in [EUROCONTROL section 3][euro] is explicitly unfinished. These intervals are
   Rocky trials. Keep absolute elevation colors independent of aircraft altitude and the glide palette.
4. For the first comparison, composite the static ground and relief offline into a single derived MBTiles per
   variant. Keep source components independently versioned. Key output by source revisions, datum transform,
   coverage, scale and style. Reuse the [package activation and overlap rules](rocky-osm-packages.md) and shared
   cartography cache. Keep live symbols, names and changing overlays out of those pixels. Verify identical Copernicus
   analysis results and unknown masks at fixed probes across all styles. Record source credits and derived data rights.
5. Choose the simplest style that improves valley identification without increasing airspace reading errors.
   Compare z12 and z13 artwork with the same Copernicus tiles and style to isolate texture resolution.

### Display calibration and interaction

Use the [D06-R1 physical display trials](avionics/display-interaction.md) for Model 1. Compare both mounts
of the 8-inch 1200 × 1920 touchscreen. Recompute chart density at the resulting viewport widths. The older
panel examples below remain useful calibration references. Mouse and wheel tests are development checks.

Set a display profile from measured active height, framebuffer height and eye distance. Use Eclipse B612 Regular.
For a target angle in radians, capital height in pixels is
`2 × eyeDistanceMm × tan(angle / 2) × framebufferHeightPx / activeHeightMm`.
Start with the bundled font's 0.75 cap-to-em ratio, then measure rendered capitals and digits on the VSG atlas.
Cache layouts by string, face and size. Rebuild on display profile changes. Avoid changing text size during zoom.

| Label role | Trial angle | Capital height at 600 mm | Nominal B612 at 24″ 1080p | At 10.1″ 1080p |
| --- | ---: | ---: | ---: | ---: |
| Airspace limits, selected identifier, active fix | 24 arcmin | 4.19 mm | 20.2 px | 48 px |
| Other aerodromes, navaids, principal towns | 20 arcmin | 3.49 mm | 16.8 px | 40 px |
| Optional terrain and settlement names | 18 arcmin | 3.14 mm | 15.1 px | 36 px |

Both examples assume 16:9 panels and native output. [FAA/Volpe guidance][text] gives 16 arcmin as a minimum
and prefers 24 for cockpit reading. Allow margin for optional text and remove it first as density rises.
Begin with simple icons 1.25 times the primary capital height and intricate ones 1.6 times. Verify that small
features such as runway strokes, triangle interiors and NDB dots remain distinct under motion.

| Role | Day sRGB trial | Night sRGB trial |
| --- | --- | --- |
| Ground / major water | `#F3EFDF` / `#ABCDDB` | `#22282B` / `#253D4C` |
| Operational text / secondary names | `#20262D` / `#48504E` | `#E5E3D8` / `#B7BDBB` |
| Controlled boundary / restricted hatching | `#263F79` / `#813252` | `#96B8EF` / `#E7A8C6` |

Try a thin light day halo and dark night halo for names in the VSG distance-field shader. Retain backed airspace
boxes for stacked limits. Use a double selection ring that preserves the object's category color. Check grayscale,
bright light, dimming and overlap with weather and terrain. Measure the actual composited background beneath each
test label. Night mode needs matching background artwork. Prototype daylight first.

Use precise geometry for feature queries. Use a physical touch search area and a ranked candidate chooser
for dense groups. Trial 22 mm chooser rows on hardware, derived from [FAA/Volpe soft-key guidance][touch].
Measure first-touch errors, drag misclassification and selection time with the installed display. Include a
tap near the glide mask, overlapping CTR/TMA volumes, a reporting point by an airport and an airspace hole.

### Radxa validation sequence

Repeat the sequence on both native Model 1 layouts with touch as the sole input. Retain the HDMI control
in step 4 and compare timings per configuration. Verify touch mapping at all edges and around the round inset.

1. Capture the current build first. The [benchmark](../../src/apps/rocky_benchmark/rocky_benchmark.cpp) restricts
   the side map to the valley replay. Add a deterministic plan-camera replay using the eight Austrian site poses
   before measuring countrywide interactive coverage. The existing top-down raster replay exercises a different path.
2. At Hohenems, Innsbruck, Salzburg, Klagenfurt, Linz, Graz, Vienna and Neusiedl, replay widths of 100, 40, 13.3 and
   6 km. Cross each threshold in both directions. Pan over a tile edge and return. At each pose save the frame,
   expected source IDs, visible IDs, suppression reasons, selection and coverage by layer. Include missing packs,
   unknown heights, overlapping country tiles and an empty tile. Require zero unexplained omissions or duplicates.
3. Compare matched frames in randomized order with pilots. Time valley and landmark identification, reading both
   limits and their references, and selecting a named field. Log wrong answers and missed touches per task.
   Reject confusing closed-field marks, misassociated limits and repeated label swaps under a steady camera.
4. Run three cold and three warm trials per finalist on HDMI at 1920 × 1080 with D08-R1 (256 MiB DEM, 512 MiB
   cartography) and repeat with 100 MiB each. Run the Inn Valley loop with synthetic vision, chart and glide
   inset together. Record p50/p95/p99, maximum presentation interval, consecutive misses, SD reads, cache bytes,
   peak RSS and time to complete detail.
   Track missing, failed, parent-only, valid-empty and full-detail tiles independently. Count an interval above
   1/30 s as a missed 30 Hz deadline and report the worst streak. Percentiles alone cannot establish a hard floor.
5. Require every designated essential feature on the first usable frame and throughout motion. Check the earlier
   one-second first-map and two-second 95% refinement goals separately. Run the chosen configuration beyond the prior
   lap-73 stall, through at least 100 laps. Require zero presentation stalls and watchdog restarts. Archive the
   build ID, manifests, display profile, frame traces, screenshots and exceptions alongside the result.

[annex]: https://www.bazl.admin.ch/dam/en/sd-web/CcuOn5AWypLl/icao_annex_4_aeronauticalcharts.pdf#page=125
[aip]: https://eaip.austrocontrol.at/
[lines]: https://rosap.ntl.bts.gov/view/dot/9925
[shortbread]: https://shortbread-tiles.org/schema/1.1/
[copdem]:
  https://dataspace.copernicus.eu/explore-data/data-collections/copernicus-contributing-missions/collections-description/COP-DEM
[copmasks]: https://developers.google.com/earth-engine/datasets/catalog/COPERNICUS_DEM_GLO30_2024_1
[coptile]: https://copernicus-dem-30m.s3.amazonaws.com/?list-type=2&prefix=Copernicus_DSM_COG_10_N47_00_E011_00_DEM/
[usgs]: https://eros.usgs.gov/doi-remote-sensing-activities/2017/blm/highly-detailed-hillshaded-relief
[euro]: https://www.eurocontrol.int/sites/default/files/2020-01/guidance-material-for-aereonautical-chart.pdf#page=23
[text]: https://hfcc.dot.gov/publications/docs/GeneralGuidance/zz_FAA_GeneralGuidanceDoc_Chapter_03_Section_02.html
[touch]: https://hfcc.dot.gov/publications/docs/GeneralGuidance/zz_FAA_GeneralGuidanceDoc_Chapter_06_Section_04.html

## Installed cartography in the earlier prototype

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
| Terrain | Elevation tint, relief, contours and water | [GLO-30 and quality masks](#copernicus-terrain-plan) |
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
   block. Keep obstacle tops and extents in a separate spatial index. Propagate unknown coverage through
   synthetic-vision and glide calculations. Recheck the Grossglockner area with the Copernicus quality masks. Validate
   vertical reference conversions against control points before using heights across layers. Flight levels need
   atmospheric context and AGL limits need local terrain. Averaged overviews cannot bound a ridge height.
5. **Make loading progressive and bounded.** Keep the resident parent visible during child loads. Track a tile
   as queued, reading, building, GPU-ready, valid-empty, outside coverage or failed. Cache prepared geometry before
   repeated normalization and atlas assembly, keyed by pack revision, tile and geometry-affecting style values.
   Bound cache bytes and GPU upload work per frame. Prioritize visible coarse coverage and essential symbols,
   then refinements and look-ahead. Limit obsolete work after panning, retain recently completed tiles for a return
   pan, and expose readiness separately for terrain, ground features and aviation. Stage checksummed, versioned
   pack components, validate compatible IDs/revisions, then atomically switch manifests with rollback.
   [Terrain pager](../../src/rocky/vsg/terrain/TerrainTilePager.cpp) ·
   [Vector tile construction](../../src/rocky/vsg/terrain/TerrainVectorTexture.cpp)

## Earlier implementation order and acceptance

| Order | Deliverable | How to accept it |
| --- | --- | --- |
| 1 | Instrument the current loader and build a reference scene for each country. Report requested, visible, published, empty and failed tiles per layer. Capture queue, SD read, decode, geometry, upload and presentation waits. | On the physical board, replay a fixed wall-clock path with a final dwell. Save screenshots and a visible-feature inventory at fixed camera poses. Account for each missing item as absent, filtered, waiting, failed or legitimately decluttered. |
| 2 | Deliver the aviation-symbol and catalogue slice from the existing snapshot. Start with airport icons, identifiers, airspace class/limits and reporting-point labels. | At Berlin EDDB select MIKE, at Zürich LSZH compare compulsory E and optional E1, and at Innsbruck LOWI select BRENNER. At each airport inspect runway and radio records against the pinned snapshot. Pan, rotate, zoom and cross tile edges without losing or duplicating the selected object. |
| 3 | Pre-tile areas and lines, add caching and independent symbol publication. Compare the current GeoPackage build, loose MVT and archived MVT with identical features and styles. | Require equal visible coverage and feature counts before ranking p95/p99 motion frame times. Check parent fallback, valid-empty areas, border crossings and return-pan cache reuse. Attribute DEM and X11 waits separately. |
| 4 | Add DACH topography, the remaining symbols, published routes, verified obstacles and coverage/freshness display. | Compare urban Berlin, the Zürich terminal area, an Alpine valley and a border crossing with the applicable country legend and publication. Record omitted features and reasons by scale. Exercise expired packs, missing regions and offline restart. |
| 5 | Add full-resolution terrain regions, datum-aware query tiles and separate analysis overlays. | Verify shared edges, conversions, ridge extrema, source voids, obstacle unknowns and memory limits. Compare profiles against independent elevation controls. Define aviation-use accuracy and integrity requirements before releasing operational guidance. |

For P1 apply the D08-R1 maximum interval to every complete motion frame at 1080p. Require the first essential
chart within one second of launch. Track 95% of optional target coverage within two seconds after a pan stops.
Measure refinement from camera stop to presentation, weighted by visible
screen area per layer, plus explicit checks for priority features. Record cold and warm starts, CPU/GPU timings,
peak RAM, cache bytes and SD reads. Repeat at native ultrawide resolution and report it separately.
Require three comparable runs, no unexplained failed visible tiles, and matching visible content. If symbol
coverage improves while frame times worsen, both numbers belong in the result.
