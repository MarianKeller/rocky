# Rocky avionics requirements

Start with the [operating concept](operational/concept-of-operations.sdoc) and
[stakeholder needs](operational/stakeholder-needs.sdoc). The product is a VFR primary flight display for
gliders and motor gliders. Synthetic vision supports situational awareness. PowerFLARM originates collision
alerts. The proposed requirements remain subject to aircraft-level validation and safety review.

## Which document owns a change?

| Question | Controlled source |
| --- | --- |
| What does the pilot or aircraft observe? | [System functions](system/system-requirements.sdoc) |
| What must happen during loss, delay or misleading output? | [Safety](system/safety-requirements.sdoc) |
| What must cross a component boundary? | [Interface contracts](system/interface-requirements.sdoc) |
| Who owns the function? | [Responsibility boundaries](architecture/allocations.sdoc) and each record's allocation |
| Which mechanism is proposed, and why? | [Architecture decisions](architecture/design-decisions.sdoc) |
| What does Rocky implement? | [Engine HLR](software/rocky-hlr.sdoc), [LLR](software/rocky-llr.sdoc) |
| What belongs to the flight display host? | [Host HLR](software/host-hlr.sdoc), [LLR](software/host-llr.sdoc) |
| What belongs to offline data preparation? | [Packager HLR](software/packager-hlr.sdoc), [LLR](software/packager-llr.sdoc) |
| What is under evaluation? | [Demonstrator](evaluation/demonstrator.sdoc), [RK3588](evaluation/rk3588-benchmarks.sdoc) |
| Verification plans | [Integrated](verification/system-verification.sdoc), [Software](verification/software-verification.sdoc) |
| What was actually measured? | [Evidence and execution records](evidence/README.md) |

HLR means software high-level requirement. LLR means software low-level requirement. The HLR specifies
a component's externally testable behavior. The LLR refines it into an algorithm, numeric rule, timing
mechanism or resource constraint. The present decomposition covers selected details. It is not a claim
of complete aircraft, implementation or verification coverage.

## Check and read the site

Run from the repository root with Python 3.11 and uv. The first command is a rapid policy check.
The second repeats it and builds the linked review site using StrictDoc 0.33.1.

```sh
python build/check-avionics-requirements.py --base HEAD
python build/export-avionics-review.py --base HEAD
```

Open `../rocky-avionics-review/current/html/index.html` in a browser. Use the main and Deep Traceability
views to follow links across documents. The pinned exporter omits some row anchors in Table views.
Edit the source records and regenerate. Generated HTML is local and can contain engineering details.

## Change policy

1. **Identify the affected function and failure effect first.** Review loss, delay, erroneous output and
   shared failures. Distinguish the aircraft interface from an internal software interface.
2. **Choose the level before writing.** If the behavior would change just because the GPU, toolkit,
   benchmark or test valley changed, review the allocation. Place implementation choices in architecture,
   specific evaluation limits in trials, and test stimuli or pass procedures in verification.
3. **Write one obligation per ID.** State the trigger, accountable subject, one observable outcome and
   a measurable bound or controlled rule. Use one `shall`. Split outcomes with independent failure conditions.
   Keep the reason in RATIONALE. Record unresolved inputs in OPEN. Identify adopted engineering revisions
   in DECISION. An unvalidated limit remains a proposal.
4. **Link in both directions.** Enter Parent links once. A system record traces to stakeholder needs.
   A component HLR traces to system behavior or an interface. An LLR needs a same-component HLR.
   An interface needs an implementing HLR. An architecture record explains an allocation. A trial or
   verification plan cannot justify a product requirement. The external audible warning RKY-DSP-011
   is an installation responsibility with an integrated case and no software allocation.
5. **Plan verification independently.** Link a case directly to each affected obligation. Define inputs,
   oracle, tolerances, operating envelope, fault cases and outcome per parent. Each system outcome needs
   an integrated case. A passing trial alone cannot validate a product requirement.
6. **Control identity and approval.** Preserve IDs across edits. Allocate a new ID when changing meaning
   or level. Retain the old record and retirement disposition with its successor. Preserve historical links.
   A controlled REVIEW reference is required for any promotion or retirement. Resolve OPEN decisions before
   approval. Return derived constraints and their failure effects to the responsible system and safety owners.
7. **Review the change as a whole.** Record affected IDs, changed assumptions, interface impact, budget
   and timing effects, verification updates and evidence in the change review. Reopen affected records on
   substantive change. Require a second reviewer for safety-relevant changes. A reviewer must assess necessity,
   atomicity, clarity, feasibility, independence from implementation, consistency and completeness.

The [engineering decision register](../docs/design/avionics/README.md#engineering-decisions) identifies D01 through D08
and their owners. Use the [review process](../docs/design/avionics/README.md#review-and-traceability) to close them.
For example, RKY-PFD-006 sets the proposed 100 ms limit from the final byte at host ingress. RKY-DSP-013
measures a separate 50 ms objective on the bench. RKY-DSP-012 and ADR-PANEL-01 describe the hardware
trial and its architecture. None changes the product deadline.

## Enforcement

The [CI workflow](../.github/workflows/avionics-requirements.yml) runs on pushes, pull requests and merge groups.
It checks the governed file set, shared grammar, type and owner, known profile and implementation terms, one
obligation marker, status gates, stable IDs, migration history, parent types, cycles, direct planned coverage,
StrictDoc diagnostics and exported local destinations. A new component or decision revision requires an explicit
policy update alongside the source change. Avoid changing the rules to bypass a finding.

The check cannot judge technical intent, validate an authority's signature or establish safety assurance.
Repository administrators enforce the merge boundary by requiring **StrictDoc and traceability** and independent
review on the protected branch. The workflow itself does not change hosting settings.

## Migration baseline

[The migration table](migration.csv) records the disposition of every original obligation at
`2869ae4322e3ba7ef7fc52962f7aa427fbb9621b`. The immutable original text, including rationales, is available with

```sh
git show 2869ae43:docs/design/avionics/rocky-avionics.sdoc
```

All 184 original obligation IDs remain searchable. The table retains original titles, basis, owners,
open decisions, adopted revisions, need IDs and verification cases. Destination IDs, types and paths
are aligned in order. Six changes separate transport fixtures, pointer trials, empty-result metadata,
geoid conversion, alert production and image completion from their original records. The 12 need IDs
and 53 original verification IDs also remain. Migration preserves 341 need relationships through the
hierarchy and 302 original verification links. New obligations and plans start as proposals and plans.

During review, resolve the maximum retained PowerFLARM error load and overflow response under D01 and
D08 before approving RKY-PFD-015 with RKY-DSP-005. Prior authorized image writes may complete after
submission. RKY-DSP-014 prohibits new writes and RKY-DSP-018 prevents early consumption.
The 30 Hz product proposal SYS-TIME-01 still needs a defined operational envelope. P1 remains a separate trial.
