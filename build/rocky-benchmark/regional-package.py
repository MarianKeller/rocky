#!/usr/bin/env python3
"""Build and validate independently installable regional evaluation components offline."""

import argparse
from contextlib import contextmanager
from dataclasses import asdict
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import re
import sqlite3
import sys
import tempfile
import time
import zlib

import regional_dem as dem


SCHEMA = 1
USAGE = "evaluation only"
FILE_KINDS = ("visual", "aviation", "osm")
KINDS = ("analysis", *FILE_KINDS)
MAX_JSON = 1024 * 1024
MAX_FILES = 1024
MAX_SELECTION = 256
COPY_BYTES = 1024 * 1024
ID_RE = re.compile(r"[a-z0-9][a-z0-9-]{0,62}\Z")
HASH_RE = re.compile(r"[a-f0-9]{64}\Z")
FILE_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}\Z")
WINDOWS_NAMES = {"CON", "PRN", "AUX", "NUL", *(f"{p}{n}" for p in ("COM", "LPT") for n in range(1, 10))}
DATA_ERRORS = (OSError, ValueError, TypeError, KeyError, OverflowError, zlib.error, RecursionError)


def json_bytes(value):
    """Encode portable metadata deterministically for stable SHA-256 identities."""
    return (json.dumps(value, sort_keys=True, ensure_ascii=True, separators=(",", ":"), allow_nan=False)
            + "\n").encode("ascii")


def unique_fields(pairs):
    """Reject duplicate keys so every reader sees one interpretation of authenticated metadata."""
    values = {}
    for key, value in pairs:
        if key in values:
            raise ValueError(f"Duplicate metadata key: {key}")
        values[key] = value
    return values


def invalid_number(value):
    """Reject JSON non-finite numeric extensions instead of passing them through provenance."""
    raise ValueError(f"Invalid JSON number: {value}")


def read_json(path):
    """Read bounded metadata and retain the original bytes for authentication."""
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"Expected a regular metadata file: {path}")
    with path.open("rb") as stream:
        content = stream.read(MAX_JSON + 1)
    if len(content) > MAX_JSON:
        raise ValueError(f"Metadata exceeds {MAX_JSON} bytes: {path}")
    return json.loads(content, object_pairs_hook=unique_fields, parse_constant=invalid_number), content


def checked_hash(value):
    """Require a full lowercase SHA-256 instead of an ambiguous prefix or path."""
    if not isinstance(value, str) or not HASH_RE.fullmatch(value):
        raise ValueError("Expected a complete lowercase SHA-256")
    return value


def checked_name(name):
    """Accept only flat file names that are portable across supported workstations."""
    if (not isinstance(name, str) or not FILE_RE.fullmatch(name) or name.endswith(".") or
            name.partition(".")[0].upper() in WINDOWS_NAMES):
        raise ValueError(f"Invalid asset name: {name!r}")
    return name


def check_components(values, *, entries):
    """Validate a unique bounded set of full pins keyed by region and component type."""
    if not isinstance(values, dict) or (not values and entries) or len(values) > MAX_SELECTION:
        raise ValueError("Invalid regional component set")
    for key, digest in values.items():
        region, _, kind = key.partition(":")
        if not ID_RE.fullmatch(region) or kind not in KINDS:
            raise ValueError(f"Invalid component selector: {key!r}")
        checked_hash(digest)
    return values


def selections(arguments, *, entries):
    """Parse the CLI's REGION:KIND=SHA bindings and reject repeated selectors."""
    pairs = []
    for argument in arguments:
        key, sep, value = argument.partition("=")
        if not sep:
            raise ValueError("Expected REGION:KIND=SHA")
        pairs.append((key, value))
    return check_components(unique_fields(pairs), entries=entries)


def utc(value):
    """Parse a UTC timestamp without silently accepting a local or unknown offset."""
    if not isinstance(value, str) or not re.fullmatch(r"\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z", value):
        raise ValueError("Expected a UTC timestamp in YYYY-MM-DDTHH:MM:SSZ form")
    return datetime.strptime(value, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=timezone.utc)


def eligibility(info, now=None):
    """Validate the optional source validity window and enforce it when serving an active set."""
    start = utc(info["valid_from"]) if info["valid_from"] is not None else None
    end = utc(info["valid_until"]) if info["valid_until"] is not None else None
    if start is not None and end is not None and start >= end:
        raise ValueError("Component validity interval is empty")
    if now is not None and ((start is not None and now < start) or (end is not None and now >= end)):
        raise ValueError(f"Outside the original validity window for {info['region']}:{info['kind']}")


