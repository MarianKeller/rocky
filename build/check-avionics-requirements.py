"""Check Rocky's trace policy before the pinned StrictDoc parser validates syntax and HTML."""

import argparse
import csv
from collections import Counter, defaultdict
from dataclasses import dataclass
import hashlib
from pathlib import Path
import re
import subprocess
import sys


REPO = Path(__file__).resolve().parents[1]
ROOT = REPO / "requirements"
# Immutable index of the migration at 2869ae43. Do not silently drop a historical row or test edge.
MIGRATION_SHA256 = "bea71718c97f1468d2f879cdc60c42bf826f2af3906eca0ac4a4708e3674a92b"
PRODUCT = {"SYSTEM", "INTERFACE", "HLR", "LLR"}
NORMATIVE = PRODUCT | {"TRIAL"}
VERIFIABLE = NORMATIVE | {"ARCHITECTURE"}
PARENTS = {
    "NEED": set(),
    "CONTEXT": {"NEED"},
    "SYSTEM": {"NEED"},
    "INTERFACE": {"SYSTEM"},
    "ASSIGNMENT": {"SYSTEM"},
    "HLR": {"SYSTEM", "INTERFACE"},
    "LLR": {"HLR", "SYSTEM", "INTERFACE"},
    "ARCHITECTURE": PRODUCT | {"ARCHITECTURE"},
    "TRIAL": PRODUCT | {"ARCHITECTURE"},
    "VERIFICATION": VERIFIABLE,
}
FILES = {
    "operational/concept-of-operations": "CONTEXT",
    "operational/stakeholder-needs": "NEED",
    "system/system-requirements": "SYSTEM",
    "system/safety-requirements": "SYSTEM",
    "system/interface-requirements": "INTERFACE",
    "architecture/allocations": "ASSIGNMENT",
    "architecture/design-decisions": "ARCHITECTURE",
    "evaluation/demonstrator": "TRIAL",
    "evaluation/rk3588-benchmarks": "TRIAL",
    "verification/system-verification": "VERIFICATION",
    "verification/software-verification": "VERIFICATION",
}
OWNERS = {"rocky": "Engine", "host": "Host", "packager": "Packager"}
for component in OWNERS:
    for level in ("hlr", "llr"):
        FILES[f"software/{component}-{level}"] = level.upper()

TRIAL_WORDS = re.compile(
    r"\b(P1|RK3588|Radxa|demo(?:nstrator)?|benchmark\w*|bench|replays?|fixtures?|trials?|"
    r"evaluation profile|test cases?|test runs?|prototype|Innsbruck|Kloten|Qt\d*|Vulkan|DRM|KMS|DMA-BUF)\b", re.I
)
IMPLEMENTATION = re.compile(
    r"\b(Rocky|Slughorn|B612|CPU|GPU|threads?|buffers?|caches?|tiles?|pagers?|mutex\w*|"
    r"scanout|debug|commit|pull request|build script|shader\w*|render targets?|API|SHA-256|GLO-30|MiB|GiB)\b|A\*", re.I
)


@dataclass
class Record:
    """Hold policy fields from the controlled, line-oriented subset of StrictDoc."""

    kind: str
    file: str
    fields: dict
    parents: set


def read_records():
    """Index the governed files and reject ambiguous identities before traversing links."""
    actual = {file.relative_to(ROOT).with_suffix("").as_posix() for file in ROOT.rglob("*.sdoc")}
    if actual != FILES.keys():
        raise ValueError(f"Missing or unclassified documents: {sorted(actual ^ FILES.keys())}")
    if (REPO / "docs/design/avionics/rocky-avionics.sdoc").exists():
        raise ValueError("The old monolithic register cannot be reinstated.")
    records = {}
    for stem, kind in FILES.items():
        name = stem + ".sdoc"
        source = (ROOT / name).read_text(encoding="utf-8")
        header, *blocks = re.split(r"^\[([A-Z_]+)\]\n", source, flags=re.M)
        if blocks[:4:2] != ["DOCUMENT", "GRAMMAR"] or "IMPORT_FROM_FILE: @rocky-avionics" not in blocks[3]:
            raise ValueError(f"{name} must import the shared grammar")
        if header.strip() or len(blocks) < 6 or re.search(r"^\[\[", source, re.M):
            raise ValueError(f"{name} must contain a flat list of {kind} records")
        for tag, block in zip(blocks[4::2], blocks[5::2]):
            pairs = re.findall(r"^([A-Z_]+): (?:>>>\n(.*?)\n<<<|([^\n]*))$", block, re.M | re.S)
            fields = {key: " ".join((long or short).split()) for key, long, short in pairs}
            uid = fields.get("UID", "")
            if tag != kind or len(pairs) != len(fields) or not re.fullmatch(r"[A-Z][A-Z0-9]*(?:-[A-Z0-9]+)+", uid):
                raise ValueError(f"{name} has a malformed or misplaced [{tag}] {uid}")
            if not block.startswith(f"UID: {uid}\n"):
                raise ValueError(f"{uid} must be the first field for Git identity checks")
            if uid in records:
                raise ValueError(f"Duplicate UID {uid}")
            links = re.findall(r"^- TYPE: Parent\n  VALUE: ([A-Z0-9-]+)$", block, re.M)
            if len(links) != len(set(links)) or block.count("- TYPE:") != len(links):
                raise ValueError(f"{uid} requires unique canonical Parent links")
            records[uid] = Record(kind, name, fields, set(links))
    return records


