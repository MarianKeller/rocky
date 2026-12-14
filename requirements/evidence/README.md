# Verification evidence

The [execution log](../../docs/design/avionics/demo-validation.md) records development observations.
The [static analysis record](../../docs/design/avionics/static-analysis.md) describes the source baseline.
Neither assigns a passing result to a formal case. All cases remain planned at migration.

| Existing observation | Relevant planned investigation | Remaining distinction |
| --- | --- | --- |
| [Panel timing][panel] | RKY-V-15 | Confirm complete visible frames with an independent inventory. |
| [Supervisor][display] | RKY-V-49 to RKY-V-52 | Show installed independence and alarm timing under combined faults. |
| [Terrain integrity][terrain] | RKY-V-07 | Compare with an independent native-grid oracle, including invalid data. |

For a controlled execution, create a versioned run record for each case and parent pair. Follow the
[record schema](../../docs/design/avionics/README.md#review-and-traceability). Record the baseline, target,
input and evidence hashes, expected and actual results with units, disposition, anomalies, operator,
date and independent reviewer. Keep raw artifacts in controlled storage. Reference the immutable location
and digest from the run record. Keep missing or insufficient measurements inconclusive. A repeat run
gets a new identity and retains the original result.

[panel]: ../../docs/design/avionics/demo-validation.md#paired-panel-timing
[display]: ../../docs/design/avionics/demo-validation.md#independent-display-supervisor
[terrain]: ../../docs/design/avionics/demo-validation.md#phase-3-terrain-integrity-on-the-radxa
