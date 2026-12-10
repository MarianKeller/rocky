#!/usr/bin/env python3
"""Build the offline DACH chart demo from published VFR charts and a benchmark data pack."""

import argparse
import json
import math
from pathlib import Path
import re
import shutil
import sqlite3
import tempfile
from zipfile import ZipFile

from osgeo import gdal

from prepare import SITES, check_dem, fetch, run


OFM = "https://storage.googleapis.com/snapshots.openflightmaps.org/live"
SWISS = ("https://data.geo.admin.ch/ch.bazl.luftfahrtkarten-icao/luftfahrtkarten-icao/"
         "luftfahrtkarten-icao_total_50_2056.tif")
OFM_CREDIT = {"text": "Copyright open flightmaps contributors", "href": "https://openflightmaps.org/"}
SWISS_CREDIT = {"text": "Swiss ICAO chart © swisstopo / skyguide / BAZL",
                "href": "https://www.bazl.admin.ch/de/luftfahrtkarte-icao"}
GEM_CREDIT = {"text": "This dataset is produced by Google",
              "href": ("https://developers.google.com/earth-engine/datasets/catalog/"
                       "projects_climate-and-sustainability_assets_gem-15_v1_1")}
LANDMARKS = {
    "de": {"Hamburg": (9.99, 53.55), "Cologne": (6.96, 50.94), "Berlin": (13.40, 52.52),
           "Munich": (11.58, 48.14), "Stuttgart": (9.18, 48.78)},
    "at": {"Bregenz": (9.75, 47.50), "Innsbruck": (11.40, 47.27), "Salzburg": (13.04, 47.80),
           "Vienna": (16.37, 48.21), "Graz": (15.44, 47.07)},
}


def lon(x, n):
    """Returns the longitude of a Web Mercator tile's west edge."""
    return 360.0 * x / n - 180.0


def lat(y, n):
    """Returns the latitude of a Web Mercator XYZ tile's north edge."""
    return math.degrees(math.atan(math.sinh(math.pi * (1.0 - 2.0 * y / n))))


def ofm_mbtiles(source, target, title, landmarks):
    """Packages the combined chart tiles losslessly and flips XYZ rows to MBTiles TMS rows."""
    pattern = re.compile(r"clip/merged/(256|512)/latest/(\d+)/(\d+)/(\d+)\.png")
    by_size = {256: [], 512: []}
    with ZipFile(source) as archive:
        for entry in archive.infolist():
            match = pattern.fullmatch(entry.filename)
            if match:
                size, zoom, x, y = map(int, match.groups())
                if zoom > 24 or not (x < 2**zoom and y < 2**zoom):
                    raise ValueError(f"Invalid XYZ tile {entry.filename}")
                by_size[size].append((zoom, x, y, entry))
        tiles = by_size[512] or by_size[256]
        if not tiles:
            raise RuntimeError(f"No combined raster chart tiles in {source}")
        max_zoom = max(tile[0] for tile in tiles)
        check_zoom = min(10, max_zoom)
        check_n = 2**check_zoom
        available = {(x, y) for zoom, x, y, _ in tiles if zoom == check_zoom}
        missing = [name for name, (longitude, latitude) in landmarks.items()
                   if (int((longitude+180.0)/360.0*check_n),
                       int((1.0-math.asinh(math.tan(math.radians(latitude)))/math.pi)*0.5*check_n)) not in available]
        if missing:
            raise RuntimeError(f"{title} is missing chart tiles at zoom {check_zoom} near {', '.join(missing)}")
        xs = [x for zoom, x, _, _ in tiles if zoom == max_zoom]
        ys = [y for zoom, _, y, _ in tiles if zoom == max_zoom]
        n = 2**max_zoom
        bounds = (lon(min(xs), n), lat(max(ys)+1, n), lon(max(xs)+1, n), lat(min(ys), n))
        metadata = {"name": title, "type": "overlay", "format": "png", "attribution": OFM_CREDIT["text"],
                    "minzoom": str(min(tile[0] for tile in tiles)), "maxzoom": str(max_zoom),
                    "bounds": ",".join(f"{coordinate:.8f}" for coordinate in bounds)}
        with sqlite3.connect(target) as db:
            db.execute("CREATE TABLE metadata (name TEXT PRIMARY KEY, value TEXT NOT NULL)")
            db.execute("CREATE TABLE tiles (zoom_level INTEGER, tile_column INTEGER, tile_row INTEGER, tile_data BLOB)")
            # Keep original PNG alpha at national borders so neighboring chart layers can show through.
            db.execute("CREATE UNIQUE INDEX tile_index ON tiles (zoom_level, tile_column, tile_row)")
            db.executemany("INSERT INTO metadata VALUES (?, ?)", metadata.items())
            db.executemany("INSERT INTO tiles VALUES (?, ?, ?, ?)",
                           ((zoom, x, 2**zoom-1-y, archive.read(entry)) for zoom, x, y, entry in tiles))
    print(f"{title}: {len(tiles)} tiles, zoom {metadata['minzoom']}–{max_zoom}, bounds {metadata['bounds']}")