def coverage(value):
    """Validate a finite, non-wrapping WGS84 coverage envelope."""
    if (not isinstance(value, (tuple, list)) or len(value) != 4 or
            any(type(n) not in (int, float) or not math.isfinite(n) for n in value)):
        raise ValueError("Expected finite west, south, east and north coverage")
    west, south, east, north = value
    if not (-180 <= west <= east <= 180 and -90 <= south <= north <= 90):
        raise ValueError("Invalid coverage envelope")
    return value


def check_manifest(info):
    """Require the supported manifest schema and validate release-wide metadata."""
    fields = {"schema", "usage", "region", "kind", "edition", "coverage", "valid_from", "valid_until",
              "requires", "provenance", "content"}
    if (not isinstance(info, dict) or set(info) != fields or type(info["schema"]) is not int or
            info["schema"] != SCHEMA or info["usage"] != USAGE or
            not isinstance(info["region"], str) or not ID_RE.fullmatch(info["region"]) or info["kind"] not in KINDS or
            not isinstance(info["edition"], str) or not 1 <= len(info["edition"]) <= 256 or
            not isinstance(info["provenance"], dict) or not isinstance(info["content"], dict)):
        raise ValueError("Unsupported regional component manifest")
    coverage(info["coverage"])
    eligibility(info)
    requires = check_components(info["requires"], entries=False)
    if f'{info["region"]}:{info["kind"]}' in requires:
        raise ValueError("A component cannot require its own selector")
    return info


def stream_digest(source, output=None, expected_size=None):
    """Hash a seekable input in fixed chunks and optionally copy exactly those bytes."""
    source.seek(0)
    digest = hashlib.sha256()
    size = 0
    while chunk := source.read(COPY_BYTES):
        size += len(chunk)
        if expected_size is not None and size > expected_size:
            raise ValueError(f"File grew beyond its recorded size: {source.name}")
        digest.update(chunk)
        if output is not None:
            output.write(chunk)
    return {"bytes": size, "sha256": digest.hexdigest()}


def regular(path):
    """Require a local regular file and reject symlinked package members."""
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"Expected a regular file: {path}")
    return path


def sync_file(stream):
    """Flush staged data before its name can become visible."""
    stream.flush()
    os.fsync(stream.fileno())


def sync_dir(path):
    """Persist POSIX directory updates after publishing or creating entries."""
    if os.name == "posix":
        descriptor = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(descriptor)
        finally:
            os.close(descriptor)


def publish_dir(staged, output):
    """Publish a complete staged directory at a new destination on the same filesystem."""
    if output.exists() or output.is_symlink():
        raise FileExistsError(output)
    sync_dir(staged)
    staged.rename(output)
    sync_dir(output.parent)


def put_json(path, value):
    """Write a new canonical metadata file and return its exact identity."""
    encoded = json_bytes(value)
    if len(encoded) > MAX_JSON:
        raise ValueError("Generated metadata exceeds its byte budget")
    with path.open("xb") as stream:
        stream.write(encoded)
        sync_file(stream)
    return hashlib.sha256(encoded).hexdigest()


