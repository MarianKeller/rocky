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
  side walls for nearby or selected boundaries. Leave the horizontal caps open in the flight view
  so a large overhead sector does not tint the entire horizon. Terrain occludes the overlay.
- Rank candidates by distance to their lateral boundary, vertical overlap and time to encounter.
  Allow explicit selection from the map or vertical profile, even outside the automatic range.
  Use hysteresis when changing visibility and keep labels away from attitude and guidance.
  For an enclosing volume, a concise containment cue is more useful than shading the whole view.
- Use consistent class and type cues across all views. Pair color with line style and text. Reserve
  alert colors and annunciation for a separate, validated alerting function. A snapshot with no
  confirmed activity state should be presented as unknown. Keep database age and coverage visible.

## Vertical and spatial model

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
