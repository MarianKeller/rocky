# /// script
# requires-python = ">=3.11"
# dependencies = ["pillow==12.1.1", "shapely==2.1.2"]
# ///
"""Prepare a static startup chart for the native portrait replay from its installed chart sources."""

import argparse
from contextlib import closing
import hashlib
import io
import json
import math
import os
from pathlib import Path
import sqlite3
import struct
import tempfile

from PIL import Image, ImageDraw, ImageFont
from shapely import make_valid
from shapely.geometry import LineString, box, shape
from shapely.ops import substring, transform


WIDTH, HEIGHT = 1200, 960
HEADER, FOOTER = 128, 96
GROUND_HEIGHT = 15_000.0
RADIUS = 6378137.0
WORLD = math.tau * RADIUS
ZOOM, TILE = 12, 512
PAPER, INK = "#f4f1e7", "#172832"


def first_position(workload):
    """Match valleyPosition(track, 0) and the stationary first pose of both panel workloads."""
    track = workload["tracks"][0]
    lon, lat = track["longitude"], track["latitude"]
    axis, radius = track["axis_deg"], track["cross_radius_m"]
    if not (-179 < lon < 179 and -80 < lat < 80 and 0 <= axis < 360 and 50 <= radius <= 10000):
        raise ValueError("Invalid opening track position")
    yaw, phi = math.radians(axis), math.radians(lat)
    return (track["id"], lon - radius * math.cos(yaw) / (111320.0 * math.cos(phi)),
            lat + radius * math.sin(yaw) / 111170)


def mercator(lon, lat):
    """Project WGS84 positions to east and north in spherical Web Mercator metres."""
    return RADIUS * math.radians(lon), RADIUS * math.asinh(math.tan(math.radians(lat)))


def basemap(path, west, north, metres_per_pixel, relief_cells):
    """Resample the exact first chart rectangle, rejecting holes in the requested z12 relief and its filter apron."""
    tile_span = WORLD / (1 << ZOOM)
    x, y = (west + WORLD / 2) / tile_span, (WORLD / 2 - north) / tile_span
    right, bottom = x + WIDTH * metres_per_pixel / tile_span, y + HEIGHT * metres_per_pixel / tile_span
    apron = 2 / TILE
    left_cell, top_cell = math.floor(x - apron), math.floor(y - apron)
    last_col, last_row = math.floor(right + apron), math.floor(bottom + apron)
    mosaic = Image.new("RGB", ((last_col - left_cell + 1) * TILE, (last_row - top_cell + 1) * TILE))
    inventory = []
    with closing(sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True)) as db:
        for col in range(left_cell, last_col + 1):
            for row in range(top_cell, last_row + 1):
                cell = db.execute("SELECT tile_data FROM tiles WHERE zoom_level=? AND tile_column=? AND tile_row=?",
                                  (ZOOM, col, (1 << ZOOM) - 1 - row)).fetchone()
                if cell is None or (col, row) not in relief_cells:
                    raise ValueError(f"Missing startup relief tile {ZOOM}/{col}/{row}")
                with Image.open(io.BytesIO(cell[0])) as tile:
                    if tile.format != "PNG" or tile.size != (TILE, TILE):
                        raise ValueError(f"Unexpected startup relief tile layout {ZOOM}/{col}/{row}")
                    if tile.convert("RGBA").getchannel("A").getextrema() != (255, 255):
                        raise ValueError(f"Partial startup relief tile {ZOOM}/{col}/{row}")
                    mosaic.paste(tile.convert("RGB"), ((col - left_cell) * TILE, (row - top_cell) * TILE))
                inventory.append({"xyz": [ZOOM, col, row], "sha256": hashlib.sha256(cell[0]).hexdigest()})
    scale = metres_per_pixel * TILE / tile_span
    affine = (scale, 0, (x - left_cell) * TILE, 0, scale, (y - top_cell) * TILE)
    return mosaic.transform((WIDTH, HEIGHT), Image.Transform.AFFINE, affine, Image.Resampling.BICUBIC), inventory


