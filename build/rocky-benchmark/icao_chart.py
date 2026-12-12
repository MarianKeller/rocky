"""Lay out openAIP chart symbols in global Web Mercator pixels before compiling the tile cache."""

from collections import defaultdict
from dataclasses import dataclass
import hashlib
import json
import math

import cairo
from osgeo import ogr


SIZE = 256
BLUE = (0.13, 0.19, 0.44)
VIOLET = (0.29, 0.20, 0.47)
RESTRICTED = (0.51, 0.17, 0.32)
SPECIAL = (0.35, 0.25, 0.45)
PAPER = (1.0, 0.99, 0.94)
FONT = "DejaVu Sans"
RESTRICTIONS = (1, 2, 3)

# Annex 4 figures 111–118, 126–128. Product colors and scale breaks are Rocky's.
AIRSPACE = {
    1: (8, RESTRICTED, (), True),      # Restricted
    2: (8, RESTRICTED, (), True),      # Danger
    3: (8, RESTRICTED, (), True),      # Prohibited
    4: (8, (0.65, 0.14, 0.21), (6, 3), False),  # CTR
    5: (9, SPECIAL, (5, 2, 1, 2), False),  # TMZ
    6: (9, SPECIAL, (5, 2, 1, 2), False),  # RMZ
    7: (9, BLUE, (), False),           # TMA
    8: (10, SPECIAL, (2, 3), False),   # TRA
    13: (10, BLUE, (1, 3), False),     # ATZ
    21: (10, SPECIAL, (1, 3), False),  # Gliding sector
    26: (8, BLUE, (), False),          # CTA
}
# The labels convey the published type. The dotted category here is a display convention.
OTHER_AIRSPACE = (11, SPECIAL, (2, 4), False)
NAVAID = {0: "DME", 1: "TACAN", 2: "NDB", 3: "VOR", 4: "VOR/DME",
          5: "VORTAC", 6: "VOR", 7: "VOR/DME", 8: "VORTAC"}


def project(lon, lat, world_pixels):
    """Converts WGS84 to global pixels on Rocky's Mercator tile pyramid."""
    lat = math.radians(max(-85.05112878, min(85.05112878, lat)))
    return world_pixels * (lon + 180) / 360, world_pixels * (1 - math.asinh(math.tan(lat)) / math.pi) / 2


def altitude(limit):
    """Formats only known vertical units and datums without converting between references."""
    value, unit, datum = (limit.get(k) for k in ("value", "unit", "referenceDatum"))
    if not isinstance(value, (int, float)) or not math.isfinite(value):
        return "?"
    if (unit, datum) == (6, 2):
        return f"FL{value:03.0f}"
    if unit in (0, 1) and datum in (0, 1):
        if datum == 0 and value == 0:
            return "GND"
        distance = "m" if unit == 0 else "ft"
        reference = "AGL" if datum == 0 else "AMSL"
        return f"{value:g} {distance} {reference}"
    return "?"


def frequency(record):
    """Returns the source's primary public channel, preserving the published digit precision."""
    for channel in record.get("frequencies") or ():
        if channel.get("primary") is True and channel.get("publicUse") is not False and channel.get("unit") == 2:
            return str(channel.get("value") or "")
    return ""


def obstruction(record):
    """Checks the Austrian overview's 100 m AGL threshold against documented obstacle height."""
    height = record.get("height") or {}
    value, unit = height.get("value"), height.get("unit")
    return (height.get("referenceDatum") == 0 and isinstance(value, (int, float))
            and ((unit == 0 and value >= 100) or (unit == 1 and value * 0.3048 >= 100)))


def primary_runway(record):
    """Report the longest active runway with a known axis. Never infer paving from the airport category."""
    candidates = []
    for runway in record.get("runways") or ():
        length = (runway.get("dimension") or {}).get("length") or {}
        heading = runway.get("trueHeading")
        if (runway.get("operations") != 0 or length.get("unit") != 0 or not length.get("value", 0) > 0
                or not isinstance(heading, (float, int)) or not 0 <= heading <= 360):
            continue
        material = (runway.get("surface") or {}).get("mainComposite")
        surface = "paved" if material in (0, 1, 5) else "soft" if material in (2, 3, 10, 12, 13) else "unknown"
        candidates.append((length["value"], heading % 180, surface))
    if not candidates:
        return None
    _, axis, surface = max(candidates, key=lambda row: row[0])
    return {"axis": axis, "surface": surface}


