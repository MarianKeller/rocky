#!/usr/bin/env python3
"""Build a local synthetic vision airspace package from a pinned openAIP snapshot."""

import argparse
import csv
from functools import lru_cache
import hashlib
import json
import math
import os
from pathlib import Path
import tempfile

from osgeo import gdal, ogr


class Grid:
    """Caches nearby raster blocks and samples them without interpolating across missing cells."""

    def __init__(self, dataset, bounds):
        """Bind a bounded block reader to the geographic window and its one-post apron."""
        west, dx, rx, north, ry, dy = dataset.GetGeoTransform()
        if dx <= 0 or dy >= 0 or rx or ry:
            raise ValueError("Expected a north-up geographic grid")
        x0 = max(0, math.floor((bounds[0] - west) / dx) - 1)
        y0 = max(0, math.floor((bounds[3] - north) / dy) - 1)
        x1 = min(dataset.RasterXSize, math.ceil((bounds[2] - west) / dx) + 1)
        y1 = min(dataset.RasterYSize, math.ceil((bounds[1] - north) / dy) + 1)
        if x1 <= x0 or y1 <= y0:
            raise ValueError("Raster does not cover the requested region")
        self.west, self.north = west + (x0 + 0.5) * dx, north + (y0 + 0.5) * dy
        self.dx, self.dy = dx, dy
        self.cols, self.rows = x1 - x0, y1 - y0
        self.nodata = dataset.GetRasterBand(1).GetNoDataValue()

        @lru_cache(maxsize=64)
        def block(col, row):
            """Read up to 256 × 256 posts, keeping the owning GDAL dataset alive for this reader."""
            band = dataset.GetRasterBand(1)
            x, y = x0 + col * 256, y0 + row * 256
            window = x, y, min(256, x1 - x), min(256, y1 - y)
            mask = (None if band.GetMaskFlags() & (gdal.GMF_ALL_VALID | gdal.GMF_NODATA)
                    else band.GetMaskBand().ReadAsArray(*window))
            return band.ReadAsArray(*window), mask

        self.block = block

    def sample(self, lon, lat):
        """Bilinearly interpolates valid contributors or returns None at a coverage gap."""
        x, y = (lon - self.west) / self.dx, (lat - self.north) / self.dy
        i, j = math.floor(x), math.floor(y)
        u, v = x - i, y - j
        value = 0.0
        for row, wy in ((j, 1 - v), (j + 1, v)):
            for col, wx in ((i, 1 - u), (i + 1, u)):
                weight = wx * wy
                if weight == 0:
                    continue
                if not (0 <= row < self.rows and 0 <= col < self.cols):
                    return None
                samples, mask = self.block(col // 256, row // 256)
                index = row % 256, col % 256
                if mask is not None and not mask[index]:
                    return None
                height = float(samples[index])
                if not math.isfinite(height) or height == self.nodata:
                    return None
                value += weight * height
        return value


def geoid_window(grid):
    """Retain the original EGM2008 post centres and apron for pointwise synthetic replay comparisons."""
    if grid.cols * grid.rows > 250000:
        raise ValueError("Vertical cue grid exceeds the regional demo budget")
    values = []
    for row in range(grid.rows):
        for col in range(grid.cols):
            data, mask = grid.block(col // 256, row // 256)
            index = row % 256, col % 256
            value = float(data[index])
            if (mask is not None and not mask[index]) or not math.isfinite(value) or value == grid.nodata:
                raise ValueError("Incomplete EGM2008 grid for vertical cues")
            values.append(value)
    return dict(west=grid.west, north=grid.north, dx=grid.dx, dy=grid.dy, cols=grid.cols, rows=grid.rows, values=values)


def limit(record, standard=False):
    """Decode lengths. Only a synthetic ISA replay may project pressure levels into geometric heights."""
    if not isinstance(record, dict):
        return None
    datum, unit, value = record.get("referenceDatum"), record.get("unit"), record.get("value")
    if type(value) not in (int, float) or not math.isfinite(value):
        return None
    if standard and datum == 2 and unit == 6 and 0 <= value <= 600:
        # In ISA the pressure altitude equals geopotential altitude. Convert to geometric metres above the geoid.
        h = value * 30.48
        return 1, h * 6356766.0 / (6356766.0 - h)
    if datum not in (0, 1) or unit not in (0, 1):
        return None
    return datum, value * (0.3048 if unit == 1 else 1.0)


def polygon_parts(geometry):
    """Yields polygons from a boundary repair, leaving collapsed lines and points out."""
    if geometry.GetGeometryName() == "POLYGON":
        yield geometry
    elif geometry.GetGeometryName() in ("MULTIPOLYGON", "GEOMETRYCOLLECTION"):
        for i in range(geometry.GetGeometryCount()):
            yield from polygon_parts(geometry.GetGeometryRef(i))


def line_parts(geometry):
    """Yields line components from a clipped boundary, including interior rings."""
    if geometry.GetGeometryName() in ("LINESTRING", "LINEARRING"):
        yield geometry
    else:
        for i in range(geometry.GetGeometryCount()):
            yield from line_parts(geometry.GetGeometryRef(i))


def sample_wall(line, lower, upper, terrain, geoid):
    """Densifies one boundary and marks missing or inverted columns with null vertices."""
    vertices = []
    points = line.GetPoints()
    uses_ground = lower[0] == 0 or upper[0] == 0
    uses_geoid = lower[0] == 1 or upper[0] == 1

    def append(lon, lat):
        """Resolves both published limits at one horizontal coordinate."""
        ground = terrain.sample(lon, lat) if uses_ground else None
        offset = geoid.sample(lon, lat) if uses_geoid else None
        bases = (ground, offset)
        base, top = bases[lower[0]], bases[upper[0]]
        if base is None or top is None or base + lower[1] >= top + upper[1]:
            vertices.append(None)
        else:
            vertices.append([lon, lat, base + lower[1], top + upper[1]])

    if not points:
        return vertices
    append(*points[0][:2])
    for (x0, y0, *_), (x1, y1, *_) in zip(points, points[1:]):
        east = (x1 - x0) * 111320 * math.cos(math.radians((y0 + y1) / 2))
        north = (y1 - y0) * 111170
        # Densify AGL boundaries more closely so they follow steep terrain.
        count = max(1, math.ceil(math.hypot(east, north) / (75 if uses_ground else 300)))
        for i in range(1, count + 1):
            t = i / count
            append(x0 + t * (x1 - x0), y0 + t * (y1 - y0))
    return vertices


def runway_strip(row, airport, terrain):
    """Match both physical ends against active openAIP axes and dimensions, then sample a local DEM strip."""
    runways = airport.get("runways") or []
    if row["closed"] != "0" or not all(row[k] for k in ("length_ft", "width_ft", "le_ident", "he_ident")):
        return None
    if not all(row[end + axis] for end in ("le", "he") for axis in ("_latitude_deg", "_longitude_deg")):
        return None
    points = [(float(row[e + "_longitude_deg"]), float(row[e + "_latitude_deg"])) for e in ("le", "he")]
    (x, y), (x1, y1) = points
    sx, sy = 111320 * math.cos(math.radians(y)), 111170
    east, north = (x1 - x) * sx, (y1 - y) * sy
    length, width = math.hypot(east, north), float(row["width_ft"]) * 0.3048
    if not (150 <= length <= 6000 and 5 <= width <= 150 and abs(length - float(row["length_ft"]) * 0.3048) < length * 0.06):
        return None
    lon, lat = airport["geometry"]["coordinates"][:2]
    if math.hypot((lon - (x + x1) / 2) * sx, (lat - (y + y1) / 2) * sy) > 2500:
        return None
    heading = math.degrees(math.atan2(east, north))
    materials = set()
    for end, axis in (("le", heading), ("he", heading + 180)):
        found = False
        for runway in runways:
            if runway.get("operations") != 0 or runway.get("designator") != row[end + "_ident"]:
                continue
            size = runway.get("dimension") or {}
            l, w = size.get("length") or {}, size.get("width") or {}
            angle = runway.get("trueHeading")
            if (l.get("unit") == w.get("unit") == 0 and angle is not None
                    and abs((angle - axis + 180) % 360 - 180) < 6
                    and abs(l["value"] - length) < 0.06 * length and abs(w["value"] - width) < max(3, 0.12 * width)):
                materials.add((runway.get("surface") or {}).get("mainComposite"))
                found = True
                break
        if not found:
            return None
    if not (materials <= {0, 1, 5} or materials <= {2, 3, 10, 12, 13}):
        return None
    strip = []
    steps = math.ceil(length / 40)
    for i in range(steps + 1):
        for offset in (-width * 0.5, width * 0.5):
            u = x + (east * i / steps + north / length * offset) / sx
            v = y + (north * i / steps - east / length * offset) / sy
            z = terrain.sample(u, v)
            if z is None:
                return None
            strip.append([u, v, z, length * i / steps])
    return dict(id=airport["_id"], paved=materials <= {0, 1, 5}, ends=row["le_ident"] + "/" + row["he_ident"], strip=strip)


def landmarks(snapshot, path, terrain, bounds):
    """Join local runway endpoints and identify reporting points by their associated aerodromes."""
    airports, identifiers, marks, strips = {}, {}, [], []
    west, south, east, north = bounds
    for country in snapshot["countries"].values():
        for airport in country["airports"]:
            code = airport.get("icaoCode")
            if code:
                identifiers[airport["_id"]] = code
                x, y = airport["geometry"]["coordinates"][:2]
                if west < x < east and south < y < north and airport["type"] in (0, 1, 2, 3, 9):
                    airports[code] = airport
    with path.open(encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream):
            code = row["airport_ident"]
            if code not in airports:
                continue
            runway = runway_strip(row, airports[code], terrain)
            if runway:
                strips.append(runway)
    for airport in airports.values():
        if any(r["id"] == airport["_id"] for r in strips):
            x, y = airport["geometry"]["coordinates"][:2]
            z = terrain.sample(x, y)
            if z is not None:
                marks.append(dict(id=airport["_id"], name=airport["icaoCode"], point=[x, y, z], kind="airport"))
    seen = set()
    for country in snapshot["countries"].values():
        for record in country["reporting-points"]:
            x, y = record["geometry"]["coordinates"][:2]
            if record["_id"] in seen or not (west < x < east and south < y < north):
                continue
            seen.add(record["_id"])
            codes = sorted({identifiers[k] for k in record.get("airports", []) if k in identifiers})
            z = terrain.sample(x, y)
            if z is None or not codes or type(record.get("compulsory")) is not bool:
                continue
            name = "/".join(codes) + " " + record["name"]
            marks.append(dict(id=record["_id"], name=name, point=[x, y, z],
                              kind="compulsory" if record["compulsory"] else "request"))
    if not strips:
        raise ValueError("No matching runway endpoints")
    return dict(runways=strips, marks=marks, source="OurAirports runways.csv and openAIP",
                runway_sha256=hashlib.sha256(path.read_bytes()).hexdigest())


def replay_region(path, bounds):
    """Cover every replay ellipse plus the surface fade range, clipped to the local DEM package."""
    import shapely as geo
    from shapely.affinity import scale

    if not hasattr(geo, "constrained_delaunay_triangles") or geo.geos_version < (3, 10, 0):
        raise ValueError("Horizontal surfaces require Shapely >= 2.1 with GEOS >= 3.10")

    tracks = json.loads(path.read_text(encoding="utf-8"))["tracks"]
    footprints = []
    for track in tracks:
        x, y = track["longitude"], track["latitude"]
        radius = max(track["along_radius_m"], track["cross_radius_m"]) + 8500
        # The shader fades out by 8 km. Allow for polygon chords and scale variation over the route.
        east = 111320 * math.cos(math.radians(abs(y) + radius / 110000))
        if east <= 0 or not 8500 <= radius <= 100000:
            raise ValueError("Invalid local replay footprint")
        footprints.append(scale(geo.Point(x, y).buffer(1), radius / east, radius / 110000))
    return geo.union_all(footprints).intersection(geo.box(*bounds))


def surface_triangles(region, spacing):
    """Triangulate bounded cells offline, preserving concavities and holes without long ellipsoid chords."""
    import numpy as np
    import shapely as geo

    x0, y0, x1, y1 = region.bounds
    dx = spacing / (111320 * math.cos(math.radians((y0 + y1) / 2)))
    dy = spacing / 111170
    nx, ny = math.ceil((x1 - x0) / dx), math.ceil((y1 - y0) / dy)
    xs = x0 + np.arange(nx + 1) * dx
    for start in range(0, ny, 32):
        ys = y0 + np.arange(start, min(start + 32, ny) + 1)[:, None] * dy
        cells = geo.box(xs[:-1], ys[:-1], xs[1:], ys[1:]).ravel()
        cells = cells[geo.intersects(region, cells)]
        pieces = geo.intersection(cells, region)
        triangles = geo.get_parts(geo.constrained_delaunay_triangles(pieces))
        yield from geo.get_coordinates(triangles).reshape((-1, 4, 2))[:, :3]


AGL_PROBE_LIMIT_M = 10.0  # Replay mesh approximation at sampled points, never an airspace tolerance.


def smooth_agl_heights(points, triangles, errors, direction, clearance):
    """Fair display heights only. Pin rims and holes and never shrink the original piecewise-linear volume."""
    import numpy as np

    if not triangles:
        return
    xyz = np.asarray(points, dtype=float)
    xy = xyz[:, :2].copy()
    xy[:, 0] *= math.cos(math.radians(xy[:, 1].mean()))
    cells = np.asarray(triangles)
    # Each probe is a convex combination. Limit all three vertices by the tightest remaining
    # allowance of the triangle, reserving room for centimetre rounding and the original posts.
    slack = np.full(len(points), min(AGL_PROBE_LIMIT_M, clearance * 0.1))
    room = [AGL_PROBE_LIMIT_M - max(direction * e for e in errors[t]) for t in triangles]
    np.minimum.at(slack, cells, np.asarray(room)[:, None])
    slack = np.maximum(0.0, slack - 0.02)

    # Mean value coordinates preserve planar slopes even on the irregular refinement fan.
    # Each corner contributes tan(angle/2) divided by the distance to each of its two neighbours.
    i, j, k = (np.roll(cells, -shift, axis=1).ravel() for shift in range(3))
    edges, counts = np.unique(np.sort(np.column_stack((i, j)), axis=1), axis=0, return_counts=True)
    slack[edges[counts != 2]] = 0.0
    a, b = xy[j] - xy[i], xy[k] - xy[i]
    la, lb = np.linalg.norm(a, axis=1), np.linalg.norm(b, axis=1)
    cross = np.abs(a[:, 0] * b[:, 1] - a[:, 1] * b[:, 0])
    denom = la * lb + (a * b).sum(axis=1)
    valid = (cross > 0) & (denom > 1e-10 * la * lb)
    slack[i[~valid]] = 0.0
    tangent = np.divide(cross, denom, out=np.zeros_like(cross), where=valid)
    wa = np.divide(tangent, la, out=np.zeros_like(la), where=valid)
    wb = np.divide(tangent, lb, out=np.zeros_like(lb), where=valid)
    total = np.bincount(i, wa + wb, minlength=len(points))
    base = xyz[:, 2]
    z = base.copy()
    for _ in range(6):
        weighted = np.bincount(i, wa * z[j] + wb * z[k], minlength=len(points))
        target = np.divide(weighted, total, out=z.copy(), where=total > 0)
        step = direction * (0.5 * (target + z) - base)
        z = base + direction * np.clip(step, 0.0, slack)
    for point, height in zip(points, z):
        point[2] = round(float(height), 2)


def refine_agl(points, indices, resolve, direction=0, clearance=0.0):
    """Bisect long edges across both neighbours where the DEM bends away from the interpolated face."""
    sample = lru_cache(maxsize=131072)(resolve)
    scale = math.cos(math.radians(points[0][1])) if points else 1

    def length(edge):
        """Rank edges in the local tangent plane to avoid subdividing into long slivers."""
        a, b = (points[i] for i in edge)
        return ((a[0] - b[0]) * scale) ** 2 + (a[1] - b[1]) ** 2

    def probe(*ids):
        """Compare a centroid or midpoint with the native height, rejecting missing or inverted posts."""
        x, y, z = (sum(axis) / len(ids) for axis in zip(*(points[i] for i in ids)))
        post = sample(x, y)
        if post is None:
            return None
        return z - post[0], [round(x, 8), round(y, 8), round(post[0], 2)]

    triangles = [tuple(indices[i:i + 3]) for i in range(0, len(indices), 3)]
    accepted = {}
    # Each iteration introduces shared midpoints. Fail preparation instead of publishing unchecked triangles.
    for _ in range(12):
        splits, valid = {}, []
        for triangle in triangles:
            a, b, c = triangle
            edges = [(min(i, j), max(i, j)) for i, j in ((a, b), (b, c), (c, a))]
            if triangle not in accepted:
                posts = [probe(*edge) for edge in edges]
                center = probe(a, b, c)
                if center is None or not all(posts):
                    continue
                errors = tuple(p[0] for p in posts + [center])
                if max(map(abs, errors)) > AGL_PROBE_LIMIT_M:
                    edge = max(edges, key=length)
                    if edge not in splits:
                        splits[edge] = len(points)
                        points.append(posts[edges.index(edge)][1])
                else:
                    accepted[triangle] = errors
            valid.append((triangle, edges))
        triangles = []
        for triangle, edges in valid:
            mids = [splits.get(edge) for edge in edges]
            count = 3 - mids.count(None)
            if count == 0:
                triangles.append(triangle)
                continue
            accepted.pop(triangle, None)
            if count == 3:
                a, b, c = triangle
                p, q, r = mids
                triangles.extend(((a, p, r), (p, b, q), (r, q, c), (p, q, r)))
                continue
            # Rotate so the first split is AB. A second split, if present, is BC.
            k = next(i for i in range(3) if mids[i] is not None and mids[i - 1] is None)
            a, b, c = triangle[k:] + triangle[:k]
            p, q = mids[k], mids[(k + 1) % 3]
            if count == 1:
                triangles.extend(((a, p, c), (p, b, c)))
            elif length((p, c)) < length((a, q)):
                triangles.extend(((p, b, q), (a, p, c), (p, q, c)))
            else:
                triangles.extend(((p, b, q), (a, p, q), (a, q, c)))
        if not splits:
            if direction:
                smooth_agl_heights(points, triangles, accepted, direction, clearance)
            return [i for triangle in triangles for i in triangle]
    raise ValueError("AGL surface did not converge within the replay refinement budget")


def replay_surfaces(candidates, region, terrain, geoid, max_floor, standard, smooth=False):
    """Deduplicate coincident visual faces only. Logical volumes, wall strips and source IDs stay independent."""
    import shapely as geo

    jobs = []
    for record, shape in candidates:
        footprint = geo.from_wkb(bytes(shape.ExportToWkb())).intersection(region)
        if footprint.area <= 0:
            continue
        lower = limit(record.get("lowerLimit"), standard)
        upper = limit(record.get("upperLimit"), standard)
        if lower is None or (upper and lower[0] == upper[0] and lower[1] >= upper[1]):
            continue
        for role, face in (("floor", lower), ("ceiling", upper)):
            if face is None or (face[0] == 0 and face[1] <= 0):
                continue
            # Keep restrictions prominent. Use the ceiling pattern where one sector rests on another.
            priority = (record.get("type") not in (1, 2, 3), role != "ceiling", record["_id"])
            jobs.append((priority, face, record, footprint, role, lower, upper))
    covered = {}
    for _, face, record, footprint, role, lower, upper in sorted(jobs, key=lambda job: job[0]):
        if face in covered:
            footprint = footprint.difference(covered[face])
        for part in geo.get_parts(footprint):
            if part.area <= 0:
                continue
            mesh = surface_mesh(record, part, role, face, lower, upper, terrain, geoid, max_floor, smooth)
            if mesh:
                yield mesh
                covered[face] = covered[face].union(part) if face in covered else part


def surface_mesh(record, part, role, face, lower, upper, terrain, geoid, max_floor, smooth=False):
    """Prepare a finite boundary. Cut only for invalid samples and let terrain depth clip mixed cells."""
    minimum = math.inf
    exposed = False
    points, indices, samples = [], [], {}

    def resolve(x, y):
        """Apply the same height and coverage checks at original and refinement posts."""
        nonlocal minimum
        ground = terrain.sample(x, y)
        offset = geoid.sample(x, y) if lower[0] == 1 or (upper and upper[0] == 1) else 0
        if ground is None or offset is None:
            return None
        bases = (ground, offset)
        floor = bases[lower[0]] + lower[1]
        # Let depth clip the mixed cells where a ground-based volume intersects a ridge.
        minimum = min(minimum, floor)
        if lower != (0, 0) and upper and floor >= bases[upper[0]] + upper[1]:
            return None
        return bases[face[0]] + face[1], ground

    def vertex(x, y):
        """Record exposure over the whole connected piece, preserving valleys between submerged posts."""
        nonlocal exposed
        key = (float(x), float(y))
        if key not in samples:
            post = resolve(x, y)
            if post is None:
                samples[key] = None
            else:
                z, ground = post
                exposed |= z > ground
                samples[key] = len(points)
                points.append([round(x, 8), round(y, 8), round(z, 2)])
        return samples[key]

    for triangle in surface_triangles(part, 220 if face[0] == 0 else 1500):
        posts = [vertex(*p) for p in triangle]
        if None not in posts:
            indices.extend(posts)
    if face[0] == 0:
        direction = -1 if role == "floor" else 1
        indices = refine_agl(points, indices, resolve, direction if smooth else 0, face[1])
    # A regional floor filter applies to a whole piece, never individual triangles within a hillside.
    if indices and exposed and minimum <= max_floor:
        return {"id": record["_id"], "role": role, "type": record.get("type"), "class": record.get("icaoClass"),
                "vertices": points, "indices": indices}


def build(args):
    """Prepares terrain-resolved boundary walls without inventing regional border edges."""
    gdal.UseExceptions()
    ogr.UseExceptions()
    west, south, east, north = args.bounds
    if not -180 <= west < east <= 180 or not -90 <= south < north <= 90:
        raise ValueError("Expected increasing regional bounds in WGS84")
    if not math.isfinite(args.max_floor_m):
        raise ValueError("Expected a finite maximum floor")

    dem = gdal.Open(str(args.dem))
    reference = dem.GetSpatialRef()
    band = dem.GetRasterBand(1)
    if (not reference or reference.GetAuthorityCode(None) != "4979"
            or dem.GetMetadataItem("ROCKY_USAGE") or dem.GetMetadataItem("ROCKY_FILL_RADIUS_PIXELS")
            or band.GetScale() not in (None, 1) or band.GetOffset() not in (None, 0)
            or band.GetUnitType().lower() not in ("", "m", "metre", "meter")):
        raise ValueError("Expected an unfilled DEM in WGS84 ellipsoidal metres (EPSG:4979)")
    grid = gdal.Open(str(args.geoid))
    if (grid.GetMetadataItem("TYPE") != "VERTICAL_OFFSET_GEOGRAPHIC_TO_VERTICAL"
            or grid.GetMetadataItem("target_crs_epsg_code") != "3855"):
        raise ValueError("Expected the PROJ EGM2008 correction grid")
    terrain, geoid = Grid(dem, args.bounds), Grid(grid, args.bounds)
    clip = ogr.CreateGeometryFromWkt(f"POLYGON (({west} {south}, {east} {south}, {east} {north}, "
                                    f"{west} {north}, {west} {south}))")
    raw = args.snapshot.read_bytes()
    snapshot = json.loads(raw)
    features, skipped, seen, sectors = [], [], set(), []
    region = replay_region(args.surface_tour, args.bounds) if args.surface_tour else None
    candidates = []
    for country, records in snapshot["countries"].items():
        for record in records["airspaces"]:
            source_id = record["_id"]
            shape = ogr.CreateGeometryFromJson(json.dumps(record["geometry"]))
            min_x, max_x, min_y, max_y = shape.GetEnvelope()
            if source_id in seen or max_x < west or min_x > east or max_y < south or min_y > north:
                continue
            shape.FlattenTo2D()
            if not shape.IsValid():
                shape = shape.MakeValid()
            if args.vertical_cues and record.get("icaoClass") in (0, 1, 2, 3, 4) and shape.Intersects(clip):
                # Query the whole footprint even if both the side walls and the ceiling are outside this pack.
                sectors.append(dict(id=source_id, name=record["name"], icao=record["icaoClass"],
                                    lower=record.get("lowerLimit"), upper=record.get("upperLimit"),
                                    rings=[part.GetGeometryRef(i).GetPoints() for part in polygon_parts(shape)
                                           for i in range(part.GetGeometryCount())]))
            if args.standard_atmosphere and record.get("type") in (10, 33):
                # FIR and FIS boundaries remain inspectable on the chart. They are not containment cues.
                seen.add(source_id)
                skipped.append(dict(id=source_id, name=record["name"], reason="information region on chart only"))
                continue
            if region is not None:
                candidates.append((record, shape))
            # Clip each boundary itself so regional cuts never turn into artificial walls.
            boundaries = [part.Boundary().Intersection(clip) for part in polygon_parts(shape)]
            segments = [line for boundary in boundaries for line in line_parts(boundary)]
            seen.add(source_id)
            if not any(line.GetPointCount() >= 2 for line in segments):
                continue
            info = {"id": source_id, "name": record["name"], "country": country,
                    "class": record.get("icaoClass"), "type": record.get("type"),
                    "lower": record.get("lowerLimit"), "upper": record.get("upperLimit")}
            lower = limit(info["lower"], args.standard_atmosphere)
            upper = limit(info["upper"], args.standard_atmosphere)
            if lower is None or upper is None:
                skipped.append(dict(info, reason="unresolved vertical reference or unit"))
                continue

            walls = [sample_wall(line, lower, upper, terrain, geoid) for line in segments if line.GetPointCount() >= 2]
            if not any(a and b for wall in walls for a, b in zip(wall, wall[1:])):
                skipped.append(dict(info, reason="no valid adjacent height samples"))
                continue
            if min(point[2] for wall in walls for point in wall if point) > args.max_floor_m:
                skipped.append(dict(info, reason="above local display filter"))
                continue
            if args.vertical_cues:
                # Clipped wall strips can be open or broken. Preserve the actual footprint and its holes separately.
                info["rings"] = [part.GetGeometryRef(i).GetPoints() for part in polygon_parts(shape)
                                 for i in range(part.GetGeometryCount())]
            if args.standard_atmosphere:
                # Match surface coordinate precision to keep additional FL walls within the local package budget.
                for wall in walls:
                    for p in wall:
                        if p:
                            p[:] = [round(p[0], 8), round(p[1], 8), round(p[2], 2), round(p[3], 2)]
            features.append(dict(info, walls=walls))
    if not features:
        raise ValueError("No renderable airspace boundaries in the preparation region")
    package = {"format": "rocky-airspace-walls-1", "height_crs": "EPSG:4979", "bounds": args.bounds,
               "source": snapshot["source"], "snapshot_utc": snapshot["downloaded_utc"],
               "snapshot_sha256": hashlib.sha256(raw).hexdigest(),
               "features": features, "skipped": skipped}
    if args.vertical_cues:
        package["egm2008"] = geoid_window(geoid)
        package["sectors"] = sectors
    if args.standard_atmosphere:
        package["replayAtmosphere"] = "ISA-1976-demo"
    if region is not None:
        faces = list(replay_surfaces(candidates, region, terrain, geoid, args.max_floor_m,
                                     args.standard_atmosphere, args.smooth_agl))
        if args.smooth_agl:
            package["replayAglSmoothing"] = {"method": "outward-mean-value-v1", "probeLimitM": AGL_PROBE_LIMIT_M}
        if not faces:
            raise ValueError("No horizontal airspace surfaces on this replay")
        package["surfaces"] = faces
    if args.runways:
        package["landmarks"] = landmarks(snapshot, args.runways, terrain, args.bounds)
    stream = tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=args.output.parent, delete=False)
    try:
        with stream:
            json.dump(package, stream, ensure_ascii=False, separators=(",", ":"), allow_nan=False)
            stream.write("\n")
        if os.stat(stream.name).st_size > 16 * 1024 * 1024:
            raise ValueError(f"Package of {os.stat(stream.name).st_size} bytes exceeds 16 MiB. Reduce the region.")
        os.replace(stream.name, args.output)
    finally:
        Path(stream.name).unlink(missing_ok=True)
    print(f"{len(features)} volumes prepared, {len(skipped)} excluded")
    for feature in features:
        print(feature["name"], sum(len(wall) for wall in feature["walls"]))


def main():
    """Reads one local region and the matching openAIP, DEM and geoid inputs."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("snapshot", type=Path)
    parser.add_argument("dem", type=Path)
    parser.add_argument("geoid", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--bounds", type=float, nargs=4, required=True, metavar=("WEST", "SOUTH", "EAST", "NORTH"))
    parser.add_argument("--max-floor-m", type=float, required=True, help="Omit volumes whose sampled floor lies higher")
    parser.add_argument("--vertical-cues", action="store_true", help="Include footprints and the local geoid for replay")
    parser.add_argument("--standard-atmosphere", action="store_true", help="Estimate FL geometry for ISA replay only")
    parser.add_argument("--surface-tour", type=Path, help="Mesh floors and ceilings near this tour (Shapely >= 2.1)")
    parser.add_argument("--runways", type=Path, help="Local OurAirports runways.csv paired with the openAIP snapshot")
    parser.add_argument("--smooth-agl", action="store_true", help="Smooth replay AGL face interiors within probe limits")
    args = parser.parse_args()
    if args.smooth_agl and not args.surface_tour:
        parser.error("--smooth-agl requires --surface-tour")
    build(args)


if __name__ == "__main__":
    main()