class Package:
    """Open one pinned manifest and validate its layout before allowing asset access."""

    def __init__(self, path, expected):
        """Check the manifest identity, schema, names and layout without trusting directory names."""
        self.path = path
        if path.is_symlink() or not path.is_dir():
            raise ValueError(f"Expected a regular package directory: {path}")
        self.info, encoded = read_json(path / "manifest.json")
        if hashlib.sha256(encoded).hexdigest() != checked_hash(expected):
            raise ValueError(f"Regional manifest digest mismatch: {path}")
        check_manifest(self.info)
        self.content = self.info["content"]
        self.dem = None
        if self.info["kind"] == "analysis":
            dem_fields = {"grid", "epsg", "core", "stored", "encoding", "payload_bytes", "index_sha256",
                          "payload_sha256"}
            if (set(self.content) != dem_fields
                    or not isinstance(self.content["grid"], dict)):
                raise ValueError("Invalid regional DEM content metadata")
            checked_hash(self.content["index_sha256"])
            checked_hash(self.content["payload_sha256"])
            self.check_members(path, {"manifest.json", "index.bin", "blocks.bin"})
            regular(path / "index.bin")
            regular(path / "blocks.bin")
            self.dem = dem.Reader(path, self.content)
            if tuple(self.info["coverage"]) != self.dem.grid.crop(self.dem.core).footprint():
                raise ValueError("Regional DEM coverage disagrees with its grid")
            checked_hash(self.info["provenance"]["source_sha256"])
        else:
            if not self.content or len(self.content) > MAX_FILES:
                raise ValueError("Missing or excessive packaged assets")
            self.check_members(path, {"manifest.json", "assets"})
            assets = path / "assets"
            if assets.is_symlink() or not assets.is_dir():
                raise ValueError(f"Expected an asset directory: {assets}")
            self.check_members(assets, set(self.content))
            seen = set()
            for name, metadata in self.content.items():
                member = regular(assets / checked_name(name))
                if (name.casefold() in seen or not isinstance(metadata, dict) or set(metadata) != {"bytes", "sha256"}
                        or type(metadata["bytes"]) is not int or metadata["bytes"] < 0 or
                        member.stat().st_size != metadata["bytes"]):
                    raise ValueError(f"Invalid packaged asset metadata: {name}")
                checked_hash(metadata["sha256"])
                seen.add(name.casefold())

    @staticmethod
    def check_members(directory, expected):
        """Validate set membership without collecting unbounded unexpected directory entries."""
        found = set()
        for path in directory.iterdir():
            if path.name not in expected:
                raise ValueError(f"Unexpected regional package member: {path}")
            found.add(path.name)
        if found != expected:
            raise ValueError(f"Missing regional package members in {directory}")

    def process_assets(self, output=None):
        """Verify assets while reading and optionally copy them into an unpublished stage."""
        for name, metadata in self.content.items():
            with regular(self.path / "assets" / name).open("rb") as source:
                if output is None:
                    actual = stream_digest(source, expected_size=metadata["bytes"])
                else:
                    with (output / name).open("xb") as target:
                        actual = stream_digest(source, target, metadata["bytes"])
                        sync_file(target)
                if actual != metadata:
                    raise ValueError(f"Packaged asset digest mismatch: {name}")

    def verify(self, source_path=None, audit=False):
        """Read all payloads and optionally compare DEM blocks with a pinned legacy source."""
        if source_path is None:
            if self.dem is None:
                if audit:
                    raise ValueError("A summary audit requires an analysis component")
                self.process_assets()
            else:
                self.dem.verify(audit=audit)
            return
        if self.dem is None:
            raise ValueError("A source grid comparison requires an analysis component")
        with regular(source_path).open("rb") as stream:
            if stream_digest(stream)["sha256"] != self.info["provenance"]["source_sha256"]:
                raise ValueError("Legacy DEM source identity does not match the manifest")
            self.dem.verify(dem.Source(stream), audit)


def base_manifest(args, kind, footprint):
    """Bind immutable component identity, dates, coverage and optional declared provenance."""
    provenance = {}
    if args.metadata is not None:
        provenance, _ = read_json(args.metadata)
        if not isinstance(provenance, dict):
            raise ValueError("Source provenance must be a JSON object")
    info = {"schema": SCHEMA, "usage": USAGE, "region": args.region, "kind": kind, "edition": args.edition,
            "coverage": footprint, "valid_from": args.valid_from, "valid_until": args.valid_until,
            "requires": selections(args.requires, entries=False), "provenance": provenance, "content": {}}
    return check_manifest(info)


def build_dem(args):
    """Convert frozen RKDEM blocks, compare them to the source, and publish one regional component."""
    output = args.output.absolute()
    if output.exists() or output.is_symlink():
        raise FileExistsError(output)
    with regular(args.source).open("rb") as stream, tempfile.TemporaryDirectory(dir=output.parent) as temp:
        staged = Path(temp)
        source = dem.Source(stream)
        core = args.blocks or (source.grid.blocks_for_bounds(args.bounds) if args.bounds else source.grid.rectangle())
        core = dem.checked_rect(core, source.grid.rectangle())
        info = base_manifest(args, "analysis", source.grid.crop(core).footprint())
        original = stream_digest(stream)
        if args.source_sha256 is not None and original["sha256"] != checked_hash(args.source_sha256):
            raise ValueError("Legacy DEM source differs from the requested pin")
        info["provenance"]["source_sha256"] = original["sha256"]
        info["content"] = dem.pack(source, staged, args.encoding, core, args.apron_blocks)
        digest = put_json(staged / "manifest.json", info)
        Package(staged, digest).dem.verify(source)
        if stream_digest(stream) != original:
            raise ValueError("Legacy DEM source changed during compilation")
        publish_dir(staged, output)
    print(digest)


