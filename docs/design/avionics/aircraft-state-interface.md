# D02 aircraft state interface

Status is proposed for bench integration. The sensor hardware will be based on Larus Breeze, with a future
protocol over Ethernet. The host owns the sensor adapter and publishes a normalized aircraft state to Rocky.
Recorded inputs, a Larus bench feed and the future Ethernet receiver use the same interface.
Larus serial NMEA is a practical candidate for initial bench captures. [Larus sensor project][larus]

## Aircraft state passed to Rocky

| Group | Proposed data contract |
| --- | --- |
| Position | WGS84 geodetic degrees. Latitude [−90°, 90°] and longitude [−180°, 180°) |
| Geometric altitude | WGS84 ellipsoidal height in metres, with a defined aircraft reference point |
| Attitude | Unit quaternion in `(w, x, y, z)` order, rotating body forward-right-down into local true north-east-down |
| Ground motion | NED velocity in m/s, or horizontal velocity from speed and true track |
| Air data | Optional true airspeed in m/s and static pressure in Pa. Identify pressure altitude separately in metres |
| Wind | Optional north and east air-mass velocity in m/s, positive toward north and east. Identify averaged or instantaneous |
| Time and identity | Source and session IDs, snapshot sequence, state epoch, group sample and receipt times |
| Validity and quality | Independent status for each group, reason when unavailable, and source uncertainty when supplied |

Use SI for linear values and double precision for geodetic coordinates and heights at the engine boundary.
For an Euler source, compose active rotations as `Rz(yaw) Ry(pitch) Rx(roll)` from body to local NED
after verifying the mounted sensor axes. Positive roll lowers the right wing, positive pitch raises the nose,
and positive yaw turns north toward east. A level eastbound body points along local east. True track comes from
translation. True heading comes from attitude. Keep the two distinct, including in crosswind and at low speed.
The host applies the installation's mounting rotation and position offsets at the declared reference point.

Use the [D04-R1 reference service](geospatial-reference.md) for all conversions after normalization. Keep
QNH altitude, setting, pressure altitude and geometric height independently valid. Supply the source, epoch,
uncertainty and validity of any atmospheric profile used to depict a flight level. An absent profile affects
the estimated 3D surface independently of pressure-based comparison.

Use a common monotonic clock in the host for state age and skew. Map source capture or estimate times to that clock
with known uncertainty. Preserve the original time reference and distinguish source time from receipt time.
If source time is unavailable, mark it unknown. The bench profile may use receipt time as a labeled estimate.
An estimate with insufficient time quality for the configured use is unavailable to that consumer. Publishing a
new snapshot must preserve the original age of an unchanged field. A duplicate or out-of-order input must never
make an older field current. Treat a sensor restart or clock discontinuity as a separate epoch and re-establish
the time mapping before accepting time-dependent data.

## Larus bench adapter

| Larus output | Mapping and checks |
| --- | --- |
| GGA and RMC | Pair by GNSS epoch. Check fix, status and plausibility. RMC adds UTC date, speed in knots and true track. |
| GGA altitude | Add the receiver's signed ellipsoid-minus-MSL separation to reported MSL height. |
| PLARA | Convert roll, pitch and true yaw from degrees. No sample time or horizon-valid flag in the sentence. |
| PLARW | Keep averaged and instantaneous wind distinct. Convert the from-direction and km/h to a toward-vector in m/s. |
| PLARV | Supply pressure altitude and TAS as separate optional inputs. The reported vario is total-energy compensated. |
| CAN health and state | Check firmware-specific health and quality fields. |

Keep the receiver's height conversion separate from the Copernicus EGM2008 terrain preparation. Never apply the
terrain geoid offset to a height that is already ellipsoidal. If either GGA term is missing, mark geometric
height unavailable unless an approved equivalent supplies it. Keep pressure altitude separate from geometric height,
and keep total-energy vario separate from geometric vertical speed. [Larus NMEA protocol][nmea] · [GNSS data][gnss]

