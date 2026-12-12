#!/usr/bin/env python3
"""Build a visual-only national terrain overlay for the Lake Constance evaluation region."""

import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import tempfile
import zipfile

import numpy as np
from osgeo import gdal, osr


PROFILES = {
    # Horizontal CRS, height reference, PROJ grid and maximum input pixel spacing (metres).
    "ch": (2056, 5728, "ch_swisstopo_chgeo2004_ETRS89_LN02.tif", 2.0),
    "de": (25832, 7837, "de_bkg_gcg2016.tif", 1.0),
    "at": (3035, 9274, "at_bev_GEOID_GRS80_Oesterreich.tif", 4.0),
}
OPTIONS = ["TILED=YES", "COMPRESS=DEFLATE", "PREDICTOR=3", "NUM_THREADS=4"]


def digest(path):
    """Fingerprint a local source without loading its entire content."""
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def german_tiles(archive, target):
    """Decode LGL DGM1 post centres, checking the compound reference and every grid coordinate."""
    crs = osr.SpatialReference()
    crs.ImportFromEPSG(25832)
    with zipfile.ZipFile(archive) as files:
        for name in sorted(files.namelist()):
            if not name.endswith(".xyz"):
                continue
            info = files.read(name[:-4] + ".csv")
            if b"ETRS89_UTM32;DE_DHHN2016_NH;DE_AdV_GCG2016_QGH" not in info:
                raise ValueError(f"Unexpected DGM1 reference in {name}")
            x, y = (int(s) * 1000 for s in Path(name).stem.split("_")[2:4])
            xyz = np.fromstring(files.read(name), dtype=np.float64, sep=" ").reshape(-1, 3)
            col, row = xyz[:, 0] - x - 0.5, y + 999.5 - xyz[:, 1]
            if (not np.isfinite(xyz).all() or np.any(col < 0) or np.any(row < 0) or np.any(col >= 1000)
                    or np.any(row >= 1000) or np.any(col != np.floor(col)) or np.any(row != np.floor(row))):
                raise ValueError(f"Invalid DGM1 coordinates in {name}")
            z = np.full((1000, 1000), -9999, np.float32)
            z[row.astype(int), col.astype(int)] = np.where(xyz[:, 2] > 0, xyz[:, 2], -9999)
            dst = target / (Path(name).stem + ".tif")
            ds = gdal.GetDriverByName("GTiff").Create(str(dst), 1000, 1000, 1, gdal.GDT_Float32, options=OPTIONS)
            ds.SetGeoTransform((x, 1, 0, y + 1000, 0, -1))
            ds.SetSpatialRef(crs)
            ds.GetRasterBand(1).SetNoDataValue(-9999)
            ds.GetRasterBand(1).WriteArray(z)
            ds = None
            yield dst


def project(dataset, bounds, crs, nearest=False):
    """Warp horizontal coordinates within 0.01 source pixel. Apply the vertical offset separately."""
    return gdal.Warp("", dataset, format="VRT", srcSRS=f"EPSG:{crs}", dstSRS="EPSG:4326",
                     outputBounds=bounds, xRes=1 / 14400, yRes=1 / 14400, errorThreshold=0.01,
                     resampleAlg="near" if nearest else "bilinear", outputType=gdal.GDT_Float32,
                     dstNodata=-9999, overviewLevel="NONE")


def input_layers(folder, bounds, pins):
    """Validate national source profiles. Keep datasets alive for the lifetime of the warped VRTs."""
    for code, (horizontal, vertical, filename, spacing) in PROFILES.items():
        paths = sorted((folder / code).glob("visible4-*.tif" if code == "at" else "*.tif"))
        if not paths:
            raise ValueError(f"No {code} survey tiles")
        catalog = {}
        if code == "ch":
            # Use only the selected 2 m LN02 assets. STAC file:checksum is SHA-256 after the multihash header.
            for index in sorted((folder / code).glob("*.json")):
                for name, _, sha in json.loads(index.read_text()).values():
                    catalog[name] = sha
        for path in paths:
            src = gdal.Open(str(path))
            _, dx, rx, _, ry, dy = src.GetGeoTransform()
            if (src.GetSpatialRef().GetAuthorityCode(None) != str(horizontal) or src.RasterCount != 1
                    or src.GetRasterBand(1).GetNoDataValue() != -9999 or rx or ry
                    or not 0 < dx <= spacing or not 0 < -dy <= spacing):
                raise ValueError(f"Unexpected survey grid in {path}")
            sha = digest(path)
            if code == "ch" and (catalog.get(path.name) != sha or not path.name.endswith("_2_2056_5728.tif")):
                raise ValueError(f"Unverified swissALTI3D edition or reference in {path}")
            pins[str(path.relative_to(folder))] = sha
        grid = folder / "geoid" / filename
        correction = gdal.Open(str(grid))
        if (correction.GetMetadataItem("target_crs_epsg_code") != str(vertical) or
                correction.GetMetadataItem("TYPE") != "VERTICAL_OFFSET_GEOGRAPHIC_TO_VERTICAL"):
            raise ValueError(f"Wrong national height reference for {code}")
        pins[str(grid.relative_to(folder))] = digest(grid)
        mosaic = gdal.BuildVRT("", list(map(str, paths)), strict=True, srcNodata=-9999, VRTNodata=-9999)
        yield (code, mosaic, correction, project(mosaic, bounds, horizontal), project(correction, bounds, 4258))