def geometry_parts(geometry, kind):
    """Iterate matching atomic geometries, including polygons repaired into multiple parts."""
    if geometry.is_empty:
        return
    if geometry.geom_type == kind:
        yield geometry
    for sub in getattr(geometry, "geoms", ()):
        yield from geometry_parts(sub, kind)


def font_at_cap(path, cap):
    """Choose the B612 raster size by actual capital height in native pixels."""
    pixels = cap
    while True:
        font = ImageFont.truetype(path, pixels)
        _, top, _, bottom = font.getbbox("H")
        if bottom - top >= cap:
            return font
        pixels += 1


def draw_airspace(image, geometry, viewport, properties):
    """Draw the true source boundaries and restriction hatching while retaining polygon holes."""
    polygons = list(geometry_parts(geometry, "Polygon"))
    restricted = properties.get("restricted", False)
    ink = "#9c172d" if restricted or properties.get("airspaceType") == 4 else "#125080"
    if restricted:
        mask = Image.new("1", image.size)
        for polygon in polygons:
            for visible in geometry_parts(polygon.intersection(viewport), "Polygon"):
                ImageDraw.Draw(mask).polygon(visible.exterior.coords, fill=1)
                for hole in visible.interiors:
                    ImageDraw.Draw(mask).polygon(hole.coords, fill=0)
        outside_hatch = Image.new("1", image.size, 1)
        for x in range(0, WIDTH + HEIGHT, 42):
            ImageDraw.Draw(outside_hatch).line((x, 0, x - HEIGHT, HEIGHT), fill=0, width=2)
        mask.paste(0, mask=outside_hatch)
        image.paste("#b23548", mask=mask)
    draw = ImageDraw.Draw(image)
    segments = []
    for polygon in polygons:
        segments.extend(geometry_parts(polygon.boundary.intersection(viewport), "LineString"))
    dashes = properties.get("dash")
    for line in segments:
        if dashes and len(dashes) == 2 and min(dashes) > 0:
            on, off = (max(5, round(value * 3.25)) for value in dashes)
            strokes = (substring(line, start, min(start + on, line.length))
                       for start in range(0, math.ceil(line.length), on + off))
        else:
            strokes = (line,)
        for stroke in strokes:
            draw.line(stroke.coords, fill=PAPER, width=7, joint="curve")
            draw.line(stroke.coords, fill=ink, width=3, joint="curve")
    return ink, bool(segments)


def draw_point(draw, x, y, properties, font):
    """Use distinct trial symbols for airfields, closed/glider sites, reporting points and hazards."""
    symbol = properties["symbol"]
    ink = "#721b5c" if properties["layer"] != "Obstacles" else "#99253a"
    ring = (x - 13, y - 13, x + 13, y + 13)
    if symbol in ("compulsory", "on request", "turbine", "obstacle"):
        triangle = ((x, y - 13), (x - 13, y + 11), (x + 13, y + 11))
        draw.polygon(triangle, fill=ink if symbol == "compulsory" else PAPER, outline=ink, width=3)
        if symbol in ("turbine", "obstacle"):
            draw.line((x, y - 4, x, y + 17), fill=ink, width=3)
    elif symbol == "heliport":
        draw.rectangle(ring, fill=PAPER, outline=ink, width=3)
        draw.text((x, y), "H", font=font, fill=ink, anchor="mm")
    else:
        draw.ellipse(ring, fill=PAPER, outline=ink, width=3)
        if symbol == "closed":
            draw.line((x - 8, y - 8, x + 8, y + 8), fill=ink, width=3)
            draw.line((x + 8, y - 8, x - 8, y + 8), fill=ink, width=3)
        elif symbol == "glider":
            draw.line((x - 8, y + 4, x, y - 6, x + 8, y + 4), fill=ink, width=3)
        elif "primaryRunway" in properties:
            axis = math.radians(properties["primaryRunway"]["axis"])
            dx, dy = 10 * math.sin(axis), 10 * math.cos(axis)
            draw.line((x - dx, y + dy, x + dx, y - dy), fill=ink, width=3)
        else:
            draw.ellipse((x - 2, y - 2, x + 2, y + 2), fill=ink)
    return ink