def inspect_dem(args):
    """Read legacy RKDEM grid geometry and map optional geographic bounds without scanning the payload."""
    with regular(args.source).open("rb") as stream:
        grid = dem.Source(stream).grid
    print(json.dumps({"grid": asdict(grid), "epsg": 4979, "bounds": grid.footprint(),
                      "blocks": grid.blocks_for_bounds(args.bounds) if args.bounds else grid.rectangle()}, indent=2))


def build_files(args):
    """Bind byte-exact existing visual, aviation or OSM assets into one independent component."""
    output = args.output.absolute()
    if output.exists() or output.is_symlink():
        raise FileExistsError(output)
    if len(args.file) > MAX_FILES:
        raise ValueError("Too many asset files")
    info = base_manifest(args, args.kind, args.coverage)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        staged = Path(temp)
        assets = staged / "assets"
        assets.mkdir()
        seen = set()
        for binding in args.file:
            name, sep, path = binding.partition("=")
            if not sep or not path:
                raise ValueError("Expected NAME=PATH for an asset")
            checked_name(name)
            if name.casefold() in seen:
                raise ValueError(f"Duplicate asset name: {name}")
            seen.add(name.casefold())
            with regular(Path(path)).open("rb") as source, (assets / name).open("xb") as target:
                info["content"][name] = stream_digest(source, target)
                sync_file(target)
                if stream_digest(source) != info["content"][name]:
                    raise ValueError(f"Asset changed during compilation: {name}")
        sync_dir(assets)
        digest = put_json(staged / "manifest.json", info)
        Package(staged, digest).verify()
        publish_dir(staged, output)
    print(digest)


def build_visual(args):
    """Prepare and verify Rocky visual elevation and relief tile archives from pinned GeoTIFFs."""
    try:
        import regional_visual
    except ImportError as error:
        raise ValueError("Visual preparation requires GDAL Python bindings and NumPy") from error
    output = args.output.absolute()
    if output.exists() or output.is_symlink():
        raise FileExistsError(output)
    if args.elevation_size not in regional_visual.HEIGHT_SIZES or args.relief_size not in regional_visual.RELIEF_SIZES:
        raise ValueError("Elevation tile size must be 33, 65, 129 or 257 and relief tile size must be 128 or 256")
    info = base_manifest(args, "visual", args.bounds)
    sources = {"elevation": args.elevation, "relief": args.relief}
    fingerprints = {}
    for role, name in sources.items():
        with regular(name).open("rb") as stream:
            fingerprints[role] = stream_digest(stream)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        staged = Path(temp)
        assets = staged / "assets"
        assets.mkdir()
        try:
            provenance, layers = regional_visual.prepare(args.elevation, args.relief, assets, args.bounds, args.zoom,
                                                         args.elevation_size, args.relief_size)
        except (RuntimeError, sqlite3.Error) as error:
            raise ValueError(f"Visual tile preparation failed: {error}") from error
        info["provenance"]["tiles"] = provenance
        info["provenance"]["raster_sources"] = fingerprints
        for role, name in sources.items():
            with regular(name).open("rb") as stream:
                if stream_digest(stream) != fingerprints[role]:
                    raise ValueError(f"Visual {role} source changed during compilation")
        put_json(assets / "layers.json", {"map": {"layers": layers}})
        for member in sorted(assets.iterdir()):
            with regular(member).open("rb+") as stream:
                info["content"][member.name] = stream_digest(stream)
                sync_file(stream)
        sync_dir(assets)
        digest = put_json(staged / "manifest.json", info)
        Package(staged, digest).verify()
        publish_dir(staged, output)
    print(digest)


def verify(args):
    """Verify one pinned package and optionally cross-check its original DEM source."""
    package = Package(args.package, args.expect)
    package.verify(args.source, args.audit_summaries)
    print(f"verified {args.expect} {package.info['region']}:{package.info['kind']}")


