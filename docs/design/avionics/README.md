# Rocky avionics requirements

The [requirements index](../../../requirements/README.md) links the controlled StrictDoc documents, the migration
map and the change policy. Begin with the operating concept and stakeholder needs. Product obligations, proposed
architecture, demonstrator trials and verification plans have separate records. The Git revision identifies the draft.
Implementation coverage, test results, aircraft safety classifications and certification credit remain unassessed.

## Intended use and boundary

The [D01 intended function](intended-function.md) is a VFR primary flight display for gliders and motor gliders.
Scope includes primary navigation, terrain and collision awareness, operational glide guidance and emergency
outlanding recommendations. Synthetic vision supports visual orientation. PowerFLARM generates collision alerts,
and the host gives them priority over Rocky. P1 remains a bench evaluation of the display and terrain engine.

Model 1 uses an [8-inch touch-only display](display-interaction.md) with a native 1200 × 1920 panel.
Evaluate both portrait and landscape with the full touch workflow. Keep the 1080p P1 control below for
repeatable performance comparisons. Neither mounting orientation has been selected.

| Allocation | Responsibility | Current design and implementation entry points |
| --- | --- | --- |
| Engine | Geospatial queries, render state, validity, selection and caches | [Shared terrain][terrain], [plan][plan] |
| Packager | Source lineage, masks, conversion and packaged content | [Terrain decision][data], [offline packages][osm] |
| Host | Input providers, installed display, system monitoring and pilot indications | [Replay][replay], [timing][timing] |

Engine includes the chart, scene and analysis adapters currently under the benchmark application. The aircraft
integrator owns input quality, time synchronization, hardware, driver configuration and installation acceptance.
The host can allocate work back to Rocky by an agreed interface change. Map the responsibilities to product
components before treating demo code as airborne software.

## Demo engineering handoff

