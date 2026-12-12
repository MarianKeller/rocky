# Interactive plan maps and cartography caching

## Cache ownership

Each Rocky VSG context owns a shared cartography cache with a 100 MiB default budget.
The primary map's `services.cartographyCacheMiB` setting and the benchmark's
`--cartography-cache-mib` option set that budget. Zero disables strong retention and
background reads. The terrain analysis DEM continues to use its own `TerrainGridCache`
and `--dem-cache-mib` setting.

The cartography budget covers decoded imagery, native decoded vector data, and validated
styled artwork. Keys include the full tile profile, layer identity and revision. Native
imagery and final reprojections have separate keys. Vector artwork also includes its
captured style scale. Main and secondary views share this service. Views using the same
layer instance can reuse entries directly. The budget tracks cache-retained bytes,
including an estimate of index overhead. Active rendering resources and references held
by consumers have their own lifetimes.

The pager offers neighboring tiles around the closest drawn leaf when the foreground
queue has nothing new to schedule. A separate single-worker pool limits background I/O.
The cache evicts speculative entries first and protects recently used foreground entries.
A demand lookup promotes a prefetched entry. Failed reads, canceled work and incomplete
imagery mosaics can be retried. MBTiles imagery opts into prefetch by default. Local
Shortbread package maps do the same for vectors. For additional tile layers, use
`"prefetch": true` when their source can support speculative reads. Time-sensitive
sources should update the layer revision when they publish a new edition.

## Plan rendering and inputs

The following describes the existing control. The [Slughorn migration](avionics/rendering-audit.md)
targets one shared renderer for aviation lettering and vector marks, starting with B612 text.

The side-by-side and circular plan views use a north-up orthographic Web Mercator
surface with flat, two-triangle tiles. The view tracks the flight position and corrects
its scale for latitude. The plan opens imagery and vector surface sources in map layer
order. The forward synthetic view and flight analysis consume elevation separately.

