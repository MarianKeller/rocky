# D04 geospatial references and accuracy

**Decision D04 revision 1, 2026-12-12.** Adopt one geometric frame for the VFR glider PFD, with explicit
conversions from each published datum. Keep the pressure reference used for flight levels independent of
the terrain model. The navigation lead owns this engineering baseline. [P1](README.md#evaluation-profile-p1)
uses Copernicus GLO-30. Higher regional and mountain quality targets apply to future packages.

## Shared reference service

The packager and all Rocky consumers use the same versioned reference definitions. The host supplies one
[aircraft state](aircraft-state-interface.md) and atmospheric context per epoch. Keep linear quantities in
metres internally. Retain the source value, unit, reference, model revision, validity and uncertainty.
Use distinct types for ellipsoidal height, orthometric elevation, height above ground, QNH altitude and
standard pressure altitude. Require an explicit transformation between types.

| Consumer | Reference and conversion |
| --- | --- |
| Aircraft and terrain geometry | WGS84 geodetic position and ellipsoidal height, double-precision Earth-fixed XYZ |
| Scene | Camera-relative east, north, up (ENU). Convert the D02 north, east, down vectors to east, north, −down. |
| Chart terrain | EGM2008 orthometric metres for GLO-30. Convert to feet for P1 contours and terrain spot heights. |
| Published aeronautical features | Preserve published datum, value and unit. Use a documented transform for placement. |
| Altimeter | Host barometric indication with the applicable QNH or standard setting and explicit reference |
| Glide, terrain and obstacle clearance | Compare heights in the same WGS84 ellipsoidal frame over the entire footprint. |

Use double precision through origin subtraction. Convert to local graphics precision only after rebasing.
Pin the reference and data revisions across views, analysis jobs and cache generations. Prepare static height
conversions offline. Carry the model validity domain, residual uncertainty and original sample quality forward.
If the conversion or required bound is missing, expired or out of domain, report the reason and withhold the
dependent result. Preserve independent chart information. Apply [D03](failure-response.md) on invalidation.

European aeronautical data uses WGS84 horizontally and MSL vertically. EASA guidance for service providers
references EGM96 and describes how to document alternatives. An MSL label alone does not identify a geoid.
[ATM/ANS.OR.A.090 and AMC1(b)][atm]

- For [Copernicus][cop], compute ellipsoidal height as **h = H + N**, using the original EGM2008 orthometric
  elevation H and signed geoid undulation N exactly once. Retain H for chart generation. Do not apply N to a
  GNSS height already converted by the D02 adapter. For other sources use the transformation for their datum.
- [Austria AIP GEN 2.1 §4][at] describes EVRS (EPSG:9274) and underlined Austrian Adriatic heights (EPSG:5778).
  Check the applicable edition and datum per record. If an import loses the distinguishing metadata, preserve
  the value for inspection and flag the conversion unresolved. Do not assume EGM2008 based on country.

## Airspace limits

Resolve each boundary separately. Keep the published limit for its label. Use [AIXM reference semantics][aixm]
and [SERA altimetry procedures][sera]. An estimated mesh never decides airspace membership.

| Published limit | Vertical comparison | 3D presentation |
| --- | --- | --- |
| GND or SFC | Zero above accepted local ground | Follow the ground along the perimeter. |
| AGL | Geometric height above accepted ground at the query position | Add the offset at each ground sample. |
| AMSL altitude | Applicable QNH altitude for operational comparison | Transform the declared MSL datum for depiction. |
| Flight level | Aircraft standard pressure altitude against FL × 100 ft | Estimated pressure surface only |
| UNL | No upper constraint | No upper cap or invented height |

Use 0.3048 m per foot. Keep flight levels in the standard pressure system (1013.25 hPa nominal). For P1,
allow an estimated FL surface only with a versioned atmospheric profile giving pressure versus geometric
height, location, time, coverage and uncertainty. Intersect the standard pressure for that FL with the
monotonic profile. Mark the result estimated. QNH alone cannot establish the true height of a pressure
surface. With no valid profile omit the affected geometry and report its status. A valid pressure comparison
can still be made. Conversely, without valid pressure altitude an FL comparison is unknown even with a mesh.
Reject reversed bounds and ambiguous ground. A surface including trees or buildings needs explicit D05
acceptance for the intended ground use. D02 owns installed input validity and D05 owns model acceptance.

## Engine accuracy budget

These are Rocky engineering maxima. Evaluate each stage against independent reference values with identical
inputs. Apply the limits throughout the declared valid domain for each enabled view, zoom, pose and source
transform. P1 covers the [replay sites and scales][plan], full valley trajectory and boundary fixtures.
Record the exact poses, frusta, model domains and timestamped inputs. Reject untested extrapolation.

| Quantity | Maximum error | Measurement |
| --- | ---: | --- |
| Horizontal coordinate transformation | 0.10 m | Horizontal distance to the independent transformed point |
| Vertical datum conversion | 0.10 m | Absolute height residual before storage, including geoid interpolation |
| Geoid interpolation | 0.10 m | Absolute residual against the pinned model evaluated independently |
| Terrain quantization | 0.10 m | Absolute encode/decode error for each valid sample |
| Tile seam | 0.10 m | Absolute difference at coincident valid posts in the same output surface |
| Angular transformation | 0.01° | Angle between transformed and reference unit directions |
| Static landmark | 0.5 pixel | Euclidean image-plane displacement at native viewport resolution |
| Moving landmark | 1 pixel | Same displacement at identical pose and timestamp during motion |

Measure projected anchors before symbol displacement and pixel rounding. Test camera rebasing, dateline,
angle wrap, high relief and tile boundaries. Keep numerical budgets separate from source survey error,
model uncertainty, sensor accuracy, mounting, latency and display calibration. Account for correlated errors
and horizontal uncertainty over slopes in the installed assessment. D01 and D02 govern the installed envelope
and registration acceptance. D05 and D07 govern usable clearance bounds. A 90% statistic cannot guarantee
clearance. [FAA AC 20-185A §4.1.2][svs] informs the evaluation of misleading imagery.

## Future terrain quality targets

Adopt the **terrain** columns of [EASA GM4 ADR.OPS.A.005(a), Table 1][adr] as voluntary product targets.
Area 4 describes runway-related coverage in the guidance. Rocky extends its numerical goals to designated
mountain polygons. This choice confers no aerodrome designation, compliance finding or obstacle coverage.

| Terrain property | Regional target based on Area 2 | Mountain target based on Area 4 |
| --- | ---: | ---: |
| Maximum post spacing | 1 arcsecond (about 30 m) | 0.3 arcsecond (about 9 m) |
| Vertical accuracy at 90% confidence | 3 m | 1 m |
| Horizontal accuracy at 90% confidence | 5 m | 2.5 m |
| Vertical resolution | 0.1 m or finer | 0.1 m or finer |
| Integrity classification target | Essential | Essential |
| Maintenance | As required | As required |

Use angular spacing on both axes for the geographic output grid. Ground spacing varies with latitude.
For mountain regions [fuse national mapping data offline][fusion]. DEM spacing, encoding resolution and
measured accuracy are independent checks. Validate the delivered surface against independent surveyed
controls by source, slope, land cover and border zone. Record sample selection, horizontal and vertical
errors, exclusions and uncertainty. Verify integrity controls and maintenance responsibility under
[D05-R1](data-quality.md). Qualify ground, surface and obstacle coverage separately for each function.
Only assign a target to verified coverage. Keep holes, fills and weaker sources identifiable at query time.
Do not promote GLO-30 or an upsampled tile solely because it occupies the finer grid.

[atm]: https://www.easa.europa.eu/en/downloads/125141/en#page=174
[cop]: https://documentation.dataspace.copernicus.eu/APIs/SentinelHub/Data/DEM.html
[at]: https://eaip.austrocontrol.at/lo/260515/PART_1/LO_GEN_2_1_en.pdf#page=3
[aixm]: https://aixm.aero/sites/default/files/imce/AIXM511HTML/AIXM/DataType_CodeVerticalReferenceBaseType.html
[sera]: https://eur-lex.europa.eu/legal-content/EN/TXT/?uri=CELEX%3A02012R0923-20250501
[svs]: https://www.faa.gov/documentLibrary/media/Advisory_Circular/AC_20-185A.pdf#page=10
[adr]: https://www.easa.europa.eu/en/document-library/easy-access-rules/easy-access-rules-aerodromes
[plan]: ../rocky-vfr-map-plan.md#radxa-validation-sequence
[fusion]: ../rocky-vfr-map-plan.md#future-mountain-dem
