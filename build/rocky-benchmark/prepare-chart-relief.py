# /// script
# requires-python = ">=3.10"
# dependencies = ["numpy", "pillow", "rasterio"]
# ///
"""Prepare a local, visual-only relief edition of a Rocky tour's OSM chart."""

import argparse
from contextlib import nullcontext
import hashlib
import io
import json
import math
from pathlib import Path
import sqlite3

import numpy as np
from PIL import Image
import rasterio
from rasterio.windows import Window

SIZE = 512
WORLD = 2 * math.pi * 6378137


def coverage(tracks):
    """Cover the 18.75 by 15 km north-up chart plus the aircraft's full orbit at z12."""
    cells = set()
    for track in tracks:
        phi = math.radians(track["latitude"])
        x = (track["longitude"] + 180) * 4096 / 360
        y = (1 - math.asinh(math.tan(phi)) / math.pi) * 2048
        orbit = max(track["along_radius_m"], track["cross_radius_m"])
        metres = WORLD * math.cos(phi) / 4096
        dx, dy = (9750 + orbit) / metres, (7900 + orbit) / metres
        for i in range(math.floor(x - dx), math.floor(x + dx) + 1):
            for j in range(math.floor(y - dy), math.floor(y + dy) + 1):
                cells.add((i, j))
    return cells


def digest(path):
    """Hash the exact input or output bytes for replay and cache verification."""
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def region(bounds):
    """Cover every intersecting z12 cell, including the space between replay tracks."""
    west, south, east, north = bounds
    if not (-180 <= west < east <= 180 and -85 <= south < north <= 85):
        raise ValueError("Expected increasing regional Web Mercator bounds")

    def row(lat):
        """Return the fractional XYZ row for a geodetic latitude."""
        return (1 - math.asinh(math.tan(math.radians(lat))) / math.pi) * 2048

    left = math.floor((west + 180) * 4096 / 360)
    right = math.ceil((east + 180) * 4096 / 360)
    top, bottom = math.floor(row(north)), math.ceil(row(south))
    return {(x, y) for x in range(left, right) for y in range(top, bottom)}


def orthometric(dataset, mask, lon, lat):
    """Read only one chart tile's source footprint. Never blend across a void or shoreline."""
    transform = dataset.transform
    u = (lon - transform.c) / transform.a - 0.5
    v = (lat[:, None] - transform.f) / transform.e - 0.5
    i, j = np.floor(u).astype(int), np.floor(v).astype(int)
    left, top = int(i.min()), int(j.min())
    width, height = int(i.max()) + 2 - left, int(j.max()) + 2 - top
    if left < 0 or top < 0 or left + width > dataset.width or top + height > dataset.height:
        raise ValueError(f"Extend DEM coverage around {lon[0]:.6f}, {lat[0]:.6f} for the relief apron")
    window = Window(left, top, width, height)
    dem = dataset.read(1, window=window, masked=True).astype(np.float32).filled(np.nan)
    water = mask.read(1, window=window, masked=True).filled(255)
    if not np.all(np.isfinite(dem)) or not np.isin(water, (0, 1, 2, 3)).all():
        raise ValueError(f"Unresolved DEM or water coverage near {lon[0]:.6f}, {lat[0]:.6f}")
    valid = np.ones((lat.size, lon.size), bool)
    heights = np.zeros(valid.shape, np.float32)
    for dx, wx in enumerate((1 - (u - i), u - i)):
        for dy, wy in enumerate((1 - (v - j), v - j)):
            index = j + dy - top, i + dx - left
            valid &= water[index] == 0
            heights += wx * wy * dem[index]
    return np.where(valid, heights, np.nan)


def survey_slopes(detail, lon, lat):
    """Return visual gradients only where a full bilinear footprint and slope apron are available."""
    u = (lon - detail.transform.c) / detail.transform.a - 0.5
    v = (lat[:, None] - detail.transform.f) / detail.transform.e - 0.5
    i, j = np.floor(u).astype(int), np.floor(v).astype(int)
    left, top = int(i.min()), int(j.min())
    width, height = int(i.max()) + 2 - left, int(j.max()) + 2 - top
    if left >= detail.width or top >= detail.height or left + width <= 0 or top + height <= 0:
        return None
    window = Window(left, top, width, height)
    posts = detail.read(1, window=window, boundless=True, masked=True).filled(np.nan)
    if not np.isfinite(posts).any():
        return None
    z = np.zeros((lat.size, lon.size), np.float32)
    for dx, wx in enumerate((1 - (u - i), u - i)):
        for dy, wy in enumerate((1 - (v - j), v - j)):
            z += wx * wy * posts[j + dy - top, i + dx - left]
    south, east = np.gradient(z)
    return south, east, np.isfinite(z) & np.isfinite(south) & np.isfinite(east)


