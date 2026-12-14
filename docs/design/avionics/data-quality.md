# D05 data quality and integrity

**Decision D05 revision 1, 2026-12-12.** The data lead owns qualification for each intended use. Adopt
DO-200B/ED-76A process principles for the offline VFR glider PFD. The [requirements register][register]
records proposed obligations. This decision establishes eligibility rules. No current package has been
qualified for operational navigation, glide guidance or outlanding recommendations.

Use [FAA AC 20-153B][faa] and [EASA Part-DAT guidance][dat] as engineering references. Prefer authoritative
data and independently validate supplementary sources against the intended use. The project levels, update
intervals and implementation choices below are Rocky allocations. Regulatory applicability depends on the
installation. [D01](intended-function.md) retains host responsibility for primary instruments and PowerFLARM.

## Qualification by use

Approve a combination of **source edition, transformation, region, feature class and function**. A package
can contain several qualifications. Record exclusions and holes explicitly. Require a positive authorization
for the requested use, including all dependencies. Never infer permission from a higher number alone.

| Level | Scope | Example |
| --- | --- | --- |
| Q0 | Development and diagnostics only | Unverified input to a labeled P1 replay |
| Q1 | Cartographic context | Roads and place names |
| Q2 | Specified operational navigation or information display | Validated airport position or airspace boundary |
| Q3 | Specified operational analysis | Qualified terrain bound for a glide corridor |

These are internal use classes, separate from software assurance levels and aeronautical data integrity
classifications. Check [D04 terrain targets][terrain] independently. A verified mountain elevation grid
cannot establish the presence or absence of wires. P1 uses evaluation data in a separate profile.

For each release, the data lead and an independent reviewer record the following data quality requirements
(DQRs) and evidence. Keep the approved record and its revision with the release manifest.

| Record | Required content |
| --- | --- |
| Identity | Producer, authority, source ID, edition and digest |
| Rights | License and permitted processing, installation and redistribution |
| Scope | Intended functions, level, footprint, feature classes, collection thresholds, exclusions and omissions |
| Spatial quality | Horizontal and vertical errors, confidence, uncertainty bounds, spacing, resolution and completeness |
| Interpretation | Format, schema, units, datum, observation epoch, quality masks and permitted transformations |
| Lineage | Input and intermediate digests, conversion tools, parameters, versions and links to output blocks |
| Currency | Acquisition and publication dates, UTC effective interval, review deadline, update triggers and owner |
| Integrity | Integrity class, authorized signer, verification controls, independent results, exceptions and approval |

Set acceptance thresholds before testing. Compare the delivered records with current national publications
and independent survey controls. Check coverage, semantic fields, omissions, border overlaps and all derived
products. Trace discrepancies to their sources. Withhold affected uses until resolved. Reassess changed
inputs, tools, transforms and dependencies before release. Missing evidence leaves the use unqualified.

## Sources and maintenance

| Component | Preferred evidence or source | Maintenance policy |
| --- | --- | --- |
| Topographic background | OpenStreetMap | Quarterly |
| Global elevation | Copernicus GLO-30 and matching masks | Each accepted release and annual source review |
| Mountain terrain | Fused national surveys | Each accepted survey update and annual review |
| Water and land cover | Copernicus WBM, national hydrography and mapping agencies | Annual review and relevant changes |
| Airspaces, airports and runways | National AIS/AIP, validated openAIP supplements | Applicable AIRAC cycles and amendments |
| Frequencies and reporting points | National AIS/AIP, validated supplements | Applicable AIRAC cycles and amendments |
| Temporary restrictions | NOTAM and AIP supplements | Before flight and during flight when connected |
| Obstacles and cables | National inventories and regional surveys | Each available authoritative update and monthly review |
| Landing fields | Surveyed sites and curated gliding inventories | Before each local flying season and on reported change |

Record a concrete UTC review deadline for each delivery, including the applicable season. Use the earlier
of source expiry and required review deadline. Withdraw affected permissions immediately on known invalidation.
Keep early deliveries staged until effective. Reinstallation, cache hits, reboot and rollback preserve original
dates. Apply [AIRAC effective dates][airac] where applicable. [EASA maintenance guidance][maintenance] calls
for terrain and obstacle update criteria in the DQRs.