The interactive map has a separate screen-space feature stack. Source catalogs are
indexed in RAM at setup. Each frame queries the visible footprint, draws enabled
features at screen scale and picks against the painted glyphs, labels and paths.
Geographic labels, symbols, airspace strokes and the glide inset share one screen-space VSG
vertex batch. VSG lays out the bundled Eclipse B612 Regular distance-field font once per label, and the renderer
keeps fractional coordinates when placing its cached glyphs. Analytic circle and stroke edges
are antialiased at framebuffer scale. Labels retain their chosen anchor while it fits, and the
same boxes drive drawing and hit testing. ImGui handles chart controls and pointer input.
The chart controls use the same B612 face through the original TrueType file. The signed-distance
atlas is generated offline from the bundled font with `vsgconv B612-Regular.ttf B612-Regular.vsgb`.
The TrueType file is pinned to upstream commit `48ac6ba67ecab8123e8e36d6aa05367db0c7b638`.
[Eclipse B612 source and license](https://github.com/polarsys/b612/tree/48ac6ba67ecab8123e8e36d6aa05367db0c7b638)
Point and label hits take precedence over line proximity and polygon interiors.
Repeated clicks or taps cycle overlapping candidates. Polygon hit testing respects
holes. The layer menu controls feature visibility and optional surface layers after the
base layer. Pointer dragging pans the chart, and the wheel or zoom buttons change its
scale. **Center** returns to the flight-centered view.

### Package configuration

For Model 1 the [D06-R2 page editor](avionics/display-interaction.md#pilot-configurable-pages) separates
the installed map catalog from each pilot's page choices. Keep visibility and picking state per pane.
Share immutable source data across panes. A visibility change in one pane must leave the others unchanged.
The benchmark setup below describes the current launch configuration.

The [Austrian chart workflow](rocky-austria-vfr-symbology.md) accepts
`--interactive-plan` with `--icao-snapshot`. It produces the map JSON, an OSM
MBTiles basemap and a companion GeoJSON catalog for the openAIP features. Pass the
map JSON to `--inset-map` or `--side-map`.

Add entries under `planFeatures` to load competition tasks, waypoints, surveyed
outlanding fields, or other local datasets. Each entry takes a GeoJSON
FeatureCollection `uri` relative to the map, a `name`, and optional `credit`,
`visible` and `minZoom`. The catalog supports points, lines, polygons and their
multipart equivalents. A feature has a stable GeoJSON `id` and may provide
`properties.name`, `layer` and `details`. The compiler can also attach
aviation glyph, color, dash, and scale information. Surface overlays such as
weather imagery use the regular ordered `map.layers` stack.

The sample package includes aviation records from the pinned Austrian openAIP
snapshot. Operational landing-field, task and weather feeds are separate data inputs.

## RK3588 validation

The Austrian plan package was exercised on HDMI using the Mali-G610. The split and
inset replays ran at 1920 × 1080 with a 32 MiB cartography budget and a separate 100 MiB
DEM budget. Every drawn plan tile reported zero elevation. The benchmark logged
prefetched entries that were subsequently used by the foreground.

| Replay | Mean FPS | 95th percentile frame time | Prefetched entries used |
|---|---:|---:|---:|
| Split plan and synthetic view | 53.0 | 25.4 ms | 1 |
| Circular inset and synthetic view | 52.7 | 25.0 ms | 8 |

Cold-start outliers ranged from 1.20 to 1.39 seconds in those runs. A separate local
Shortbread test reused decoded geometry across two style scales and promoted the
prefetched artwork on demand. The cache fixture covered budget enforcement under
concurrent reads, promotion, revisions, fallback rejection and DEM isolation.
All 146 Rocky test cases passed on the RK3588, including the existing map
configuration round-trip tests.

An X11 mouse click selected a competition turnpoint. A VSG touch-event fixture
selected an outlanding-field marker through the same map input path. The HDMI
validation also toggled airspace and a temporary raster overlay while leaving task
features visible. The continuously looping map uses the Austrian openAIP catalog.

## Combined glide demonstration and display recovery

Keep the following radial demonstration as the P1 control. The [D07-R1 reachable region](avionics/glide-performance.md)
will preserve holes and valley detours. The round view keeps its scale-only text and relative-height palette.
Use chart selection to inspect the modeled path, limiting clearance and arrival margin.

`--side-map MAP --glide-inset` retains synthetic vision on the left and the selectable
ICAO chart on the right. The round bottom-center inset displays a north-up DEM relief
map with a terrain-screened glide estimate. It is composed in the chart's existing HUD
pass.

The demo assumes still air, a 20:1 glide ratio and 100 m of terrain clearance. The worker
accepts new aircraft states up to four times a second and pins one DEM generation per run.
It prefers the shared RAM DEM when the 12 km radius map and its motion apron fit and uses
the mapped DEM on the worker otherwise. Relief uses a 125 m lattice with interpolated
shading. The HUD projects each available relief result and glide envelope from its
original position to the current view, so both move with the aircraft between worker
updates. The aircraft symbol and relative-height palette use the current fix on every frame.
Green terrain is below the aircraft, yellow is within ±25 m, and red is above that band.
The palette uses the same WGS84 ellipsoidal height reference for the aircraft and terrain.

Each wedge is sampled in 50 m steps using bounds that include the contributing native
DEM samples. Unknown terrain stops a sector. A solid white edge marks a terrain-limited sector,
a broken lavender edge marks an unknown limit, and faint marks show the range or viewport limit.
Purple hatching marks missing relief samples. The inset displays only its distance scale as text.
The estimate disappears when the worker result is more than two seconds old. Operational glide
guidance requires a validated aircraft model, wind, obstacle coverage and error margins.

Google's published object checksum matched the cached GEM-15 v1.1 bare-earth tile `w11s47`.
In a 161 by 161 native sample window centered near 11.50° E, 47.282° N, 775 of 776 missing
pixels were within 30 m of OpenStreetMap water geometry. In a 24.5 km square around the
same position, the DTM and DSM had identical masks. Both contained 273,790 missing native
pixels out of 2,660,161. Most were away from mapped water. Google's catalog documents
water and other terrain masks without providing a reason for individual pixels.
[Google GEM-15 v1.1 catalog](https://developers.google.com/earth-engine/datasets/catalog/projects_climate-and-sustainability_assets_gem-15_v1_1)

A separate comparison of 2,563,201 samples on the ellipsoidal mosaic grid found 287,564
missing values in both the source mosaic and the Austrian analysis pack. Their valid
heights also matched exactly throughout the sampled area.

On 11 December 2026 the board stopped making frame progress after lap 73 of the
earlier circular-chart demo. The main thread was blocked acquiring a Vulkan swapchain
image. The Mali X11 page-flip thread was waiting indefinitely inside
`vkWaitForFences`. The process remained alive and the terrain workers were idle.
The captured stack identifies the presentation stall. Kernel logs contain no GPU fault
around the stall. VSG 1.1.13 already uses per-swapchain-image render-finished semaphores.

The X11 layer submitted to the graphics queue during acquisition, outside VSG's queue lock.
The call occurred even when native synchronization had signaled every acquire object.
That submission could race with background compilation on the same queue. The Radxa build
now signals acquire objects exclusively through imported SYNC_FD payloads.

The Radxa layer exports each present fence to a Linux `sync_file` and checks successful
completion before copying or recycling its image. This bypasses the Mali userspace fence
wait that stalled. The FIFO wait has a five-second deadline. A failed completion publishes
`VK_ERROR_DEVICE_LOST` and wakes image acquisition. The unattended replay treats a display
failure as a nonzero exit so systemd can restart it. The original stall's exact driver
state could not be recovered. The watchdog remains available for other stalls.

The benchmark sends Linux systemd watchdog notifications only after completed frames.
For unattended HDMI runs with the existing launcher, set `WatchdogSec=25s`,
`NotifyAccess=all`, `WatchdogSignal=SIGKILL` and `Restart=on-failure` on the user unit.
The user service restarts the demo if it stops receiving frame heartbeats.

Matched 1920 × 1080 HDMI replays on the new presentation backend averaged 53.7 FPS with
the original relief and 53.5 FPS with the 125 m relief. The 95th-percentile frame time
was 24.3 ms and 24.7 ms respectively. The new relief replay published 85 glide estimates
and its final worker evaluation took 20 ms. An injected kernel fence timeout woke image
acquisition and let the process exit with status 1. In a separate watchdog test, a
deliberately suspended render process timed out after 25 seconds and systemd started
a replacement that rendered all three panels.

With native acquisition enabled, the final HDMI replay produced 1,233 frame samples at
53.4 FPS with a 25.6 ms 95th-percentile frame time. The looping process continued presenting
through 12 window resizes and returned to 1920 × 1080 with zero watchdog restarts. All
146 Rocky test cases passed on the RK3588.