def extract(args):
    """Verify data during extraction and publish only a complete legacy file or asset directory."""
    package = Package(args.package, args.expect)
    output = args.output.absolute()
    if output.exists() or output.is_symlink():
        raise FileExistsError(output)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        staged = Path(temp)
        if package.dem is None:
            if args.blocks is not None:
                raise ValueError("Block selection requires an analysis component")
            package.process_assets(staged)
            publish_dir(staged, output)
        else:
            temporary_file = staged / "terrain.dem"
            with temporary_file.open("xb") as stream:
                package.dem.extract(stream, args.blocks)
                sync_file(stream)
            os.link(temporary_file, output)
            sync_dir(output.parent)


def bench_dem(args):
    """Measure bounded indexed reads, decode and hash work over a selected block workload."""
    start = time.perf_counter_ns()
    reader = Package(args.package, args.expect).dem
    setup_ns = time.perf_counter_ns() - start
    if reader is None:
        raise ValueError("Block benchmark requires an analysis component")
    selected = dem.checked_rect(args.blocks or reader.stored, reader.stored)
    if not 1 <= args.repeat <= 100:
        raise ValueError("Repeat count must be between 1 and 100")
    totals = []
    with reader.payload_path.open("rb") as stream:
        for _ in range(args.repeat):
            stats = dict(blocks=0, read_bytes=0, decoded_bytes=0, read_ns=0, decode_ns=0, verify_ns=0)
            start = time.perf_counter_ns()
            for x, y in dem.coordinates(selected):
                reader.block(stream, x, y, stats)
            stats["elapsed_ns"] = time.perf_counter_ns() - start
            totals.append(stats)
    result = {"manifest_sha256": args.expect, "encoding": reader.encoding, "blocks": selected,
              "payload_bytes": reader.payload_path.stat().st_size, "index_bytes": len(reader.index),
              "decoded_block_bytes": reader.size, "max_read_bytes": reader.size + dem.MAX_ENCODED_EXTRA,
              "setup_ns": setup_ns, "runs": totals}
    print(json.dumps(result, indent=2))


@contextmanager
def locked_store(path):
    """Serialize updates and release the platform lock automatically after process termination."""
    path.mkdir(parents=True, exist_ok=True)
    packages = path / "packages"
    packages.mkdir(exist_ok=True)
    sync_dir(path.parent)
    sync_dir(path)
    with (path / ".lock").open("a+b") as lock:
        if os.name == "nt":
            import msvcrt
            lock.seek(0)
            msvcrt.locking(lock.fileno(), msvcrt.LK_LOCK, 1)
        else:
            import fcntl
            fcntl.flock(lock.fileno(), fcntl.LOCK_EX)
        yield packages


def install(args):
    """Stage a separate installed copy and make only a complete verified digest-addressed directory visible."""
    with locked_store(args.store) as installed:
        package = Package(args.package, args.expect)
        output = installed / args.expect
        if output.exists():
            Package(output, args.expect).verify()
            print(output)
            return
        with tempfile.TemporaryDirectory(dir=installed) as temp:
            staged = Path(temp)
            if package.dem is None:
                assets = staged / "assets"
                assets.mkdir()
                package.process_assets(assets)
                sync_dir(assets)
            else:
                sizes = {"index.bin": len(package.dem.index), "blocks.bin": package.content["payload_bytes"]}
                for name, size in sizes.items():
                    with regular(package.path / name).open("rb") as source, (staged / name).open("xb") as target:
                        stream_digest(source, target, size)
                        sync_file(target)
            with (staged / "manifest.json").open("xb") as target:
                target.write(read_json(package.path / "manifest.json")[1])
                sync_file(target)
            Package(staged, args.expect).verify()
            publish_dir(staged, output)
        print(output)


def read_state(store):
    """Read one atomic active/previous selection or return a newly initialized state."""
    path = store / "active.json"
    if not path.exists() and not path.is_symlink():
        return {"schema": SCHEMA, "current": {}, "previous": {}}
    state, _ = read_json(path)
    if (not isinstance(state, dict) or set(state) != {"schema", "current", "previous"} or
            type(state["schema"]) is not int or state["schema"] != SCHEMA):
        raise ValueError("Invalid active regional package state")
    check_components(state["current"], entries=True)
    check_components(state["previous"], entries=False)
    return state


