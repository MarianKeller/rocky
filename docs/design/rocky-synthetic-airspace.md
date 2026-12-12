# Airspace in Rocky synthetic vision

The flight display should answer whether a boundary is ahead, whether it is above or below the
aircraft, and which way the volume extends. Keep the terrain, attitude and guidance symbology
readable. Show detailed limits and overlapping volumes in the companion moving map and vertical
profile, where the pilot can inspect them without obscuring the outside view.
[FAA synthetic vision guidance](https://www.faa.gov/regulations_policies/advisory_circulars/index.cfm/go/document.information/documentID/1039337)
[Garmin Smart Airspace](https://www8.garmin.com/manuals/webhelp/GUID-7317DC85-4516-4684-BBAF-FD7BE84D5E86/EN-US/GUID-E5CD8BFB-B9A5-4E0F-9E3D-66432C189EC1.html)
[Garmin vertical airspace profile](https://www8.garmin.com/manuals/webhelp/GUID-7317DC85-4516-4684-BBAF-FD7BE84D5E86/EN-US/GUID-66BFFF7D-C8A6-436F-98CF-09AFE6EC4BBE.html)

## Flight display

- Draw the real upper and lower perimeter and sparse vertical connectors. Use faint translucent
  side walls for nearby or selected boundaries. The current replay also evaluates horizontal
  faces so a pilot can see an overhead sector when its perimeter is outside the view. Terrain
  occludes the overlay. Keep the open version for comparison.
- Rank candidates by distance to their lateral boundary, vertical overlap and time to encounter.
  Allow explicit selection from the map or vertical profile, even outside the automatic range.
  Use hysteresis when changing visibility and keep labels away from attitude and guidance.
  For an enclosing volume, a concise containment cue is more useful than shading the whole view.
- Use consistent class and type cues across all views. Pair color with line style and text. Reserve
  alert colors and annunciation for a separate, validated alerting function. A snapshot with no
  confirmed activity state should be presented as unknown. Keep database age and coverage visible.

## Horizontal boundary trial

[Peukert, TU Darmstadt, 2026](https://doi.org/10.26083/tuda-7815), pp. 58–61, reports a UAV
camera study by Kopp. A 3D overlay alongside a moving map improved position and criticality
judgments. Numeric distance improved estimates. A proposed follow-up display marked the upper
surface under the aircraft with a textured patch. [NASA pilot experiments][nasa] also support
combining perspective and plan views. Neither result establishes the safety or superiority of
full horizontal faces, a specific pattern, or removing distance readouts for glider pilots.

The new replay anchors the texture to the world so the image moves as the aircraft moves.
A continuous grid marks a floor and a dashed grid marks a ceiling. Both use the side-wall
palette. Keep the position cue, including direction of entry, since a surface projects to a
thin line as the eye crosses it. Where only the base is resolved, passing it cannot establish
containment. Compare with the numeric option in [the replay notes][replay].

Evaluate below, inside and above an isolated volume, beneath a broad shelf, and through
overlapping sectors. Include transitions between contiguous sectors with a shared altitude
and a terrain-following face crossing a ridge. Have pilots identify the nearer boundary and
direction of entry, then estimate separation and locate a runway. Compare response times,
mistakes and missed terrain cues across open, textured and textured-plus-number conditions.
Check for excessive tint, aliasing and loss of contrast on the installed panel in sunlight.

[nasa]: https://ntrs.nasa.gov/citations/20090017795
[replay]: avionics/demo-validation.md#horizontal-airspace-faces

## Vertical and spatial model

Follow [D04-R1](avionics/geospatial-reference.md#airspace-limits) for comparison and geometry. The Inn Valley
prototype below assumes a common geoid for its fixture. Resolve each source datum before operational use.

Retain source ID, provider revision, country or region, class, type, polygon parts and holes,
published lower and upper values with units and reference, and any activation information.
Keep one logical volume across package boundaries and deduplicate by source ID and revision.
Publish country and regional packages with coverage and data-cycle metadata. Index feature envelopes
and conservative altitude ranges offline. Pack nearby geometry in contiguous vertex/index buffers,
prefetch on a worker and retain visible geometry in RAM and GPU buffers. Use the same feature ID
for picking, labels, moving map and vertical profile. Aircraft motion should update visibility
and ranking without reading storage or tessellating geometry on the render thread.
[openAIP schema](https://openaip.github.io/openaip-api-documentation/)

- MSL limits need an identified geoid transform into the ellipsoidal rendering frame. Densify long
  edges before transforming positions so globe curvature remains visible.
- Ground-relative limits follow the DEM along the perimeter. Use measurement terrain, preserve
  missing samples as gaps, and reject wall segments where the sampled floor exceeds the ceiling.
- Flight levels are pressure surfaces. Preserve them as published and derive an approximate
  visual surface only with an explicit pressure model and validity indication. Represent unlimited
  ceilings without a fabricated upper perimeter. Keep the original values for labels.

## Inn Valley prototype

Prepare an offline geometry pack from the existing openAIP snapshot and render a limited set of
local volumes on the existing 500 m AGL, zero-pitch replay. Use MSL and ground-relative limits with
known units, the same EGM2008 conversion as the GEM-15 pipeline, and a local depth-tested style.
Load and upload the mesh once before the flight. Log which features and references are included.
Check the approaching and departing views, terrain occlusion, and any remaining altitude or
coverage gaps. Compare frame times with the terrain-only replay at 1920 × 1080 on the RK3588.

The first pass is an evaluation overlay using a pinned snapshot. Operational coverage, activation,
pressure surfaces, labels, and package streaming require follow-on validation.

```sh
python3 "$bench/prepare-airspace.py" "$raw/openaip-dach.json" "$source" \
  "$raw/us_nga_egm08_25.tif" "$data/inn-valley.json" \
  --bounds 11.23 47.11 11.82 47.45 --max-floor-m 1800
python3 "$bench/run.py" --install "$install" --map "$data/synthetic.map.json" \
  --output "$results/inn-valley-airspace" --valley-dem "$data/analysis/at.dem" \
  --airspace-pack "$data/inn-valley.json" --site innsbruck --seconds-per-leg 30 \
  --replays 1 --refresh 30 --trace --mali-x11 --inhibit-idle
```

The versioned replay package carries snapshot provenance, the region, source airspace attributes
and precomputed geodetic wall columns. Preparation clips the true boundary and introduces no
walls along the edges of the package. The region and the maximum sampled floor filter keep the
replay focused on local traffic-height boundaries. The test snapshot yields four volumes, including
CTR LOWI from ground to 7,000 ft MSL. It excludes 16 features with unresolved vertical references
and two above the local display filter. Attribution is to openAIP for airspace and Google for GEM-15.
[openAIP](https://www.openaip.net/)

The renderer uses two static VSG draws for the entire region, one for walls and one for the
perimeter and vertical posts. Both test against the terrain depth buffer without writing to it.
The geometry is localized around the region center at load time and stays resident for the
replay. Fixed pipeline state works on the Mali configuration that does not expose the dynamic
depth-test command required by Rocky's general mesh and line systems.

On the RK3588 HDMI display at 1920 × 1080, the 90-second overlay replay averaged 58.0 fps.
The 95th-percentile frame time was 22.1 ms, and two of 5,227 motion frames exceeded the
33.3 ms budget. The maximum motion frame was 34.3 ms. The longest frame during initial
settlement was 874 ms. The recorded camera held 500 m AGL and zero pitch.

The last two legs averaged 58.5 fps with terrain alone and 58.0 fps with airspace. Their
95th-percentile frame times were 21.2 ms and 22.1 ms respectively. The comparison uses those
60 seconds because the first terrain-only leg overlapped processing screenshots on the board.
The captured overlay views show the walls and edges disappearing behind intervening terrain.

## Continuous display

From the signed-in desktop session, use the installed launcher to keep the 500 m AGL
flythrough running without collecting benchmark samples or pausing between laps. The example
uses a 90-second lap. On the Rockchip desktop, the launcher can inhibit screen standby while
the flythrough is running.

```sh
ROCKY_INHIBIT_IDLE=1 "$install/launch-rocky-demo.sh" --flythrough \
  --map "$data/synthetic.map.json" --valley-dem "$data/analysis/at.dem" \
  --airspace-pack "$data/inn-valley.json" --seconds-per-leg 30
```
