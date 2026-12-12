#!/usr/bin/env python3
"""Prepare one co-registered GLO-30 trial tile and native ellipsoidal analysis pack."""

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


def prepare(source, output, pin, bounds):
    """Validates pinned inputs and publishes the tile and its quality evidence in one directory."""
    gdal.UseExceptions()
    if output.exists():
        raise FileExistsError(output)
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
    crop = window(datasets["DEM"], bounds)
    paths = os.pathsep.join((str(source), *osr.GetPROJSearchPaths()))
    env = dict(os.environ, PROJ_NETWORK="OFF", PROJ_DATA=paths, PROJ_LIB=paths)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="copernicus-", dir=output.parent) as temp:
        staged = Path(temp) / "pack"
        staged.mkdir()
        for name, dataset in datasets.items():
            path = staged / f"{name}.tif"
            gdal.Translate(str(path), dataset, srcWin=crop, creationOptions=["TILED=YES", "COMPRESS=DEFLATE"])
        ellipsoid = staged / "ellipsoid.tif"
        subprocess.run(["gdalwarp", "-q", "-s_srs", "EPSG:4326+3855", "-t_srs", "EPSG:4979",
                        "-vshift", "-r", "near", "-dstnodata", "-9999", "-co", "TILED=YES",
                        "-co", "COMPRESS=DEFLATE", str(staged / "DEM.tif"), str(ellipsoid)], env=env, check=True)
        checks = verify_shift(staged / "DEM.tif", ellipsoid, env)
        subprocess.run([sys.executable, Path(__file__).with_name("pack-dem.py"),
                        ellipsoid, staged / "terrain.dem"], check=True)

        quality = {}
        for name in ("WBM", "EDM", "FLM"):
            band = gdal.Open(str(staged / f"{name}.tif"))
            values, counts = np.unique(band.ReadAsArray(), return_counts=True)
            quality[name] = {str(int(value)): int(count) for value, count in zip(values, counts, strict=True)}
            band = None
        material = staged / "water-material.tif"
        water_texture(staged / "WBM.tif", material)
        scene = {"map": {"name": f'{manifest["tile"]} · GLO-30 trial', "layers": [
            {"type": "GDALElevation", "uri": ellipsoid.name, "name": "Copernicus GLO-30 ellipsoidal"},
            {"type": "GDALImage", "uri": material.name, "name": "Copernicus surface water coverage"},
        ]}, "terrain": {"syntheticColor": True, "syntheticWaterMask": True, "maxLevel": 14}}
        (staged / "scene.json").write_text(json.dumps(scene, indent=2) + "\n", encoding="utf-8")
        report = {"source": manifest, "usage": "evaluation only", "native_crop": crop,
                  "vertical_transform": "EPSG:4326+3855 to EPSG:4979", "geoid_checks": checks,
                  "quality_counts": quality, "gdal_version": gdal.VersionInfo(),
                  "sha256": {file.name: digest(file) for file in sorted(staged.iterdir())}}
        (staged / "manifest.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        staged.rename(output)


def main():
    """Reads the pinned local GLO-30 tile and writes one evaluation package."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--pin", required=True, type=Path)
    parser.add_argument("--bounds", type=float, nargs=4, metavar=("WEST", "SOUTH", "EAST", "NORTH"))
    args = parser.parse_args()
    prepare(args.source.resolve(), args.output.resolve(), args.pin, args.bounds)


if __name__ == "__main__":
    main()
