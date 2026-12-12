# /// script
# requires-python = ">=3.10"
# dependencies = ["numpy", "pillow", "pmtiles==3.8.2", "rasterio", "requests"]
# ///
"""Prepare a local, visual-only relief edition of a Rocky tour's OSM chart."""

import argparse
import hashlib
import io
import json
import math
from pathlib import Path
import sqlite3

import numpy as np
from PIL import Image
from pmtiles.reader import Reader, deserialize_directory, find_tile, zxy_to_tileid
import rasterio
import requests
from requests.adapters import HTTPAdapter
from urllib3.util.retry import Retry

ZOOM = 14
SIZE = 512
WORLD = 2 * math.pi * 6378137
SOURCE = "https://download.mapterhorn.com"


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


def extract(url, cells, cache):
    """Collect adjacent PMTiles ranges in one request, pinning a single archive revision per extract."""
    session = requests.Session()
    session.mount("https://", HTTPAdapter(max_retries=Retry(total=4, backoff_factor=1, status_forcelist=[429, 502, 503, 504])))
    tag = None

    def read(offset, length):
        """Refuse a whole-archive response or a changed revision between directory and data reads."""
        nonlocal tag
        span = f"{offset}-{offset + length - 1}"
        with session.get(url, headers={"Range": "bytes=" + span}, stream=True, timeout=60) as response:
            if response.status_code != 206 or not response.headers["Content-Range"].startswith(f"bytes {span}/"):
                raise ValueError(f"Bad range response for {url} {span}: {response.status_code}")
            tag = tag or response.headers["ETag"]
            if response.headers["ETag"] != tag or len(response.content) != length:
                raise ValueError(f"Inconsistent source {url}")
            return response.content

    header = Reader(read).header()
    root = deserialize_directory(read(header["root_offset"], header["root_length"]))
    directories, ranges = {}, []
    folder = cache / hashlib.sha256((url + tag).encode()).hexdigest()[:20]
    folder.mkdir(parents=True, exist_ok=True)
    index = folder / "index.json"
    hashes = json.loads(index.read_text()) if index.exists() else {}
    files = {}
    for x, y in sorted(cells):
        path = folder / f"{ZOOM}-{x}-{y}.webp"
        files[x, y] = path
        if path.exists() and hashes.get(path.name) == digest(path):
            continue
        key = zxy_to_tileid(ZOOM, x, y)
        entry = find_tile(root, key)
        for _ in range(3):
            if not entry or entry.run_length:
                break
            offset = header["leaf_directory_offset"] + entry.offset
            if offset not in directories:
                directories[offset] = deserialize_directory(read(offset, entry.length))
            entry = find_tile(directories[offset], key)
        if not entry or not entry.run_length:
            raise ValueError(f"No z{ZOOM} coverage at {x},{y} in {url}")
        start = header["tile_data_offset"] + entry.offset
        ranges.append((start, start + entry.length, path))

    batches = []
    for item in sorted(ranges):
        if not batches or item[0] - batches[-1][-1][1] > 65536 or item[1] - batches[-1][0][0] > 8388608:
            batches.append([])
        batches[-1].append(item)
    print(url, tag, len(cells), "tiles,", len(batches), "new ranges", flush=True)
    for batch in batches:
        start = batch[0][0]
        block = read(start, batch[-1][1] - start)
        for a, b, path in batch:
            data = block[a - start:b - start]
            with Image.open(io.BytesIO(data)) as tile:
                if tile.size != (SIZE, SIZE) or tile.format != "WEBP" or tile.mode != "RGB":
                    raise ValueError(f"Unexpected Terrarium encoding at {path}")
                tile.load()
            path.write_bytes(data)
            hashes[path.name] = hashlib.sha256(data).hexdigest()
        index.write_text(json.dumps(hashes, sort_keys=True))
    session.close()
    return files, dict(url=url, etag=tag, tiles={p.name: hashes[p.name] for p in files.values()})


def download(cells, cache):
    """Request a one-tile apron for slope gradients across chart and archive edges."""
    groups, tiles, sources = {}, {}, []
    for i, j in cells:
        for x in range(i * 4 - 1, i * 4 + 5):
            for y in range(j * 4 - 1, j * 4 + 5):
                url = f"{SOURCE}/6-{x >> 8}-{y >> 8}.pmtiles"
                groups.setdefault(url, set()).add((x, y))
    for url, keys in sorted(groups.items()):
        files, source = extract(url, keys, cache)
        tiles.update(files)
        sources.append(source)
    return tiles, sources


