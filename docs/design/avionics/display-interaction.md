# D06 display and touch interaction

**Decision D06 revision 3, 2026-12-12.** Model 1 has one 8-inch, 1200 × 1920 touchscreen as its sole pilot
input device. Evaluate portrait and landscape equally. Mounting orientation remains open. The human factors
lead owns the installed profile and pilot evaluation. Preserve outside lookout and allow the pilot to read
essential information in brief glances. [D01][scope] owns the aircraft backup and reversion architecture.

See the [DS1 design system](display-system.md) for the separate Qt 6 host, visual language and a
candidate alternative to the R3 control arrangement. The older layout preview exercises interaction only.

## Physical display trials

Assume square pixels, an 8-inch active diagonal and native 1:1 scanout for planning. This gives about 283 ppi,
107.7 × 172.3 mm of active surface and 11.14 pixels/mm. Measure both active axes, visible bezel, viewing
distance, touch registration, parallax, refresh and scanout before accepting either mount. Lock orientation
for each run. Apply the same transform to drawing, touch, clipping, feature picking and alert placement.
Never rotate in flight in response to aircraft attitude.

| Combined view trial | Portrait | Landscape |
| --- | --- | --- |
| Output in pixels | 1200 × 1920 | 1920 × 1200 |
| Primary controls | 4 across the top | 6 across the top |
| Active leg | 1200 × 168, two lines | 1920 × 100, one line |
| Synthetic vision | Top, 1200 × 443 | Left, 960 × 536 |
| North-up chart | Below, 1200 × 443 | Right, 960 × 536 |
| Remaining controls | 2 rows of 4 below | 6 across the bottom |
| Glide inset trial | 300 px, lower left | 340 px, lower center |

Revision 3 replaces the four-key strip and initial pane rectangles. Retain the R1 physical minima and
R2 configurable pages. Allow 282 px per outer row including padding and 302 px for the second bottom row.
Reserve the exact inset mask for drawing and hit testing. Keep ownship and active leg clear. Recompute
the camera projection for every viewport. Compare inset off, the compact inset and 40 mm (446 px) in
single view. Test whether pilots can resolve the reach boundary and holes. Suspend the inset with an
indication if it competes with a plot or essential symbols. Keep its saved setting.

The cost is less vertical space for the scene and chart. Compare fixed-field legibility, horizon and terrain
visibility, time to identify the next conflict and outside scan with a larger single view. Reject a layout
that cannot fit the host's essential instruments and independent alerts. Reduce optional content first.

Retain the [P1 1080p HDMI replay][budget] for comparison. Both native panel trials render 2,304,000 pixels,
11.1% more than P1. Repeat the timing, thermal, memory, touch and fault tests on the actual unit in both
mounts, including any rotation or composition cost. A rotated desktop screenshot cannot establish a pass.

## Pilot controls

### Glide computer functions

The [XCSoar manual, p. 31][xc] describes configurable InfoBoxes, stable geometry and different sets
for cruise and circling. [LXNAV LX9000][lx] distinguishes airport, waypoint and task workflows, including
runway details and assigned area tasks (AAT). The [LXNAV V8 instruments][vario] illustrate average climb,
netto, thermal average and speed-to-fly cues. [LX navigation NAVIA][navia] shows the active leg, MC,
vario, altitude, speed to fly, glide ratio and arrival together. It also brings landing options within one
tap and relates thermal history to the flown track. These are product references. The following control
count, placement, data selection and trial targets are Rocky design choices.

Give the pilot **twelve touch targets**. Use measured hit areas of at least 22 mm per side with 5 mm clear
separation. At nominal pitch use 246 px minimum and 56 px gaps. Four columns fit the short edge with
24 px end margins. Six columns of 265–266 px fit the long edge with the same margins. Keep the same
reading order in both mounts. Apply these minima to the choices on a sheet too. Verify bezel access.