def headings(record):
    """Returns distinct source-provided runway axes clockwise from true north."""
    axes = []
    for runway in record.get("runways") or ():
        value = runway.get("trueHeading")
        if isinstance(value, (int, float)) and math.isfinite(value) and 0 <= value <= 360:
            axis = value % 180
            if all(abs((axis - existing + 90) % 180 - 90) > 3 for existing in axes):
                axes.append(axis)
    return tuple(axes)


@dataclass(frozen=True)
class Mark:
    x: float
    y: float
    kind: str
    ink: tuple
    detail: tuple = ()


@dataclass(frozen=True)
class Label:
    x: float
    y: float
    lines: tuple
    ink: tuple
    width: float
    boxed: bool = False


def outline(ctx, vertices):
    """Appends a closed symbol silhouette with vertices relative to the symbol's anchor."""
    ctx.move_to(*vertices[0])
    for vertex in vertices[1:]:
        ctx.line_to(*vertex)
    ctx.close_path()


def line(ctx, x1, y1, x2, y2):
    """Appends an open stroke without disturbing other subpaths."""
    ctx.move_to(x1, y1)
    ctx.line_to(x2, y2)


def mark_path(ctx, kind):
    """Describes the primary silhouette and returns whether its interior carries ink."""
    if kind in ("civil", "military", "heliport", "closed", "water", "glider", "field"):
        ctx.arc(0, 0, 7, 0, math.tau)
    elif kind in ("compulsory", "on request"):
        outline(ctx, ((0, -6), (6.2, 4.5), (-6.2, 4.5)))
        return kind == "compulsory"
    elif kind in ("VOR", "VOR/DME", "VORTAC"):
        outline(ctx, ((6, 0), (3, 5), (-3, 5), (-6, 0), (-3, -5), (3, -5)))
    elif kind == "DME":
        ctx.rectangle(-6, -5, 12, 10)
    elif kind == "TACAN":
        outline(ctx, ((0, 7), (-6.5, -4.5), (6.5, -4.5)))
    elif kind == "NDB":
        return False
    elif kind == "turbine":
        for i in range(3):
            angle = i * math.tau / 3 - math.pi / 2
            line(ctx, 0, 0, 6 * math.cos(angle), 6 * math.sin(angle))
        line(ctx, 0, 0, 0, 7)
    else:
        line(ctx, -3.4, 5.5, 0, -5.8)
        line(ctx, 0, -5.8, 3.4, 5.5)
    return False


def draw_mark(ctx, mark):
    """Paints an original Annex 4 based glyph with a small contrast halo."""
    ctx.save()
    ctx.translate(mark.x, mark.y)
    ctx.set_dash(())
    filled = mark_path(ctx, mark.kind)
    ctx.set_source_rgb(*PAPER)
    ctx.set_line_width(3.8)
    ctx.stroke_preserve()
    ctx.set_source_rgb(*mark.ink)
    ctx.set_line_width(1.45)
    if filled:
        ctx.fill_preserve()
    ctx.stroke()
    kind = mark.kind
    if kind == "civil":
        for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            line(ctx, 7 * dx, 7 * dy, 9.5 * dx, 9.5 * dy)
    elif kind == "military":
        ctx.arc(0, 0, 4.8, 0, math.tau)
    elif kind == "heliport":
        line(ctx, -2.6, -3.5, -2.6, 3.5)
        line(ctx, 2.6, -3.5, 2.6, 3.5)
        line(ctx, -2.6, 0, 2.6, 0)
    elif kind == "closed":
        line(ctx, -3.5, -3.5, 3.5, 3.5)
        line(ctx, -3.5, 3.5, 3.5, -3.5)
    elif kind == "water":
        line(ctx, 0, -3.5, 0, 4)
        line(ctx, -2, -1, 2, -1)
        ctx.new_sub_path()
        ctx.arc(0, 1, 3.3, 0, math.pi)
    elif kind == "glider":
        # Activity mark is separate from the aerodrome ring.
        ctx.set_source_rgb(0, 0.43, 0.22)
        line(ctx, 6, 8, 18, 8)
        line(ctx, 12, 8, 16, 6)
        line(ctx, 12, 8, 8, 10)
    elif kind == "VOR/DME":
        ctx.rectangle(-6.8, -5.3, 13.6, 10.6)
    elif kind == "VORTAC":
        line(ctx, -3, -5, -4.3, -7.5)
        line(ctx, 3, -5, 4.3, -7.5)
        line(ctx, 0, 5, 0, 8)
    ctx.stroke()
    if kind in ("civil", "military", "field", "glider"):
        ctx.set_source_rgb(*mark.ink)
        for axis in mark.detail:
            angle = math.radians(axis)
            dx, dy = math.sin(angle) * 4.3, -math.cos(angle) * 4.3
            line(ctx, -dx, -dy, dx, dy)
        ctx.stroke()
    if kind == "NDB":
        for radius, count in ((2, 5), (4.4, 10), (6.6, 15)):
            for i in range(count):
                angle = math.tau * i / count
                ctx.new_sub_path()
                ctx.arc(radius * math.cos(angle), radius * math.sin(angle), 0.72, 0, math.tau)
        ctx.fill()
    if kind in NAVAID.values():
        ctx.arc(0, 0, 0.9, 0, math.tau)
        ctx.fill()
    ctx.restore()


