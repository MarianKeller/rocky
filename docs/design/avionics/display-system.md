# Flight display design system · DS1

**Design proposal for the Qt 6 avionics host and Rocky.** Evaluate on Model 1 in both D06 mounts.
[Visual specimens](display-specimen.html) illustrate hierarchy and state. No layout is approved for flight.
The previous [interaction prototype](layout-preview.html) remains a record of the functions under test.
Do not reproduce its styling in Qt. DS1 is a candidate refinement of [D06-R3](display-interaction.md),
including a different placement trial for UX-028. Retain the current baseline until the human factors review.

## Reference observations

- [ForeFlight Maps Sidebar][ff] keeps the selected item, related airspaces and nearby objects beside the map.
  The selected row relates directly to a highlighted feature. The pilot can still use the map. The
  [upper toolbar and instrument panel][guide] separate commands from information. Try a single contextual
  inspector, with the selected object still in view. Avoid covering the whole chart for routine inspection.
- [LX navigation NAVIA][navia] uses a leg line, map, edge tools, instruments and a navbox line.
  Its [screen and profile model][profiles] separates navigation and instrument screens. Its
  [soaring functions][soaring] connect the lift trace, current climb, task and landables. Keep three
  editable fields together, close to the map. Show what they measure before showing how to edit them.
- [Lufty][lufty] groups the active turnpoint, bearing, distance and arrival over subdued terrain.
  Its task list and nearest landings share a view while the leg stays visible. Its task-specific
  instruments suggest presets for racing, assigned-area and distance flights. Adopt the leg grouping,
  light relief, numbered route and persistent context. Use signed, labeled margins. Reserve red
  and amber for alert severity. Avoid a warning-like color change for every negative estimate.
- These products inform the hierarchy. Their target sizes, gestures, colors and approval status do not
  transfer to this panel. Test with the D06 22 mm targets, gloves and vibration. Keep single-contact access.

## What the pilot sees

1. **Fixed scan.** Anchor IAS, QNH altitude, total energy vario and MC. Group the number, unit and
   reference. Show heading and instrument health under the host's PFD allocation. Reserve independent
   space and priority for PowerFLARM, reversion and failures. The map can disappear without taking these
   away. Synthetic vision is for VFR orientation.
2. **Navigation.** Keep one compact leg line for the active fix, distance, true bearing, true ground track
   and signed safety arrival above reserve. Keep the finish separate. Use an explicit NO LEG state.
   Never substitute track for heading. Keep ownship and the relevant forward corridor clear of overlays.
3. **Map.** Start with a continuous chart surface. Show orientation and ground scale directly on it.
   Use [D05](data-quality.md) permissions and the [chart inventory][chart]. Give route, airspace and
   obstacles priority over decorative relief. A selected item keeps its symbol, gains an outline and has
   its identifier repeated at the inspector. Avoid legends over the forward corridor.
4. **Soaring.** Place the three assigned fields on a continuous baseline. Use the same column boundaries
   across Cruise, Thermal, Final and Task. Show the data set once. Open its chooser explicitly.
   Keep the scale-only inset optional. Move or suppress it when it would erase required information.
5. **Commands.** Reserve a verb or familiar noun and a simple glyph for a command. An instrument remains
   a readout at rest even when tapping it opens details. Mark an editable parameter by a small chevron.
   Never turn every value into an outlined or raised button.

## Shared tokens

Values below are candidate day colors in sRGB. Use semantic names at the interface. Store the palette
revision and verified font files in each replay manifest. Use an opaque background under primary text.
Keep the chart paper palette separate from the instrument palette. Night mode needs separate glare,
luminance, legibility and color testing. Do not invert the day rendering.

| Role | Value | Use |
| --- | --- | --- |
| panel / rule | #101A24 / #445462 | Instrument band, flat 2 px separators at native size |
| number / caption | #FFFFFF / #C6D3DD | Primary values / labels, references and units on panel |
| sheet / ink | #F8FAFC / #142332 | Inspector, feature callouts and their text |
| active on light / on dark | #005D92 / #84D9FF | Selected item, current mode underline and focus brackets |
| route / casing | #932072 / #FFFFFF | Active geometry with continuous contrasting underlay |
| caution / warning | #FFC447 / #B41224 | Black text on amber or white on red, reserved for host severity |
| unknown | #48545E | Diagonal hatch and explicit state, never a clear terrain fill |

Keep alert severity and lifecycle under [D03](failure-response.md). Suppress decorative color during an
alert. Do not repaint all invalid fields as warnings. Preserve [relative terrain and reach][reach] inside
their own mask, including patterns and a cased boundary. Assess contrast after blending, dimming and
installation. Approve both the palette and the pairing. Test monochrome copies and polarized eyewear.

### Type, geometry and motion

Use pinned Eclipse B612. The repository has Regular. Verify provenance and package Bold before enabling it.
Do not synthesize weight. The D06 capital and digit minima at the assumed 600 mm are **78 / 71 / 59 /
47 / 39 / 36 native pixels** for primary, alert, navigation, essential labels, other operational labels
and optional names. These are ink heights. Measure the actual face through each pipeline. Recompute for
installed pitch and distance. Retain the full value, sign, decimal point, degree mark and reference.
Reserve sign and digit columns. Align decimal points. Test negative zero, 999 to 1000, four-digit
altitude, longest identifiers, umlauts and missing glyphs. Do not squeeze a number or ellipsize an ID.

Use a 4 px construction grid, 12 px inner padding, 24 px outer margin, 2 px rules and square joins for
panels. Exceptions are measured typography, touch geometry and cartographic symbols. No card shadows,
decorative gradients or rounded button grids. Keep label choice and glyph advances stable through pan.
Update readings in place without animated interpolation. No layout animation on a failure or alert.