def place_label(draw, lines, fonts, x, y, ink, occupied, leaders, leader=False):
    """Place a whole label or leave its omission traceable without drawing misleading partial numerals."""
    sizes = [draw.textbbox((0, 0), line, font=font, anchor="lt") for line, font in zip(lines, fonts)]
    width = max(s[2] for s in sizes) + 22
    height = sum(s[3] + 8 for s in sizes) + 10
    candidates = [(x + 20, y - height / 2), (x - width - 20, y - height / 2),
                  (x - width / 2, y + 20), (x - width / 2, y - height - 20)]
    if leader:
        # Try displaced placements for crowded airspaces. Keep a leader to the interior of the source area.
        candidates.append((x - width / 2, y - height / 2))
        for distance in (100, 175, 250, 325):
            for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (-1, 1), (1, -1), (-1, -1)):
                candidates.append((x + dx * distance - width / 2, y + dy * distance - height / 2))
    for left, top in candidates:
        right, bottom = left + width, top + height
        if not (8 <= left < right <= WIDTH - 8 and 8 <= top < bottom <= HEIGHT - 8):
            continue
        if any(left < a2 and right > a1 and top < b2 and bottom > b1 for a1, b1, a2, b2 in occupied):
            continue
        if any(line.intersects(box(left, top, right, bottom)) for line in leaders):
            continue
        if leader:
            near = (min(max(x, left), right), min(max(y, top), bottom))
            line = LineString(((x, y), near))
            if line.length and any(line.intersects(box(*p)) for p in occupied):
                continue
            leaders.append(line)
            draw.line(((x, y), near), fill=PAPER, width=5)
            draw.line(((x, y), near), fill=ink, width=2)
            draw.ellipse((x - 3, y - 3, x + 3, y + 3), fill=ink)
        occupied.append((left, top, right, bottom))
        draw.rectangle((left, top, right, bottom), fill=PAPER, outline=ink, width=2)
        baseline = top + 8
        for line, font, size in zip(lines, fonts, sizes):
            draw.text((left + 11, baseline), line, fill=ink, font=font, anchor="lt")
            baseline += size[3] + 8
        return True
    return False


def airspace_limits(properties):
    """Use the declared vertical units and retain reference, special-use identifier and unknown limits."""
    kind, name = properties.get("airspaceType"), properties["name"]
    use = {1: "R", 2: "DGR", 3: "P", 4: "CTR", 5: "TMZ", 6: "RMZ", 8: "TRA", 9: "TSA",
           13: "ATZ", 21: "GLD", 25: "MTA", 28: "SPORT", 32: "VFR"}.get(kind, "")
    code = name.split()[0]
    if properties.get("restricted") and len(code) <= 9 and any(c.isdigit() for c in code):
        use = code
    classification = properties.get("icaoClass")
    label = name.split("  [", 1)[0].strip()
    if use and not label.startswith(use):
        label = f"{use} {label}"
    if isinstance(classification, int) and classification in range(7):
        label += f" [{chr(65 + classification)}]"
    upper, lower = (properties.get("details", []) + ["?", "?"])[:2]
    return (label, upper.removesuffix(" ft AMSL"), lower.removesuffix(" ft AMSL"))


