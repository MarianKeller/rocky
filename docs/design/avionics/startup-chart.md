# Independent startup chart on the native panel

The RK3588 portrait replay can present a prepared north-up chart while the Rocky scene starts.
The chart uses the opening pose and scale of the selected workload. It carries a terrain-unavailable
indication and explicitly identifies absent position and glide information, unknown activation and
any omitted labels. A startup scene failure leaves the static chart available during recovery.
After the first dynamic scene latches, every subsequent scene failure uses the existing scene failure mask.

This prototype addresses the startup observations in
[phase 4](engineering-roadmap.md#4-present-the-chart-independently-at-startup).
[RKY-RT-017 and RKY-RT-018](../../../requirements/evaluation/rk3588-benchmarks.sdoc) retain
their proposed one- and five-second trial objectives. [RKY-V-26](../../../requirements/verification/system-verification.sdoc)
requires an independent content inventory and separate deadlines for the essential chart and complete
composite. The chart's static position and guidance limitations, any omitted label and the controller
receipt alone preclude using this prototype's early visibility timestamp as an RKY-RT-017 pass.
No requirement, allocation, approval or verification status changes.

## Preparation and installation

Prepare the artifact where the final chart dependencies are available.
The [builder](../../../build/rocky-benchmark/supervisor/prepare-startup-chart.py)
uses the z12 relief MBTiles, aviation GeoJSON and B612 font. It rejects missing, transparent or malformed
tiles, including the resampling apron. It checks bounds and places an airfield symbol, reporting points,
available obstruction symbols and relevant airspace using the source geometry and vertical limits.
The 18.75 by 15 km source footprint and local ground scale match the first replay camera.
Status strips occupy part of that footprint. Labels fit the remaining aperture at native dimensions.

Airspace plates use a filled type tab and a separate class tab where the source declares a class.
The ceiling and floor remain on separate rows with a solid divider. CTRs retain their muted red
outline and long dashed boundary. Point names use white-cased dark lettering that leaves the
relief visible between letters. Ordinary operational names use 39 native pixel capitals, with
47 pixels for the primary airfield identifier and airspace limits.

The offline layout reserves symbol cores, the area around the airport runway artwork and the
protected status bands before placing labels. It checks full label outlines and leader clearances
for overlap and uses bounded, repeatable searches across alternate positions. The tour and
stress opening views each place all eight non-context airspace labels and seven point labels
from the staged source. A directional arrow at the map edge ties the tour's TMZ LOWI E plate
to the source polygon behind the reserved lower band. The arrow does not add a boundary
inside the visible chart aperture. A future unresolved placement retains the labels-omitted
status and records the source ID and reason in the manifest.

```bash
chart=/path/to/chart
stage=$(mktemp -d)
builder=build/rocky-benchmark/supervisor/prepare-startup-chart.py
font=data/fonts/b612/B612-Regular.ttf
for profile in tour stress; do
    work="build/rocky-benchmark/cache-$profile.json"
    uv run "$builder" --chart "$chart/navigation.chart.json" --workload "$work" \
        --font "$font" --output "$stage/cache-$profile.rkchart"
done
```

Deploy each selected `.rkchart` and its matching `.manifest.json` in the chart directory with the
other local assets. The separate PNG is for review. The manifest records the exact source identities,
tile hashes, projected extent and the feature IDs and labels represented in the viewport. Keep it
with the replay evidence. Verify against the actual installation files before starting the service,
using the same builder on a preparation host with the installation files mounted or staged.

```bash
profile=tour
uv run "$builder" --verify --chart "$chart/navigation.chart.json" \
    --workload "$root/share/rocky/benchmarks/cache-$profile.json" \
    --font "$root/share/rocky/data/B612-Regular.ttf" --output "$chart/cache-$profile.rkchart"
```

`rocky-panel-tour` finds `cache-tour.rkchart` or `cache-stress.rkchart` beside the chart configuration
for the active workload. `ROCKY_STARTUP_CHART` can select an explicit artifact. The direct launcher
equivalent is `--startup-chart IMAGE CONFIG WORKLOAD`. Without a startup asset, the normal scene
failure mask appears during initialization.

## Containment and timing

The private raster belongs to the KMS supervisor. One worker verifies fixed dimensions, byte count and
content checksum, then confirms exact chart configuration and workload file checksums. The worker
copies complete rows to one private 1200 by 1920 XRGB scanout buffer. The extra scanout allocation
is approximately 8.8 MiB before stride padding. Preparation uses at most another 6.5 MiB for the
fixed-size file reads, excluding filesystem cache and graphics kernel overhead. The large source
database is checked at installation. The startup worker never opens it. An unreadable, malformed
or mismatched startup asset leaves the stock scene failure buffer. No producer receives access
to the startup framebuffer.

The supervisor still dispatches instrument, PowerFLARM test input, Qt and KMS events independently.
The startup chart uses the existing scene plane beneath all three protected and control surfaces.
It preserves the scene failure cross above the chart. The essential notices start below the Qt
sheet, and the final 96 chart rows exclude labels to accommodate the Qt failure indication.
Initial chart adoption has its own KMS flip receipt. Candidate scene frames qualify behind the mask
under the original continuous one-second dwell. The scene fault timestamps, restart budgets,
display heartbeat and renderer watchdog retain their existing timing rules.

For each trial retain the installed manifest, replay arguments, launcher log, scene receipts and
independent capture. Use `Panel launcher start_us=` as the existing launch timestamp.
The event `KMS startup_chart state=visible` contains the first controller timestamp for the static
chart. Separately measure the first visible scene and first paged scene with a valid preview
from the application and KMS records. Also check the controller observations for the instrument
and alert planes. The controller timestamps do not measure optical response.

Run three cold and three warm launches per configuration, as specified by RKY-V-26.
Compare the capture with an independent aviation feature and status inventory. In the first pose
check registration of LOWI and reporting points, chart heading, scale and vertical units.
Review every omitted feature ID and state which essential items were visible. For a delayed startup,
run the same scene command through a test wrapper that sleeps and then uses `exec` so the launcher
continues to supervise the same process. Exercise failed startup by making the scene input
unavailable, allowing the service supervisor to handle the failed generation and then making the
valid input available for a replacement. Check that the chart remains static during recovery and
that a qualified scene replaces it at a flip. After handoff suspend or terminate Rocky and verify
that the original scene fault mask appears without reviving the startup chart. Test a truncated
artifact and a valid artifact paired with the wrong workload. Each case must retain the protected
indications and the normal watchdog path.

## Native failure and recovery trials

On the RK3588 the supervisor from 5e92eefd was tested with the paired tour artifact before
the label refinement. A first producer generation received missing terrain input. The next
generation waited three seconds before starting its real scene. The controller kept the same
static chart visible for 7.458 seconds through failure and recovery. Once the scene qualified,
the chart retired. Terminating the new scene produced the normal expired-sample fault and a
third generation. The chart never reappeared. The final controller observation had all four
sources visible. This checks indication selection in the controller. Physical visibility still
requires an independent observation.

During the repeated failure test, the simulated alert producer toggled 14 pairs with 350 ms
between transitions. All 28 samples matched the same supervisor and producer sessions. The
first inactive notification preceded the stimulus and was excluded. Median command-to-flip
was 24.854 ms, maximum 32.902 ms. This uses synthetic commands and controller time. It
does not measure PowerFLARM input assembly or emitted light.

With the refined artifacts from 7eba0e29, one separate service run presented a truncated file
and another paired a stress artifact with the tour route. The reader rejected both before
publication. In both tests the normal dynamic scene recovered with all four sources visible
and no startup chart receipt. Deployment also checks the prepared package and input bindings
offline. Do not treat a matching checksum as evidence that the underlying data is current.

### Release pairing and alert continuity on 07a6c834

The direct Python launcher now compares the supplied chart configuration and workload with the
actual `--side-map` and `--valley-tour` arguments. A missing, different or duplicate selection or
a detected opening-view override disables the static plate while leaving dynamic recovery available.
Pass the same path spelling to both. The launcher assumes a trusted scene command. A wrapper that
substitutes arguments after validation invalidates the pairing. Seven temporary launcher cases
exercised the matching command, alternate site, duplicate selection, truncated argument list,
different route, clipped lap and unspecified wrapper command.

The two artifacts from 7eba0e29 passed `--verify` with Pillow 12.1.1 and Shapely 2.1.2. The
staged chart, MBTiles, aviation GeoJSON, font and two route digests matched their board copies.
A separate spatial query converted the 18.75 by 15 km opening rectangle back to geographic bounds
for each center and intersected the full local feature collection with it. Both returned exactly
the 18 manifest IDs. The 11 ceiling and floor pairs agreed with source data in chart notation.
The context-only volumes were the two upper CTA C sectors and the upper TMA LOWI sector. Point
content was LOWI, the INN NDB, GOLF, INDIA, MIKE 3, LOIU and LOJO. This tests local inventory
agreement. An independent aeronautical database and optical capture are still needed for a
completeness claim.

The installed RK3588 candidate used the refined tour plate and the same three-generation fault
sequence described above. The first generation could not open the scene. The replacement waited
three seconds, then qualified. The plate remained visible for 8.706 s. After handoff a controlled
termination produced an expired-sample fault. Generation three recovered with all four sources
visible and the plate never returned. The launcher kept the same simulated alert producer and
supervisor for the entire burst. At 250 ms intervals all 70 transitions matched in order.
Median request-to-flip was 24.660 ms, maximum 33.505 ms. Scheduled-to-flip maximum was 33.510 ms.
These times exclude real alert input and panel response.

### Recovery on aefd137d

On the RK3588 the final release candidate repeated the missing-input, three-second delay
and controlled termination sequence. The supervisor presented the startup chart once for
7.424 seconds. It retired the chart at qualification of generation two. Termination triggered
the expired-sample fault and generation three recovered with all four sources visible.
The chart did not return. All 70 simulated alert transitions matched at 250 ms spacing,
including those during faults. Command-to-flip median was 25.184 ms and maximum 37.582 ms.
Scheduled-to-flip median was 25.263 ms and maximum 37.683 ms. These measurements end at
KMS latch and exclude external avionics input, panel response and observer recognition.
