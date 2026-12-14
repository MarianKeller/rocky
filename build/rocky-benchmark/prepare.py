#!/usr/bin/env python3
"""Prepare offline DACH data for rocky_benchmark using GDAL and bounded download caches."""

import argparse
import concurrent.futures
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile
from urllib.parse import urljoin
from urllib.request import urlopen

from osgeo import gdal, osr

import landing_data
import openaip


GEM = "https://storage.googleapis.com/climate-and-sustainability/gem-15_v1.1.0/stac/gem-15/"
GEOID = "https://cdn.proj.org/us_nga_egm08_25.tif"
DACH = (5.8, 45.7, 17.2, 55.2)
SITES = {"berlin": (13.405, 52.52), "zurich": (8.5417, 47.3769), "innsbruck": (11.4041, 47.2692)}
NODATA = "-9999"


def run(*arguments, env=None):
    """Runs one data conversion or download, surfacing its exit status."""
    subprocess.run(arguments, check=True, env=env)


def fetch(url, path, size=None):
    """Downloads to a resumable partial file and publishes only a completed object."""
    if path.is_file() and (size is None or path.stat().st_size == size):
        return path
    partial = path.with_suffix(path.suffix + ".part")
    run("curl", "--fail", "--location", "--silent", "--show-error", "--retry", "3",
        "--connect-timeout", "15", "--speed-limit", "512", "--speed-time", "60",
        "--user-agent", "Rocky offline benchmark data preparation",
        "--continue-at", "-", "--output", partial, url)
    if not partial.stat().st_size or (size is not None and partial.stat().st_size != size):
        raise RuntimeError(f"Incomplete download: {url}")
    partial.replace(path)
    return path


def stac_json(url):
    """Reads a small GEM-15 STAC catalog or item with a bounded connection timeout."""
    with urlopen(url, timeout=30) as response:
        return json.load(response)


def gem_assets(bounds):
    """Selects the expected one-degree DTM assets from the corresponding STAC catalogs."""
    catalogs = {}
    for y in range(math.floor(bounds[1]), math.ceil(bounds[3])):
        for x in range(math.floor(bounds[0]), math.ceil(bounds[2])):
            catalog = urljoin(GEM, f"p{y // 10 * 10}_p{x // 10 * 10}/catalog.json")
            if catalog not in catalogs:
                catalogs[catalog] = {Path(link["href"]).stem: urljoin(catalog, link["href"])
                                     for link in stac_json(catalog)["links"] if link["rel"] == "item"}
            tile = f"w{x}s{y}"  # GEM names the tile by its west and south edges.
            if tile in catalogs[catalog]:
                yield tile, catalogs[catalog][tile]


def prepare_dem(bounds, output, cache, jobs):
    """Builds an overviewed COG in WGS84 ellipsoidal heights from GEM-15 EGM2008 DTMs."""
    grid = fetch(GEOID, cache / Path(GEOID).name)
    proj_paths = [str(grid.parent), *osr.GetPROJSearchPaths()]
    env = dict(os.environ, PROJ_NETWORK="OFF", PROJ_DATA=os.pathsep.join(proj_paths),
               PROJ_LIB=os.pathsep.join(proj_paths))
    check = subprocess.run(["gdaltransform", "-s_srs", "EPSG:4326+3855", "-t_srs", "EPSG:4979"],
                           input="13.405 52.52 0\n", text=True, capture_output=True, check=True, env=env)
    if not 30.0 < float(check.stdout.split()[2]) < 50.0:
        raise RuntimeError("PROJ did not apply the expected EGM2008 correction at Berlin")
    west, south, east, north = bounds
    with tempfile.TemporaryDirectory(prefix="dem-", dir=cache) as scratch:
        scratch = Path(scratch)

        def warp(entry):
            """Downloads one DTM tile, crops it and applies the EGM2008 vertical shift."""
            tile, url = entry
            item = stac_json(url)
            asset = item["assets"]["dtm"]
            source = fetch(asset["href"], cache / f"gem15-v1.1-{tile}.tif", asset.get("file:size"))
            x0, y0, x1, y1 = item["bbox"]
            clip = [max(west, x0), max(south, y0), min(east, x1), min(north, y1)]
            target = scratch / f"{tile}.tif"
            run("gdalwarp", "-q", "-s_srs", f"EPSG:{asset['proj:epsg']}+3855", "-t_srs", "EPSG:4979",
                "-vshift", "-r", "bilinear", "-tr", "0.00015", "0.00015", "-tap", "-te", *map(str, clip),
                "-dstnodata", NODATA, "-co", "TILED=YES", "-co", "COMPRESS=DEFLATE",
                source, target, env=env)
            return target, {"tile": tile, "url": asset["href"], "size": source.stat().st_size}

        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
            warped = list(pool.map(warp, gem_assets(bounds)))
        if not warped:
            raise RuntimeError(f"No GEM-15 DTM tiles intersect {bounds}")
        vrt = scratch / "mosaic.vrt"
        run("gdalbuildvrt", "-q", "-srcnodata", NODATA, "-vrtnodata", NODATA, vrt,
            *(path for path, _ in warped))
        run("gdal_translate", "-q", "-of", "COG", "-co", "BIGTIFF=IF_SAFER", "-co", "BLOCKSIZE=256",
            "-co", "COMPRESS=DEFLATE", "-co", "PREDICTOR=FLOATING_POINT", "-co", "RESAMPLING=AVERAGE", vrt, output)
    return [asset for _, asset in warped]


