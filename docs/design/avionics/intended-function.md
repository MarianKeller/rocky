# D01 intended function and safety allocation

The product is a primary flight display (PFD) for gliders and motor gliders flown under VFR. The product
will be developed with certification-grade requirements, safety assessment and independent verification.
The project does not plan to seek a TSO authorization. The aircraft program will determine the applicable
airworthiness and installation basis. [EASA sailplane specifications][cs22] · [FAA TSO guidance][tso]

## Intended functions

| Function | Product intent and Rocky allocation |
| --- | --- |
| Primary flight information | The host owns primary flight indications, instrument status and reversion. |
| Primary navigation information | Rocky supplies the geospatial information for VFR navigation on the PFD. |
| Synthetic vision | Rocky depicts terrain, water and airspace for visual orientation in VFR. |
| Terrain collision avoidance support | Rocky supplies terrain, relative elevation and coverage information. |
| Collision alerts | The connected PowerFLARM generates the alerts. The host presents them above Rocky content. |
| Operational glide guidance | Rocky supplies terrain-aware glide range and candidate paths for pilot decisions. |
| Emergency outlanding recommendations | Rocky ranks candidate areas and exposes the evidence and uncertainty. |

Synthetic vision is for VFR situational awareness. The operating concept excludes reliance on the rendered
scene for aircraft control, instrument guidance or flight in instrument meteorological conditions. Primary flight
and navigation functions require their own validity and reversion provisions. Operational glide and emergency
outlanding recommendations remain subject to the aircraft performance model, terrain and obstacle coverage, and
pilot assessment of the landing area. The current bench profile P1 exercises an evaluation-only terrain glide
model and does not substantiate these operational functions. [FAA synthetic vision guidance][svs]

## Alert ownership and priority

PowerFLARM owns collision alert generation, severity and lifecycle. The PFD host owns presentation and its
availability indication. An active alert takes precedence over all Rocky output, including the 3D scene, chart,
weather and other overlays, glide guidance, outlanding results and renderer dialogs. Reserve an alert presentation
path that can meet its time budget while Rocky is stalled, overloaded, invalid or restarting. The installation
assessment will determine how to realize that independence and how concurrent alerts and essential flight
indications share the display.

The host uses the documented interface and validity rules of the selected PowerFLARM model and firmware.
When the alert feed is unavailable, the host shows that state. It cannot infer an all-clear, nor infer an alert
from a rendered obstacle, proximity cue or gap in terrain. PowerFLARM fixed-obstacle alerts depend on the
installed and licensed regional obstacle database. Confirm the model, database, coverage and status indications.
General terrain and obstacle depiction by Rocky provides awareness alongside these alerts. [FLARM obstacle warning][flarm]

## Initial failure conditions for the aircraft assessment

These are inputs to the functional hazard assessment. Severity, development assurance objectives and
independence still need allocation for the actual installation. Assess loss, misleading information and excessive
delay separately where their effects differ.

| Function | Failure conditions to assess | Evidence or decision needed |
| --- | --- | --- |
| Primary flight and navigation | Loss, stale frame, misregistration | Reliance and reversion by flight phase |
| Synthetic vision and terrain | False horizon, omitted ridge, misleading coverage | Isolation and scene invalidation |
| PowerFLARM presentation | Late, missing, masked, stale or spurious alert | Timing and isolation under renderer faults |
| Operational glide guidance | Optimistic reach, stale route | Model validation, data acceptance and result invalidation |
| Emergency outlanding | Unsuitable site ranked as usable, missing evidence | Data quality and rejection criteria |

Assess common causes across Rocky, the host instruments and PowerFLARM, including clocks, power, display,
compositor, GPU, scheduling and shared data. Confirm the flight phases, permissible reliance, pilot tasks,
independent indications and reversion available after a failure. Allocate the required assurance and verification
independence from the resulting safety assessment. Preserve traceability from failure conditions to requirements
and evidence, including data processing and reused platform components. [Requirements assurance basis](README.md)

## D01 closure evidence

The [first device](display-interaction.md) has only touchscreen input. Assess total input loss, unintended
commands, shared touch/display faults and loss of the panel. Establish aircraft-level reversion for functions
needing control or acknowledgement during such faults. Do not rely on an unavailable touch action to contain
failure or maintain PowerFLARM priority.

The product scope, VFR limitation, assurance intent and PowerFLARM priority are established. Close D01 when
the aircraft program reviews the intended functions and allocates failure conditions, flight-phase and reversion
criteria, assurance objectives and alert-path independence to the installed architecture. Validate the
[D03 response limits](failure-response.md) against those allocations and demonstrate feasibility under D08.
Verify collision presentation on the installed display
during a representative alert, feed interruption, high renderer load and a frozen or restarting renderer.

[cs22]: https://www.easa.europa.eu/en/document-library/certification-specifications/group/cs-22-sailplanes-and-powered-sailplanes
[tso]: https://www.faa.gov/aircraft/air_cert/design_approvals/tso
[svs]: https://www.faa.gov/documentLibrary/media/Advisory_Circular/AC_20-185A.pdf#page=11
[flarm]: https://www.flarm.com/en/general-aviation/obstacle-warning-system/