def draw_label(ctx, label):
    """Draws outlined text or an Annex 4 style stacked airspace data box."""
    ctx.save()
    ctx.translate(label.x, label.y)
    ctx.select_font_face(FONT, cairo.FONT_SLANT_NORMAL, cairo.FONT_WEIGHT_BOLD)
    ctx.set_font_size(11)
    if label.boxed:
        ctx.rectangle(-4, -12, label.width + 8, len(label.lines) * 13 + 3)
        ctx.set_source_rgba(*PAPER, 0.94)
        ctx.fill_preserve()
        ctx.set_source_rgb(*label.ink)
        ctx.set_line_width(1)
        ctx.stroke()
        if len(label.lines) >= 3:
            line(ctx, 0, 16, label.width, 16)
            ctx.stroke()
    for i, text in enumerate(label.lines):
        ctx.move_to(0, i * 13)
        ctx.text_path(text)
        ctx.set_source_rgb(*PAPER)
        ctx.set_line_width(2.6)
        ctx.stroke_preserve()
        ctx.set_source_rgb(*label.ink)
        ctx.fill()
    ctx.restore()


class Bins:
    """Build-time spatial grid storing intersecting rectangles once per coarse cell."""

    def __init__(self, step):
        """Starts an empty grid in pixel coordinates."""
        self.step = step
        self.cells = defaultdict(list)

    def keys(self, box):
        """Enumerates cells touched by a rectangle, including its boundary."""
        x1, y1, x2, y2 = (math.floor(v / self.step) for v in box)
        for y in range(y1, y2 + 1):
            for x in range(x1, x2 + 1):
                yield x, y

    def insert(self, box, entry):
        """Makes an entry visible to every tile or collision cell it touches."""
        for key in self.keys(box):
            self.cells[key].append((box, entry))

    def collides(self, box):
        """Checks exact rectangle overlap within the intersecting cells."""
        x1, y1, x2, y2 = box
        return any(x1 < a2 and a1 < x2 and y1 < b2 and b1 < y2
                   for key in self.keys(box) for (a1, b1, a2, b2), _ in self.cells.get(key, ()))


