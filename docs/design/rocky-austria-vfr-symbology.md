# Austria VFR chart symbology

The offline color compiler can render a pinned openAIP snapshot with symbol geometry based on
[ICAO Annex 4, Appendix 2](https://www.bazl.admin.ch/dam/en/sd-web/CcuOn5AWypLl/icao_annex_4_aeronauticalcharts.pdf#page=150).
A Shortbread OSM basemap and GEM-15 terrain supply the geographic context. The Austrian test package
covers 9.40°E to 17.30°E and 46.25°N to 49.15°N through imagery zoom 12. It uses the Austrian aviation
extract and a buffered rectangle of OSM data. The global OSM overview is available at zooms 0–5.

| Features | Presentation |
|---|---|
| Aerodromes | Separate civilian, military, heliport, water and closed-site marks. Civil field ticks and military concentric circles follow figures 84 and 86. Heliports use the circled H from figure 94. Runway axes come from published true headings. |
| Radio navigation | NDB stipple, VOR hexagon, DME square and paired VOR/DME outlines follow figures 100–103. Labels use the identifier, type and published channel or frequency. |
| VFR reporting | Figure 121 uses filled triangles for compulsory reports and open triangles for on-request reports. Records without a reporting requirement are omitted. |
| Controlled airspace | CTR uses a dashed boundary and TMA/CTA use solid boundaries. Classified TMA/CTA get an interior band. Stacked labels show class, upper and lower limits, and primary channel where available. |
| Restrictions | Prohibited, restricted and danger areas have interior diagonal rulings following figure 128. Other use areas use a separate dotted or dash-dot convention. Published NOTAM, on-demand and on-request flags appear on their labels. |
| Obstacles | Figure 130 supplies the generic obstacle shape. Wind turbines have a distinct mark. This profile requires a published height of at least 100 m AGL, the threshold listed for the Austrian 1:500,000 chart. |

[openAIP schema reference](https://docs.openaip.net/) ·
[2026 Austrian chart product description](https://www.freytagberndt.com/de/luftfahrtkarte-icao-1-500-000-ausgabe-2026-gefaltet.html) ·
[AIP Austria chart inventory](https://eaip.austrocontrol.at/lo/261127/PART_1/LO_GEN_3_2_en.pdf)

The compiler places glyphs and labels in global Mercator pixels once per zoom. It reserves higher
priority point symbols first, looks up collision candidates in a grid, and paints objects into every
tile they touch. Each airspace box stays anchored inside its polygon. Clipped strokes preserve polygon
holes and use the same dash and hatching phase across tile boundaries. The runtime reads the compiled
PNG tiles using the existing MBTiles layer, including in the split and circular views. Symbol layout
and data ingestion run during package preparation.

The imagery displays a static edition. Current activation and reconciliation with Austrian AIP and
NOTAM require separate validation. The obstacle layer depends on available source height data. Scale
and collision rules suppress some marks and labels. Country coverage describes the package footprint.
Data completeness and approval for operational use need independent verification. The edition,
country selection, style and input hash are recorded in the MBTiles `rocky_aviation` metadata.

## Rebuild and replay

Use the workstation compiler with Python, GDAL, Pycairo, DejaVu Sans and the existing VersaTiles
extractor. Keep the world and Austrian OSM packages on the same planet edition. The openAIP snapshot
and the GEM-15 source come from the [offline preparation workflow](rocky-offline-benchmark.md).
The Annex 4 compiler reads aviation directly from the snapshot, so an input map needs only OSM
packages and the desired elevation layers.

```bash
bench=build/rocky-benchmark
at_package=$(python3 "$bench/osm-packages.py" build \
    --id at-icao --scope country --bounds 9.40 46.25 17.30 49.15 --zoom 6 12 --output "$osm_install")
python3 "$bench/osm-packages.py" activate --package "$world_package" --package "$at_package" \
    --regional-dem "$gem15" --output "$output/inputs.map.json"
python3 "$bench/prepare-map-colors.py" "$output/inputs.map.json" "$output/austria-vfr.map.json" \
    --icao-snapshot "$raw/openaip-dach.json" --icao-country AT
```

Install the companion map and MBTiles together. Resolve the map's elevation URI against the
installed GEM-15 layer. Run the following in the Radxa display session with the release's Vulkan
environment. `--site all` still selects the original Berlin, Zürich and Innsbruck replay.

```bash
rocky_benchmark --map "$map" --site austria --camera-pitch -90 --replays 1 \
    --map-ranges 35 14 --seconds-per-leg 4 --output austria.csv
```

The schedule includes Hohenems, Innsbruck, Salzburg, Klagenfurt, Linz, Graz, Vienna and Neusiedl.
Each location settles, pans, zooms and returns. Compare the top-down captures against the source
records, check tile seams near labels, and run both `--side-map` and `--inset-map` with the Inn Valley
DEM replay to exercise concurrent rendering.

## Radxa validation on 11 December 2026

The RK3588 opened the 293 MiB atlas from SD and verified SQLite integrity, every XYZ coordinate,
and every tile's PNG checksums and decompression. The atlas contains 6,142 Austrian-region tiles
and 1,365 global overview tiles. The build with only the OSM packages, GEM-15 and the openAIP
snapshot reproduced the installed MBTiles byte for byte.

All 146 Rocky test cases passed on the board. The shader cases were cross-compiled with their
source path mapped to a board-local copy of the shader fixtures.

The eight locations, the country overview, the split view and the circular inset ran on HDMI-1
with the Mali-G610 Vulkan driver. Captures confirmed aerodromes, heliports, both reporting-point
triangles, NDB and VOR/DME marks, airspace data boxes and interior restricted-area rulings.
At 1920 × 1080, the following timings include startup and movement.

| Replay | Mean FPS | 95th percentile frame time |
|---|---:|---:|
| Eight Austrian sites at chart scale | 54.4 | 25.8 ms |
| Synthetic vision and split chart view, 3-second legs | 44.8 | 33.8 ms |
| Synthetic vision and Austrian inset, 8-second legs | 52.0 | 26.1 ms |
| Synthetic vision and previous inset, 8-second legs | 51.8 | 26.5 ms |

During the dedicated Hohenems cold replay, terrain paging first reported ready at 6.7 seconds.
The slowest cold frames were 0.93 seconds for the eight-site chart replay and approximately
1.28 seconds for both longer inset replays. The inset pace recovered after startup, with 1,290
of 1,513 frames reporting its terrain paging ready. The main synthetic view still reported
outstanding terrain paging through that replay. These readiness counters describe terrain
paging. The independent atlas audit checks stored imagery coverage.

Chart textures can be magnified above zoom 12 and labels can bend with the terrain surface.
Dynamic scale-independent text, terrain-independent chart placement, and a hard 30 FPS frame
budget are separate engineering work.
