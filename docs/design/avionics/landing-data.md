# Offline obstacles and landing sites

The optional `rocky-landing-1` package is a **Q0 development inventory**. It supports point and geometry
inspection in an offline replay. Every package declares unknown coverage and every landing record has
`eligible=false` and `approach_assessed=false`. A successful import establishes neither clear airspace
nor a suitable landing area. Keep operational clearance, recommendation and ranking unavailable.

## Prepare a regional inventory

Use local files whose terms permit the intended use. The standalone converter uses Python 3.11 and
the standard library. It makes no network requests. This example selects the Hohenems and Bodensee area.

```sh
python build/rocky-benchmark/landing_data.py \
    --openaip "$cache/openaip-dach.json" \
    --swiss-obstacles "$cache/luftfahrthindernis_4326.aixm.zip" \
    --outlandings-cup "$cache/authorized-fields.cup" \
    --landing-bounds 9.10 47.15 9.95 47.85 --output "$pack/landing.json"
```

Supply at least one source. Save the printed JSON inventory with the original editions, acquisition dates,
permissions and source digests. To build a new DACH map package, add the same `--landing-bounds` and optional
`--swiss-obstacles` or `--outlandings-cup` arguments to [prepare.py](../../../build/rocky-benchmark/prepare.py).
That workflow uses its existing openAIP snapshot and publishes `landing.json` with its SHA-256 digest,
byte count and input inventory in `manifest.json` under `landing`. Omitting the options leaves the existing
workflow unchanged. Only the original map builder may fetch its usual dependencies.

For a pinned [Copernicus tile or mosaic](../../../build/rocky-benchmark/prepare-copernicus.py), supply one
or more local sources with `--openaip`, `--swiss-obstacles` or `--outlandings-cup`. For example, this command
builds a small Hohenems crop from cached inputs in the RK3588 development container.

```sh
cache="$HOME/.cache/rocky-benchmark-data"
tile="$cache/bodensee/N47_00_E009_00"
python3 build/rocky-benchmark/prepare-copernicus.py "$tile/source" hohenems-trial \
    --pin "$tile/pin.json" --bounds 9.66 47.36 9.74 47.47 --openaip "$cache/raw/openaip-dach.json"
```

By default the inventory uses the requested terrain bounds, or the full native grid if no crop was
requested. Use `--landing-bounds` to select a smaller rectangle within that area. The Copernicus packager
publishes the terrain, sidecar and manifest together. Check the digest in `landing.sha256` against
`sha256["landing.json"]` and the file bytes. The terrain pin covers the raster inputs, geoid and tile
metadata. Each inventory source has a separate digest in `landing.sources`. Omitting all inventory
options preserves the terrain-only package.

The [converter](../../../build/rocky-benchmark/landing_data.py) processes a local openAIP JSON file up to
64 MiB, a Swiss ZIP up to 64 MiB containing up to 1 GiB of XML, and a CUP file up to 8 MiB. It checks the
Swiss XML against the accompanying SHA-512 before publication. These checks detect accidental damage.
Source authentication, signatures and verified block indexes remain open under [D05-R1](data-quality.md).
Use controlled offline inputs. Keep local test inputs outside source control and check rights before sharing.

## Source selection and rights

* **Switzerland and Liechtenstein**. [FOCA][source-1] publishes a [STAC inventory][source-2]. Use the AIXM
  ZIP. The [skyguide specification][source-3] restricts it to aviation use. The [collection][source-4]
  lists proprietary terms. Confirm processing and distribution rights separately.
* **Austria**. [Austro Control][source-5] publishes Area 1 and aerodrome datasets with copyright
  restrictions. [AIP GEN 3.1 §6][source-6] identifies collection thresholds. Check the applicable edition,
  ENR 5.4 and notices. A separate importer and rights review are required.
