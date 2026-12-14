#!/usr/bin/env python3
"""Prepare co-registered GLO-30 trial rasters and a native ellipsoidal analysis pack."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from xml.etree import ElementTree

import numpy as np
from osgeo import gdal, osr

import landing_data


RASTERS = ("DEM", "WBM", "EDM", "FLM", "HEM")
GEOID = "us_nga_egm08_25.tif"
INPUTS = tuple(f"{name}.tif" for name in RASTERS) + (GEOID, "tile.xml")


def digest(path):
    """Hashes one complete input or output file."""
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def grid(dataset):
    """Describes the pixel grid independently of the band's storage format."""
    return (dataset.RasterXSize, dataset.RasterYSize, dataset.GetGeoTransform())


def window(dataset, bounds):
    """Computes a native grid window without any resampling."""
    width, height, transform = grid(dataset)
    west, dx, rx, north, ry, dy = transform
    if not all(map(math.isfinite, transform)) or dx <= 0 or dy >= 0 or rx or ry:
        raise ValueError("Expected a north-up geographic tile")
    if bounds is None:
        return (0, 0, width, height)
    xmin, ymin, xmax, ymax = bounds
    if not all(map(math.isfinite, bounds)) or not xmin < xmax or not ymin < ymax:
        raise ValueError("Bounds must be finite and increasing")
    # Include every native cell intersected by the crop and preserve the original grid alignment.
    left = math.floor((xmin - west) / dx)
    top = math.floor((ymax - north) / dy)
    right = math.ceil((xmax - west) / dx)
    bottom = math.ceil((ymin - north) / dy)
    if min(left, top) < 0 or right > width or bottom > height:
        raise ValueError("Requested bounds extend outside the source tile")
    return (left, top, right - left, bottom - top)


