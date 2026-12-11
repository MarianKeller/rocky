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

The side-by-side and circular plan views use a north-up orthographic Web Mercator
surface with flat, two-triangle tiles. The view tracks the flight position and corrects
its scale for latitude. The plan opens imagery and vector surface sources in map layer
order. The forward synthetic view and flight analysis consume elevation separately.

The interactive map has a separate screen-space feature stack. Source catalogs are
indexed in RAM at setup. Each frame queries the visible footprint, draws enabled
features at screen scale and picks against the painted glyphs, labels and paths.
Point and label hits take precedence over line proximity and polygon interiors.
Repeated clicks or taps cycle overlapping candidates. Polygon hit testing respects
holes. The layer menu controls feature visibility and optional surface layers after the
base layer. Pointer dragging pans the chart, and the wheel or zoom buttons change its
scale. **Center** returns to the flight-centered view.

### Package configuration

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

`--side-map MAP --glide-inset` retains synthetic vision on the left and the selectable
ICAO chart on the right. The round bottom-center inset displays a north-up DEM relief
map with a terrain-screened glide estimate. It is composed in the chart's existing HUD
pass.

The demo assumes still air, a 20:1 glide ratio and 100 m of terrain clearance. The worker
accepts new aircraft states up to four times a second and pins one DEM generation per run.
It prefers the shared RAM DEM when the 12 km map fits and uses the mapped DEM on the worker
otherwise. Each wedge is sampled in 50 m steps using bounds that include the contributing
native DEM samples. Unknown terrain stops a sector. The estimate disappears when the
worker result is more than two seconds old. Operational glide guidance requires a
validated aircraft model, wind, obstacle coverage and error margins.

On 11 December 2026 the board stopped making frame progress after lap 73 of the
earlier circular-chart demo. The main thread was blocked acquiring a Vulkan swapchain
image. The Mali X11 page-flip thread was waiting indefinitely inside
`vkWaitForFences`. The process remained alive and the terrain workers were idle.
The captured stack identifies the presentation stall. The trigger inside the graphics
stack remains unknown.

The benchmark sends Linux systemd watchdog notifications only after completed frames.
For unattended HDMI runs with the existing launcher, set `WatchdogSec=25s`,
`NotifyAccess=all`, `WatchdogSignal=SIGKILL` and `Restart=on-failure` on the user unit.
The user service restarts the demo if it stops receiving frame heartbeats.

The combined view ran on HDMI at 1920 × 1080. The finite replay averaged 53.9 FPS
with a 23.8 ms 95th-percentile frame time, including a 1.22 second cold-start outlier.
It published 85 glide results with a 3 ms final worker evaluation. A direct probe of
the installed DEM confirmed missing samples near the loop. The demo displays the
gaps and clips the affected sectors. A deliberately suspended render process timed
out after 25 seconds and systemd started a replacement that rendered all three panels.
