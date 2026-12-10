#!/usr/bin/env python3
"""Build an offline Rocky demo with a worldwide Natural Earth vector basemap."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import tempfile

from osgeo import gdal

from prepare import SITES, check_dem, fetch, run


NATURAL_EARTH = "https://naciscdn.org/naturalearth"
MAX_ZOOM = 6
SOURCES = (
    ("110m/physical/ne_110m_land", "land", 0, 2),
    ("50m/physical/ne_50m_land", "land", 3, 4),
    ("10m/physical/ne_10m_land", "land", 5, MAX_ZOOM),
    ("10m/physical/ne_10m_lakes", "lakes", 3, MAX_ZOOM),
    ("10m/physical/ne_10m_rivers_lake_centerlines", "rivers", 4, MAX_ZOOM),
    ("10m/cultural/ne_10m_admin_0_boundary_lines_land", "borders", 2, MAX_ZOOM),
    ("10m/cultural/ne_10m_roads", "roads", 5, MAX_ZOOM),
)
GEM_CREDIT = {"text": "This dataset is produced by Google",
              "href": ("https://developers.google.com/earth-engine/datasets/catalog/"
                       "projects_climate-and-sustainability_assets_gem-15_v1_1")}


def pad_ocean_tiles(root, scratch):
    """Adds decodable empty tiles for ocean, since the current reader expects a resource for every XYZ request."""
    # MVT v2 layer named empty, with one dummy point and extent 4096. Rocky skips point geometry in this pass.
    layer = b"\x0a\x05empty\x12\x07\x18\x01\x22\x03\x09\x00\x00\x28\x80\x20\x78\x02"
    dummy = scratch / "empty.pbf"
    payload = b"\x1a" + bytes([len(layer)]) + layer
    dummy.write_bytes(payload)
    driver = gdal.OpenEx(str(dummy), gdal.OF_VECTOR, ["MVT"], ["X=0", "Y=0", "Z=0", "METADATA_FILE="])
    if driver is None or driver.GetLayerCount() != 1:
        raise RuntimeError("The local GDAL build cannot decode the ocean placeholder")
    count = 0
    for z in range(MAX_ZOOM + 1):
        for x in range(2**z):
            column = root / str(z) / str(x)
            column.mkdir(parents=True, exist_ok=True)
            for y in range(2**z):
                tile = column / f"{y}.pbf"
                if not tile.exists():
                    tile.write_bytes(payload)
                    count += 1
    return count


def build_basemap(cache, staging, scratch):
    """Generalizes Natural Earth layers and writes XYZ MVT with a bounded tile size."""
    gpkg = scratch / "natural-earth.gpkg"
    config = {}
    assets = []
    for path, target, min_zoom, max_zoom in SOURCES:
        url = f"{NATURAL_EARTH}/{path}.zip"
        name = path.split("/")[-1]
        source = fetch(url, cache / f"{name}.zip")
        mode = ("-update",) if gpkg.exists() else ()
        # Natural Earth already generalizes land at the three source scales. Keep only the geometry for these styles.
        run("ogr2ogr", "-f", "GPKG", *mode, "-select", "scalerank", "-nln", name,
            "-clipsrc", "-180", "-85.05112878", "180", "85.05112878", "-makevalid", "-nlt", "PROMOTE_TO_MULTI",
            gpkg, f"/vsizip/{source}/{name}.shp")
        config[name] = {"target_name": target, "minzoom": min_zoom, "maxzoom": max_zoom}
        assets.append({"url": url, "sha256": hashlib.sha256(source.read_bytes()).hexdigest()})
    spec = scratch / "mvt.json"
    spec.write_text(json.dumps(config), encoding="utf-8")
    root = staging / "natural-earth"
    run("ogr2ogr", "-f", "MVT", "-dsco", f"MAXZOOM={MAX_ZOOM}", "-dsco", f"CONF={spec}",
        "-dsco", "SIMPLIFICATION=3", "-dsco", "COMPRESS=NO", "-dsco", "MAX_SIZE=350000", root, gpkg)
    empty = pad_ocean_tiles(root, scratch)
    print(f"Natural Earth tiles: {sum(4**z for z in range(MAX_ZOOM+1)) - empty} data, {empty} ocean")
    return assets


def natural_earth_layer():
    """Returns a Rocky style that keeps less important geographic features out of wide views."""
    source = {"type": "vector", "tiles": ["natural-earth/{z}/{x}/{y}.pbf"], "maxzoom": MAX_ZOOM}
    paint = []
    for name, kind, color, zoom, width in (("land", "fill", "#e4d8b8", 0, 0),
                                          ("lakes", "fill", "#8ab7ce", 3, 0),
                                          ("rivers", "line", "#4a91b2", 4, 1.1),
                                          ("borders", "line", "#82786d", 2, 1.4),
                                          ("roads", "line", "#aa8051", 5, 1.3)):
        style = {f"{kind}-color": color}
        if width:
            style["line-width"] = width
        paint.append({"id": name, "type": kind, "source": "world", "source-layer": name,
                      "minzoom": zoom, "paint": style})
    return {"type": "StyledFeature", "name": "Natural Earth worldwide basemap",
            "attribution": {"text": "Made with Natural Earth", "href": "https://www.naturalearthdata.com/"},
            "maxDataLevel": 12, "style": {"version": 8, "sources": {"world": source}, "layers": paint}}


def prepare(args):
    """Stages a self-contained map and preserves the terrain pack's vertical-datum metadata."""
    output = args.output.resolve()
    if output.exists():
        raise ValueError(f"Output already exists: {output}")
    output.parent.mkdir(parents=True, exist_ok=True)
    cache = args.cache.resolve()
    cache.mkdir(parents=True, exist_ok=True)
    config = json.loads((args.pack / "dach.map.json").read_text(encoding="utf-8"))
    manifest = json.loads((args.pack / "manifest.json").read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory(prefix="rocky-world-", dir=output.parent) as temp:
        scratch = Path(temp)
        staging = scratch / "pack"
        staging.mkdir()
        assets = build_basemap(cache, staging, scratch)
        layers = [natural_earth_layer()]
        if args.regional_terrain:
            name = "gem15-dach-overview.tif"
            run("gdal_translate", "-q", "-ovr", "2", "-of", "COG", "-co", "COMPRESS=DEFLATE",
                "-co", "PREDICTOR=FLOATING_POINT", args.regional_terrain, staging / name)
            check_dem(staging / name, SITES)
            layers.append({"type": "GDALElevation", "name": "GEM-15 regional terrain", "uri": name,
                           "maxDataLevel": 10, "attribution": GEM_CREDIT})
            manifest["regional_render_terrain"] = {"file": name, "source": args.regional_terrain.name,
                                                   "gdal_overview": 2}
        for layer in config["map"]["layers"]:
            if layer["type"] == "GDALElevation":
                layer["attribution"] = GEM_CREDIT
            layers.append(layer)
        for source in (*args.pack.glob("gem15-*.tif"), args.pack / "openaip.gpkg"):
            shutil.copy2(source, staging)
        config["map"].update({"name": "World basemap | openAIP | GEM-15", "layers": layers})
        config["terrain"].update({"backgroundColor": "#8ab7ce", "lighting": True})
        manifest["basemap"] = {"provider": "Natural Earth", "format": "XYZ MVT", "max_source_zoom": MAX_ZOOM,
                               "latitude_limit": 85.05112878, "assets": assets}
        (staging / "world.map.json").write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
        (staging / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        staging.rename(output)


def main():
    """Accepts the existing openAIP/GEM-15 pack and an optional regional render overview."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pack", type=Path, required=True)
    parser.add_argument("--cache", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--regional-terrain", type=Path, help="Native DACH GEM-15 COG for the regional render overview")
    prepare(parser.parse_args())


if __name__ == "__main__":
    main()