def verify_shift(native_path, ellipsoid_path, env):
    """Checks that the vertical transform preserved the grid and applied the geoid at independent points."""
    native, converted = (gdal.Open(str(path)) for path in (native_path, ellipsoid_path))
    for a, b in zip(grid(native)[2], grid(converted)[2]):
        if not math.isclose(a, b, rel_tol=0, abs_tol=1e-10):
            raise ValueError("Vertical conversion changed the geographic sample grid")
    if grid(native)[:2] != grid(converted)[:2]:
        raise ValueError("Vertical conversion changed the sample count")
    width, height, transform = grid(native)
    points = [(width * column // 4, height * row // 4) for column, row in ((1, 1), (2, 2), (3, 3))]
    locations = [gdal.ApplyGeoTransform(transform, x + 0.5, y + 0.5) for x, y in points]
    query = "".join(f"{lon:.14f} {lat:.14f} 0\n" for lon, lat in locations)
    output = subprocess.run(["gdaltransform", "-s_srs", "EPSG:4326+3855", "-t_srs", "EPSG:4979"],
                            input=query, text=True, capture_output=True, check=True, env=env)
    offsets = [float(line.split()[2]) for line in output.stdout.splitlines()]
    if len(offsets) != len(points):
        raise ValueError("Incomplete geoid check")
    measured = []
    for (x, y), (lon, lat), offset in zip(points, locations, offsets, strict=True):
        value = float(native.ReadAsArray(x, y, 1, 1)[0, 0])
        shifted = float(converted.ReadAsArray(x, y, 1, 1)[0, 0])
        if not math.isfinite(offset) or abs(offset) < 0.01 or not math.isclose(
                shifted, value + offset, abs_tol=0.005, rel_tol=0):
            raise ValueError(f"Could not verify geoid correction at {lon}, {lat}")
        measured.append({"lon": lon, "lat": lat, "offset_m": offset})
    return measured


def water_texture(mask_path, output):
    """Encodes supported water classes as coverage, leaving the categorical source untouched."""
    mask = gdal.Open(str(mask_path))
    width, height, transform = grid(mask)
    alpha = np.isin(mask.ReadAsArray(), (1, 2, 3)).astype(np.uint8) * 255
    with_alpha = gdal.GetDriverByName("GTiff").Create(
        str(output), width, height, 4, gdal.GDT_Byte, options=["TILED=YES", "COMPRESS=DEFLATE", "ALPHA=YES"])
    with_alpha.SetGeoTransform(transform)
    with_alpha.SetProjection(mask.GetProjection())
    for band, value in enumerate((61, 112, 143), 1):
        with_alpha.GetRasterBand(band).Fill(value)
    with_alpha.GetRasterBand(4).WriteArray(alpha)
    with_alpha.FlushCache()


def add_visual_overviews(path):
    """Adds nearest-sample levels for distant rendering and leaves the native samples intact."""
    dataset = gdal.Open(str(path), gdal.GA_Update)
    if dataset.BuildOverviews("NEAREST", [2, 4, 8, 16, 32, 64]) != gdal.CE_None:
        raise ValueError(f"Could not build render overviews for {path.name}")


def open_tile(source, pin):
    """Checks the tile provenance and opens the co-registered raster bands."""
    manifest = json.loads(pin.read_text(encoding="utf-8"))
    if manifest.get("product") != "Copernicus GLO-30" or not manifest.get("tile") or not manifest.get("tile_version"):
        raise ValueError("Pin must identify the GLO-30 tile and its version")
    if set(manifest["sha256"]) != set(INPUTS):
        raise ValueError("Pin must list all DEM, mask, tile metadata and geoid inputs")
    for name in INPUTS:
        if digest(source / name) != manifest["sha256"][name]:
            raise ValueError(f"Source hash mismatch for {name}")
    version = next((node.text for node in ElementTree.parse(source / "tile.xml").iter()
                    if node.tag.rsplit("}", 1)[-1] == "demTileVersion"), None)
    if version != str(manifest["tile_version"]):
        raise ValueError("Tile XML version does not agree with the pin")
    datasets = {name: gdal.Open(str(source / f"{name}.tif")) for name in RASTERS}
    native_grid = grid(datasets["DEM"])
    crs = datasets["DEM"].GetSpatialRef()
    if not crs or not crs.IsGeographic():
        raise ValueError("The GLO-30 source must use geographic coordinates")
    for name, dataset in datasets.items():
        if dataset.RasterCount != 1 or grid(dataset) != native_grid or not crs.IsSame(dataset.GetSpatialRef()):
            raise ValueError(f"{name} does not match the DEM sample grid and CRS")
    return manifest, datasets


def mosaic(tiles, bounds):
    """Joins congruent native grids and rejects gaps or overlaps within the requested area."""
    first = tiles[0]["DEM"]
    _, _, (west, dx, _, north, _, dy) = grid(first)
    crs = first.GetSpatialRef()
    boxes = []
    for tile in tiles:
        width, height, (x, sx, rx, y, ry, sy) = grid(tile["DEM"])
        col, row = (x - west) / dx, (y - north) / dy
        if (rx or ry or sx != dx or sy != dy or not crs.IsSame(tile["DEM"].GetSpatialRef()) or
                abs(col - round(col)) > 1e-6 or abs(row - round(row)) > 1e-6):
            raise ValueError("GLO-30 mosaic tiles must use the same native sample grid")
        x0, y0 = round(col), round(row)
        boxes.append((x0, y0, x0 + width, y0 + height))
    datasets = {name: gdal.BuildVRT("", [tile[name] for tile in tiles], strict=True) for name in RASTERS}
    reference = datasets["DEM"]
    crop = window(reference, bounds)
    origin = reference.GetGeoTransform()
    left = round((origin[0] - west) / dx) + crop[0]
    top = round((origin[3] - north) / dy) + crop[1]
    right, bottom = left + crop[2], top + crop[3]
    for i, (x0, y0, x1, y1) in enumerate(boxes):
        if any(max(x0, a) < min(x1, c) and max(y0, b) < min(y1, d) for a, b, c, d in boxes[:i]):
            raise ValueError("Overlapping GLO-30 mosaic tiles")
    covered = sum(max(0, min(right, x1) - max(left, x0)) * max(0, min(bottom, y1) - max(top, y0))
                  for x0, y0, x1, y1 in boxes)
    if covered != crop[2] * crop[3]:
        raise ValueError("The requested GLO-30 mosaic contains missing source cells")
    if any(grid(dataset) != grid(reference) for dataset in datasets.values()):
        raise ValueError("The assembled layers have different sample grids")
    return datasets


def landing_region(dataset, bounds, selection):
    """Default to the requested terrain crop and reject a separate inventory outside it."""
    if bounds is None:
        width, height, (west, dx, _, north, _, dy) = grid(dataset)
        bounds = (west, north + height * dy, west + width * dx, north)
    if selection is None:
        return bounds
    west, south, east, north = selection
    if not (bounds[0] <= west < east <= bounds[2] and bounds[1] <= south < north <= bounds[3]):
        raise ValueError("Landing bounds must be an increasing rectangle inside the terrain region")
    return selection


def prepare(source, output, pin, bounds, extra_tiles=(), *, landing_bounds=None, openaip=None,
            swiss_obstacles=None, outlandings_cup=None, native_boundary_level=0):
    """Publishes one tile or a native-grid mosaic and its quality evidence atomically."""
    gdal.UseExceptions()
    if not 0 <= native_boundary_level <= 13:
        raise ValueError("Native boundary refinement must be between zero and the scene maximum level of 13")
    if output.exists():
        raise FileExistsError(output)
    inventory = any((openaip, swiss_obstacles, outlandings_cup))
    if landing_bounds is not None and not inventory:
        raise ValueError("Landing bounds require at least one local inventory source")
    manifest, datasets = open_tile(source, pin)
    provenance = manifest
    title = f'{manifest["tile"]} · GLO-30 trial'
    if extra_tiles:
        opened = [open_tile(Path(path), Path(pin_path)) for path, pin_path in extra_tiles]
        pins = [manifest, *(item[0] for item in opened)]
        if any(item["sha256"][GEOID] != manifest["sha256"][GEOID] for item in pins):
            raise ValueError("All GLO-30 mosaic tiles must use the same geoid")
        datasets = mosaic([datasets, *(item[1] for item in opened)], bounds)
        provenance = {"product": "Copernicus GLO-30", "tiles": pins}
        title = "GLO-30 regional trial"
    crop = window(datasets["DEM"], bounds)
    paths = os.pathsep.join((str(source), *osr.GetPROJSearchPaths()))
    env = dict(os.environ, PROJ_NETWORK="OFF", PROJ_DATA=paths, PROJ_LIB=paths)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="copernicus-", dir=output.parent) as temp:
        staged = Path(temp) / "pack"
        staged.mkdir()
        landing = None
        if inventory:
            region = landing_region(datasets["DEM"], bounds, landing_bounds)
            landing = landing_data.write_package(staged / "landing.json", region, openaip, swiss_obstacles, outlandings_cup)
        for name, dataset in datasets.items():
            path = staged / f"{name}.tif"
            gdal.Translate(str(path), dataset, srcWin=crop, creationOptions=["TILED=YES", "COMPRESS=DEFLATE"])
        ellipsoid = staged / "ellipsoid.tif"
        subprocess.run(["gdalwarp", "-q", "-s_srs", "EPSG:4326+3855", "-t_srs", "EPSG:4979",
                        "-vshift", "-r", "near", "-dstnodata", "-9999", "-co", "TILED=YES",
                        "-co", "COMPRESS=DEFLATE", str(staged / "DEM.tif"), str(ellipsoid)], env=env, check=True)
        checks = verify_shift(staged / "DEM.tif", ellipsoid, env)
        subprocess.run([sys.executable, Path(__file__).with_name("pack-dem.py"),
                        ellipsoid, staged / "terrain.dem", "--copernicus-quality", staged], check=True)

        quality = {}
        for name in ("WBM", "EDM", "FLM"):
            band = gdal.Open(str(staged / f"{name}.tif"))
            values, counts = np.unique(band.ReadAsArray(), return_counts=True)
            quality[name] = {str(int(value)): int(count) for value, count in zip(values, counts, strict=True)}
            band = None
        material = staged / "water-material.tif"
        water_texture(staged / "WBM.tif", material)
        for path in (ellipsoid, material):
            add_visual_overviews(path)
        # Keep the finest mesh spacing with 32 intervals at level 13 instead of 16 at level 14.
        scene = {"map": {"name": title, "layers": [
            {"type": "GDALElevation", "uri": ellipsoid.name, "name": "Copernicus GLO-30 ellipsoidal"},
            {"type": "GDALImage", "uri": material.name, "name": "Copernicus surface water coverage"},
        ]}, "terrain": {"syntheticColor": True, "syntheticWaterMask": True, "maxLevel": 13,
                        "tileSize": 33, "tilePixelSize": 512, "pixelError": 256, "prefetchMargin": 1800}}
        if native_boundary_level:
            scene["terrain"]["nativeBoundaryLevel"] = native_boundary_level
        (staged / "scene.json").write_text(json.dumps(scene, indent=2) + "\n", encoding="utf-8")
        report = {"source": provenance, "usage": "evaluation only", "native_crop": crop,
                  "vertical_transform": "EPSG:4326+3855 to EPSG:4979", "geoid_checks": checks,
                  "quality_counts": quality, "gdal_version": gdal.VersionInfo(),
                  "sha256": {file.name: digest(file) for file in sorted(staged.iterdir())}}
        if landing:
            if landing["sha256"] != report["sha256"]["landing.json"]:
                raise ValueError("Landing inventory changed during packaging")
            report["landing"] = landing
        (staged / "manifest.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        staged.rename(output)


def main():
    """Reads the pinned local GLO-30 tile and writes one evaluation package."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--pin", required=True, type=Path)
    parser.add_argument("--tile", action="append", nargs=2, metavar=("SOURCE", "PIN"), default=[])
    parser.add_argument("--bounds", type=float, nargs=4, metavar=("WEST", "SOUTH", "EAST", "NORTH"))
    parser.add_argument("--native-boundary-level", type=int, default=0,
                        help="Refine visible DEM edge tiles up to this level (default 0, disabled)")
    parser.add_argument("--openaip", type=Path, help="Local openaip-dach.json Core API snapshot for Q0 landing.json")
    landing_data.add_options(parser)
    args = parser.parse_args()
    prepare(args.source.resolve(), args.output.resolve(), args.pin, args.bounds, args.tile,
            landing_bounds=args.landing_bounds, openaip=args.openaip, swiss_obstacles=args.swiss_obstacles,
            outlandings_cup=args.outlandings_cup, native_boundary_level=args.native_boundary_level)


if __name__ == "__main__":
    main()