class Chart:
    """Immutable snapshot input plus a lazy, deterministic layout for each requested zoom."""

    def __init__(self, path, countries):
        """Loads selected openAIP exports without introducing a runtime or network dependency."""
        payload = path.read_bytes()
        document = json.loads(payload)
        exports = document["countries"]
        selected = sorted(set(countries or exports))
        self.source = {"style": "rocky-swiss-trial-v2", "countries": selected, "downloaded_utc": document["downloaded_utc"],
                       "snapshot_sha256": hashlib.sha256(payload).hexdigest()}
        self.records = defaultdict(list)
        seen = set()
        for nation in selected:
            for collection, entries in exports[nation].items():
                for entry in entries:
                    key = (collection, entry["_id"])
                    if key not in seen:
                        self.records[collection].append(entry)
                        seen.add(key)
        self.levels = {}

    def feature_collection(self):
        """Exports selectable WGS84 geometry and the same symbol choices used in the offline chart."""
        features = []
        for record in self.records["airspaces"]:
            minimum, ink, dash, hatch = AIRSPACE.get(record["type"], OTHER_AIRSPACE)
            lines = airspace_label(record, 12)
            shape = ogr.CreateGeometryFromJson(json.dumps(record["geometry"]))
            anchor = shape.PointOnSurface() if shape is not None else None
            properties = {"name": lines[0], "layer": "Airspaces", "symbol": "airspace",
                          "details": lines[1:], "minZoom": minimum,
                          "ink": ink, "dash": dash, "restricted": hatch,
                          "airspaceType": record["type"], "icaoClass": record.get("icaoClass")}
            if anchor is not None and not anchor.IsEmpty():
                properties["anchor"] = [anchor.GetX(), anchor.GetY()]
            features.append({"type": "Feature", "id": record["_id"], "geometry": record["geometry"],
                             "properties": properties})
        layers = {"civil": "Aerodromes", "military": "Aerodromes", "field": "Aerodromes",
                  "heliport": "Heliports", "glider": "Aerodromes", "closed": "Aerodromes", "water": "Aerodromes",
                  "compulsory": "Reporting points", "on request": "Reporting points",
                  "turbine": "Obstacles", "obstacle": "Obstacles"}
        for rank, record, kind, ink, detail, lines in self.points(12):
            layer = layers.get(kind, "Navaids")
            properties = {"name": lines[0] if lines else record["name"], "layer": layer, "symbol": kind, "ink": ink,
                          "details": [record["name"], *lines[1:]], "headings": detail, "priority": rank,
                          "minZoom": 7 if rank == 0 else 9 if rank < 30 else 10 if rank < 50 else 11}
            if layer in ("Aerodromes", "Heliports"):
                properties["airportType"] = record["type"]
                properties["winchOnly"] = record.get("winchOnly") is True
                runway = primary_runway(record)
                if runway:
                    properties["primaryRunway"] = runway
            if kind in ("VOR", "VOR/DME", "VORTAC", "TACAN"):
                # Preserve the source orientation separately from any published runway axes.
                aligned = record.get("alignedTrueNorth")
                declination = record.get("magneticDeclination")
                if aligned is True:
                    properties["roseTrueDeg"] = 0.0
                    properties["details"].append("Rose aligned to true north")
                elif (aligned is False and type(declination) in (float, int)
                      and math.isfinite(declination) and abs(declination) <= 180):
                    properties["roseTrueDeg"] = declination
                    properties["details"].append(f"Rose uses source declination {declination:+.2f} deg")
                else:
                    properties["details"].append("Rose orientation unknown")
            features.append({"type": "Feature", "id": record["_id"], "geometry": record["geometry"],
                             "properties": properties})
        return {"type": "FeatureCollection", "features": features, "source": self.source}

    def draw(self, ctx, z, x, y):
        """Paints only the globally laid out objects touching this XYZ tile."""
        if z < 7:
            return
        if z not in self.levels:
            self.levels[z] = self.layout(z)
        shapes, marks, text = self.levels[z]
        ctx.save()
        ctx.translate(-x * SIZE, -y * SIZE)
        for _, shape in shapes.cells.get((x, y), ()):
            draw_airspace(ctx, shape)
        for _, mark in marks.cells.get((x, y), ()):
            draw_mark(ctx, mark)
        for _, label in text.cells.get((x, y), ()):
            draw_label(ctx, label)
        ctx.restore()

    def layout(self, z):
        """Places marks and labels once per zoom so zoom-level tiles share the same decisions."""
        shapes, marks, labels, occupied = Bins(SIZE), Bins(SIZE), Bins(SIZE), Bins(32)
        scratch = cairo.Context(cairo.ImageSurface(cairo.FORMAT_ARGB32, 1, 1))
        scratch.select_font_face(FONT, cairo.FONT_SLANT_NORMAL, cairo.FONT_WEIGHT_BOLD)
        scratch.set_font_size(11)
        world = SIZE * (1 << z)
        candidates = []
        for rank, record, kind, ink, detail, lines in self.points(z):
            geometry = record["geometry"]
            if geometry["type"] != "Point":
                continue
            x, y = project(*geometry["coordinates"][:2], world)
            box = (x - 10, y - 10, x + 10, y + 10)
            if occupied.collides((x - 2, y - 2, x + 2, y + 2)):
                continue
            mark = Mark(x, y, kind, ink, detail)
            occupied.insert(box, None)
            marks.insert(box, mark)
            candidates.append((rank, record["_id"], x, y, lines, ink, None))
        for record in sorted(self.records["airspaces"], key=lambda a: (a["type"] in RESTRICTIONS, a["_id"])):
            minimum, ink, dash, hatch = AIRSPACE.get(record["type"], OTHER_AIRSPACE)
            if z < minimum:
                continue
            for polygon in polygons(record["geometry"], world):
                x1, x2, y1, y2 = polygon.GetEnvelope()
                if max(x2 - x1, y2 - y1) < 10:
                    continue
                style = polygon, ink, dash, hatch, record["type"], record.get("icaoClass")
                shapes.insert((x1 - 5, y1 - 5, x2 + 5, y2 + 5), style)
                if (z >= 10 or z >= 9 and (hatch or record["type"] == 4)) and polygon.GetArea() > 900:
                    anchor = polygon.PointOnSurface()
                    if anchor is not None and not anchor.IsEmpty():
                        rank = 25 if hatch else (35 if record["type"] == 4 else 100)
                        candidates.append((rank, record["_id"], anchor.GetX(), anchor.GetY(),
                                           airspace_label(record, z), ink, polygon))
        for _, _, x, y, lines, ink, polygon in sorted(candidates, key=lambda candidate: candidate[:4]):
            if not lines:
                continue
            width = max(scratch.text_extents(line).x_advance for line in lines)
            if polygon is not None:
                positions = ((x - width / 2, y + 1), (x + 10, y + 1), (x - 10 - width, y + 1),
                             (x - width / 2, y - 23), (x - width / 2, y + 24))
            else:
                positions = ((x + 12, y + 3), (x - 12 - width, y + 3),
                             (x - width / 2, y + 24), (x - width / 2, y - 15 - 13 * (len(lines) - 1)))
            for left, base in positions:
                bounds = (left - 4, base - 12, left + width + 4, base + (len(lines) - 1) * 13 + 5)
                if occupied.collides(bounds):
                    continue
                if polygon is not None:
                    center = ogr.Geometry(ogr.wkbPoint)
                    center.AddPoint_2D(left + width / 2, (bounds[1] + bounds[3]) / 2)
                    if not polygon.Contains(center):
                        continue
                occupied.insert(bounds, None)
                labels.insert(bounds, Label(left, base, lines, ink, width, polygon is not None))
                break
        return shapes, marks, labels

    def points(self, z):
        """Yields recognized point features in stable priority order for the requested zoom."""
        points = []
        for record in self.records["airports"]:
            t = record["type"]
            kind = {0: "civil", 1: "glider", 2: "civil", 3: "civil", 4: "heliport", 5: "military",
                    6: "field", 7: "heliport", 8: "closed", 9: "civil", 10: "water",
                    11: "field", 12: "field", 13: "field"}.get(t)
            rank, minimum = (0, 7) if t in (3, 9) else ((60, 12) if t in (4, 7, 8) else (10, 9))
            if kind is not None and z >= minimum:
                ident = record.get("icaoCode") or record.get("name")
                lines = [ident] if ident else []
                channel = frequency(record)
                if channel and z >= 12:
                    lines.append(channel)
                points.append((rank, record, kind, BLUE, headings(record), tuple(lines)))
        if z >= 9:
            for record in self.records["navaids"]:
                kind = NAVAID.get(record["type"])
                if kind:
                    info = record.get("frequency") or {}
                    value = str(info.get("value") or "")
                    if kind == "DME":
                        value = record.get("channel") or ""
                    elif info.get("unit") != (1 if kind == "NDB" else 2):
                        value = ""
                    elif kind == "NDB" and "." in value:
                        value = value.rstrip("0").rstrip(".")
                    lines = [f'{record.get("identifier") or record["name"]} {kind}']
                    if value and z >= 11:
                        lines.append(value + (" kHz" if kind == "NDB" else ""))
                    points.append((20, record, kind, VIOLET, (), tuple(lines)))
        if z >= 10:
            for record in self.records["reporting-points"]:
                compulsory = record.get("compulsory")
                if compulsory is True or compulsory is False:
                    kind = "compulsory" if compulsory else "on request"
                    points.append((30 if compulsory else 40, record, kind, VIOLET, (), (record["name"],)))
        if z >= 11:
            for record in self.records["obstacles"]:
                if obstruction(record):
                    kind = "turbine" if record["type"] == 3 else "obstacle"
                    lines = (f'({altitude(record["height"])})',) if z >= 12 else ()
                    points.append((50, record, kind, VIOLET, (), lines))
        return sorted(points, key=lambda p: (p[0], p[1]["_id"]))


