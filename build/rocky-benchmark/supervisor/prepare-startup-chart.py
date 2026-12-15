# /// script
# requires-python = ">=3.11"
# dependencies = ["pillow==12.1.1", "shapely==2.1.2"]
# ///
"""Prepare a static startup chart for the native portrait replay from its installed chart sources."""

import argparse
from contextlib import closing
from dataclasses import dataclass
from functools import lru_cache
import hashlib
import io
from itertools import cycle
import json
import math
import os
from pathlib import Path
from random import Random
import sqlite3
import struct
import tempfile

from PIL import Image, ImageDraw, ImageFont
from shapely import STRtree, make_valid
from shapely.affinity import translate
from shapely.geometry import LineString, Point, box, shape
from shapely.geometry.base import BaseGeometry
from shapely.ops import nearest_points, substring, transform, unary_union


WIDTH, HEIGHT = 1200, 960
HEADER, FOOTER = 128, 96
GROUND_HEIGHT = 15_000.0
RADIUS = 6378137.0
WORLD = math.tau * RADIUS
ZOOM, TILE = 12, 512
PAPER, INK = "#f4f1e7", "#172832"
SYMBOL_CLEARANCE = 17
LAYOUT_BUDGET = 60_000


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
    kind = properties.get("airspaceType")
    ink = "#9c172d" if restricted or kind == 4 else "#125080"
    if kind == 21:
        ink = "#146447"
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
    dashes = {4: (30, 12), 5: (36, 10, 9, 10), 6: (36, 10, 9, 10)}.get(kind)
    if dashes is None:
        source = properties.get("dash", ())
        if source and len(source) % 2 == 0 and min(source) > 0:
            dashes = tuple(max(5, round(value * 3.25)) for value in source)
    for line in segments:
        for stroke in dash_strokes(line, dashes):
            draw.line(stroke.coords, fill=PAPER, width=6, joint="curve")
            draw.line(stroke.coords, fill=ink, width=3, joint="curve")
    return ink, segments


def dash_strokes(line, pattern):
    """Split a clipped source boundary into strokes using the chart's line-pattern vocabulary."""
    if not pattern:
        yield line
        return
    offset, length = 0, line.length
    for index, width in enumerate(cycle(pattern)):
        if offset >= length:
            return
        if index % 2 == 0:
            yield substring(line, offset, min(length, offset + width))
        offset += width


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
    elif symbol == "NDB":
        draw.ellipse((x - 3, y - 3, x + 3, y + 3), fill=ink, outline=PAPER)
        for radius, count in ((7, 8), (13, 14)):
            for index in range(count):
                angle = math.tau * index / count
                dot_x, dot_y = x + radius * math.cos(angle), y + radius * math.sin(angle)
                draw.ellipse((dot_x - 2, dot_y - 2, dot_x + 2, dot_y + 2), fill=ink, outline=PAPER)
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


@dataclass(frozen=True, slots=True)
class LabelArtwork:
    """Keep the rendered pixels, collision footprint and plate backing in local coordinates."""

    image: Image.Image
    footprint: BaseGeometry
    backing: BaseGeometry | None


@dataclass(frozen=True, slots=True)
class Placement:
    """Keep one complete label with its source leader and space reserved for its stroke and casing."""

    origin: tuple[int, int]
    footprint: BaseGeometry
    clearance: BaseGeometry
    score: float
    leader: LineString


def text_patch(text, font, ink, halo=0):
    """Render a full glyph run with room for its optional white casing."""
    left, top, right, bottom = font.getbbox(text, anchor="lt", stroke_width=halo)
    patch = Image.new("RGBA", (right - left + 2, bottom - top + 2))
    ImageDraw.Draw(patch).text((1 - left, 1 - top), text, font=font, fill=ink,
                               anchor="lt", stroke_width=halo, stroke_fill="white")
    return patch


def point_artwork(text, font):
    """Keep geographical and aviation point labels legible without obscuring terrain with a box."""
    patch = text_patch(text, font, INK, 3)
    return LabelArtwork(patch, box(0, 0, patch.width, patch.height), None)