### Native placement trial

Reserve the top and bottom 270 px as continuous instrument bands with 246 px high hit areas. Center the
areas vertically. Use four columns of 246 px or six of 265–266 px, with 56 px gaps and 24 px end margins.
Separators sit midway in dead space. Distinguish visual groups from the hit rectangles. Do not dispatch
touches in the gaps to underlying content. Validate every state against the independent host masks.

| Surface | Landscape 1920 × 1200 | Portrait 1200 × 1920 |
| --- | --- | --- |
| Upper band | IAS, ALT, VAR, MC, Near, Map | IAS, ALT, VAR, MC |
| Lower band | Three fields, Data, View, Home | Three fields, Data |
| Edge tools | Included in bands | Near, Map, View, Home vertically in a 270 px left rail |
| Center before leg and masks | 1920 × 660 | 930 × 1380 beside rail |
| Leg trial | 100 px single line | 184 px two lines |
| Remaining plan rectangle | 1920 × 560 | 930 × 1196 |

The portrait stack needs 1152 px plus end clearance. Center it within the 1380 px rail. This retains
twelve actions without requiring a third horizontal band. Compare with the original placement using the
same tasks. Measure how often the left hand covers the chart. Trial the opposite edge on the ground.
Never move anchors automatically. The full-screen instrument page, split page and single chart use
the same hit map within each mount. Validate all reserved rectangles before accepting a page.

For inspection trial a 660 px right column in landscape or a 604 px bottom panel in portrait within
the remaining plan rectangle. Reproject the visible area and preserve selected-object visibility.
Show identity, type, validity, limits or landing evidence, then a separate named action. Paginate details.
If the reduced chart would omit essential cues, close optional views first and indicate the limitation.
No activation on inspection. Home always returns to live follow with valid position. Keep the alert path
independent of drawer state. Test [D06](display-interaction.md) tap counts, interruption and release rules.

## Component and state contract

| Component | Nominal | Degraded or interrupted |
| --- | --- | --- |
| Instrument | Caption, fixed numeric columns, unit, reference | Clear invalid digits in place, cause and standby source |
| Data field | Quantity, value, unit or window, inspect on tap | Dash and unavailable reason, preserve slot and identity |
| Leg | Current fix and ARR, route revision | NO LEG, unavailable margin or stale position separately |
| Command | Text plus glyph, press feedback then matching release | Cancel on lost contact, replaced revision or takeover |
| Selection | Outline, selected row, detail and provenance | Clear invalid action, keep reason and previous identity |
| Layer | Requested and effective states per view | Required, suppressed or unavailable with reason |
| Sheet | Inspect, edit draft, Apply or Cancel | Drop draft on Home or preemption. Require a fresh action |
| Map surface | Frame ID, data revision, viewport, completeness | Mark missing content or suppress the view |

### Task and landing inspection

Keep the active-leg line when switching between task points and nearby sites. Use one inspector with
two labeled choices, stable row identities and a single selected row. Show distance, signed arrival
above reserve, availability and whether the site is a published aerodrome or an unverified candidate.
Separate preview, navigation activation and task amendment. Do not silently sort the row under a finger.
Offer presets at setup. A racing task can use elapsed time, speed and distance left. An assigned-area
task can substitute time to minimum duration and predicted early or late finish. Preserve custom field
choices and never switch the data set automatically because a new task was loaded.

### Ownership and handoff

The **separate avionics project** owns the host display. Its Qt 6 GUI handles page persistence,
translated strings, input arbitration, settings, drawers and focus. Under the
[protected display proposal](failure-response.md#protected-display-proposal), separate instrument
and alert processes supply protected surfaces. The display supervisor owns final composition.
Keep Qt types, signals, QML and product styling outside Rocky. The benchmark can replay host
commands and draw test masks. It must not become an alternative aircraft UI.

**Rocky** owns map and scene pixels, geospatial text and symbols, label placement, view transforms,
masked picking, completeness and source provenance. The host supplies immutable frame inputs, view IDs,
physical rectangles, exclusions, scale, selections, active layers and revisions. Use native pixels,
top-left origin, half-open rectangles and one calibrated rotation. Convert logical units once in Qt.
Emit an immutable frame receipt tying the pixels to their pick data, timestamp, pose, view and package
revisions, completeness and failure reasons. Retire only after display and pending picks release it.
A suppressed label remains inspectable through geometry. Do not duplicate its drawing in Qt.

Use the [shared Slughorn path](rendering-audit.md#target-architecture) for Rocky's aviation lettering,
symbols and vector annotations across plan, synthetic view and inset. VSG/Vulkan hosts that path.
Use the same pinned font file and measured ink-height roles across host surfaces. Verify them together.
Prepare protected glyphs independently so instrument and alert text survives loss of Rocky or Qt.

At handoff review the specimen, representative chart captures, a host mask overlay and a table of
measured glyph heights and tap bounds for both mounts. Include overlapping airspaces, stale terrain,
PowerFLARM preemption while editing, MC change during glide, and degraded host operation with Rocky
stalled. Record pilot task results and the disposition of UX-028 before changing the approved order.

[lufty]: https://lufty.app/
[ff]: https://foreflight.com/enhancements/maps-sidebar
[guide]: https://cloudfront.foreflight.com/docs/ff/14.9/ForeFlight%20Mobile%20Pilot%27s%20Guide%20v14.9.pdf#page=186
[navia]: https://www.lxnavigation.com/navia
[profiles]: https://lxnavigation.com/kb/article/navia-accounts-roles-profiles-and-screens
[soaring]: https://www.lxnavigation.com/navia/features
[chart]: ../rocky-vfr-map-plan.md#scale-and-topography
[reach]: display-interaction.md#map-and-glide