def check_record(uid, rec, records):
    """Enforce document ownership, abstraction boundaries and review prerequisites."""
    kind, f = rec.kind, rec.fields
    text = f["STATEMENT"]
    if not text or not f["TITLE"] or re.search(r"\b(TBD|TBC|TODO|FIXME)\b", text):
        raise ValueError(f"{uid} needs a complete statement and title")
    if kind in NORMATIVE:
        if len(re.findall(r"\bshall\b", text, re.I)) != 1 or not text.endswith(".") or re.search(r"[.;] [A-Z]", text):
            raise ValueError(f"{uid} needs one obligation in a single sentence with one 'shall'")
    elif re.search(r"\bshall\b", text, re.I):
        raise ValueError(f"{uid} puts a normative obligation outside the requirement or trial documents")
    if kind in PRODUCT and TRIAL_WORDS.search(text):
        raise ValueError(f"{uid} contains a trial, platform or implementation term in a product obligation")
    if kind == "SYSTEM" and (IMPLEMENTATION.search(text) or
                             not re.search(r"\b(?:system|installation) shall\b", text, re.I)):
        raise ValueError(f"{uid} must specify an observable system or installation outcome")
    if kind in VERIFIABLE and (f.get("BASIS") == "Profile") != (kind == "TRIAL"):
        raise ValueError(f"{uid} must keep Profile obligations in evaluation")
    if kind in ("HLR", "LLR") and f["ALLOCATION"] != OWNERS[Path(rec.file).stem.split("-")[0]]:
        raise ValueError(f"{uid} is in the wrong component")
    if kind in VERIFIABLE:
        if not f.get("RATIONALE") or any(not re.fullmatch(r"D0[1-8]", x) for x in f.get("OPEN", "").split()):
            raise ValueError(f"{uid} has missing rationale or an unknown open decision")
        if any(not re.fullmatch(r"D0[34578]-R1|D06-R[123]", x) for x in f.get("DECISION", "").split()):
            raise ValueError(f"{uid} cites an unregistered decision revision")
    if f.get("OPEN") and f["STATUS"] == "Approved":
        raise ValueError(f"{uid} cannot be approved with open decisions")
    if f["STATUS"] not in ("Proposed", "Planned") and not f.get("REVIEW"):
        raise ValueError(f"{uid} needs a controlled review reference for {f['STATUS']}")
    if bool(rec.parents) != bool(PARENTS[kind]):
        raise ValueError(f"{uid} has missing or unexpected parents")
    for p in rec.parents:
        if p not in records or records[p].kind not in PARENTS[kind]:
            raise ValueError(f"{uid} has an unresolved or wrong-level parent {p}")
        if records[p].fields["STATUS"] == "Retired" and f["STATUS"] != "Retired":
            raise ValueError(f"{uid} relies on retired {p}")
    if kind == "LLR" and not any(records[p].kind == "HLR" and
                                  records[p].fields["ALLOCATION"] == f["ALLOCATION"] for p in rec.parents):
        raise ValueError(f"{uid} needs a parent HLR in its component")