| Position | Always available | One tap |
| --- | --- | --- |
| 1–3 | IAS, barometric altitude, total energy vario with units | Inspect source, reference or averaging details |
| 4 | Cruise MC and mode | Open cruise stepper with current value, units, Apply and Cancel |
| 5 | Near, distance to nearest listed site | Inspect landing options, including unassessed candidates |
| 6–8 | Three pilot-selected fields | Inspect definition, source, time basis and validity |
| 9 | Data and current set | Choose Cruise, Thermal, Final or Task |
| 10 | Map and page identity | Zoom ±, pinned layers, first favorite, more pages and tools |
| 11 | View and favorite count | Advance through saved favorites |
| 12 | Home | Cancel sheets and pending edits, restore ownship follow in the active layout |

Keep the **active leg** separate from editable boxes. Show fix identity, distance, ground track, bearing
and signed safety arrival above reserve at that fix. State the north reference. Distinguish heading from
track, indicated from ground speed, QNH altitude from GNSS altitude and AGL. Identify the selected
pressure reference and source health continuously in the installed host. Do not substitute ground track
for a required heading indication. Provide explicit no-leg and unavailable states.

### Field sets and supporting views

| Set | Initial three fields | Supporting information to retrieve without changing the active task |
| --- | --- | --- |
| Cruise | Speed to fly, wind from and speed, achieved L/D | Speed deviation, netto, polar, bugs, ballast, wind profile |
| Thermal | Mean climb over 30 s, height gain, thermal mean | Track by lift, elapsed time, radius, drift, previous climb |
| Final | Required L/D to next, limiting clearance, finish margin | Selected route profile, reserves, safety MC, alternate |
| Task | Remaining distance, task speed, AAT time left | Turn order, sector, start gate, elapsed time, finish estimate |

Offer separate thermal and route profile panes. Distinguish observed lift from a predicted core. Show
age and wind basis for drift compensation. Label achieved glide with averaging window and reference.
Suppress ratios with invalid denominators. A favorable glide ratio conveys no obstacle clearance.
Distinguish next fix from task finish and identify the route for each result. Show AAT time only for the
applicable task type and distinguish time remaining from overtime. Preserve the active task when
reviewing alternatives. Require deliberate, separate confirmation for changing it or activating a site.

Provide access to aircraft and recorder state, UTC and flight time, power, sensor validity, QNH, wind
source, polar, bugs, ballast, airspace detail, traffic status, alert audio status and data currency.
Keep setup and task editing separate from read-only inspection. Indicate the currently effective values.
Keep [D07 cruise and safety MC][glide] independent. Adjusting cruise MC invalidates dependent guidance
until recomputed. It cannot change safety arrival or terrain reach. Never use a previous solution with
new inputs. Mark unavailable values in place and withhold affected derived cues under [D03][faults].

### Touch behavior

Keep Home accessible in every chart interaction. Offer a labeled Outlanding action in the chart tools
available from Map and Near. Require explicit selection to enter assessment. Display the current
state and a single-tap exit. Use the same target sizes for action sheets and chooser rows. Paginate long
lists. Keep an accessible single-contact path for every pilot function, including overlays, configuration,
data status, adjustment, standby return and error recognition. No function requires a mouse, encoder, key,
multi-finger gesture, long press, timed double tap or hover. Mouse input remains a development test aid.

- Give visible press feedback within 100 ms of touch-down. Activate a control only on matching release
  inside its original hit area. Leaving that area cancels the command. Do not activate the release target.
  Bind the press to the original action and layout revision across normal frame refreshes. Cancel on
  modal change, alarm takeover, interrupted contact or unexpected additional touch.
  Require a fresh press after interruption.
- One finger drags the chart. Show INSPECT while follow is suspended. Trial a 3 mm motion threshold from
  initial contact. Once crossed, suppress selection until all contacts lift. A completed pinch cannot tap.
  Hold the chart scale, orientation and optional layout changes stable during selection.
- For a tap, resolve the feature IDs from the frame seen at touch-down. Search an 11 mm radius, clipped to
  the chart mask. Keep precise geometry for airspaces, including holes. Offer a ranked chooser for nearby
  objects and all volumes covering the point, including suppressed labels. A tap inspects. A separate
  named action activates a destination after rechecking identity and validity. The inset consumes touches
  inside its mask without selecting the chart below. Use the main chart for route inspection.