def add_aviation(image, features, west, north, metres_per_pixel, font_path):
    """Add source features at the opening scale, retaining visible IDs and any masked or omitted content."""
    viewport = box(0, 0, WIDTH, HEIGHT)
    map_area = box(8, HEADER + 8, WIDTH - 8, HEIGHT - FOOTER - 8)
    east, south = west + WIDTH * metres_per_pixel, north - HEIGHT * metres_per_pixel
    geographic = box(math.degrees(west / RADIUS), math.degrees(math.atan(math.sinh(south / RADIUS))),
                     math.degrees(east / RADIUS), math.degrees(math.atan(math.sinh(north / RADIUS))))
    zoom = math.log2(WORLD / (256 * metres_per_pixel))

    def project(lon, lat, _=None):
        """Use the same metric scale as the base raster for each vertex."""
        x, y = mercator(lon, lat)
        return (x - west) / metres_per_pixel, (north - y) / metres_per_pixel

    points, airspaces, inventory = [], [], []
    for source_index, feature in features:
        properties = feature["properties"]
        if zoom + 0.25 < properties.get("minZoom", 0):
            continue
        original = shape(feature["geometry"])
        if original.is_empty or not box(*original.bounds).intersects(geographic):
            continue
        geometry = transform(project, original)
        geometry = geometry if geometry.is_valid else make_valid(geometry)
        visible = geometry.intersection(viewport)
        if visible.is_empty:
            continue
        entry = {"source": source_index, "id": feature["id"], "name": properties["name"],
                 "symbol": properties["symbol"], "label": False, "mark": False}
        inventory.append(entry)
        if properties["symbol"] == "airspace":
            limits = airspace_limits(properties)
            kind = properties.get("airspaceType")
            context = kind in (10, 33) or (kind == 0 and properties.get("icaoClass") == 4) or (
                kind not in (5, 6) and limits[2].startswith("FL"))
            entry.update(context_only=context, limits=limits[1:])
            if not context:
                ink, entry["mark"] = draw_airspace(image, geometry, viewport, properties)
                inner = visible.intersection(map_area)
                if not inner.is_empty:
                    priority = {4: 2, 0: 3, 5: 4, 6: 4, 8: 5}.get(kind, 6)
                    airspaces.append((1 if properties.get("restricted") else priority,
                                      inner.representative_point(), limits, ink, entry))
        else:
            for point in geometry_parts(visible, "Point"):
                points.append((properties.get("priority", 25), point, properties, entry))

    draw = ImageDraw.Draw(image)
    occupied = [(0, 0, WIDTH, HEADER), (0, HEIGHT - FOOTER, WIDTH, HEIGHT)]
    leaders = []
    cap20, cap24, designator, heliport = (font_at_cap(font_path, value) for value in (39, 47, 26, 17))
    labels = []
    for priority, point, properties, entry in sorted(points, key=lambda item: (item[0], str(item[3]["id"]))):
        x, y = point.x, point.y
        core = (x - 15, y - 15, x + 15, y + 15)
        if not viewport.covers(box(*core)) or any(box(*core).intersects(box(*p)) for p in occupied):
            continue
        occupied.append(core)
        ink = draw_point(draw, x, y, properties, heliport)
        labels.append((priority, (entry["name"],), (cap24 if priority == 0 else cap20,), x, y, ink, entry))
        entry["mark"] = True
    for priority, point, limits, ink, entry in airspaces:
        labels.append((priority, limits, (designator, cap24, cap24), point.x, point.y, ink, entry))
    for _, lines, fonts, x, y, ink, entry in sorted(labels, key=lambda item: (item[0], str(item[-1]["id"]))):
        entry["label"] |= place_label(draw, lines, fonts, x, y, ink, occupied, leaders, entry["symbol"] == "airspace")
    return inventory