def relief(x, y, tiles):
    """Average 4x4 Terrarium samples per chart texel, including a one-texel slope apron."""
    heights = np.empty((SIZE + 2, SIZE + 2), np.float32)
    for i in range(-1, 5):
        for j in range(-1, 5):
            left, top = max(-1, i * 128), max(-1, j * 128)
            right, bottom = min(513, i * 128 + 128), min(513, j * 128 + 128)
            with Image.open(tiles[x * 4 + i, y * 4 + j]) as tile:
                box = ((left - i * 128) * 4, (top - j * 128) * 4, (right - i * 128) * 4, (bottom - j * 128) * 4)
                rgb = np.asarray(tile.crop(box), dtype=np.float32)
            h = rgb[:, :, 0] * 256 + rgb[:, :, 1] + rgb[:, :, 2] / 256 - 32768
            if not np.all((h > 0) & (h < 5000)):
                raise ValueError(f"Invalid Alpine relief near {x},{y}")
            heights[top + 1:bottom + 1, left + 1:right + 1] = h.reshape(bottom - top, 4, right - left, 4).mean((1, 3))
    return heights


def orthometric(dem, water, transform, lon, lat):
    """Interpolate only complete land cells of the registered P1 orthometric grid."""
    u = (lon - transform.c) / transform.a - 0.5
    v = (lat[:, None] - transform.f) / transform.e - 0.5
    i, j = np.floor(u).astype(int), np.floor(v).astype(int)
    valid = (i >= 0) & (j >= 0) & (i + 1 < dem.shape[1]) & (j + 1 < dem.shape[0])
    i, j = i.clip(0, dem.shape[1] - 2), j.clip(0, dem.shape[0] - 2)
    heights = np.zeros(valid.shape, np.float32)
    for dx, wx in enumerate((1 - (u - i), u - i)):
        for dy, wy in enumerate((1 - (v - j), v - j)):
            h = dem[j + dy, i + dx]
            valid &= np.isfinite(h) & (water[j + dy, i + dx] == 0)
            heights += wx * wy * h
    return np.where(valid, heights, np.nan)


def render(base, x, y, terrain, grid):
    """Apply northwest lighting and anti-aliased 1,000 ft indices in local ground units."""
    offset = (np.arange(-1, SIZE + 1) + 0.5) / SIZE
    lat = np.arctan(np.sinh(math.pi * (1 - 2 * (y + offset) / 4096)))
    metres = (WORLD / (4096 * SIZE)) * np.cos(lat[:, None])
    south, east = np.gradient(terrain) / metres
    light = (0.7071 + 0.5 * (south + east)) / np.sqrt(1 + south ** 2 + east ** 2)
    shade = (light - 0.7071).clip(-0.74, 0.30)[1:-1, 1:-1]
    h = orthometric(*grid, (x + offset) * 360 / 4096 - 180, np.degrees(lat))
    interval = 1000 * 0.3048
    slope = np.hypot(*np.gradient(h))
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


def build(args, cells, tiles, sources):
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
    with rasterio.open(dem) as d, rasterio.open(water) as w:
        if (d.crs.to_epsg() != 4326 or d.crs != w.crs or d.transform != w.transform or d.shape != w.shape
                or d.transform.b or d.transform.d):
            raise ValueError("Expected registered north-up WGS84 P1 DEM and WBM")
        grid = d.read(1, masked=True).astype(np.float32).filled(np.nan), w.read(1, masked=True).filled(255), d.transform
    tmp = target.with_suffix(".partial")
    with sqlite3.connect(base.resolve().as_uri() + "?mode=ro", uri=True) as original, sqlite3.connect(tmp) as db:
        original.backup(db)
        for x, y in sorted(cells):
            base_tile = tile_image(db, 12, x, y)
            replace_tile(db, 12, x, y, render(base_tile, x, y, relief(x, y, tiles), grid))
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
    credits = "Relief via Mapterhorn | https://mapterhorn.com/attribution/\nContours: Copernicus DEM GLO-30, EGM2008"
    layer["attribution"]["text"] += "\n" + credits
    config["chartRelief"] = dict(credit=credits, intervalFt=1000, zoom=12, cells=sorted(cells))
    inputs = (args.map, args.tour, dem, water, base, provenance, Path(__file__))
    manifest = dict(use="visual hillshade only", mapterhorn=sources, cells=sorted(cells),
                    inputs={p.name: digest(p) for p in inputs}, output=digest(target))
    out.with_suffix(".manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    out.write_text(json.dumps(config, indent=2), encoding="utf-8")
    print(out, len(cells), "relief tiles", manifest["output"])


def main():
    """Build the chart next to the original map without altering the source pack."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("map", type=Path)
    parser.add_argument("mosaic", type=Path)
    parser.add_argument("--tour", type=Path, default=Path(__file__).with_name("valley-tour.json"))
    parser.add_argument("--cache", type=Path, required=True)
    parser.add_argument("--fetch-only", action="store_true")
    args = parser.parse_args()
    cells = coverage(json.loads(args.tour.read_text(encoding="utf-8"))["tracks"])
    tiles, sources = download(cells, args.cache)
    if not args.fetch_only:
        build(args, cells, tiles, sources)


if __name__ == "__main__":
    main()