def trace(records):
    """Reject cycles, orphaned needs and uncovered obligations, then return their ancestors."""
    children = defaultdict(set)
    ancestors = {}

    def visit(uid, active):
        """Collect transitive parents once and report the first cycle."""
        if uid in active:
            raise ValueError(f"Parent cycle at {uid}")
        if uid not in ancestors:
            closure = set()
            for parent in records[uid].parents:
                children[parent].add(uid)
                closure.add(parent)
                closure.update(visit(parent, active | {uid}))
            ancestors[uid] = closure
        return ancestors[uid]

    for uid in records:
        visit(uid, set())
    for uid, rec in records.items():
        if rec.fields["STATUS"] == "Retired":
            continue
        kinds = {records[c].kind for c in children[uid] if records[c].fields["STATUS"] != "Retired"}
        if rec.kind in VERIFIABLE and "VERIFICATION" not in kinds:
            raise ValueError(f"{uid} has no direct verification plan")
        if rec.kind == "NEED" and "SYSTEM" not in kinds:
            raise ValueError(f"{uid} has no system allocation")
        if rec.kind == "INTERFACE" and "HLR" not in kinds:
            raise ValueError(f"{uid} has no software allocation")
        if rec.kind == "SYSTEM" and not any(
            records[c].file == "verification/system-verification.sdoc" and records[c].fields["STATUS"] != "Retired"
            for c in children[uid]
        ):
            raise ValueError(f"{uid} lacks a system verification plan")
        # Independent audible warnings are an aircraft installation responsibility, external to display software.
        if rec.kind == "SYSTEM" and not kinds.intersection({"HLR", "INTERFACE"}) and uid != "RKY-DSP-011":
            raise ValueError(f"{uid} lacks a product allocation. Trial coverage alone is insufficient.")
    return ancestors


def check_migration(records, ancestors):
    """Preserve every original ID, destination, need path and planned verification edge."""
    path = ROOT / "migration.csv"
    if hashlib.sha256(path.read_text(encoding="utf-8").encode()).hexdigest() != MIGRATION_SHA256:
        raise ValueError("Historical migration map changed. Keep the original index immutable.")
    with path.open(encoding="utf-8", newline="") as stream:
        for row in csv.DictReader(stream):
            for uid, kind, file in zip(*(row[key].split() for key in ("destination_ids", "record_types", "documents"))):
                rec = records[uid]
                if (rec.kind, rec.file, rec.fields["ALLOCATION"]) != (kind, file, row["original_owner"]):
                    raise ValueError(f"{uid} no longer matches the migrated type, document or owner")
                if not set(row["original_needs"].split()) <= ancestors[uid]:
                    raise ValueError(f"{uid} lost a historical need")
                for case in row["original_cases"].split():
                    if uid not in records[case].parents:
                        raise ValueError(f"{case} lost its link to {uid}")
                for column, field in (("original_decisions", "DECISION"), ("original_open", "OPEN")):
                    if not set(row[column].split()) <= set(rec.fields.get(field, "").split()) and not rec.fields.get("REVIEW"):
                        raise ValueError(f"{uid} lost {field} without a review reference")


def check_base(base, records):
    """Protect IDs introduced after migration from silent deletion or reclassification."""
    revision = subprocess.check_output(["git", "rev-parse", "--verify", "--end-of-options", base + "^{commit}"],
                                       cwd=REPO, text=True).strip()
    paths = subprocess.check_output(["git", "ls-tree", "-r", "--name-only", revision, "requirements/"],
                                    cwd=REPO, text=True).splitlines()
    for path in paths:
        if path.endswith(".sdoc"):
            data = subprocess.check_output(["git", "show", f"{revision}:{path}"], cwd=REPO).decode("utf-8")
            for tag, uid in re.findall(r"^\[([A-Z]+)\]\nUID: ([A-Z0-9-]+)$", data, re.M):
                if uid not in records or records[uid].kind != tag:
                    raise ValueError(f"Retain the {tag} identity {uid} and retire it through review.")


def main():
    """Run the same trace checks locally and in CI, failing closed on invalid input."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", help="also protect identities from this Git revision")
    args = parser.parse_args()
    try:
        records = read_records()
        for uid, rec in records.items():
            check_record(uid, rec, records)
        check_migration(records, trace(records))
        if args.base:
            check_base(args.base, records)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        print(f"Requirements check failed: {exc}", file=sys.stderr)
        return 1
    print(f"Checked {len(records)} records. {dict(Counter(rec.kind for rec in records.values()))}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