def polygons(document, world):
    """Projects and simplifies complete rings, preserving topology and interior rings across tile edges."""
    kind, coordinates = document["type"], document["coordinates"]
    parts = [coordinates] if kind == "Polygon" else coordinates if kind == "MultiPolygon" else ()
    for part in parts:
        polygon = ogr.Geometry(ogr.wkbPolygon)
        for ring in part:
            boundary = ogr.Geometry(ogr.wkbLinearRing)
            for lon, lat, *_ in ring:
                boundary.AddPoint_2D(*project(lon, lat, world))
            boundary.CloseRings()
            polygon.AddGeometry(boundary)
        simplified = polygon.SimplifyPreserveTopology(0.35)
        if simplified is not None and not simplified.IsEmpty():
            yield simplified


def airspace_label(record, z):
    """Keeps both vertical references explicit in an Annex 4 stacked upper/lower label."""
    classification = record.get("icaoClass")
    suffix = f"  [{chr(65 + classification)}]" if isinstance(classification, int) and 0 <= classification <= 6 else ""
    lines = [record["name"] + suffix, altitude(record.get("upperLimit") or {}),
             altitude(record.get("lowerLimit") or {})]
    if z >= 12 and (channel := frequency(record)):
        lines.append(channel)
    for field, mode in (("byNotam", "BY NOTAM"), ("onDemand", "ON DEMAND"), ("onRequest", "ON REQUEST")):
        if record.get(field) is True:
            lines.append(mode)
    return tuple(lines)