def draw_status(image, font_path, dates, partial):
    """Keep degraded-state, scale and source cues below the Qt sheet and above the Qt failure mask."""
    draw = ImageDraw.Draw(image)
    title, detail, small = (font_at_cap(font_path, value) for value in (45, 28, 17))
    draw.rectangle((0, 0, WIDTH, HEADER), fill="#1a2631")
    draw.text((18, 35), "SIM TERRAIN UNAVAILABLE", font=title, fill="#ffe4e4", anchor="lm")
    draw.text((18, 83), "STATIC CHART / POSITION AND GLIDE UNAVAILABLE", font=detail, fill=PAPER, anchor="lm")
    draw.polygon(((WIDTH - 62, 16), (WIDTH - 49, 47), (WIDTH - 75, 47)), fill=PAPER)
    draw.text((WIDTH - 40, 35), "N", font=detail, fill=PAPER, anchor="lm")
    status = "ACTIVATION UNKNOWN / PLAIN HEIGHTS FT AMSL"
    if partial:
        status += " / LABELS OMITTED"
    draw.text((18, 112), status, font=small, fill=PAPER, anchor="lm")
    edition = dates[0] if len(dates) == 1 else "various editions"
    draw.text((WIDTH - 18, 112), "OSM / openAIP " + edition, font=small, fill=PAPER, anchor="rm")
    x, y = WIDTH - 148, 88
    end = x + round(2000 * HEIGHT / GROUND_HEIGHT)
    draw.line((x, y - 6, x, y, end, y, end, y - 6), fill=PAPER, width=2)
    draw.text(((x + end) / 2, y - 7), "2 km", font=small, fill=PAPER, anchor="mb")


