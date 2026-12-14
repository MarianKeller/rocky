# D03 failure detection, indication and recovery

**Decision D03 revision 1, 2026-12-12.** Adopt the following engineering baseline for the VFR glider and motor
glider PFD. The host supervises each Rocky view independently and can remove its output while continuing to
present primary flight information and PowerFLARM alerts. A restart is a repair action after containment.
The [intended functions](intended-function.md) define pilot reliance and the boundary of the renderer.

## Basis and authority

- Use EASA CS-22 Amendment 3 as the sailplane design reference. Sections 22.1301, 22.1303 and 22.1321 address
  installed function, hazards, required instruments and visibility. Identify which instruments the installation
  supplies, including airspeed and altitude and, for motor gliders, direction and the applicable powerplant
  indications under 22.1305. Retain all required pilot positions in the assessment. [CS-22, pages 89–90][cs]
- Apply the ED-12C/DO-178C process to trace each timing allocation to a system requirement, failure effect and
  verification case. Its objectives depend on the assigned software level. The aircraft assessment sets the
  tolerable exposure to misleading information. [EASA AMC 20-115D][amc] · [FAA AC 20-115D §6][do]
- Use electronic display and synthetic vision guidance as supporting design references for visible reversion,
  failure indication and keeping flight information readable. [FAA AC 23.1311-1C][display] · [AC 20-185A][svs]
- Adopt the integrated-display behavior of FLARM FTD-013 v2.0 SC6 and SD1–SD4 with the applicable FTD-012
  interface version. Confirm the selected device, firmware, port settings and any gateway against these documents.
  [FLARM display specification][flarm] · [FLARM data port ICD][icd]

The millisecond limits below are project allocations for design and verification. CS-22 and DO-178C supply
no universal Rocky timeout. The FLARM protocol timers in seconds come from the manufacturer. D01 must validate
the total exposure by flight phase, including sensor latency, pilot recognition and available reversion.
Tighten these limits wherever that assessment requires a faster response. Demonstrate feasibility under
[D08-R1](platform-budget.md), including scheduling interference and display refresh. Record deviations under change control.

## Time origins and deadlines

Use elapsed monotonic time. The end of an indication interval is the first physically visible correct response
at the pilot position. Include queueing, processing, composition and scanout. Never restart a deadline at a
software handoff. Concurrent conditions use the earliest applicable deadline for each affected output.

| Condition and clock origin | Required action | Maximum elapsed time |
| --- | --- | ---: |
| Last independently confirmed new frame of a continuously updating view | Detect stalled progress | 100 ms |
| Same last confirmed frame | Hide stale content and show unavailable or valid reversion | 200 ms total |
| Explicit display failure or lost monitor integrity, from fault signal | Contain affected output independently | 100 ms |
| Invalid flight input or navigation solution, from invalidity boundary | Invalidate dependent depiction visibly | 100 ms |
| Required layer becomes missing, failed, expired or of unknown currency | Indicate affected layer and coverage | 250 ms |
| Analysis expires or its dependencies become invalid | Remove stale guidance visibly | 100 ms |
| Eligible PowerFLARM alarm, from receipt of final byte at host ingress | Present above all Rocky content | 100 ms |

At 30 Hz, 100 ms spans three frame periods. This allows a monitor to distinguish a short scheduling delay from
sustained loss of progress and budgets another three periods for independent containment. The 30 Hz performance
criterion counts each missed deadline separately. A known invalid input or explicit failure skips the stall
wait. Allocate the same three-period maximum to the independent PowerFLARM path so alerts never wait for
the renderer's stall timeout. Background coverage reporting gets 250 ms, about one P1 glide update. If it affects a navigation
or guidance function, apply the faster 100 ms response to that function.