def validate_selection(installed, selected):
    """Verify content, declared dependencies, original validity and analysis seams before activation."""
    now = datetime.now(timezone.utc)
    analysis = []
    checked = []
    for name, digest in sorted(selected.items()):
        package = Package(installed / digest, digest)
        info = package.info
        if f'{info["region"]}:{info["kind"]}' != name:
            raise ValueError(f"Installed manifest does not supply {name}")
        eligibility(info, now)
        for dependency, expected in info["requires"].items():
            if selected.get(dependency) != expected:
                raise ValueError(f"{name} requires {dependency}={expected}")
        package.verify()
        checked.append({key: info[key] for key in ("region", "kind", "valid_from", "valid_until")})
        if package.dem is not None:
            # Keep at most two bounded index snapshots in memory during the pair checks.
            for previous in analysis:
                other = Package(installed / previous, previous)
                dem.compatible(package.dem, other.dem, info, other.info)
                del other
            analysis.append(digest)
        del package
    now = datetime.now(timezone.utc)
    for info in checked:
        eligibility(info, now)


def write_state(store, current, previous):
    """Publish a complete validated selection as a single crash-recoverable rename."""
    with tempfile.TemporaryDirectory(dir=store) as temp:
        staged = Path(temp) / "active.json"
        put_json(staged, {"schema": SCHEMA, "current": current, "previous": previous})
        staged.replace(store / "active.json")
        sync_dir(store)


def activate(args):
    """Commit a complete explicit selection and retain the previous active release for rollback."""
    selected = selections(args.package, entries=True)
    with locked_store(args.store) as installed:
        state = read_state(args.store)
        validate_selection(installed, selected)
        if selected != state["current"]:
            write_state(args.store, selected, state["current"])
    print(json.dumps(selected, sort_keys=True))


def rollback(args):
    """Restore the prior set only if its original data and dependent regions are still eligible."""
    with locked_store(args.store) as installed:
        state = read_state(args.store)
        if not state["previous"]:
            raise ValueError("No previous regional package selection")
        validate_selection(installed, state["previous"])
        write_state(args.store, state["previous"], state["current"])
    print(json.dumps(state["previous"], sort_keys=True))


def status(args):
    """Show the selection and optionally verify each active component in isolation."""
    state = read_state(args.store)
    failed = False
    if args.verify:
        state["checks"] = {}
        dependencies = {}
        for name, digest in sorted(state["current"].items()):
            try:
                package = Package(args.store / "packages" / digest, digest)
                if name != f'{package.info["region"]}:{package.info["kind"]}':
                    raise ValueError("Manifest does not supply the active component")
                eligibility(package.info, datetime.now(timezone.utc))
                package.verify()
                state["checks"][name] = "verified"
                dependencies[name] = package.info["requires"]
            except DATA_ERRORS as error:
                state["checks"][name] = str(error)
                failed = True
            finally:
                package = None
        # A component with valid bytes is still unusable if any dependency was withdrawn.
        pending = set(dependencies)
        while pending:
            removed = set()
            for name in sorted(pending):
                for dependency, expected in dependencies[name].items():
                    if (state["current"].get(dependency) != expected or
                            state["checks"].get(dependency) != "verified"):
                        state["checks"][name] = f"Unavailable dependency: {dependency}"
                        removed.add(name)
                        failed = True
                        break
            if not removed:
                break
            pending -= removed
    print(json.dumps(state, indent=2, sort_keys=True))
    return int(failed)


def add_metadata(parser):
    """Share release metadata flags between builders."""
    parser.add_argument("--region", required=True, help="Stable regional ID in lowercase")
    parser.add_argument("--edition", required=True, help="Frozen source or component edition")
    parser.add_argument("--valid-from", help="Original UTC start, inclusive")
    parser.add_argument("--valid-until", help="Original UTC expiry, exclusive")
    parser.add_argument("--requires", action="append", default=[], metavar="REGION:KIND=SHA")
    parser.add_argument("--metadata", type=Path, help="Source provenance JSON object")


def add_pin(parser):
    """Require an out-of-band manifest pin for every direct package read."""
    parser.add_argument("package", type=Path)
    parser.add_argument("--expect", required=True, metavar="SHA256", help="Trusted manifest SHA-256")