def render(base, x, y, grid, detail=None):
    """Apply northwest lighting and anti-aliased 1,000 ft indices in local ground units."""
    offset = (np.arange(-1, SIZE + 1) + 0.5) / SIZE
    lat = np.arctan(np.sinh(math.pi * (1 - 2 * (y + offset) / 4096)))
    metres = (WORLD / (4096 * SIZE)) * np.cos(lat[:, None])
    # The one-pixel apron keeps lighting continuous across chart tile edges.
    lon = (x + offset) * 360 / 4096 - 180
    h = orthometric(*grid, lon, np.degrees(lat))
    derivatives = np.gradient(h)
    south, east = derivatives / metres
    # Survey gradients affect lighting only. Contours below stay on the registered P1 orthometric grid.
    if detail is not None:
        slopes = survey_slopes(detail, lon, np.degrees(lat))
        if slopes is not None:
            dy, dx, valid = slopes
            south = np.where(valid, dy / metres, south)
            east = np.where(valid, dx / metres, east)
    light = (0.7071 + 0.5 * (south + east)) / np.sqrt(1 + south ** 2 + east ** 2)
    shade = np.where(np.isfinite(h), light - 0.7071, 0).clip(-0.74, 0.30)[1:-1, 1:-1]
    shade = np.nan_to_num(shade)
    interval = 1000 * 0.3048
    slope = np.hypot(*derivatives)
    distance = np.abs(h - interval * np.round(h / interval)) / np.maximum(slope, 0.1)
    line = np.where(slope > 0.1, np.clip(1.05 - distance, 0, 1), 0)[1:-1, 1:-1]
    line = np.nan_to_num(line)
    rgb = np.asarray(base.convert("RGB").resize((SIZE, SIZE), Image.Resampling.BICUBIC), np.float32)
    # Cool the sand-colored OSM paper, preserve hydrography and subdue minor streets.
    blue = (rgb[:, :, 2] > rgb[:, :, 0] + 15) & (rgb[:, :, 2] > rgb[:, :, 1])
    rgb = rgb * 0.79 + np.array([45, 50, 53], np.float32)
    rgb += np.array([-12, 0, 6], np.float32)
    rgb += np.where(blue, 0, 91 * shade)[:, :, None]
    alpha = np.where(blue, 0, line * 0.55)[:, :, None]
    rgb = rgb * (1 - alpha) + alpha * np.array([111, 77, 52], np.float32)
    return Image.fromarray(rgb.clip(0, 255).astype(np.uint8))


def tile_image(db, z, x, y):
    """Read an XYZ address from the TMS database and detach its pixels from the decoder."""
    key = (z, x, (1 << z) - 1 - y)
    sql = "SELECT tile_data FROM tiles WHERE zoom_level=? AND tile_column=? AND tile_row=?"
    row = db.execute(sql, key).fetchone()
    if row is None:
        raise ValueError(f"Missing OSM tile {z}/{x}/{y}")
    with Image.open(io.BytesIO(row[0])) as image:
        return image.convert("RGB")


def replace_tile(db, z, x, y, image):
    """Replace one existing TMS raster inside the staging transaction."""
    png = io.BytesIO()
    image.save(png, "PNG", compress_level=3)
    sql = "UPDATE tiles SET tile_data=? WHERE zoom_level=? AND tile_column=? AND tile_row=?"
    db.execute(sql, (png.getvalue(), z, x, (1 << z) - 1 - y))