- On detected touch loss or stuck input, cancel pending commands, inhibit affected input and indicate
  unavailability independently. Recover a live ownship view without requiring touch when valid. Preserve
  primary indications, alert delivery and D03 containment. Never infer acknowledgement or return from
  standby. Restore commands only after input health and full release are confirmed. D01 must assess loss of
  all interaction, undetected faults, common panel failures and any required independent aircraft provision.

## Pilot-configurable pages

The pilot chooses **which views are open**, **which map each view uses** and **which optional layers
appear in that view**. Keep the same controls in both mounts. The [interactive layout preview][preview]
uses fictional samples. Tap Data to switch sets. Edit each field beside the panel, then save the page.
Try Thermal assistant and Glide profile as pane choices. Near inspects three sites. Map exercises two
pinned layers and zoom on the first chart. Home closes sheets and resets sample zoom. Try stale GNSS
and a cruise MC change. The preview exercises presentation only. Plots are schematic. It has no live
inputs, calculations, task activation, alert path, touch fault containment or installed display validation.

| Action from the live display | Trial interaction |
| --- | --- |
| Next favorite | Tap View once, cycling in the saved order without intermediate menus. |
| Jump to a favorite | Tap Map, then a pinned favorite. Use Pages for the rest. |
| Quick layer change | Tap Map, then a pinned toggle labeled with the pane and layer. |
| Change map or view | Open Map, choose Pages and Edit, select the pane and pick an available map or view. |
| Keep changes | Preview, then Save or Save as a named page. Cancel discards the draft. |
| Revert | Undo the last quick change or restore a built-in page without deleting other pages. |

Identify the page on the Map control. Limit the first menu to the favorites and pinned controls that fit
at the approved size. Put the rest under Pages. Home closes the menu and cancels unsaved editor changes.
Keep accepted quick changes on the current page until explicitly undone, reset or the session ends.
Switching pages and returning preserves those changes. Save is explicit. No need to edit files or restart.

### What a page stores

- **Data.** Store three ordered field IDs for each set on each page. Choose a set in at most two taps.
  Keep the chosen set across page changes. Restore that page's assignments. Switching sets leaves the
  page, camera, selected route, effective flight parameters and zoom alone. Show units and time basis.
- **Views.** Use a single pane or split template. Assign synthetic vision, plan, thermal or profile
  views to compatible slots, swap the panes, or use two independent plan views. Offer Off, Glide and a compatible plan map
  for the circular inset. Keep it scale-only and noninteractive. Reserve its mask only while shown.
- **Maps.** Choose an installed, compatible map for each plan view, for example a shaded topographic chart
  or a low-detail competition map. The two charts can differ in map, range, orientation and visible layers.
  Keep the flight-following camera independent of a chart being inspected.
- **Layers.** Toggle optional relief, geographic names, additional aerodromes, waypoints, task geometry,
  weather, outlanding candidates, 3D airspace context and glide comparisons where supported. Show the
  target view, requested state and effective state. Distinguish Off, On, Hidden at this scale, Required
  and Unavailable. Give the reason and data status for restrictions. Do not silently substitute sources.
- **Organization.** Create, name, duplicate, reorder and remove personal pages with touch controls.
  Retain a built-in recovery page. Keep page identity and logical pane roles across orientations, with
  placements validated separately for each mount. Never require reconfiguration on every flight.

### Apply and recover

Store versioned page definitions by stable map, layer and pane IDs per pilot. Persist named pages, favorite
order and the selected startup page atomically. Restore only compatible settings after restart. Exclude
transient contacts, a panned position, pending commands and acknowledgements. A missing optional layer
keeps its requested state and shows why it is unavailable. Revalidate it when its package returns.
If a required dependency is missing, keep the current valid page, or recover the built-in page at startup.
Indicate any degraded content under [D03][faults]. Preserve inspection and repair of the rejected page.

User choices affect presentation. Keep primary anchors, PowerFLARM priority, essential content for the
active function, source validity and uncertainty indications protected. Hiding an overlay never changes
its role in clearance analysis, MC settings, the active destination or task. Automatic phase adaptation
must respect explicit layer choices. Supplying a saved page confers no [data permission][quality].