The RK3588 portrait bench uses a 60 ms silence timer for the combined Rocky scene. At 60.07 Hz this
allows a three-refresh gap and leaves about 4.4 ms before the fourth refresh's normal commit cutoff.
The supervisor withdraws that scene behind the red X while independent surfaces continue updating.
It retains a 45 ms silence timer for the other producers and a 45 ms age limit for queued messages.
Known faults bypass the silence delay. Producer replacement after two seconds without progress is a
separate recovery action. These implementation choices leave the limits above and the one-second
requalification requirement unchanged. See [panel measurements](demo-validation.md#scene-timeout-selection).
Re-evaluate the cutoff and physical presentation margin for any new mode or display.

For [aircraft state](aircraft-state-interface.md), use arrival of an explicit invalid flag, expiry of the D02
age limit, or the instant another acceptance criterion first fails, whichever occurs first. Use the same rule
for D05 currency and D07 result validity. Timing includes time to detect the expired condition. For example, a P1
glide result with a two-second age limit must be absent by 2.1 s from its state timestamp. Suppress it on the
first invalid frame even when that is earlier. Evaluate timeouts even with no incoming packets or render callbacks.

## Detection and containment

1. **Observe actual progress.** Carry independent session and content sequence identifiers from each rendered
   view through final presentation. Supervise them against a clock outside Rocky. A submission callback, an
   advancing cursor, a moving host overlay or a repeated framebuffer cannot prove that a view is current.
   Bind the progress token to the rendered content. Monitor state age and revision separately so that rendering
   stale inputs at full rate also fails. A deliberately static inspection view still requires a healthy display
   path. Exclude only the explicitly static content from the motion check.
2. **Limit the fault.** Mask the affected view with a named unavailable indication. Retain valid primary
   instruments, independent alerts and unaffected functions. Loss of attitude invalidates the aircraft-relative
   scene. Valid horizontal position can still support the chart. Loss of position invalidates ownship, follow
   mode and dependent guidance. Permit clearly identified static chart inspection with valid chart data.
   Show unknown terrain and unassessed glide sectors explicitly. Suppress recommendations with invalid inputs.
3. **Handle shared failures.** If the extent of the fault is uncertain, invalidate all dependent views.
   Provide a failure indication and reversion path outside the failed components. A compositor on the same GPU
   may cover a Rocky process failure but cannot cover a frozen final scanout or panel. For a common display
   failure, use independently visible standby indications and an independent PowerFLARM presentation path.
   Establish coverage for supervisor failure, loss of its observation channel, common power and clock faults
   under D01. Loss of monitor evidence is loss of confirmed progress. Apply the same timeout to silent loss.
4. **Preserve primary flight information.** A Rocky-only failure must leave valid primary indications continuously
   available. For shared failure, keep independent instruments accessible and indicate reversion by the applicable
   containment deadline. The [existing demo watchdog][watchdog] can restart a stalled process. Its 25 s timeout
   and GPU wait deadline are outside the pilot indication path.

## Protected display proposal

**Proposed host allocation, 2026-12-13.** See RKY-DSP-001 through RKY-DSP-017 and RKY-V-49 through
RKY-V-53 in the [register](../../../requirements/README.md). D03-R1 remains the timing baseline. D01 owns
installation independence, alert arbitration, audible warning and standby acceptance. D08 owns
resource reservations, plane feasibility and timing measurements. Keep both reviews open.

| Surface, front to back | Producer | Trial update policy |
| --- | --- | --- |
| Critical notifications | Dedicated CPU renderer, fixed buffers and prepared glyphs | On alarm, validity or status change |
| Primary indications | Instrument process with independent aircraft input | 60 Hz with source freshness checks |
| Configurable controls and pages | Qt 6 GUI process | 30 to 60 Hz under interaction |
| Scene, charts and insets | Rocky process | 30 to 60 Hz under motion |

PowerFLARM retains collision alert generation, severity and lifecycle. Route its supervised input
directly to the alert process. Include loss of service and reversion in the protected presentation
policy. Preserve essential flight indications with approved, non-overlapping masks. Define concurrent
alert arbitration and the complete critical notification inventory with the system safety lead.
Changing a map, a page, a theme or touch focus cannot alter protected regions or alert precedence.

A separate supervisor owns the panel and selects ready surfaces at each refresh. Check producer,
generation, sequence, timestamp, geometry, format, ownership and completion before use. Prevent
writers from reusing submitted buffers until released. Exclude unfinished client work from the
commit. Keep the last valid buffer only within its freshness limit. Apply the D03 deadlines on loss
of validity, progress or observation. A steady active warning can legitimately retain the same pixels
while its input service and lifetime remain supervised. Contain failures before attempting repair.

For Model 1, trial a 60 Hz atomic DRM/KMS presentation path with the four surfaces above. The board
reported four candidate overlay planes with alpha and stacking properties. Enumeration alone does
not establish simultaneous support for the required formats, rotations, bandwidth or deadlines.
The [independent display bench](demo-validation.md#independent-display-supervisor) demonstrated
simultaneous scanout of all four planes. The
[interactive cockpit trial](demo-validation.md#interactive-qt-cockpit-and-producer-recovery)
then exercised recovery of each producer with the same supervisor. The warning input was simulated.
The [recorded scene trial](demo-validation.md#phase-3-recorded-scene-supervision-and-chart-performance)
checks camera motion, traversal records and replay sample age separately from transport progress.
It retains a single Rocky failure region. The simulation timestamps end at the controller. Optical
measurements and representative workloads remain necessary for D03.

Measure the **50 ms trial target** and the **100 ms D03-R1 limit** from the same final input byte
to the same visible alarm. A 70 ms upper bound fails the trial target while meeting RKY-PFD-006.
Account for the fixed alert working set in D08 host overhead and its scanout buffers in graphics.
Bounded preallocation alone cannot establish scheduling independence.

Evaluate interference from CPU load, memory pressure, GPU fences and kernel scheduling. A GPU stall
may also block display updates. For loss of the supervisor, kernel, controller, panel, power or common
clock, assess shared causes under D01 and demonstrate independent reversion under RKY-RT-015.
Preserve the independent audible PowerFLARM warning in addition to the required visual reversion.

### Shared image transport

Prefer DMA-BUF for eligible Rocky and Qt surfaces in the RK3588 trial. Keep separate instrument and
alert pools. Preserve the CPU notification path when GPU rendering, imports or client fences fail.
The supervisor approves the pool layout before registration. Match format, modifier, stride, offsets
and allocation bounds across the entire producer-to-display path. A descriptor alone proves none of these.

Track each slot by pool, producer session and sequence. A renderer writes only while it holds a free
slot. Submission ends producer updates, but rendering may still be in flight. Admit a completed image
only after successful synchronization. Release the old front after every consumer, including scanout,
has finished with it. Quarantine uncertain ownership during recovery. A process exit or fence timeout
alone cannot authorize reuse. Demonstrate enforcement against late writes before claiming isolation.
If enforcement is unavailable, evaluate supervisor-owned copies or contain the affected surface.
See RKY-DSP-014 through RKY-DSP-017 and RKY-V-53. The [single-process control](demo-validation.md#dma-buf-panel-trial)
and [four-plane trial](demo-validation.md#independent-display-supervisor) use the same physical panel.
Rocky's DMA-BUF release discipline still requires a cooperating writer. The CPU overlays use private
scanout copies. Neither trial establishes protection against shared driver or kernel failure.

## PowerFLARM

Use the FLARM input clock independently of Larus and Rocky. Check the configured protocol, framing and checksum
before accepting an input. An invalid sentence cannot clear an alarm or refresh a timer. If a gateway is used,
budget and measure its upstream delay separately. Record the last byte time before parsing or scheduling.

| Trigger | Adopted host behavior |
| --- | --- |
| Startup | Show waiting until the first valid PFLAU. Indicate no communication after 10 s without a valid PFLA* sentence. |
| After startup | Indicate communication loss after 3 s without valid PFLAU. Only valid PFLAU resets this timer. |
| PFLAU reports GPS zero | Indicate GPS loss after 3 s without nonzero GPS. Repeated zeros do not restart the timer. |
| Eligible alarm | Honor SD4 type and level. Sustain until a valid clear or 2 s from the most recent relevant PFLAU. |
| PFLAE error | Retain and present severity, code and available text. Indicate lost service when applicable. |

Evaluate the timers at their specified thresholds and present status changes on the next independent refresh
within 100 ms of the transition. Start the startup silence timer at equipment power-up. A valid PFLA* sentence
refreshes startup communication evidence. At an exact deadline process all valid inputs received by that instant
before declaring silence. End the GPS loss indication only on positive recovery evidence. Keep communication,
GPS, device errors and alarm states distinct. If a warning times out during silence, show unconfirmed status
pending a fresh report or the communication-loss indication. Never convert timeout into a positive all-clear.
Present new alarms immediately even during recovery. For a fatal PFLAE (severity 3), start the 100 ms service
loss budget at final-byte receipt. Preserve early startup errors for presentation as soon as the indication path
is available. For Model 1, use explicit acknowledgement under [D06-R1](display-interaction.md) to record
recognition per SD1. Keep service marked unavailable during initialization. Acknowledgement cannot restore
service. [FTD-012 device errors][errors]

## Recovery and verification

Begin with protected outputs unavailable. For a failed Rocky view, discard pending work from its failed generation.
Requalify only after validated data, fresh coherent state, a complete new frame and one continuous second of
independently observed healthy updates at the required cadence. Use a monitored candidate output behind the
failure indication. Reset the dwell on any failed prerequisite. Restore at a frame boundary after confirming
the current generation. Retain the indication indefinitely if qualification fails. Keep any selected standby
source until the pilot explicitly accepts return to the primary source. The one-second dwell is an engineering
choice to reject transient restarts. It applies to restored Rocky views, independently of FLARM and primary instruments.

Inject freezes of individual views, the renderer, compositor and final output while upstream work continues.
Run on the actual installed display path under peak load, including simultaneous alerts. Compare synchronized
input, supervisor, generation and external display captures. Test each timer just below, at and above its threshold.
Record the maximum observed interval plus measurement uncertainty. Require every upper bound to meet its limit.
Report missing observability as inconclusive. The [register](../../../requirements/README.md) tracks these checks under
RKY-V-01, V-04, V-13, V-16, V-21, V-22, V-24 and V-25.

[cs]: https://www.easa.europa.eu/sites/default/files/dfu/CS-22%20Amendment%203.pdf#page=89
[amc]: https://www.easa.europa.eu/en/document-library/agency-decisions/ed-decision-2017020r
[do]: https://www.faa.gov/documentLibrary/media/Advisory_Circular/AC_20-115D.pdf#page=3
[display]: https://www.faa.gov/documentLibrary/media/Advisory_Circular/AC_23_1311-1C.pdf#page=45
[svs]: https://www.faa.gov/documentLibrary/media/Advisory_Circular/AC_20-185A.pdf#page=11
[flarm]: https://www.flarm.com/wp-content/uploads/2024/04/FTD-013-FLARM-Compatible-Certification-Specification.pdf#page=12
[icd]: https://www.flarm.com/wp-content/uploads/2026/11/FTD-012-Data-Port-Interface-Control-Document-ICD-7.23.pdf#page=18
[errors]: https://www.flarm.com/wp-content/uploads/2026/11/FTD-012-Data-Port-Interface-Control-Document-ICD-7.23.pdf#page=29
[watchdog]: ../rocky-interactive-plan-map.md#combined-glide-demonstration-and-display-recovery