def add_blocks(parser):
    """Expose the half-open registered block window accepted by block-oriented commands."""
    parser.add_argument("--blocks", nargs=4, type=int, metavar=("X0", "Y0", "X1", "Y1"),
                        help="Zero-based source blocks with exclusive upper bounds")


def add_bounds(parser):
    """Accept an optional WGS84 selection fully contained in the legacy source grid."""
    parser.add_argument("--bounds", nargs=4, type=float, metavar=("WEST", "SOUTH", "EAST", "NORTH"))


def main(argv=None):
    """Dispatch offline prototype commands and report data failures without partial publication."""
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    native = commands.add_parser("build-dem", help=build_dem.__doc__)
    native.add_argument("source", type=Path)
    native.add_argument("output", type=Path)
    options = native.add_mutually_exclusive_group()
    add_blocks(options)
    add_bounds(options)
    native.add_argument("--apron-blocks", type=int, default=1)
    native.add_argument("--encoding", choices=dem.ENCODINGS, default="raw")
    native.add_argument("--source-sha256")
    add_metadata(native)
    native.set_defaults(handler=build_dem)
    inspect = commands.add_parser("inspect-dem", help=inspect_dem.__doc__)
    inspect.add_argument("source", type=Path)
    add_bounds(inspect)
    inspect.set_defaults(handler=inspect_dem)
    assets = commands.add_parser("build-files", help=build_files.__doc__)
    assets.add_argument("output", type=Path)
    assets.add_argument("--kind", choices=FILE_KINDS, required=True)
    assets.add_argument("--coverage", nargs=4, type=float, required=True, metavar=("WEST", "SOUTH", "EAST", "NORTH"))
    assets.add_argument("--file", action="append", required=True, metavar="NAME=PATH")
    add_metadata(assets)
    assets.set_defaults(handler=build_files)
    visual = commands.add_parser("build-visual", help=build_visual.__doc__)
    visual.add_argument("output", type=Path)
    visual.add_argument("--elevation", type=Path, required=True, help="Self-contained EPSG:4979 Float32 GeoTIFF")
    visual.add_argument("--relief", type=Path, required=True, help="Self-contained synthetic-relief-v1 GeoTIFF")
    visual.add_argument("--bounds", nargs=4, type=float, required=True, metavar=("WEST", "SOUTH", "EAST", "NORTH"))
    visual.add_argument("--zoom", nargs=2, type=int, required=True, metavar=("LOW", "HIGH"))
    visual.add_argument("--elevation-size", type=int, default=129)
    visual.add_argument("--relief-size", type=int, default=128)
    add_metadata(visual)
    visual.set_defaults(handler=build_visual)
    check = commands.add_parser("verify", help=verify.__doc__)
    add_pin(check)
    check.add_argument("--source", type=Path, help="Also compare every DEM block against this legacy RKDEM file")
    check.add_argument("--audit-summaries", action="store_true",
                       help="Independently recompute native extrema and provenance summaries from decoded posts")
    check.set_defaults(handler=verify)
    unpack = commands.add_parser("extract", help=extract.__doc__)
    add_pin(unpack)
    unpack.add_argument("output", type=Path)
    add_blocks(unpack)
    unpack.set_defaults(handler=extract)
    bench = commands.add_parser("bench-dem", help=bench_dem.__doc__)
    add_pin(bench)
    add_blocks(bench)
    bench.add_argument("--repeat", type=int, default=1)
    bench.set_defaults(handler=bench_dem)
    stage = commands.add_parser("install", help=install.__doc__)
    stage.add_argument("store", type=Path)
    add_pin(stage)
    stage.set_defaults(handler=install)
    select = commands.add_parser("activate", help=activate.__doc__)
    select.add_argument("store", type=Path)
    select.add_argument("--package", action="append", required=True, metavar="REGION:KIND=SHA")
    select.set_defaults(handler=activate)
    prior = commands.add_parser("rollback", help=rollback.__doc__)
    prior.add_argument("store", type=Path)
    prior.set_defaults(handler=rollback)
    listing = commands.add_parser("status", help=status.__doc__)
    listing.add_argument("store", type=Path)
    listing.add_argument("--verify", action="store_true")
    listing.set_defaults(handler=status)
    args = parser.parse_args(argv)
    try:
        return args.handler(args) or 0
    except DATA_ERRORS as error:
        print(f"regional-package: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