The inspected Larus formatter emits zero roll and pitch when the horizon solution is unavailable. It also emits
the nominal wind-valid status unconditionally. Treat those fields as unconfirmed until the selected firmware and
configuration provide usable health evidence. Check actual output during startup and loss of solution. Record the
board revision, GNSS model, firmware build, configuration, source format and rate in every captured fixture.
[Larus formatter][fmt] · [CAN sensor objects][can]

## Consumer dependencies

| Consumer | Required inputs | Behavior with missing inputs |
| --- | --- | --- |
| North-up chart | Valid horizontal position | Invalidate ownship and follow mode. Keep chart inspection available. |
| Synthetic vision | Position, height, attitude within skew limit | Invalidate aircraft-relative scene and indicate per D03. |
| Relative glide inset | Position and ellipsoidal height | Invalidate palette and result. Show status. |
| Operational glide | D07 aircraft state, performance profile, wind, terrain and obstacles | Withhold affected results. |
| Flight level comparison | Valid standard pressure altitude | Report unknown vertical relation. |
| Flight level in 3D | Synthetic view inputs and D04 atmospheric profile | Flag unresolved walls. Keep published labels. |

Use one immutable state snapshot for all flight-following views in a composite frame. Pin the snapshot used by
each analysis job and retain its state ID through result publication. [Requirements register](../../../requirements/README.md)

For [D07 reachability](glide-performance.md), supply initial heading, airspeed and velocity along with
position and geometric height. Associate the aircraft configuration, atmospheric density inputs and wind
field with their source epochs, uncertainties and validity. Keep measured, forecast and manual wind
distinguishable. A total-energy vario reading alone does not establish vertical air motion along a route.

## Future Ethernet protocol

Design the protocol around the same state and validity semantics. Include message version, source identity,
session or restart identifier, sequence, source time and clock identity, validity and quality per group, and explicit
units and reference conventions. Budget delivery age and jitter separately from measurement age. The host adapter
handles framing, clock alignment and loss, duplication and reordering before delivering state to Rocky. Test the
adapter and the rendering path with the same recorded semantic fixture as the bench adapter.

Protocol framing and transport selection, clock synchronization, integrity checks, update rates, and the precise
hardware and firmware configuration remain D02 decisions. Check the Ethernet interface choice against the latency
and resource limits in [D08-R1](platform-budget.md), including acquisition and transport within the 100 ms
measurement-to-display budget for P1.

## D02 closure evidence

Capture a representative Larus feed on the selected hardware. Include startup, a GNSS fix transition, loss of a
horizon solution, a clock reset, known attitudes on each axis, and known height and track references. Quantify
source update intervals, jitter, gaps, absolute age where observable, and position-to-attitude skew. Agree and
record the allowable age, skew, timestamp uncertainty, update rate and source ranges for each consumer. Verify
the final Ethernet mapping with equivalent golden snapshots and loss, duplication, reordering and restart cases.
The current replay can establish engine semantics before those installation values are approved.

[larus]: https://github.com/larus-breeze
[nmea]:
  https://github.com/larus-breeze/doc_larus/blob/5727221c64b42412ecceac5904da42227bfbf9d5/documentation/Larus_NMEA_Protocol.md
[gnss]:
  https://github.com/larus-breeze/sw_algorithms_lib/blob/ff3db4280a8b8c49086288305b4c425f73321180/NAV_Algorithms/GNSS.h
[fmt]:
  https://github.com/larus-breeze/sw_algorithms_lib/blob/ff3db4280a8b8c49086288305b4c425f73321180/Output_Formatter/NMEA_format.cpp
[can]:
  https://github.com/larus-breeze/doc_larus/blob/5727221c64b42412ecceac5904da42227bfbf9d5/documentation/can_details/object_directory/sensorbox.md
