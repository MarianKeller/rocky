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


def limit(record):
    """Decodes supported openAIP units and references, keeping pressure limits unresolved."""
    if not isinstance(record, dict):
        return None
    datum, unit, value = record.get("referenceDatum"), record.get("unit"), record.get("value")
    if datum not in (0, 1) or unit not in (0, 1) or not isinstance(value, (int, float)) or not math.isfinite(value):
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
        ends = [r["ends"] for r in strips if r["id"] == airport["_id"]]
        if ends:
            x, y = airport["geometry"]["coordinates"][:2]
            z = terrain.sample(x, y)
            if z is not None:
                name = airport["icaoCode"] + (" " + ends[0] if len(ends) == 1 else "")
                marks.append(dict(id=airport["_id"], name=name, point=[x, y, z], kind="airport"))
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
            # Clip each boundary itself so regional cuts never turn into artificial walls.
            boundaries = [part.Boundary().Intersection(clip) for part in polygon_parts(shape)]
            segments = [line for boundary in boundaries for line in line_parts(boundary)]
            seen.add(source_id)
            if not any(line.GetPointCount() >= 2 for line in segments):
                continue
            info = {"id": source_id, "name": record["name"], "country": country,
                    "class": record.get("icaoClass"), "type": record.get("type"),
                    "lower": record.get("lowerLimit"), "upper": record.get("upperLimit")}
            lower, upper = limit(info["lower"]), limit(info["upper"])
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
    if args.runways:
        package["landmarks"] = landmarks(snapshot, args.runways, terrain, args.bounds)
    stream = tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=args.output.parent, delete=False)
    try:
        with stream:
            json.dump(package, stream, ensure_ascii=False, separators=(",", ":"), allow_nan=False)
            stream.write("\n")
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
    parser.add_argument("--runways", type=Path, help="Local OurAirports runways.csv paired with the openAIP snapshot")
    build(parser.parse_args())


if __name__ == "__main__":
    main()