Validate IDs, masks, essential inventory and [D08][budget] capacity before committing a change. Prepare
replacements off the frame thread, sharing resident data across views. Switch rendering, visible state,
hit testing and control identity together on a frame boundary. Reject stale work and canceled touches.
Retain the previous page when a switch fails, report the reason and preserve independent indications.
Test rapid switching and repeated edits under load. A page switch cannot restart a fault deadline.

## Information and flight phases

PowerFLARM and critical failure indications take priority over Rocky. Preserve continuous primary flight
information, then tactical navigation and glide information, then optional context. Use the host for alerts,
flight instruments and supervision. Use VSG/Vulkan for maps and the
[Slughorn path](rendering-audit.md#target-architecture) for their B612 text and vector marks.
Keep diagnostics out of the pilot interface. Apply [D03][faults] fault deadlines independently
of touch and map activity.

| Phase | Emphasize without moving primary indications |
| --- | --- |
| Preparation | Configuration, task, data validity and coverage |
| Tow or winch | Airspeed, altitude, heading and essential status |
| Cruise | Navigation, relevant airspace, wind and safety reach |
| Thermalling | Vario, drift, thermal history and nearby airspace |
| Ridge soaring | Terrain breaks, obstacles, wind and relative height |
| Final glide | Destination, limiting clearance, arrival margin and wind |
| Outlanding assessment | Candidate evidence, approach constraints and terrain-aware routes |
| Approach and landing | Airspeed, altitude and runway or selected site |
| Powered flight | Applicable engine indications, airspeed and airspace |

Automatic adaptation can change optional density only. Indicate the active phase, permit override and use
hysteresis. Keep page, orientation and zoom under pilot control. Do not cover primary indications or move
their anchors when a sheet, profile or alarm appears. Identify invalid values at their normal location.
On reversion show the active standby source continuously until deliberate acceptance of a qualified return.

### Map and glide

Apply the [chart inventory and scale bands][map] at measured viewport ground width in both orientations.
Protect ownship, orientation, scale, active leg, destination, relevant airspace limits, restrictions,
significant obstacles, applicable landing alternatives and data status at the active scale. Reserve masks
first. Place selected and active items, relevant limits, hazards and qualified alternatives before other
fixes, geographic names and artwork. Keep fractional anchors stable. Use a 10% scale dead band for trials.
Remove optional text before shrinking essential labels. Use keyed callouts for crowded essentials. When
an essential item cannot be represented, report the view incomplete with its ID and reason in that frame.

Verify ICAO-derived symbols against the applicable national legend. Keep closed sites, glider sites,
published aerodromes and unverified field candidates distinct by shape. Show source limits ceiling over
floor with units, reference and unknown activation. Mark unassessed terrain over its full area with diagonal
hatching. Never draw a void as an unobstructed valley.

When the glide inset is enabled, keep it scale-only. Show the [D07 safety region][glide] with a solid white edge
and dark casing. Direct reach uses dots and MC 0 uses dashes when enabled. Use a double stroke for the
selected route. Preserve holes and distinguish terrain, obstacle, unknown, incomplete and range limits
with non-color cues. Retain the muted green, yellow and red relative-height bands in P1. Test their
separation from alerts. Lower terrain alone conveys no reach or landing qualification.

On selection offer a longitudinal profile along the actual curved route. Plot distance along the path,
predicted height, conservative terrain and obstacle envelope, limiting clearance, applicable airspace,
arrival reserve and unknown coverage. Keep the profile tied to the same route revision. Show candidate
evidence, source currency and unresolved suitability factors outside the inset. Apply [D05][quality].

### Typography, color and alerts

Use Eclipse B612 Regular for chart text and Bold for emphasis. Stabilize changing numeric fields with
fixed digit advances. Measure actual capitals and digits on the rendered output. For viewing distance d,
angle a in radians and density p in pixels/mm, round up `2 × d × tan(a / 2) × p`. Keep text physically
stable through zoom. The table assumes 600 mm eye distance for comparison only.

| Role | Trial angle in arcminutes | Minimum capital height in native pixels |
| --- | ---: | ---: |
| Primary airspeed and altitude | 40 | 78 |
| Critical alerts | 36 | 71 |
| Primary navigation values | 30 | 59 |
| Airspace limits, selected identifier, active fix | 24 | 47 |
| Other operational labels | 20 | 39 |
| Optional geographic names | 18 | 36 |

Use subdued earth tones, blue sky and water, and restrained relief and airspace fills. Start with the
[chart palette][palette]. Trial white primary text, cyan selection, magenta route and gray inactive content.
Protect warning red and caution amber from competing emphasis. Pair colors with text, shapes and patterns.
Test grayscale, direct sun, reflections, low light, dimming and polarized lenses in both panel orientations.

Present PowerFLARM alerts above every Rocky layer and sheet. Follow [FTD-013 SD1–SD4 and SD6][flarm].
Keep aircraft-relative bearing independent of map orientation. Show distance and vertical relation. Omit
bearing for non-directional traffic and distinguish it by shape. Distinguish obstacles, alert zones and
ordinary traffic. Retain device error severity, code and text until explicit recognition. A dedicated fresh
touch on the error acknowledgement cannot clear collision warnings, restore service or change flight source.

## Verification and remaining D06 approvals

Compare both mounts in counterbalanced order against a familiar gliding computer. Start with 8–12 pilots,
including instructors and different experience levels, for formative work. Use the Austrian P1 sites,
thermalling traffic, Alpine passes, outlanding, final glide, dense airspace and failure injection. Test
gloves, seated reach, vibration, glare and concurrent D08 load. Record outside-looking time, longest and
median cockpit glance, repeat glances, external traffic detection, flight monitoring, errors and NASA-TLX.

| Pilot trial | Initial target in each mount |
| --- | --- |
| Read airspeed or altitude, recognize invalid primary data | 95th percentile within 1 s per task |
| Read destination and arrival margin, airspace limits or selected route availability | 95th percentile within 2 s per task |
| Common control actions | At least 98% correct on first attempt per action and condition |
| Next favorite / first-menu favorite or pinned layer | 1 tap / at most 2 taps, with no drag or long press |
| Inspect nearest list / select data set or change scale by one step | 1 tap / at most 2 taps |
| Read safety arrival at next versus finish, or required versus achieved glide | 95th percentile within 2 s per task |
| Essential overlaps, uncommanded layout changes or stationary anchor swaps | Zero |

Time from a scripted cue to correct response. Record misses separately and review every safety-related
error. These are engineering targets, never permissible head-down durations. Require evidence that outside
lookout and flight monitoring are preserved. Before selection, agree on comparison margins, sample size,
confidence and pass criteria. Validate the actual panel, controller, viewing geometry, legibility, target
sizes, phase and cue inventory, touch failure response and workload with representative pilots. Keep any
flight evaluation supervised and independent of prototype guidance.

## Research basis

[FAA/Volpe 2024, pp. 107 and 306 of the PDF][faa] informs capital angles and soft-key behavior.
[Vibration research][touch] motivates testing rather than assuming a static target size is adequate.
[Glider simulator training research][scan] and the [flight deck visualization review][review] motivate
measuring outside attention. They do not establish installed acceptance thresholds.

[xc]: https://download.xcsoar.org/releases/latest/XCSoar-manual.pdf#page=31
[lx]: https://gliding.lxnav.com/products/lx9000/
[vario]: https://gliding.lxnav.com/products/v8/specs/
[navia]: https://www.lxnavigation.com/navia/features
[preview]: layout-preview.html
[scope]: intended-function.md
[budget]: platform-budget.md
[faults]: failure-response.md
[quality]: data-quality.md
[glide]: glide-performance.md
[map]: ../rocky-vfr-map-plan.md#scale-and-topography
[palette]: ../rocky-vfr-map-plan.md#display-calibration-and-interaction
[flarm]: https://shop.flarm.com/wp-content/uploads/man/FTD-013-FLARM-Compatible-Certification-Specification.pdf#page=14
[faa]: https://rosap.ntl.bts.gov/view/dot/87936/dot_87936_DS1.pdf
[touch]: https://doi.org/10.1080/10447318.2023.2212225
[scan]: https://doi.org/10.1027/2192-0923/a000201
[review]: https://doi.org/10.1080/23729333.2025.2603069