def airspace_artwork(designator, fonts, ink):
    """Build a compact type/class tab and the complete unbroken ceiling and floor plate."""
    badge, classification, name, upper, lower = designator
    title_font, limit_font = fonts
    tabs = [text_patch(text, title_font, "white") for text in (badge, classification) if text]
    name_patch = text_patch(name, title_font, ink, 3) if name else None
    upper_patch, lower_patch = (text_patch(limit, limit_font, ink) for limit in (upper, lower))
    title_w, title_h = name_patch.size if name_patch else (0, 0)
    row_h = max(upper_patch.height, lower_patch.height) + 5
    limits_w = max(upper_patch.width, lower_patch.width) + 12
    limits_h = row_h * 2 + 4
    tabs_w = max(tab.width for tab in tabs) + 10
    body_w = tabs_w + 4 + limits_w
    width = max(title_w, body_w)
    tab_right = (width - body_w) // 2 + tabs_w
    limits_x = tab_right + 4
    patch = Image.new("RGBA", (width, title_h + limits_h))
    draw = ImageDraw.Draw(patch)
    shapes = []
    if name_patch:
        title_x = (width - title_w) // 2
        patch.alpha_composite(name_patch, (title_x, 0))
        shapes.append(box(title_x, 0, title_x + title_w, title_h))
    for row, tab in enumerate(tabs):
        x = tab_right - tab.width - 6
        centre = title_h + limits_h // 2 if len(tabs) == 1 else title_h + 2 + row * row_h + row_h // 2
        y = centre - tab.height // 2 - 3
        draw.rectangle((x, y, tab_right - 1, y + tab.height + 5), fill=ink)
        patch.alpha_composite(tab, (x + 4, y + 3))
        shapes.append(box(x, y, tab_right, y + tab.height + 6))
    draw.rectangle((limits_x, title_h, limits_x + limits_w - 1, patch.height - 1),
                   fill=(255, 254, 250, 222), outline=ink, width=2)
    middle = title_h + row_h + 2
    draw.line((limits_x + 4, middle, limits_x + limits_w - 5, middle), fill=ink, width=2)
    for row, limit in enumerate((upper_patch, lower_patch)):
        y = title_h + 2 + row * row_h + (row_h - limit.height) // 2
        patch.alpha_composite(limit, (limits_x + (limits_w - limit.width) // 2, y))
    limits = box(limits_x, title_h, limits_x + limits_w, patch.height)
    shapes.append(limits)
    return LabelArtwork(patch, unary_union(shapes), unary_union(shapes[1:] if name_patch else shapes))


def chart_label_origins(artwork, anchor, viewport, role):
    """Try local positions for a point and a fixed grid of clear placements for a volume."""
    width, height = artwork.image.size
    if role == "point":
        for gap in (25, 37, 51, 74, 105, 140, 180, 225):
            x, y = anchor.x, anchor.y
            left, right = x - width - gap, x + gap
            top, bottom = y - height - gap, y + gap
            mid_x, mid_y = x - width / 2, y - height / 2
            for origin in ((right, mid_y), (left, mid_y), (mid_x, top), (mid_x, bottom),
                           (right, top), (right, bottom), (left, top), (left, bottom)):
                yield tuple(round(value) for value in origin)
        return
    x0, y0, x1, y1 = (int(value) for value in viewport.bounds)
    columns = range(x0 + 4, x1 - width - 3, 54)
    rows = range(y0 + 4, y1 - height - 3, 52)
    for x in (*columns, x1 - width - 4):
        for y in (*rows, y1 - height - 4):
            yield x, y


def label_leaders(anchor, footprint, role):
    """Propose source-connected leaders for a symbol, an airspace interior or a clipped airspace."""
    if role != "volume":
        _, end = nearest_points(anchor, footprint)
        if role == "edge":
            line = LineString((anchor, end))
            if line.length <= 280:
                yield line
            return
        dx, dy = end.x - anchor.x, end.y - anchor.y
        offset = (SYMBOL_CLEARANCE + 6) / max(abs(dx), abs(dy))
        if offset < 1:
            yield LineString(((anchor.x + offset * dx, anchor.y + offset * dy), (end.x, end.y)))
        return
    sources = anchor.difference(footprint.buffer(13, join_style=2))
    if sources.is_empty:
        return
    left, top, right, bottom = footprint.bounds
    centre_x, centre_y = (left + right) / 2, (top + bottom) / 2
    targets = (footprint, Point(left, centre_y), Point(right, centre_y), Point(centre_x, top), Point(centre_x, bottom))
    seen = set()
    for target in targets:
        point, _ = nearest_points(sources, target)
        if (point.x, point.y) in seen:
            continue
        seen.add((point.x, point.y))
        _, end = nearest_points(point, footprint)
        line = LineString((point, end))
        if line.length <= 280:
            yield line


def placements(artwork, anchor, viewport, reserved, boundaries, role):
    """Score only whole labels that could fit without covering a symbol, runway guide or status strip."""
    candidates = []
    centre = anchor.representative_point()
    for origin in dict.fromkeys(chart_label_origins(artwork, anchor, viewport, role)):
        footprint = translate(artwork.footprint, *origin)
        padded = footprint.buffer(4, join_style=2)
        if not viewport.covers(padded) or padded.intersects(reserved):
            continue
        backing = translate(artwork.backing, *origin) if artwork.backing is not None else None
        obscured = backing.intersection(boundaries).length if backing is not None else 0
        distance = centre.distance(footprint)
        local = []
        for line in label_leaders(anchor, footprint, role):
            path = line.buffer(7 if role == "edge" else 4)
            if not viewport.covers(path) or path.intersects(reserved):
                continue
            score = line.length + 0.22 * distance + 0.30 * obscured + path.intersection(boundaries).length
            local.append(Placement(origin, footprint, padded.union(path), score, line))
        candidates.extend(sorted(local, key=lambda p: p.score)[:2])
    return sorted(candidates, key=lambda p: (p.score, p.origin))[:200]


def choose_placements(options):
    """Search the most constrained labels first, then improve proximity without losing an existing label."""
    candidates = []
    initial = {}
    for label, group in enumerate(options):
        initial[label] = ((1 << len(group)) - 1) << len(candidates)
        candidates.extend(group)
    if not candidates or not all(initial.values()):
        return fill_placements(options, {})
    tree = STRtree([p.clearance for p in candidates])
    remaining = LAYOUT_BUDGET

    @lru_cache(maxsize=2048)
    def blocked(position):
        """Return the candidate bits that cannot coexist with one placement."""
        hits = tree.query(candidates[position].clearance, predicate="intersects")
        mask = 0
        for hit in hits:
            mask |= 1 << int(hit)
        return mask

    def search(choices):
        """Prefer whole layouts that preserve more feasible positions for the remaining labels."""
        nonlocal remaining
        if not choices:
            return {}
        index = min(choices, key=lambda key: (choices[key].bit_count(), key))
        viable = []
        pool = choices[index]
        others = {key: slots for key, slots in choices.items() if key != index}
        while pool and remaining:
            remaining -= 1
            head = pool & -pool
            pool ^= head
            position = head.bit_length() - 1
            clear = ~blocked(position)
            future = {key: slots & clear for key, slots in others.items()}
            if all(future.values()):
                reduced = sum(1 - slots.bit_count() / others[key].bit_count() for key, slots in future.items())
                viable.append((candidates[position].score + 90 * reduced, position, future))
        for _, position, future in sorted(viable):
            rest = search(future)
            if rest is not None:
                return {index: candidates[position], **rest}
        return None

    def repair():
        """Resolve local placement conflicts with bounded, reproducible restarts."""
        generator = Random(0)
        pools = []
        cursor = 0
        for group in options:
            pools.append(range(cursor, cursor + len(group)))
            cursor += len(group)
        order = sorted(range(len(pools)), key=lambda label: len(pools[label]))
        for attempt in range(10):
            assigned, active = {}, 0
            for label in order:
                pool = sorted(pools[label], key=lambda p: ((blocked(p) & active).bit_count(), candidates[p].score))
                position = generator.choice(pool[:min(1 + attempt, 8)])
                assigned[label] = position
                active |= 1 << position
            for _ in range(350):
                clashes = [label for label, p in assigned.items() if (blocked(p) & active) != (1 << p)]
                if not clashes:
                    return {label: candidates[p] for label, p in assigned.items()}
                label = generator.choice(clashes)
                active ^= 1 << assigned[label]
                scored = [((blocked(p) & active).bit_count(), p) for p in pools[label]]
                fewest = min(count for count, _ in scored)
                tied = [p for count, p in scored if count == fewest]
                position = generator.choice(tied)
                assigned[label] = position
                active |= 1 << position
        return None

    return fill_placements(options, repair() or search(initial) or {})


def fill_placements(options, selected):
    """Shorten leaders in a complete assignment, or retain placeable labels by priority after search failure."""
    for index, choices in enumerate(options):
        blockers = [p.clearance for key, p in selected.items() if key != index]
        for choice in choices:
            if all(not choice.clearance.intersects(other) for other in blockers):
                selected[index] = choice
                break
    return selected


def airspace_limits(properties):
    """Retain the source identifier, applicable type and class, and both declared altitude references."""
    kind, name = properties.get("airspaceType"), properties["name"]
    use = {1: "R", 2: "DGR", 3: "P", 4: "CTR", 5: "TMZ", 6: "RMZ", 8: "TRA", 9: "TSA",
           13: "ATZ", 21: "GLD", 25: "MTA", 28: "SPORT", 32: "VFR"}.get(kind, "")
    code = name.split()[0]
    if properties.get("restricted") and len(code) <= 9 and any(c.isdigit() for c in code):
        use = code
    classification = properties.get("icaoClass")
    label = name.split("  [", 1)[0].strip()
    first, _, tail = label.partition(" ")
    badge = use or first
    if first == badge:
        label = tail
    class_tab = chr(65 + classification) if isinstance(classification, int) and classification in range(7) else ""
    upper, lower = (properties.get("details", []) + ["?", "?"])[:2]
    return badge, class_tab, label, upper.removesuffix(" ft AMSL"), lower.removesuffix(" ft AMSL")


def add_aviation(image, features, west, north, metres_per_pixel, font_path):
    """Add source features at the opening scale, retaining visible IDs and any masked or omitted content."""
    viewport = box(0, 0, WIDTH, HEIGHT)
    map_area = box(8, HEADER + 8, WIDTH - 8, HEIGHT - FOOTER - 8)
    anchor_area = map_area.buffer(-10, join_style=2)
    east, south = west + WIDTH * metres_per_pixel, north - HEIGHT * metres_per_pixel
    geographic = box(math.degrees(west / RADIUS), math.degrees(math.atan(math.sinh(south / RADIUS))),
                     math.degrees(east / RADIUS), math.degrees(math.atan(math.sinh(north / RADIUS))))
    zoom = math.log2(WORLD / (256 * metres_per_pixel))

    def project(lon, lat, _=None):
        """Use the same metric scale as the base raster for each vertex."""
        x, y = mercator(lon, lat)
        return (x - west) / metres_per_pixel, (north - y) / metres_per_pixel

    points, airspaces, inventory, edges = [], [], [], []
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
                kind not in (5, 6) and limits[4].startswith("FL"))
            entry.update(context_only=context, limits=limits[3:])
            if not context:
                ink, segments = draw_airspace(image, geometry, map_area, properties)
                edges.extend(segments)
                entry["mark"] = bool(segments)
                priority = {4: 2, 0: 3, 5: 4, 6: 4, 8: 5}.get(kind, 6)
                airspaces.append((1 if properties.get("restricted") else priority, visible, limits, ink, entry))
        else:
            for point in geometry_parts(visible, "Point"):
                points.append((properties.get("priority", 25), point, properties, entry))

    draw = ImageDraw.Draw(image)
    cap20, cap24, heliport = (font_at_cap(font_path, value) for value in (39, 47, 17))
    symbols, keepouts, labels = [], [], []
    for priority, point, properties, entry in sorted(points, key=lambda item: (item[0], str(item[3]["id"]))):
        x, y = point.x, point.y
        radius = SYMBOL_CLEARANCE
        core = box(x - radius, y - radius, x + radius, y + radius)
        if not map_area.covers(core) or any(core.intersects(other) for other in symbols):
            continue
        symbols.append(core)
        ink = draw_point(draw, x, y, properties, heliport)
        entry["mark"] = True
        entry.setdefault("symbol_native_px", []).append((x, y))
        artwork = point_artwork(entry["name"], cap24 if priority == 0 else cap20)
        labels.append((priority, point, artwork, ink, "point", entry))
        if priority == 0 and "primaryRunway" in properties:
            axis = math.radians(properties["primaryRunway"]["axis"])
            # Protect the nearby runway artwork along its plotted axis, independent of any operational runway length.
            dx, dy = 86 * math.sin(axis), 86 * math.cos(axis)
            keepouts.append(LineString(((x - dx, y + dy), (x + dx, y - dy))).buffer(15))

    reserved = unary_union(symbols + keepouts)
    boundaries = unary_union(edges)
    available = anchor_area.difference(reserved.buffer(7))
    for priority, visible, designator, ink, entry in airspaces:
        role = "volume"
        anchors = visible.intersection(available)
        if anchors.is_empty and not available.is_empty and not visible.intersects(anchor_area):
            # The volume can reach the masked portion of this chart. Point out of the aperture to the real geometry.
            source, anchors = nearest_points(visible, available)
            entry["edge_reference_native_px"] = (source.x, source.y)
            role = "edge"
        if not anchors.is_empty:
            artwork = airspace_artwork(designator, (cap20, cap24), ink)
            entry["type_tab"], entry["class_tab"], entry["designator"] = designator[:3]
            labels.append((priority, anchors, artwork, ink, role, entry))
    labels.sort(key=lambda item: (item[0], str(item[-1]["id"])))
    alternatives = [placements(art, anchor, map_area, reserved, boundaries, role)
                    for _, anchor, art, _, role, _ in labels]
    chosen = choose_placements(alternatives)
    for index, (_, _, artwork, ink, role, entry) in enumerate(labels):
        if index not in chosen:
            continue
        choice = chosen[index]
        draw_chart_leader(draw, choice.leader, ink, role, entry.get("edge_reference_native_px"))
        image.paste(artwork.image, choice.origin, artwork.image)
        entry["label"] = True
        entry.setdefault("placements", []).append({"footprint": choice.footprint.__geo_interface__,
                                                    "leader_native_px": list(choice.leader.coords), "role": role})
    for entry in inventory:
        if not entry.get("context_only") and not entry["label"]:
            entry["label_omission"] = "no_clear_label_position" if entry["mark"] else "no_drawable_symbol_or_label"
    return inventory


def draw_chart_leader(draw, line, ink, role, edge_source):
    """Draw the checked leader with an interior dot or an arrow toward a volume behind the reserved mask."""
    draw.line(line.coords, fill=PAPER, width=5)
    draw.line(line.coords, fill=ink, width=2)
    x, y = line.coords[0]
    if role == "edge":
        dx, dy = edge_source[0] - x, edge_source[1] - y
        length = math.hypot(dx, dy)
        dx, dy = dx / length, dy / length
        draw.polygon(((x + 6 * dx, y + 6 * dy), (x - 4 * dx + 4 * dy, y - 4 * dy - 4 * dx),
                      (x - 4 * dx - 4 * dy, y - 4 * dy + 4 * dx)), fill=ink, outline=PAPER)
    elif role == "volume":
        draw.ellipse((x - 3, y - 3, x + 3, y + 3), fill=ink, outline=PAPER)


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