def feather(valid):
    """Fade eight posts from each coverage boundary, including voids and shorelines."""
    weight = valid.astype(np.float32)
    for _ in range(7):
        erosion = np.zeros_like(valid)
        erosion[1:-1, 1:-1] = valid[1:-1, 1:-1] & valid[:-2, 1:-1] & valid[2:, 1:-1] & valid[1:-1, :-2] & valid[1:-1, 2:]
        valid = erosion
        weight += valid
    return weight / 8


def prepare(folder, base, output, bounds):
    """Publish a visual-only ellipsoidal TIFF, a source-index raster and the exact preparation evidence."""
    if output.exists():
        raise FileExistsError(output)
    manifest = json.loads((base / "manifest.json").read_text())
    if manifest["vertical_transform"] != "EPSG:4326+3855 to EPSG:4979":
        raise ValueError("Expected the converted GLO-30 pack")
    pins = {}
    for name in ("ellipsoid.tif", "WBM.tif"):
        if digest(base / name) != manifest["sha256"][name]:
            raise ValueError(f"Base hash mismatch for {name}")
    layers = list(input_layers(folder, bounds, pins))
    base_height = project(str(base / "ellipsoid.tif"), bounds, 4326)
    water = project(str(base / "WBM.tif"), bounds, 4326, nearest=True)
    width, height = base_height.RasterXSize, base_height.RasterYSize
    counts = Counter()
    output.parent.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        stage = Path(temp) / "visual"
        stage.mkdir()
        target = stage / "survey.tif"
        index = stage / "coverage.tif"
        crs = osr.SpatialReference()
        crs.ImportFromEPSG(4979)
        driver = gdal.GetDriverByName("GTiff")
        surface = driver.Create(str(target), width, height, 1, gdal.GDT_Float32, options=OPTIONS + ["BIGTIFF=YES"])
        coverage = driver.Create(str(index), width, height, 1, gdal.GDT_Byte, options=OPTIONS[:2])
        coverage.SetSpatialRef(base_height.GetSpatialRef())
        coverage.SetGeoTransform(base_height.GetGeoTransform())
        surface.SetGeoTransform(base_height.GetGeoTransform())
        surface.SetSpatialRef(crs)
        surface.SetMetadataItem("ROCKY_USAGE", "visual-only")
        surface.SetMetadataItem("ROCKY_BASE_SHA256", manifest["sha256"]["ellipsoid.tif"])
        surface.GetRasterBand(1).SetNoDataValue(-9999)
        for y in range(0, height, 512):
            first, last = max(0, y - 8), min(height, y + 520)
            crop = slice(y - first, min(y + 512, height) - first)
            window = (0, first, width, last - first)
            ground = base_height.ReadAsArray(*window)
            land = water.ReadAsArray(*window) == 0
            result = np.full_like(ground, -9999)
            sources = np.zeros(ground.shape, np.uint8)
            for i, (code, _, _, dem, geoid) in enumerate(layers, 1):
                z = dem.ReadAsArray(*window)
                valid = land & (ground > 0) & (z > 0) & (z < 5000) & (sources == 0)
                if not valid.any():
                    continue
                shift = geoid.ReadAsArray(*window)
                valid &= (shift > 30) & (shift < 65)
                delta = z + shift - ground
                # Reject implausible differences in this Alpine trial. This is not an accuracy bound.
                valid &= np.abs(delta) <= 120
                result[valid] = ground[valid] + feather(valid)[valid] * delta[valid]
                sources[valid] = i
                counts[code] += int(valid[crop].sum())
            surface.GetRasterBand(1).WriteArray(result[crop], 0, y)
            coverage.GetRasterBand(1).WriteArray(sources[crop], 0, y)
            print(y, counts, flush=True)
        if not all(counts[k] for k in PROFILES):
            raise ValueError("A national input has no usable terrain")
        surface.BuildOverviews("NEAREST", [2, 4, 8, 16])
        surface = coverage = None
        info = dict(usage="visual-only", bounds=bounds, counts=counts, source_codes=list(PROFILES),
                    base_sha256=manifest["sha256"]["ellipsoid.tif"], inputs=pins,
                    survey_sha256=digest(target), coverage_sha256=digest(index))
        (stage / "survey.json").write_text(json.dumps(info, indent=2))
        stage.rename(output)


def main():
    """Convert LGL archives or assemble the registered demo inputs from local files."""
    gdal.UseExceptions()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sources", type=Path)
    parser.add_argument("base", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--decode-lgl", action="store_true")
    parser.add_argument("--bounds", type=float, nargs=4, default=[8.42, 46.92, 12.95, 47.82])
    args = parser.parse_args()
    if args.decode_lgl:
        target = args.sources / "de"
        target.mkdir(exist_ok=True)
        for path in sorted((args.sources / "bw").glob("*.zip")):
            list(german_tiles(path, target))
    prepare(args.sources, args.base, args.output, args.bounds)


if __name__ == "__main__":
    main()