Use the [engineering roadmap](engineering-roadmap.md) for current priorities and the next investigation.
The [original demo implementation plan](demo-implementation-plan.md) records the migration sequence. The
[rendering audit](rendering-audit.md) traces the existing split rendering paths and the B612 atlas probe.
The demo migration starts with text, then unifies vector symbology on Slughorn under VSG/Vulkan.
The [design system](display-system.md) defines the visual contract with the separate Qt 6 application.
The [protected display proposal](failure-response.md#protected-display-proposal) assigns final composition
to a host supervisor separate from Rocky and the configurable Qt GUI. Review RKY-DSP-001 through
RKY-DSP-017 with RKY-V-49 through RKY-V-53. The 50 ms alarm trial leaves the D03-R1 limit unchanged.
These are design and verification plans. The register remains the source of proposed obligations.

The [execution report](demo-validation.md) records the implementation, replay commands and benchmark evidence.
The [Radxa static analysis workflow](static-analysis.md) defines the development checks, baseline and review limits.

## Evaluation profile P1

Use the [Radxa validation sequence][data] and [D08-R1 platform budget](platform-budget.md) with local SD,
16 GB RK3588/Mali-G610 and a physical 1920 × 1080 display at nominal 60 Hz. Budget 256 MiB for DEM and 512 MiB
for cartography within a 4 GiB integrated PFD ceiling. Retain the 100 MiB per cache comparison run.
Render the forward 500 m AGL nominal Inn Valley replay on the left,
the interactive north-up chart on the right and the bottom-center glide inset. Exercise simultaneous radial
and A* terrain reads. Run all eight Austrian chart sites, cold and warm starts, pan and zoom, then 100 valley laps.
The [current replay][replay] needs additional instrumentation and a countrywide interactive camera schedule.

- Use the pinned Copernicus GLO-30 release, OSM Shortbread and openAIP editions from the test manifest.
  Keep the GEM-15 replay as a separate comparator. A source comparison alone cannot establish terrain accuracy.
- A complete frame has every required visible item at its profile detail, valid aircraft inputs, one consistent
  data revision and no missing, failed or inherited substitutes for required content. Determine this with an
  independently prepared inventory per pose. Report source edits and quality separately from display readiness.
  A correctly indicated invalid scene counts as degraded, even when the failure response passes its own test.
- Measure motion from the first commanded motion after initial readiness through the last motion command.
  Count every interval between distinct complete displayed frames, including gaps due to repeats, stalls and
  incomplete frames. Include the first and final window boundaries. Any missed interval fails the 30 Hz target.
  Record time to readiness separately. An absent first frame or a missing measurement cannot yield a pass.
  Use synchronized external capture or validated display instrumentation. Frame submission alone is insufficient.
- Use B612 Regular and trial minimum capital angles of 24, 20 and 18 arcmin by [chart role][data]. Record the
  measured eye distance and pixel pitch. Retain the current [glide prototype][plan] assumptions of still air,
  20:1 ratio, 100 m clearance, 12 km radius, 4 Hz request schedule and a two-second expiry from state capture.
  These are repeatable evaluation settings. Operational values require aircraft-specific validation.
- Use the [cache tour and profiling guide](cache-tour.md) to compare the aircraft and camera policies.
  The [glide engine evaluation](glide-engine.md) describes the fixed workspaces and scope of the replay.
- Run the [D07 terrain-aware region trial](glide-performance.md#rk3588-evaluation) separately. Keep the P1
  radial control for comparisons. The fixed-height A* read benchmark cannot establish a flyable detour.

## Engineering decisions

Each OPEN field refers to one or more entries below. These are decision owners and closure criteria.
An unresolved decision blocks approval of the affected records. D01 also gates the entire installation.
When resolved, record the decision revision, value, units, rationale, validity range and approval reference.
Replace the placeholder in each affected statement or bind it to a controlled interface or profile revision.

| ID | Owner | Required decision or evidence |
| --- | --- | --- |
| D01 | Aircraft safety lead | [D01 allocations](intended-function.md) for flight phases, reliance, reversion and assurance |
| D02 | Avionics interface lead | Verify Larus and finalize the [aircraft state interface](aircraft-state-interface.md) |
| D03 | System safety lead | Decided for engineering in [D03 revision 1](failure-response.md). Validate under D01 and D08. |
| D04 | Navigation lead | [D04 revision 1](geospatial-reference.md) adopted. Verify registration and terrain quality. |
| D05 | Data lead | [D05 revision 1](data-quality.md) adopted. Qualify each release for its intended uses. |
| D06 | Human factors lead | [D06 revision 3](display-interaction.md). Evaluate both mounts and soaring controls. |
| D07 | Performance model lead | [D07 revision 1](glide-performance.md) adopted. Approve aircraft profiles and limits. |
| D08 | Platform lead | [D08 revision 1](platform-budget.md) adopted for P1. Verify on the installed 16 GB RK3588. |

DECISION lists the adopted engineering revisions. D03-R1 defines fault response and recovery. D04-R1 defines
reference frames, accuracy limits and future terrain targets. D05-R1 sets qualification, maintenance and
fallback rules. D06-R2 adds [configurable pages](display-interaction.md#pilot-configurable-pages) to
the D06-R1 touch trials. D06-R3 specifies [flight fields and touch controls](display-interaction.md#glide-computer-functions).
Review the [design system](display-system.md) and [visual specimens](display-specimen.html) for the
separate Qt 6 host. The [R3 interaction study](layout-preview.html) retains the previous layout for comparison.
D07-R1 defines glide performance
and terrain-aware reach. D08-R1 sets the platform and concurrent load for verification.
OPEN alongside DECISION identifies remaining allocations, including the
[D07 operational approvals](glide-performance.md#remaining-d07-approvals). Requirements remain Proposed
pending validation and installed tests.
The D02 draft adopts Larus-based hardware and a host adapter with a transport-independent Rocky state interface.
Hardware evidence, timing limits and the Ethernet protocol remain open. P1 remains evaluation-only.
Operational data qualification requires independent evidence for each region, feature class and function.

## Review and traceability

1. **Validate the need.** Walk through the scenario with pilots, system safety and the integrator. Consider loss,
   erroneous or misleading information, untimely presentation and unintended behavior separately. Assess shared
   causes across displays such as position, time, DEM, GPU and power. Record the aircraft function and safety
   assessment IDs when available. The rationale fields are prompts for this assessment.
2. **Allocate the requirement.** Keep one testable obligation per stable identifier. Allocated means a proposed
   refinement of a need, Derived adds a design or failure-control obligation, and Profile records a trial setting.
   Return derived requirements to system and safety review. Resolve conflicts, assumptions and OPEN decisions.
   Record the reviewer, date and decision in the linked review. Promote Proposed to Validated after agreement on
   intent and acceptance criteria, then Approved after allocation and baseline authorization.
3. **Maintain both directions.** Enter Parent relations once. StrictDoc generates the reverse links. Link each
   approved requirement to its design, lower-level requirements, implementation revision, procedure and result.
   Include IDs in the change request and commit. Record the exact source path and symbol in the implementation
   review. Check for unallocated needs, missing verification, unintended functionality and orphaned links.
4. **Verify the implementation.** Expand each case into controlled steps with inputs, independent expected results,
   tolerances and pass criteria per parent. Reviewed means the procedure has been reviewed. Record actual results
   separately for each configuration. Use the independence agreed in the assurance plan. A failing parent stays
   open even if the remaining checks in a shared case pass.
5. **Control change.** Baseline approved records at a reviewed Git tag. Before changing a record, inspect its
   parents, children, interfaces, failure effects and evidence. Reopen affected records, link the change rationale
   and repeat impacted verification. Retire superseded IDs with a replacement reference. Never recycle an ID.

### Example trace through a terrain void

| Relationship | Example |
| --- | --- |
| Need | RKY-N-03, trustworthy terrain |
| System outcome | SYS-TERR-01, distinguish unknown terrain from qualified coverage |
| Rocky high-level requirement | RKY-DEM-004, unknown terrain for any rejected contributing sample |
| Decision | [D05-R1](data-quality.md), acceptance of each fill and quality class by use |
| Design candidate | [TerrainGrid](../../../src/rocky/TerrainGrid.h) and [shared snapshots][terrain] |
| Planned case | RKY-V-07, independent native-grid scan with a rejected border cell |
| Evidence to collect | Versioned fixture, expected and actual validity, extrema and cache traces for each run |

For each execution, retain one result row per requirement and case pair in the controlled verification record.
Use the following fields. Retain the artifacts at immutable locations and record their digests.

```text
Run ID | Requirement ID | Case and procedure revision | Baseline commit | Build and target configuration
Input manifest and fixture hashes | Expected and observed result with units | Pass, fail, blocked or inconclusive
Evidence URI and digest | Anomaly ID | Operator and date | Independent review disposition
```

## Open the traceability views

From the repository root with Python 3.11 and uv installed, run the checked export.

```powershell
python build/export-avionics-review.py --base HEAD
```

Open `../rocky-avionics-review/current/html/index.html`. Use Traceability for labeled parent and child links,
or Deep Traceability for the full chain. The export validates policy, syntax and links before installing the site.
Review correctness, coverage and evidence separately. If a tool replaces a required verification activity,
assess its qualification needs for that use. [StrictDoc features][strictdoc]

## Engineering basis

The following references inform the proposed process. Agree applicable standards, revisions and means of
compliance with the aircraft program and its authority. The numerical P1 settings are Rocky engineering choices.

- Use ARP4754B for development and allocation and ARP4761A for the aircraft safety assessment. Establish software
  assurance levels from the installation assessment. FAA AC 20-174 recognizes ARP4754A. Document the agreed
  revision and any differences before baselining. [SAE development guidance][arp] · [FAA AC 20-174][ac174]
- Use ED-12C/DO-178C for the airborne software life cycle where applicable. Evaluate tools, reused software,
  platform dependencies and multicore interference. [EASA AMC 20-115D][amc] · [EASA AMC 20-193][mcp]
- Review aeronautical data processing against DO-200B/ED-76A and agree data quality requirements with suppliers.
  Assess the specific display placement and effects of misleading synthetic vision. [Data guidance][db] · [SVS][svs]
- Use the NASA handbook's requirements and verification matrices as practical review aids. [NASA handbook][nasa]

[terrain]: ../rocky-shared-terrain.md
[plan]: ../rocky-interactive-plan-map.md
[data]: ../rocky-vfr-map-plan.md
[osm]: ../rocky-osm-packages.md
[replay]: ../../../src/apps/rocky_benchmark/rocky_benchmark.cpp
[timing]: ../rocky-rk3588-frame-pacing.md
[strictdoc]: https://strictdoc-project.github.io/features/
[arp]: https://saemobilus.sae.org/standards/arp4754b-guidelines-development-civil-aircraft-systems
[ac174]: https://www.faa.gov/documentLibrary/media/Advisory_Circular/AC_20-174.pdf
[amc]: https://www.easa.europa.eu/en/document-library/agency-decisions/ed-decision-2017020r
[mcp]: https://www.easa.europa.eu/en/document-library/agency-decisions/ed-decision-2022001r
[db]: https://www.faa.gov/documentLibrary/media/Advisory_Circular/AC_20-153B.pdf
[svs]: https://www.faa.gov/documentLibrary/media/Advisory_Circular/AC_20-185A.pdf#page=11
[nasa]: https://www.nasa.gov/reference/system-engineering-handbook-appendix/
