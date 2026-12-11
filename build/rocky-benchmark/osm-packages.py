#!/usr/bin/env python3
"""Build independently installable OSM vector packages and activate a local selection for Rocky."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import tempfile


PLANET = "https://download.versatiles.org/osm-vector/osm-vector.versatiles"
MERCATOR_LIMIT = 85.0511287798066
WORLD = (-180.0, -MERCATOR_LIMIT, 180.0, MERCATOR_LIMIT)
OSM = {"text": "© OpenStreetMap contributors", "href": "https://www.openstreetmap.org/copyright"}
GEM = {"text": "This dataset is produced by Google",
       "href": "https://developers.google.com/earth-engine/datasets/catalog/projects_climate-and-sustainability_assets_gem-15_v1_1"}


def digest(path):
    """Hashes a package in bounded chunks without loading the archive into RAM."""
    hasher = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            hasher.update(chunk)
    return hasher.hexdigest()


def edition(source):
    """Identifies a planet snapshot so intersecting extracts can safely share complete tiles."""
    if source.startswith("https://"):
        etag = subprocess.check_output(["curl", "--fail", "--silent", "--show-error", "--head", "--location",
                                        "--max-time", "30", "--output", os.devnull, "--write-out", "%header{etag}",
                                        source], text=True).strip()
        if not etag or etag.startswith("W/"):
            raise ValueError("A remote source needs a strong ETag. Use a frozen local snapshot instead.")
        return etag
    return digest(Path(source))


def coverage(bounds, low, high):
    """Computes inclusive XYZ tile rectangles for a non-wrapping WGS84 extraction window."""
    west, south, east, north = bounds
    if not (-180 <= west < east <= 180 and -MERCATOR_LIMIT <= south < north <= MERCATOR_LIMIT):
        raise ValueError("Expected west south east north within Web Mercator coverage")
    if not 0 <= low <= high <= 14:
        raise ValueError("Shortbread zooms range from 0 to 14")
    rows = []
    for z in range(low, high + 1):
        n = 1 << z
        top, bottom = [(1 - math.asinh(math.tan(math.radians(lat))) / math.pi) * n / 2 for lat in (north, south)]
        row = (math.floor((west + 180) * n / 360), math.floor(top),
               math.ceil((east + 180) * n / 360) - 1, math.ceil(bottom) - 1)
        rows.append([z, *(max(0, min(n - 1, i)) for i in row)])
    return rows


def build(args):
    """Extracts a coherent set of whole tiles and atomically publishes an immutable package directory."""
    if not re.fullmatch(r"[a-z0-9][a-z0-9-]{0,62}", args.id):
        raise ValueError("Invalid package ID")
    rows = coverage(args.bounds, *args.zoom)
    if args.scope == "world" and (tuple(args.bounds) != WORLD or args.zoom[0] != 0):
        raise ValueError("The world overview must cover the globe starting at zoom 0")
    revision = edition(args.source)
    parent = args.output.resolve() / args.id
    parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=parent) as tmp:
        stage = Path(tmp) / "pack"
        stage.mkdir()
        archive = stage / "map.mbtiles"
        subprocess.run([args.versatiles, "convert", "--min-zoom", str(args.zoom[0]), "--max-zoom", str(args.zoom[1]),
                        "--bbox=" + ",".join(map(str, args.bounds)), args.source, str(archive)], check=True)
        if edition(args.source) != revision:
            raise ValueError("The source changed during extraction. Retry against a single snapshot.")
        with sqlite3.connect(archive.as_uri() + "?mode=ro", uri=True) as db:
            meta = dict(db.execute("SELECT name, value FROM metadata"))
            if meta.get("format") != "pbf" or meta.get("tile_schema") != "shortbread@1.1":
                raise ValueError("Expected Shortbread 1.1 MVT in MBTiles")
            if db.execute("PRAGMA quick_check").fetchone() != ("ok",):
                raise ValueError("Invalid SQLite archive")
        sha = digest(archive)
        info = {"schema": 1, "id": args.id, "scope": args.scope, "component": "osm-basemap", "edition": revision,
                "source": args.source, "tile_schema": meta["tile_schema"], "bounds": args.bounds, "coverage": rows,
                "bytes": archive.stat().st_size, "sha256": sha, "attribution": OSM,
                "license": "https://opendatacommons.org/licenses/odbl/1-0/"}
        payload = json.dumps(info, indent=2, sort_keys=True) + "\n"
        (stage / "package.json").write_text(payload, encoding="utf-8")
        dest = parent / hashlib.sha256(payload.encode()).hexdigest()
        try:
            stage.rename(dest)
        except OSError:
            if not dest.is_dir() or (dest / "package.json").read_text(encoding="utf-8") != payload or (
                    digest(dest / "map.mbtiles") != sha):
                raise
        print(dest)


def basemap(packages, maximum):
    """Builds one styled source whose archive selection resolves overlapping whole tiles exactly once."""
    paint = []
    for name, layer, kind, color, zoom, criteria in (
        ("sea", "ocean", "fill", "#91bfd1", 0, None),
        ("wood", "land", "fill", "#b1c59c", 7, ("kind", "forest")),
        ("lakes", "water_polygons", "fill", "#91bfd1", 4, None),
        ("rivers", "water_lines", "line", "#5899b1", 8, None),
        ("roads", "streets", "line", "#ba9572", 5, None),
        ("rail", "streets", "line", "#8d8984", 8, ("rail", True)),
        ("borders", "boundaries", "line", "#77717b", 2, ("admin_level", 2)),
    ):
        entry = {"id": name, "source": "osm", "source-layer": layer, "type": kind, "minzoom": zoom,
                 "paint": {f"{kind}-color": color}}
        if criteria:
            entry["filter"] = ["==", ["get", criteria[0]], criteria[1]]
        if kind == "line":
            entry["paint"]["line-width"] = 1.1
        paint.append(entry)
    return {"type": "StyledFeature", "name": "OpenStreetMap", "attribution": OSM, "prefetch": True,
            "sourceBindings": {"osm": {"type": "VectorMBTiles", "archives": packages}},
            "style": {"version": 8, "sources": {"osm": {"type": "vector", "maxzoom": maximum,
                                                       "attribution": OSM["text"]}}, "layers": paint}}


def activate(args):
    """Verifies the selected packages and atomically replaces a map, preserving the previous map on failure."""
    output = args.output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    selected = {}
    editions = set()
    maximum = 0
    for path in args.package:
        path = path.resolve()
        info = json.loads((path / "package.json").read_text(encoding="utf-8"))
        archive = path / "map.mbtiles"
        rows = info["coverage"]
        if (info["schema"] != 1 or info["component"] != "osm-basemap" or info["tile_schema"] != "shortbread@1.1"
                or info["id"] in selected or digest(archive) != info["sha256"]
                or rows != coverage(info["bounds"], rows[0][0], rows[-1][0])):
            raise ValueError(f"Incompatible, corrupt or duplicate package: {path}")
        editions.add(info["edition"])
        maximum = max(maximum, rows[-1][0])
        selected[info["id"]] = (info, {"uri": os.path.relpath(archive, output.parent), "coverage": rows})
    world = [p for p, _ in selected.values() if p["scope"] == "world"]
    if len(editions) != 1 or len(world) != 1 or tuple(world[0]["bounds"]) != WORLD or world[0]["coverage"][0][0] != 0:
        raise ValueError("Select exactly one global overview and packages from the same planet edition")
    archives = [selected[key][1] for key in sorted(selected)]
    layers = [basemap(archives, maximum)]
    if args.regional_dem:
        dem = args.regional_dem.resolve(strict=True)
        layers.append({"type": "GDALElevation", "uri": os.path.relpath(dem, output.parent),
                       "maxDataLevel": 10, "attribution": GEM})
    if args.overlay:
        base = args.overlay.resolve()
        config = json.loads(base.read_text(encoding="utf-8"))
        for layer in config["map"]["layers"]:
            if layer["type"] == "GDALElevation":
                bindings = [layer]
            elif layer["name"] == "openAIP":
                bindings = layer["sourceBindings"].values()
            else:
                raise ValueError("Expected the openAIP/GEM benchmark overlay map")
            for binding in bindings:
                asset = (base.parent / binding["uri"]).resolve(strict=True)
                binding["uri"] = os.path.relpath(asset, output.parent)
            layers.append(layer)
    config = {"map": {"name": "OSM | " + ", ".join(sorted(selected)), "layers": layers},
              "terrain": {"lighting": True, "backgroundColor": "#dfd7bd"}}
    with tempfile.NamedTemporaryFile(dir=output.parent, delete=False, mode="w", encoding="utf-8") as temp:
        scratch = Path(temp.name)
        try:
            json.dump(config, temp, indent=2)
            temp.write("\n")
            temp.close()
            os.replace(scratch, output)
        finally:
            scratch.unlink(missing_ok=True)


def main():
    """Dispatches versioned package creation or offline activation of an explicit local selection."""
    cli = argparse.ArgumentParser(description=__doc__)
    commands = cli.add_subparsers(dest="command", required=True)
    pack = commands.add_parser("build")
    pack.add_argument("--source", default=PLANET)
    pack.add_argument("--versatiles", default="versatiles")
    pack.add_argument("--id", required=True)
    pack.add_argument("--scope", choices=("world", "country", "region"), required=True)
    pack.add_argument("--bounds", type=float, nargs=4, default=WORLD, metavar=("WEST", "SOUTH", "EAST", "NORTH"))
    pack.add_argument("--zoom", type=int, nargs=2, required=True, metavar=("MIN", "MAX"))
    pack.add_argument("--output", type=Path, required=True)
    select = commands.add_parser("activate")
    select.add_argument("--package", type=Path, action="append", required=True)
    select.add_argument("--overlay", type=Path, help="Existing offline openAIP benchmark map")
    select.add_argument("--regional-dem", type=Path)
    select.add_argument("--output", type=Path, required=True)
    args = cli.parse_args()
    (build if args.command == "build" else activate)(args)


if __name__ == "__main__":
    main()
