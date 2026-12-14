# D07 glide performance and terrain-aware reach

**Decision D07 revision 1, 2026-12-12.** Make the terrain-aware reachable region the primary glide planning
product for the VFR glider and motor-glider PFD. A pilot should be able to select a point beyond a ridge and
see the modeled path around it, the limiting clearance and the arrival reserve. Keep the existing [P1 replay][p1]
as a reproducible terrain-only control. The performance model lead owns the remaining aircraft allocations.

## What the pilot sees

| Product | Question answered | Required evidence |
| --- | --- | --- |
| Direct reach | How far can I glide along a track? | Feasible initial turn and a clear, continuous track |
| Terrain-aware region | Where can I glide around a ridge? | A checked path to each claimed point |
| Selected route | How would I get there? | Flyable turns, minimum clearance, approach constraints and arrival margin |
| Minimum return altitude | How high must I be to retain a route to this destination? | Forward-validated return path |

Use the safety calculation for the primary boundary. Keep direct reach and the optional MC 0 reference
distinct from it. Retain the scale-only inset and [relative-height palette][inset]. Green means lower terrain.
Show the selected corridor and the limiting point on the chart. Distinguish terrain or obstacle limits,
unknown coverage, search extent, and a calculation that did not finish. Preserve holes and concave valleys.
Never close the region by connecting the furthest points on adjacent bearings across a ridge.
[D06-R1](display-interaction.md#map-and-glide) defines the default safety boundary and optional comparisons.
The selected route profile follows the actual detour, including turns. Keep details outside the round inset.

Keep a route to a point separate from a recommendation to land. Apply [D05 eligibility][data] to the landing
footprint and approach. Keep airspace activity and restrictions visible independently. A modeled path alone
confers no clearance to enter airspace or assurance of landing suitability. [D01][scope] keeps PowerFLARM
above all Rocky output and excludes synthetic vision as an aircraft control reference.

The [initial engine evaluation](glide-engine.md) documents the implemented model, the shared publication
API and open gaps between this decision and the executable prototype. Pilot-selected residual terrain
height is independent of MC and terminal reserves. Apply it along the complete corridor.

## Aircraft and MacCready settings

Use a versioned aircraft profile independent of the pilot settings. Record flight manual edition, variant,
wing configuration and area, reference mass and density, speed convention, speed and bank limits, flap ranges,
configuration-specific sink curves, uncertainty and validation evidence. Prefer measured multi-point data
with shape-preserving interpolation. Support a validated three-point quadratic for interchange. Reject
extrapolation. Track actual mass, ballast changes, fuel, contamination, propulsion state and configuration.

| Input | Effect |
| --- | --- |
| MC Cruise | Pilot or automatic expected climb rate for speed-to-fly optimization |
| MC Safety | Independently configured planning speed policy for reach, alternates and return altitude |
| MC 0 | Separate best modeled glide reference under the stated conditions, available when inputs are valid |

Changing cruise MC, including automatic thermal estimates, leaves the safety calculation unchanged. Never
credit future lift, an engine restart or powered range in unpowered reach. Use the applicable retracted,
extended, stopped or fixed-propeller drag model. For unknown configuration use a validated conservative
envelope covering all plausible states or withhold the result. A safety MC alone cannot bound the weather.

### Calculation conventions

Use SI, positive downward sink and a wind vector pointing toward its destination. Keep the polar's declared
airspeed reference through mass and density correction. Resolve to true speed for wind calculations. For
geometrically similar conditions at fixed density, the first-order mass model is
`k = sqrt(actual mass / reference mass)` and `s(v) = k × s_ref(v / k)`. Verify it per aircraft before use.
Keep calibrated, equivalent and true airspeed distinct. Include configuration drag, speed transitions and
bank-dependent sink. Use [D02 state and timestamp conventions][state] and [D04 reference frames][geo].

In the steady, still-air cruise fixture minimize `(s(v) + MC) / v` over the permitted speed range. For
`s(v) = a v² + b v + c` with a positive quadratic coefficient and a real positive interior optimum, compare
`sqrt((c + MC) / a)` with feasible endpoints. For a fixed ground track in steady wind, let V be horizontal
true airspeed, T the tailwind component and C the signed crosswind. Forward speed along track is
`g = sqrt(V² − C²) + T`. Reject speeds with `abs(C) > V` or `g <= 0`. For MC 0 minimize actual loss per
ground metre. For a fixed-track planning policy use `(s + d + MC) / g` to choose speed, where d is the
adverse vertical air velocity allowance. Integrate actual loss `(s + d) × elapsed time` for that speed.
MC prices time in the optimization. Adding MC to physical sink would charge a second, fictitious loss.
Check the full altitude and arrival constraints independently of the cruise objective.

Use a wind field by position, height and time. Record source, age, domain and uncertainty for local Larus
estimates, measured layers, explicit pilot overrides and forecasts. Apply a declared source selection policy
and bound adverse wind and downdrafts over each segment. A single total-energy vario sample cannot establish
valley-wide vertical motion. Outside validated wind coverage use a qualified conservative envelope or
return unknown. Never silently substitute calm air.

## Search and clearance

1. Capture one immutable request with pose, velocity, input epochs, aircraft configuration, polar, relevant
   MC setting, wind, margin policy, terrain, obstacles and destination revisions. Use the same [native terrain
   service][shared] across all views and analyses. Keep the CPU solver independent of Vulkan and VSG.
2. Compute direct reach by adaptive radial traversal. Stop at the first unassessed or blocked footprint.
   Seed a separate priority-queue search with feasible states from the aircraft. Propagate altitude loss
   along directed straight and turning segments. Preserve states with different headings, airspeeds, times
   or altitudes unless dominance is established for their feasible continuations.
3. Use heading-aware A* for a selected destination. Model the initial turn, bank and radius constraints,
   wind drift, turn sink, acceleration, terminal direction and energy. For minimum return altitude work
   backward using forward-direction costs and terminal reserves. Recheck the resulting path forward under
   its departure conditions. Bound the stated solution by the declared discretization and numerical tolerance.
4. Evaluate the full swept corridor, including arcs between nodes and uncertainty at the edges. Compare
   lower-bound aircraft height with upper-bound terrain and obstacle elevations in the same frame. Apply
   the respective clearance, performance, wind and maneuver allowances exactly once. Check approach and
   arrival reserves independently. Unknown samples or unbounded errors invalidate that path. Another path
   may still qualify. Preserve the limiting location, clearance and reason.
5. Retain a reconstructible path for every reachable sample. Claim an area only where coverage of its
   interior is established. Validate any simplification or smoothing against the same constraints. A search
   cutoff means incomplete assessment. Never turn it into a physical limit or publish a partial region as
   complete. Recheck dependencies and age before publication and display. Apply [D03][faults] independently.

## RK3588 evaluation

Keep P1 unchanged at 20:1 in still air, 100 m clearance, 12 km radius, 4 Hz, 200 ms deadline and two-second
expiry from state capture. The existing A* terrain slice measures shared reads only. Add a separate combined
trial under [D08][budget] with the same foreground display. Measure scheduled release to complete publication
including queueing. The times below are concurrent engineering targets, pending board measurements.

| Workload | Release rate | Maximum elapsed time |
| --- | ---: | ---: |
| Speed to fly | 20 Hz | 1 ms |
| Direct reach | 4 Hz | 50 ms |
| Terrain-aware region | 4 Hz | 200 ms |
| Selected route | 1 Hz | 500 ms |
| Landing candidate assessment | 1 Hz | 500 ms |
| Minimum return altitude | 0.5 Hz | 1000 ms |

Use bounded preallocated queues and search storage. Reuse verified polar tables and native extrema. Prioritize
direct and regional reach and the selected destination over speculative work. Cancel obsolete jobs without
blocking display. Measure shared computation once for resource accounting and each deadline from its own
release. Preserve the D08 frame and memory limits. Compare optimized paths with a scalar reference before
enabling vectorization or incremental reuse. Log misses, cancellations, incomplete results and resource peaks.

### Valley detour verification fixture

Use a local east/north square from (-500, -500) to (2500, 2500) in metres, with a flat floor at 0 m.
Place a 600 m ridge in the square from (500, 500) to (1500, 1500). Use still air. Start at (0, 0),
500 m high, heading east. Target (2000, 2000) heading north.
The straight diagonal intersects the ridge. A reference path runs east for 1750 m, turns
left through 90° at radius 250 m about (1750, 250), then runs north for 1750 m. Specify 25 m/s horizontal
speed, 1 m/s straight sink and 1.5 m/s turn sink. The path loses 140 m on the straights and about 23.56 m
on the arc. It arrives about 336.44 m above the floor, exceeding a 100 m test reserve. Use a 100 m test
clearance for terrain and obstacles and a 10 m corridor half-width. Permit instantaneous changes of curvature
only in this analytical fixture. Keep the aircraft-specific maneuver tests separate. Use these values only for testing.

Require direct reach to stop before the ridge and regional reach to include the target via a checked detour.
Compare the stated reference path separately so another valid solution can pass. In separate runs insert a
cable at x = 1900 m from y = 0 to 150 m at 350 m elevation, mask the arc midpoint as unknown, then raise
the minimum radius to 300 m. Each must invalidate the reference path. Finally add a 600 m ridge spanning
the entire domain from x = 950 to 1050 m. Require no optimistic bridge across this barrier.
Repeat with crosswind, a narrow pass and a height-dependent wind reversal. Replay Innsbruck, Zillertal,
Ötztal, Brenner, Salzach and Großglockner with independent controls. Supplement IGC tracks with synchronized
air data, aircraft configuration and wind observations.

## Remaining D07 approvals

Before operational use, approve the actual aircraft polars and degradation models, maneuver envelope, wind
selection and uncertainty rules, terrain and obstacle clearances, arrival and approach reserves, landing
criteria and ranking, state and result age limits, search extent, discretization error and installed timing.
Validate against the flight manuals, independent calculations, measured performance and representative
replays. Keep operational advice unavailable for unqualified profiles. None of the test values establish
operational minima.

## Engineering references

- [XCSoar manual][xc] covers direct and turning reach and safety MC. [LXNAV §7.1.1.3.2][lx] describes an
  offset approach. Rocky selects independent settings following [Cochrane, Safety Glides][mc].
- [Piccioli, 2024][paper] treats reach and minimum return altitude with wind. Its simplifying assumptions
  allow arbitrarily sharp turns and omit additional turn sink. Rocky requires explicit maneuver checks.
- [FAA Glider Flying Handbook, chapter 5][faa] describes weight, wind and density effects.

[p1]: README.md#evaluation-profile-p1
[inset]: ../rocky-interactive-plan-map.md#combined-glide-demonstration-and-display-recovery
[scope]: intended-function.md
[state]: aircraft-state-interface.md
[faults]: failure-response.md
[geo]: geospatial-reference.md
[data]: data-quality.md
[shared]: ../rocky-shared-terrain.md
[budget]: platform-budget.md
[xc]: https://download.xcsoar.org/releases/7.6/XCSoar-manual.pdf
[lx]: https://gliding.lxnav.com/wp-content/uploads/manuals/lx90xx-80xxUserManualEnglishVer950rev61.pdf#page=39
[mc]: https://www.johnhcochrane.com/s/safety_glides_metric.pdf
[paper]: https://arxiv.org/html/2407.18056v1
[faa]: https://www.faa.gov/sites/faa.gov/files/Glider-Flying-Handbook.pdf#page=61