* **Germany**. [EUROCONTROL's DFS directory][source-7] identifies Area 1 obstacle data. Obtain the
  applicable edition and terms from DFS. The separate [DFS INSPIRE service][source-8] lists airports and
  runways. It supplies no basis for obstacle completeness. No German AIS dataset is imported directly here.
* **DACH**. The [openAIP Core API][source-9] specifies [CC BY-NC 4.0][source-10]. Credit
  [openAIP][source-11], link the licence and identify regional filtering and field conversion. The obstacle
  snapshot also contains OSM identifiers. Check [OpenStreetMap attribution and ODbL obligations][source-12]
  and resolve combined rights before sharing.
* **Alpine outlandings**. [streckenflug.at][source-13] limits use to private needs and requires permission
  for copying or passing data to others. It is never fetched automatically. [Planeur.net][source-14] offers
  French Alpine CUP examples for information. A public download alone grants no general redistribution
  permission.

The [Swiss inventory description][source-15]
describes thresholds of 25 m outside built-up areas, 40 m for mobile cranes there and 60 m in built-up areas,
with vegetation exceptions. Lower aerodrome obstacles have separate coverage. Austrian Area 1 includes
obstacles at least 100 m AGL and certain obstacles above 30 m on significant elevations. Neither inventory
can establish an absence of low wires, cranes, temporary hazards, vegetation or unreported structures.

## Coordinate and record contract

* The UTF-8 JSON root carries `format`, `height_crs`, `bounds`, `qualification`, `coverage`, `sources`,
  `obstacles` and `landings`. Bounds are west, south, east, north in degrees without antimeridian wrapping.
  Bounds select source data. They do not certify survey extent. Each record links to a source by `source`.
  Pair its ID with the source digest to identify a specific edition.
* `points` holds longitude, latitude and nullable WGS84 ellipsoidal metres in that order. `kind` is
  `point`, `line` or `polygon`. Swiss AIXM 5.1 CRS84 points, paths and exterior rings retain their original
  vertices. The structure UUID and part ordinal link supports to their parent feature within an edition.
  The regional filter includes a part whose coordinate envelope overlaps the crop, including a span with
  both endpoints outside. Known radius and horizontal accuracy expand the filter. Off-region vertices
  remain intact. This is a broad spatial filter without a certified geodesic intersection bound.
* Swiss elevations in LN02 and vertical extents remain separate source values. The [swisstopo grids][source-16]
  reference ETRS89. A validated datum and epoch transformation with independent checks and bounded residuals
  is still needed for WGS84. The [openAIP obstacle schema][source-17]
  reports elevation, ellipsoidal height and sometimes height above ground. It does not settle base versus
  top semantics. Both importers therefore leave obstacle top heights null. Retain source accuracies
  separately from conservative uncertainty bounds. Never connect two support heights to infer cable clearance.
* Landings use `lon`, `lat`, nullable `height_m`, `length_m`, `width_m`, `heading_deg`, `surface` and `direction`.
  The [openAIP airport schema][source-18]
  supplies aerodrome reference points and reported ellipsoidal heights. Each selected aerodrome describes
  one reported active land runway, preferring the main runway. The dimensions describe the physical runway.
  Published threshold positions, displaced thresholds, usable distances and permission to land require
  separate checks. The heading is true degrees and surface codes retain the openAIP namespace.
* [SeeYou CUP][source-19] style 3 yields `outlanding`
  only. The converter reads hemisphere-qualified degrees and minutes, explicit metres or feet, and preserves
  raw direction. It does not assign a true heading or ellipsoidal height from unspecified references.
  A point supplies no surveyed footprint, assessed width, slope, obstacle-free approach or seasonal status.
  Distinguish such points visually from aerodromes.

The sidecar limit is 16 MiB, 32,768 obstacle parts, 4,096 landing sites, 1,024 vertices per part and
262,144 obstacle vertices overall. Reduce the region if a total limit is exceeded. Landing records with
reported ellipsoidal heights outside −1,000 to 10,000 m, lengths above 20,000 m or widths above 2,000 m
fail conversion. Unknown measurements stay null. A completely empty selection fails. An empty class
inside a nonempty package, missing source geometry or an unknown value must remain unknown. No source
overrides another, and duplicates across providers need independent reconciliation. The file-size cap
does not bound the memory needed for parsing, rendering, search or deferred release.

## Field evidence for the engine

The separately authorized test interface for RKY-DB-020/021 and RKY-GL-022 requires
`footprint_maximum_hae_m`, the maximum surveyed WGS84 ellipsoidal elevation over the approved landing
area, including its horizontal uncertainty. It cannot be lower than the field reference elevation.
The assessment adds vertical uncertainty once to that maximum for both reserves. A reference point
alone is insufficient on a sloping strip. The Q0 converter cannot grant this evidence.

The host binds route evidence to a field ID and package revision. Its UTC validity range is the intersection
of the qualified route, approach, weather and field evidence after time uncertainty. Both that interval and
the authorized package must cover the current instant through the latest conservative landing completion.
End times are exclusive. Unknown times, an expired release or an absent upper elevation bound prevent
a positive assessment. Coverage of the approach box alone cannot establish obstacle clearance.
The host must also verify the actual swept trajectory, restrictions and suitability for the aircraft.

## Package integration checks

The [RK3588 trial inventory](cache-tour.md#reproduction-inputs) gives the measured input counts and digests.
Building a pinned 289 by 397 post Copernicus crop at Hohenems with the openAIP inventory yielded one
aerodrome and one obstacle. All nine existing terrain and scene file digests matched the build without
the inventory. The tenth digest matched the new sidecar. Separate converter checks covered a span
crossing the crop with both endpoints outside, malformed geometry, invalid units and coordinates,
a changed Swiss SHA-512, empty selections, byte and record ceilings, and atomic replacement on failure.

## Review before any operational use

Follow [D04-R1](geospatial-reference.md) and [D05-R1](data-quality.md). Review obstacle releases at each
authoritative update and monthly, landing fields before the local season and on reported change, and
aerodromes with the applicable AIRAC cycle and amendments. Record explicit UTC review and validity limits
for a proposed qualified release. A download date cannot substitute for a survey date or effective time.

For RKY-DB-002/009/010/014, exercise RKY-V-03 and RKY-V-31 with corrupted, expired, missing and replaced
sources and interrupted publication. For RKY-DB-019/020/021, use the independent RKY-V-33 survey oracle
for crossing cables, height uncertainty, unsupported spans, footprint edges, water and unassessed approaches.
Check RKY-DEM-002 and RKY-GEO-006/011 before accepting any transformed height. Keep RKY-MAP-011 inspection
independent of RKY-GL-008 and RKY-PFD-009 eligibility. Require complete qualified evidence for the entire
uncertainty-expanded landing area and approach, including surface, slope, wind, aircraft performance,
water, temporary obstacles and current use restrictions. Unknown inputs preclude a positive recommendation.

[source-1]: https://www.bazl.admin.ch/en/air-navigation-obstacles
[source-2]: https://data.geo.admin.ch/api/stac/v1/collections/ch.bazl.luftfahrthindernis/items
[source-3]: https://www.bazl.admin.ch/dam/de/sd-web/CpfHnV604RSJ/dps_obstacle_datenset_aixm.pdf
[source-4]: https://data.geo.admin.ch/api/stac/v1/collections/ch.bazl.luftfahrthindernis
[source-5]: https://www.austrocontrol.at/en/pilots/pre-flight_preparation/aim_products/obstacle_data_set_icao
[source-6]: https://eaip.austrocontrol.at/lo/261126/PART_1/LO_GEN_3_1_en.pdf#page=14
[source-7]: https://ext.eurocontrol.int/aixm_confluence/display/AIX/Germany
[source-8]: https://www.dfs.de/homepage/en/services/geo-data/
[source-9]: https://api.core.openaip.net/api/system/specs/v1/schema.json
[source-10]: https://creativecommons.org/licenses/by-nc/4.0/
[source-11]: https://www.openaip.net/
[source-12]: https://www.openstreetmap.org/copyright
[source-13]: https://landewiesen.streckenflug.at/?inc=cup
[source-14]: https://github.com/planeur-net/outlanding/blob/main/README.en.md
[source-15]: https://api3.geo.admin.ch/rest/services/api/MapServer/ch.bazl.luftfahrthindernis/legend?lang=de
[source-16]: https://cdn.proj.org/ch_swisstopo_README.txt
[source-17]: https://api.core.openaip.net/api/schemas/response/obstacle/obstacle-schema.json
[source-18]: https://api.core.openaip.net/api/schemas/response/airport/airport-schema.json
[source-19]: https://downloads.naviter.com/docs/SeeYou_CUP_file_format.pdf