def airspace_path(ctx, polygon):
    """Appends all projected rings with their original phase and no per-tile clipping."""
    for ring in polygon:
        coords = ring.GetPoints()
        if coords:
            outline(ctx, coords)


def draw_airspace(ctx, shape):
    """Strokes an ATS boundary or a boundary with interior diagonal ruling for restricted airspace."""
    polygon, ink, dash, hatch, kind, classification = shape
    ctx.save()
    ctx.set_dash(())
    ctx.set_line_cap(cairo.LINE_CAP_BUTT)
    if hatch:
        ctx.save()
        ctx.set_source_rgb(*ink)
        airspace_path(ctx, polygon)
        ctx.clip()
        x1, y1, x2, y2 = ctx.clip_extents()
        # Cover only the clipped portion, with one repeating diagonal phase across the atlas.
        ctx.push_group()
        for i in range(math.floor((x1 + y1) / 6) * 6, math.ceil((x2 + y2) / 6) * 6 + 1, 6):
            line(ctx, i - y1, y1, i - y2, y2)
        ctx.set_line_width(1.2)
        ctx.stroke()
        pattern = ctx.pop_group()
        airspace_path(ctx, polygon)
        ctx.set_source(pattern)
        ctx.set_line_width(12)
        ctx.stroke()
        ctx.restore()
    elif kind == 4:
        airspace_path(ctx, polygon)
        ctx.set_fill_rule(cairo.FILL_RULE_EVEN_ODD)
        ctx.set_source_rgba(216 / 255, 40 / 255, 58 / 255, 46 / 255)
        ctx.fill()
    elif kind in (7, 26) and classification in (0, 1, 2, 3, 4):
        ctx.save()
        airspace_path(ctx, polygon)
        ctx.clip()
        airspace_path(ctx, polygon)
        ctx.set_source_rgba(*ink, 0.17)
        ctx.set_line_width(7)
        ctx.stroke()
        ctx.restore()
    airspace_path(ctx, polygon)
    ctx.set_source_rgb(*ink)
    ctx.set_dash(dash)
    ctx.set_line_width(1.7 if hatch or kind == 4 else 1.15)
    ctx.stroke()
    ctx.restore()