def checksum(data):
    """Match the supervisor's FNV-1a checksum for accidental corruption and configuration mismatch."""
    result = 14695981039346656037
    for byte in data:
        result = ((result ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return result


def identity(path):
    """Record the complete input identity for preparation and deployment review."""
    with path.open("rb") as stream:
        return {"file": path.name, "sha256": hashlib.file_digest(stream, "sha256").hexdigest()}


def publish(args, image, config, workload, report):
    """Publish complete review data and the runtime artifact together, exposing the artifact last."""
    payload = image.tobytes("raw", "BGRX")
    header = struct.pack("<8sIIQQQ", b"RKYCHRT1", WIDTH, HEIGHT, checksum(payload), checksum(config), checksum(workload))
    data = header + payload
    report["artifact_sha256"] = hashlib.sha256(data).hexdigest()
    paths = (args.output, args.output.with_suffix(".manifest.json"), args.output.with_suffix(".png"))
    if any(path.exists() for path in paths):
        raise FileExistsError("Use a fresh startup chart output path")
    with tempfile.TemporaryDirectory(dir=args.output.parent, prefix=".startup-") as directory:
        raster, manifest, preview = (Path(directory) / path.name for path in paths)
        raster.write_bytes(data)
        manifest.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        image.save(preview)
        written = []
        try:
            for source, target in ((manifest, paths[1]), (preview, paths[2]), (raster, paths[0])):
                os.link(source, target)
                written.append(target)
        except OSError:
            for target in written:
                target.unlink()
            raise


def verify(args, config, config_data, workload_data):
    """Enforce the complete preparation manifest against the staged chart, workload, font and source files."""
    report = json.loads(args.output.with_suffix(".manifest.json").read_bytes())
    asset = args.output.read_bytes()
    header = struct.pack("<8sIIQQQ", b"RKYCHRT1", WIDTH, HEIGHT, checksum(asset[40:]),
                         checksum(config_data), checksum(workload_data))
    if (len(asset) != len(header) + WIDTH * HEIGHT * 4 or asset[:len(header)] != header or
            report["artifact_sha256"] != hashlib.sha256(asset).hexdigest()):
        raise ValueError("Startup chart bytes or configuration identity differ from the manifest")
    layer, = config["map"]["layers"]
    files = {"chart": args.chart, "workload": args.workload, "font": args.font,
             "basemap": args.chart.parent / layer["uri"]}
    for key, path in files.items():
        if report[key] != identity(path):
            raise ValueError(f"Different installed {key} for {args.output}")
    expected = [identity(args.chart.parent / source["uri"]) for source in config["planFeatures"]]
    verified = [{"file": source["file"], "sha256": source["sha256"]} for source in report["aviation_sources"]]
    if expected != verified:
        raise ValueError(f"Different installed aviation sources for {args.output}")
    print(f"Verified {args.output} against all installed inputs")


def main():
    """Prepare a fresh artifact and a review manifest using only local chart and replay inputs."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--chart", type=Path, required=True)
    parser.add_argument("--workload", type=Path, required=True)
    parser.add_argument("--font", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--verify", action="store_true", help="Validate the installed asset and all declared inputs")
    args = parser.parse_args()
    if args.output.suffix != ".rkchart":
        parser.error("--output must end in .rkchart")
    config_data, workload_data = args.chart.read_bytes(), args.workload.read_bytes()
    if len(config_data) > 2 * 1024 * 1024 or len(workload_data) > 65536:
        parser.error("Configuration input exceeds the supervisor's startup limit")
    config, workload = json.loads(config_data), json.loads(workload_data)
    if args.verify:
        verify(args, config, config_data, workload_data)
        return
    layer, = config["map"]["layers"]
    relief = config["chartRelief"]
    if layer["type"] != "MBTilesImage" or layer.get("format") != "png" or relief["zoom"] != ZOOM:
        parser.error("Expected a single z12 PNG relief chart")
    track, lon, lat = first_position(workload)
    centre_x, centre_y = mercator(lon, lat)
    metres_per_pixel = GROUND_HEIGHT / (HEIGHT * math.cos(math.radians(lat)))
    west, north = centre_x - WIDTH * metres_per_pixel / 2, centre_y + HEIGHT * metres_per_pixel / 2
    base = args.chart.parent / layer["uri"]
    image, tiles = basemap(base, west, north, metres_per_pixel, {tuple(cell) for cell in relief["cells"]})
    dates, features, sources = set(), [], []
    for index, source in enumerate(config["planFeatures"]):
        path = args.chart.parent / source["uri"]
        data = path.read_bytes()
        document = json.loads(data)
        if document["type"] != "FeatureCollection":
            parser.error("Expected a GeoJSON FeatureCollection")
        snapshot = document["source"]
        dates.add(snapshot["downloaded_utc"][:10])
        sources.append({"file": path.name, "sha256": hashlib.sha256(data).hexdigest(), "source": snapshot})
        features.extend((index, feature) for feature in document["features"])
    if not features:
        parser.error("No aviation features in the startup chart sources")
    inventory = add_aviation(image, features, west, north, metres_per_pixel, args.font)
    if not any(item["mark"] and item["symbol"] != "airspace" for item in inventory):
        parser.error("No aviation point symbols visible in the startup viewport")
    partial = any(not item.get("context_only") and not item["label"] for item in inventory)
    draw_status(image, args.font, sorted(dates), partial)
    report = {"track": track, "centre": [lon, lat], "crs": "EPSG:3857", "ground_height_m": GROUND_HEIGHT,
              "bounds_3857": [west, north - HEIGHT * metres_per_pixel, west + WIDTH * metres_per_pixel, north],
              "chart": {"file": args.chart.name, "sha256": hashlib.sha256(config_data).hexdigest()},
              "workload": {"file": args.workload.name, "sha256": hashlib.sha256(workload_data).hexdigest()},
              "font": identity(args.font), "basemap": identity(base), "tiles": tiles, "aviation_sources": sources,
              "features_in_view": inventory, "attribution": layer["attribution"], "partial_labels": partial,
              "label_rows": [HEADER, HEIGHT - FOOTER],
              "static_limitations": ["position", "active leg and destination", "glide", "live airspace activation"]}
    publish(args, image, config_data, workload_data, report)
    print(f"{args.output} ({track}, {len(tiles)} tiles, {len(inventory)} aviation features in view)")


if __name__ == "__main__":
    main()