Evaluate currency at startup and at every validity transition, including offline operation without new input.
An effective interval includes its start and excludes its end. If time uncertainty straddles a boundary or
the required date is absent, report unknown currency. Use separate validity for permanent geometry, temporary
restrictions and current activation. Without adequate updates, retain eligible geometry and label activity
unknown. Never infer inactive airspace from an absent feed.

## Offline packages

1. Sign a manifest for each independently versioned regional component. Bind the DQR revision, coverage,
   validation report, compatibility dependencies, SHA-256 content digest and per-block SHA-256 index to it.
   The installed trust configuration identifies the permitted producers and scopes.
2. Verify signature, authorization, contents, dependencies and coverage in staging. Activate a compatible set
   by switching one manifest revision atomically. Preserve the previous set for rollback while still eligible.
   Reject failed replacements. After interruption reopen a fully validated set or report unavailable.
3. Verify each block against its authenticated index on a worker before publishing a storage read into RAM.
   Reuse immutable verified blocks under the same signed identity. Keep verification and package maintenance
   off frame threads. Pin one compatible revision per frame or job. Recheck eligibility before presenting
   results, even if a reader holds an old generation. [D08 memory and timing](platform-budget.md)
4. Isolate faults by dependency. A failed Austrian chart component cannot authorize substitute terrain or
   invalidate independent Swiss coverage. Report affected footprint, layer, edition, status and reason.
   Revoke dependent results when a block fails. Preserve unaffected functions and primary alert priority.

## Terrain, surface and obstacle decisions

Maintain independent ground elevation, surface cover and obstacle models. Preserve whether an input is bare
ground or a surface including buildings and vegetation. Keep cable spans and obstacle extents in a separate
index. Require explicit evidence for every model used by the function. See the [Alpine cable project][cables].

| Input | Visual presentation | Operational analysis |
| --- | --- | --- |
| Qualified measurement or validated external fill | Within authorized scope | Only for authorized Q3 uses |
| Unvalidated fill or interpolated void | Mark as substitute where display is permitted | Unknown |
| Coarser visual fallback | Indicate reduced detail | Use only an independently qualified analysis source |
| Missing elevation | Explicit gap | Unknown |
| Water | Water treatment | Assess overflight separately and exclude landing |
| Unknown surface class | Indicate uncertainty | Reject landing suitability |

Retain WBM, EDM, FLM and HEM provenance in the Copernicus profile. Distinguish interpolation among valid
neighbors within a validated error bound from filling a void. Carry coverage, provenance and uncertainty
through native queries, cache reuse and display fallback. Precompute block extrema and unknown flags.
Use compact masks and shared metadata so queries can inspect validity without decoding visual tiles.

Expand the analysis footprint for horizontal aircraft, terrain, datum and obstacle uncertainty. Include
the interpolation border and all intersecting native maxima, even across package edges. Account for vertical
uncertainty in the aircraft, transformed heights and obstacle tops. Preserve correlations and avoid counting
the same allowance twice. Require a conservative bound for the full corridor. A missing bound or rejected
sample makes the affected analysis unknown. D07 owns the aircraft model, additional margins and ranking rules.

For outlanding, require qualified evidence for the entire landing footprint and relevant approach corridor.
Exclude any footprint touching water or lacking valid surface classification. Withhold ranking when a required
criterion is unresolved. Expose remaining limitations and the evidence to the pilot. Keep candidate inspection
separate from an operational recommendation.

## Status and containment

Distinguish valid, valid with reduced quality, valid empty, missing, expired, unknown currency, unreadable,
corrupt and incompatible. Only report valid empty for a successfully verified query inside declared coverage
of the relevant class. An empty inventory still carries its survey limits and omissions.

Use [D03](failure-response.md) from the first failure or validity boundary. Indicate affected required layers
within 250 ms. Apply the earlier 100 ms response to invalid navigation or guidance. Suppress invalid output
on the first affected update. Preserve D01 alert priority. Recovery requires renewed evidence for each use.

[register]: ../../../requirements/README.md
[cables]: ../rocky-vfr-map-plan.md#alpine-obstacle-and-cable-database
[terrain]: geospatial-reference.md#future-terrain-quality-targets
[faa]: https://www.faa.gov/documentLibrary/media/Advisory_Circular/AC_20-153B.pdf
[dat]: https://www.easa.europa.eu/en/downloads/125141/en
[maintenance]: https://www.easa.europa.eu/en/faq/96120
[airac]: https://www.eurocontrol.int/publication/aeronautical-information-regulation-and-control-airac-dates