def check_dem(path, sites):
    """Rejects missing, invalid, or non-finite terrain at each replay center covered by this COG."""
    data = gdal.Open(str(path))
    if data is None or data.RasterCount != 1:
        raise RuntimeError(f"Cannot read single-band DEM: {path}")
    transform = gdal.InvGeoTransform(data.GetGeoTransform())
    band = data.GetRasterBand(1)
    for site in sites:
        x, y = gdal.ApplyGeoTransform(transform, *SITES[site])
        if not 0 <= x < data.RasterXSize or not 0 <= y < data.RasterYSize:
            raise RuntimeError(f"{site} is outside {path}")
        height = float(band.ReadAsArray(int(x), int(y), 1, 1)[0, 0])
        if not math.isfinite(height) or height == band.GetNoDataValue():
            raise RuntimeError(f"Missing GEM-15 height for {site} in {path}")


def make_map(dem_names, path):
    """Writes a local map with airspace outlines and openAIP point glyphs."""
    names = ("airspaces", "markers")
    sources = {name: {"type": "geojson", "data": {"type": "FeatureCollection", "features": []}}
               for name in names}
    bindings = {name: {"type": "GDAL", "uri": "openaip.gpkg", "layer": name} for name in names}
    paint = [
        {"id": "airspace-fill", "type": "fill", "source": "airspaces", "minzoom": 8,
         "paint": {"fill-color": "#4689ab", "fill-opacity": 0.25}},
        {"id": "airspace-boundary", "type": "line", "source": "airspaces", "minzoom": 8,
         "paint": {"line-color": "#225d87", "line-width": 2.0}},
    ]
    for name, zoom, color in (("airports", 10, "#153a6b"), ("navaids", 11, "#643998"),
                              ("reporting-points", 12, "#174a9e"), ("obstacles", 13, "#a43628"),
                              ("hotspots", 12, "#df851b")):
        paint.append({"id": name, "type": "fill", "source": "markers", "minzoom": zoom,
                      "filter": ["==", ["get", "category"], name], "paint": {"fill-color": color}})
    layers = [{"type": "GDALElevation", "name": "This dataset is produced by Google",
               "uri": name, "maxDataLevel": 13} for name in dem_names]
    layers.append({"type": "StyledFeature", "name": "openAIP", "attribution": openaip.ATTRIBUTION,
                   "sourceBindings": bindings, "maxDataLevel": 16,
                   "style": {"version": 8, "sources": sources, "layers": paint}})
    config = {"map": {"name": "Offline DACH openAIP benchmark", "layers": layers},
              "terrain": {"maxLevel": 16, "lighting": True, "backgroundColor": "#c2bb9d"}}
    path.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")


def prepare(args):
    """Stages a complete data pack and publishes JSON only after all inputs convert successfully."""
    output = args.output.resolve()
    if output.exists():
        raise ValueError(f"Output already exists: {output}")
    cache = args.cache.resolve()
    cache.mkdir(parents=True, exist_ok=True)
    output.parent.mkdir(parents=True, exist_ok=True)
    source = cache / "openaip-dach.json"
    data = openaip.snapshot(source)
    with tempfile.TemporaryDirectory(prefix="rocky-dach-", dir=output.parent) as scratch:
        staging = Path(scratch) / "pack"
        staging.mkdir()
        landing = None
        if args.landing_bounds:
            landing = landing_data.write_package(staging / "landing.json", args.landing_bounds, source,
                                                 args.swiss_obstacles, args.outlandings_cup)
        counts = openaip.prepare_vectors(data, staging / "openaip.gpkg")
        if args.scope == "full":
            regions = {"dach": DACH}
        else:
            regions = {site: (x - 0.10, y - 0.08, x + 0.10, y + 0.08) for site, (x, y) in SITES.items()}
        assets = {}
        for name, bounds in regions.items():
            dem = staging / f"gem15-{name}.tif"
            assets[name] = prepare_dem(bounds, dem, cache, args.jobs)
            check_dem(dem, SITES if args.scope == "full" else (name,))
        make_map([f"gem15-{name}.tif" for name in regions], staging / "dach.map.json")
        checksum = hashlib.sha256()
        with source.open("rb") as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b""):
                checksum.update(chunk)
        manifest = {"scope": args.scope, "dem": "Google GEM-15 v1.1 DTM", "vertical_crs": "WGS84 ellipsoidal",
                    "geoid": GEOID, "bounds": regions, "gem15_assets": assets,
                    "vector": {"provider": "openAIP", "api": data["source"], "snapshot_utc": data["downloaded_utc"],
                               "snapshot_sha256": checksum.hexdigest(), "counts": counts,
                               "attribution": openaip.ATTRIBUTION, "license": openaip.LICENSE_URL},
                    "attribution": "This dataset is produced by Google. Aeronautical data by openAIP."}
        if landing:
            if landing["sources"][0]["sha256"] != checksum.hexdigest():
                raise ValueError("The openAIP snapshot changed during packaging")
            manifest["landing"] = landing
        (staging / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        staging.rename(output)


def main():
    """Parses scope and cache options for the host-side preparation workflow."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scope", choices=("full", "routes"), default="full")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cache", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=3)
    landing_data.add_options(parser)
    args = parser.parse_args()
    if (args.swiss_obstacles or args.outlandings_cup) and not args.landing_bounds:
        parser.error("Additional obstacle and landing data require --landing-bounds")
    if not 1 <= args.jobs <= 12:
        parser.error("--jobs must be 1–12")
    prepare(args)


if __name__ == "__main__":
    main()