def prepare(args):
    """Stages verified chart imagery and keeps openAIP available as a selectable vector layer."""
    output = args.output.resolve()
    if output.exists():
        raise ValueError(f"Output already exists: {output}")
    output.parent.mkdir(parents=True, exist_ok=True)
    cache = args.cache.resolve()
    cache.mkdir(parents=True, exist_ok=True)
    layout = json.loads((args.pack / "dach.map.json").read_text(encoding="utf-8"))
    manifest = json.loads((args.pack / "manifest.json").read_text(encoding="utf-8"))
    if not any(layer.get("type") == "StyledFeature" and layer.get("name") == "openAIP"
               for layer in layout["map"]["layers"]):
        raise ValueError("The source pack must contain the openAIP benchmark map")

    with tempfile.TemporaryDirectory(prefix="rocky-chart-", dir=output.parent) as work:
        staging = Path(work) / "pack"
        staging.mkdir()
        swiss = fetch(SWISS, cache / "icao-ch-2026.tif")
        if gdal.Open(str(swiss)) is None:
            raise RuntimeError(f"Cannot read Swiss chart {swiss}")
        shutil.copy2(swiss, staging / swiss.name)
        layers = [{"type": "GDALImage", "name": "Switzerland ICAO 1:500,000 (2026)",
                   "uri": swiss.name, "attribution": SWISS_CREDIT}]
        charts = [{"country": "CH", "edition": "2026-03-19", "official": True, "source": SWISS, "file": swiss.name}]
        areas = (("de", "ed", "Germany", args.germany_airac or args.airac),
                 ("at", "lovv", "Austria", args.airac))
        for iso, code, name, cycle in areas:
            url = f"{OFM}/{cycle}/tiles/{code}/noninteractive/epsg3857/slippyTiles_clipped.zip"
            source = fetch(url, cache / f"ofm-{iso}-{cycle}.zip")
            filename = f"ofm-{iso}-{cycle}.mbtiles"
            title = f"{name} VFR chart (open flightmaps {cycle})"
            ofm_mbtiles(source, staging / filename, title, LANDMARKS[iso])
            layers.append({"type": "MBTilesImage", "name": title, "uri": filename, "attribution": OFM_CREDIT})
            charts.append({"country": iso.upper(), "airac": cycle, "official": False, "source": url, "file": filename})

        if args.regional_dem:
            dem = staging / "gem15-dach-overview.tif"
            run("gdal_translate", "-q", "-ovr", "2", "-of", "COG", "-co", "COMPRESS=DEFLATE",
                "-co", "PREDICTOR=FLOATING_POINT", args.regional_dem, dem)
            check_dem(dem, SITES)
            layers.append({"type": "GDALElevation", "name": "This dataset is produced by Google (DACH overview)",
                           "uri": dem.name, "maxDataLevel": 10, "attribution": GEM_CREDIT})
            manifest["regional_terrain"] = {"file": dem.name, "source": args.regional_dem.name, "gdal_overview": 2}
        for layer in layout["map"]["layers"]:
            if layer["type"] == "StyledFeature":
                layer["open"] = False
            elif layer["type"] == "GDALElevation":
                layer["attribution"] = GEM_CREDIT
            layers.append(layer)
        for source in (*args.pack.glob("gem15-*.tif"), args.pack / "openaip.gpkg"):
            shutil.copy2(source, staging)
        layout["map"] = {"name": "DACH VFR chart demo", "layers": layers}
        manifest["charts"] = charts
        (staging / "dach-chart.map.json").write_text(json.dumps(layout, indent=2) + "\n", encoding="utf-8")
        (staging / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        staging.rename(output)


def main():
    """Accepts a prepared offline benchmark pack and the cycle of the published chart tiles."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pack", type=Path, required=True)
    parser.add_argument("--cache", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--airac", required=True, help="Four-digit open flightmaps AIRAC cycle")
    parser.add_argument("--germany-airac", help="Use a different cycle for Germany when its archive is incomplete")
    parser.add_argument("--regional-dem", type=Path, help="Optional native DACH GEM-15 COG for regional relief")
    args = parser.parse_args()
    if not all(re.fullmatch(r"[0-9]{4}", cycle) for cycle in (args.airac, args.germany_airac or args.airac)):
        parser.error("AIRAC cycle identifiers must be four digits")
    prepare(args)


if __name__ == "__main__":
    main()