def overviews(db, cells):
    """Propagate only covered child quadrants to prevent flat parent flashes during scene changes."""
    for zoom in range(11, 7, -1):
        parents = {(x // 2, y // 2) for x, y in cells}
        for x, y in sorted(parents):
            parent = tile_image(db, zoom, x, y).resize((SIZE, SIZE), Image.Resampling.BICUBIC)
            for i in range(2):
                for j in range(2):
                    child = x * 2 + i, y * 2 + j
                    if child in cells:
                        tile = tile_image(db, zoom + 1, *child)
                        half = SIZE // 2
                        parent.paste(tile.resize((half, half), Image.Resampling.LANCZOS), (i * half, j * half))
            replace_tile(db, zoom, x, y, parent)
        cells = parents


def build(args, cells, tracks):
    """Publish a copy with traceable inputs, leaving unprocessed OSM tiles intact."""
    config = json.loads(args.map.read_text(encoding="utf-8"))
    layer = config["map"]["layers"][0]
    base = args.map.parent / layer["uri"]
    out = args.map.with_suffix(".relief.json")
    target = out.with_suffix(".mbtiles")
    if target.resolve() == base.resolve() or layer["format"] != "png" or layer["maxDataLevel"] != 12:
        raise ValueError("Expected the z12 PNG tour base")
    dem, water = args.mosaic / "DEM.tif", args.mosaic / "WBM.tif"
    provenance = args.mosaic / "manifest.json"
    pack = json.loads(provenance.read_text(encoding="utf-8"))
    if (pack["source"]["product"] != "Copernicus GLO-30" or
            pack["vertical_transform"] != "EPSG:4326+3855 to EPSG:4979" or
            any(pack["sha256"][p.name] != digest(p) for p in (dem, water))):
        raise ValueError("Expected the pinned P1 EGM2008 DEM and water mask")
    extra = []
    if args.survey:
        report = args.survey.with_suffix(".json")
        info = json.loads(report.read_text(encoding="utf-8"))
        if (info["usage"] != "visual-only" or info["base_sha256"] != pack["sha256"]["ellipsoid.tif"] or
                info["survey_sha256"] != digest(args.survey)):
            raise ValueError("Survey relief and analysis inputs do not share the same base")
        extra = [args.survey, report]
    tmp = target.with_suffix(".partial")
    with (rasterio.open(dem) as d, rasterio.open(water) as w,
          (rasterio.open(args.survey) if args.survey else nullcontext()) as detail,
          sqlite3.connect(base.resolve().as_uri() + "?mode=ro", uri=True) as original, sqlite3.connect(tmp) as db):
        if (d.crs.to_epsg() != 4326 or d.crs != w.crs or d.transform != w.transform or d.shape != w.shape
                or d.transform.b or d.transform.d or d.transform.a <= 0 or d.transform.e >= 0):
            raise ValueError("Expected registered north-up WGS84 P1 DEM and WBM")
        if detail is not None and (detail.crs.to_epsg() != 4979 or detail.tags().get("ROCKY_USAGE") != "visual-only"
                                   or detail.transform.b or detail.transform.d or detail.transform.e >= 0
                                   or detail.transform.a <= 0 or detail.nodata != -9999):
            raise ValueError("Expected registered visual survey heights")
        original.backup(db)
        for x, y in sorted(cells):
            base_tile = tile_image(db, 12, x, y)
            replace_tile(db, 12, x, y, render(base_tile, x, y, (d, w), detail))
        overviews(db, cells)
        if db.execute("PRAGMA quick_check").fetchone() != ("ok",):
            raise ValueError("Invalid derived MBTiles")
    original.close()
    db.close()
    tmp.replace(target)
    # This single-layer, planar chart has no raster detail beyond the last stored tile.
    if len(config["map"]["layers"]) == 1:
        config["terrain"]["maxLevel"] = min(config["terrain"].get("maxLevel", 12), layer["maxDataLevel"])
    layer["uri"] = target.name
    credits = "Hillshade and contours derived from Copernicus DEM GLO-30, EGM2008"
    if args.survey:
        credits += "\nSurvey hillshade: BEV, swisstopo, LGL Baden-Württemberg, BKG (height grid)."
    layer["attribution"]["text"] += "\n" + credits
    config["chartRelief"] = dict(credit=credits, intervalFt=1000, zoom=12, cells=sorted(cells))
    inputs = (args.map, *args.tour, *extra, dem, water, base, provenance, Path(__file__))
    manifest = dict(use="visual hillshade and contours", bounds=args.bounds, cells=sorted(cells),
                    inputs={p.name: digest(p) for p in inputs}, output=digest(target))
    out.with_suffix(".manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    out.with_suffix(".tour.json").write_text(json.dumps({"tracks": tracks}, indent=2), encoding="utf-8")
    out.write_text(json.dumps(config, indent=2), encoding="utf-8")
    print(out, len(cells), "relief tiles", manifest["output"])


def main():
    """Build the chart next to the original map without altering the source pack."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("map", type=Path)
    parser.add_argument("mosaic", type=Path)
    parser.add_argument("--survey", type=Path, help="Optional display-only survey.tif with its survey.json evidence")
    parser.add_argument("--tour", type=Path, action="append", help="Repeat to compose one ordered tour")
    parser.add_argument("--bounds", type=float, nargs=4, metavar=("WEST", "SOUTH", "EAST", "NORTH"))
    args = parser.parse_args()
    args.tour = args.tour or [Path(__file__).with_name("valley-tour.json")]
    tracks = [t for path in args.tour for t in json.loads(path.read_text(encoding="utf-8"))["tracks"]]
    if not 1 <= len(tracks) <= 32 or len({t["id"] for t in tracks}) != len(tracks):
        raise ValueError("Expected 1 to 32 uniquely identified tracks")
    cells = coverage(tracks)
    if args.bounds:
        cells.update(region(args.bounds))
    build(args, cells, tracks)


if __name__ == "__main__":
    main()
