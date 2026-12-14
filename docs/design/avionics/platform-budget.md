# D08 platform and performance budget

**Decision D08 revision 1, 2026-12-12.** Use the 16 GB Radxa RK3588 as the reference for the [P1 bench
profile](README.md#evaluation-profile-p1). The platform lead owns this allocation. The numerical limits are
engineering targets for this configuration. Installed performance, safety validation and approval remain pending.

For [Model 1](display-interaction.md#physical-display-trials), repeat the combined workload at 1200 × 1920
and 1920 × 1200 on the 8-inch panel. Preserve the deadlines and pool ceilings. Record actual refresh,
composition, touch latency, mask changes and native scanout timing per mount. Include any rotation buffers
in the graphics pool. Keep these results separate from the historical 1920 × 1080 P1 control.

## What runs together

Use local SD packages, Mali-G610 graphics and one physical 1920 × 1080 HDMI output at nominal 60 Hz. Keep
synthetic vision, the interactive chart and glide inset visible together. Follow the [eight-site replay][map]
with 100 continuous Inn Valley laps. Keep flight state, the independent monitor and PowerFLARM input active.
Exercise chart motion while flying. Include alert onset during cache turnover and a heavy chart redraw.

- Replay coherent aircraft state at 50 Hz with source timestamps. This exercises coalescing of newer inputs.
  D02 still owns the installed source rates, age, skew and clock error limits.
- Release one radial glide request every 250 ms. Run one concurrent A* worker, repeating the [terrain
  benchmark][terrain] search once per second with its test box centered on the aircraft. Share the same
  terrain service with the display and glide calculation. Keep at most one search outstanding. Count unfinished
  jobs at the next release as workload overruns. The standalone benchmark has its own cache and cannot verify
  this integration. [D07-R1](glide-performance.md#rk3588-evaluation) adds a separate combined trial for
  terrain-aware reach, routes, return altitude and landing assessment. Preserve the P1 workload for comparison.
- Use the pinned P1 data, poses, pan speeds, layer inventory and alert script from the run manifest. Freeze
  them before comparison. Missing scenarios or independent expected content prevent acceptance.

### Display and response times

| Measurement | P1 limit |
| --- | ---: |
| Host launch to first visible chart with every essential item at the initial scale | 1 s |
| Same launch to first complete composite with valid glide result | 5 s |
| Time between distinct complete visible composites during motion | 1/30 s maximum |
| Aircraft measurement to visible primary indication, ownship or camera update | 100 ms maximum |
| Scheduled glide release to publication or explicit unavailable result | 200 ms maximum |

Start the launch clock at process activation with packages installed, storage mounted and a valid feed available.
Include application initialization, validation and warmup. Record power-on to availability separately. Label
partial coverage and withhold affected functions until ready. The five-second target allows additional paging
after the chart appears and deliberately challenges the earlier 6.3 s secondary-view result. Use [D03][faults]
for fault recovery. A restart cannot restart a fault deadline.

Aim for a new frame each refresh. At 59.94 Hz two refresh intervals take about 33.37 ms, exceeding 1/30 s.
Measure actual scanout and include clock and capture uncertainty. Never round a miss into a pass. Track 95%
screen-area refinement per layer within two seconds of pan stop separately for optional detail. Required content
has no refinement grace period during motion.

For each valid dynamic input in the ready interval, identify the first visible frame reflecting that measurement
or a newer valid measurement of the same quantity. Trace the source sequence per quantity through scanout.
Allow 30 ms for acquisition and delivery, 50 ms for host scheduling and rendering and 20 ms for presentation
as planning shares of the 100 ms total. Measure the total directly. Check age even when updates cease under D02.
The glide calculation has a separate deadline with 50 ms spare per period. An unexpected unavailable result
fails normal operation even if timely. Keep the two-second P1 expiry anchored to the original state timestamp.

## Physical memory

Limit the integrated PFD to **4 GiB (4096 MiB)** including its host, Rocky, display and attributable driver
resources. This leaves most of the nominal 16 GB for firmware reservations, Linux, other avionics and margin.
Check actual usable memory and competing peak demand on the installed image. Never infer usable bytes from
the product label. Reject a configuration that requires swapping or exceeds the available physical capacity.

| Pool | Limit in MiB | Includes |
| --- | ---: | --- |
| Native DEM | 256 | One shared block arena, up to 128 MiB per window for all views, glide and A* |
| Cartography | 512 | Retained decoded and prepared tiles across contexts, including speculative entries |
| Graphics | 1024 | Textures, geometry, render targets, compositor, scanout and driver backing |
| Live CPU data | 768 | Scene, symbols, pinned evicted entries, indexes, analysis scratch and queues |
| Transient work | 512 | Decode, staging, uploads and overlapping replacements outside the DEM arena |
| Package pages | 512 | Resident file-backed source pages, including mappings |
| Host and overhead | 512 | Primary instruments, monitor, alert path, code, stacks and allocator overhead |

Charge each physical page once across all owners, including CPU mappings of GPU allocations. Keep retained
entries in their cache pool while shared. Transfer the charge for still-live evicted entries before admitting
replacements. Check reservations against pool limits even before first touch. Reconcile peak resident bytes
with OS, allocator and driver records. Report unaccounted memory and block a pass if the bound is uncertain.
Process RSS alone misses device allocations and can count shared pages more than once.

Run `--dem-cache-mib 256 --cartography-cache-mib 512` against the unchanged 100/100 MiB control. The larger
native window budgets space for quality masks and movement beyond the 12 km analysis radius. For each pose
sum the bytes of all blocks intersecting the 24 km square plus the interpolation border and forecast movement
during refill. Verify this fits one 128 MiB window. Measure the actual refill time with the packaged sample
layout. Cartography gets more space for both decoded and
prepared versions across scales. Keep the smallest tested allocation meeting coverage and timing through a
controlled profile revision. Never expand to consume reported free RAM during flight.

The [earlier replay][terrain] populated 49.65 MiB in 923 ms with the 100 MiB terrain setting. Mean frame
rates were 57.6 mapped and 57.3 cached. A larger fill can delay readiness. Prioritize required blocks and
defer speculative reads, decoding and uploads first. Preserve pinned generations and foreground capacity.
Never silently reduce required detail or publish partial analysis to stay within budget.

### Proposed isolated map replay limit

[RKY-RT-022](../../../requirements/evaluation/rk3588-benchmarks.sdoc) screens the **standalone** renderer for
excessive resident memory during the prefetch trial. The trial uses a fixed **3584 MiB** process RSS ceiling.
Subtracting the 512 MiB host allocation from the 4096 MiB combined envelope gives a starting point for this
screen. The benchmark process includes CPU data, mapped package pages, temporary buffers and graphics
mappings. Applying the graphics pool limit alone to all those pages rejected the prefetch replay.

The screen leaves D08-R1 and the individual pool limits intact. It grants no runtime allocation and cannot
demonstrate that 512 MiB actually remains available to the host. Require independent page accounting and
preserved primary and alert reservations in the integrated trials. Excessive prefetch can increase paging
latency or deprive other functions of memory. Check RKY-RT-013, RKY-RT-019, RKY-RT-020 and SYS-RES-01
under RKY-V-17 and RKY-V-27. No interface changes are proposed. RKY-V-54 covers the isolated measurement
pending platform and safety review under D08. See the [paired observation](local-ci.md#hohenems-memory-comparison).

## Scheduling and verification

Start with one Cortex-A76 for host input, monitoring and alerts, two for foreground scene and graphics work,
and one for glide. Use the four Cortex-A55 cores for OS services, A*, package reads, decode and prefetch.
Verify topology, interrupts and actual scheduling before selecting affinities. Bound worker queues and GPU
uploads, coalesce obsolete camera requests and keep speculative work off the display path. CPU placement
alone cannot isolate memory bandwidth, GPU stalls or a shared panel failure. Preserve independent D03
reversion and the 100 ms PowerFLARM response during overload. [Radxa RK3588 reference][soc]

Apply [EASA AMC 20-193][mcp] objectives MCP_Resource_Usage_1, _3, _4 and MCP_Software_1 as engineering
guidance. Document the configuration, identify interference channels and test mitigations with all consumers
active. Take no credit for robust partitioning without evidence.

1. Record board revision, usable RAM, firmware, kernel, driver, display timing, SD model, cooling, frequency
   policies, software, queue limits and background loads. Capture CPU/GPU clocks, throttling and temperature.
2. Compare three cold and three warm launches per configuration. Start cold with package pages absent and warm
   with pages already resident. Measure both from activation. Run sustained motion through thermal equilibrium.
3. Stress shared caches, DRAM, GPU, SD and interrupt traffic individually and together at the declared maximum
   co-load. Repeat with the installed cooling and power limits. Compare against identical unloaded runs.
   Record worst intervals, age, misses, queue depths, page faults, pool peaks and analysis completion.
4. Require zero missed normal deadlines, lost required content, unexpected unavailable results, swaps of PFD
   pages or pool overruns. Test overload and injected faults separately against D03. Missing telemetry,
   unbounded co-load or an undefined installation envelope leaves verification open. Repeat after any
   relevant platform, driver, workload or data change.

[map]: ../rocky-vfr-map-plan.md#radxa-validation-sequence
[terrain]: ../rocky-shared-terrain.md
[faults]: failure-response.md
[soc]: https://dl.radxa.com/rock5/5b%2B/docs/radxa_rock5bp_product_brief.pdf#page=5
[mcp]: https://www.easa.europa.eu/en/document-library/agency-decisions/ed-decision-2022001r
