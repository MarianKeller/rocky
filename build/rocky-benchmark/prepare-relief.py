#!/usr/bin/env python3
"""Build a display-only synthetic relief texture from a pinned prepare-copernicus package."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import tempfile

import numpy as np
from osgeo import gdal


RADII = (30, 60, 120, 240, 450, 900, 1500, 2400)
BLOCK = 512


def digest(path):
    """Hash a package member without loading the complete raster into memory."""
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def relief_block(z, halo, dx, dy):
    """Estimate signed openness over eight rays at three scales. Inputs include the full metric neighbourhood."""
    center = z[halo:-halo, halo:-halo]
    height, width = center.shape
    fine = np.zeros_like(center)
    broad = np.zeros_like(center)
    # Opposite directions use the same support. A plane must remain neutral beside gaps and package edges.
    for u, v in ((1, 0), (0, 1), (1, 1), (1, -1)):
        run = math.hypot(u * dx, v * dy)
        high = [np.full_like(center, -np.inf) for _ in range(2)]
        low = [np.full_like(center, np.inf) for _ in range(2)]
        valid = np.isfinite(center)
        for radius in RADII:
            steps = max(1, round(radius / run))
            slopes = []
            for sign in (-1, 1):
                row, col = halo + sign * v * steps, halo + sign * u * steps
                neighbour = z[row:row + height, col:col + width]
                valid &= np.isfinite(neighbour)
                slopes.append((neighbour - center) / (steps * run))
            for i, slope in enumerate(slopes):
                np.maximum(high[i], slope, out=high[i], where=valid)
                np.minimum(low[i], slope, out=low[i], where=valid)
            if radius in (120, 450, 2400):
                # Signed average of upper and lower horizon angles. Positive means a crest.
                angles = sum(np.arctan(h) + np.arctan(l) for h, l in zip(high, low))
                contribution = np.where(valid, -angles / 16.0, 0.0)
                if radius == 2400:
                    broad += contribution
                else:
                    fine += contribution * (0.60 if radius == 120 else 0.40)
    return tuple(np.clip(np.rint(128 + 126 * np.tanh(channel * 3.0)), 2, 254).astype(np.uint8)
                 for channel in (fine, broad))


def build_texture(dem, water, path):
    """Stream overlapping blocks, writing each output pixel once. Blue carries categorical surface-water coverage."""
    w, h = dem.RasterXSize, dem.RasterYSize
    transform = dem.GetGeoTransform()
    _, sx, rx, north, ry, sy = transform
    if (w != water.RasterXSize or h != water.RasterYSize or transform != water.GetGeoTransform()
            or rx or ry or sx <= 0 or sy >= 0 or dem.GetSpatialRef().GetAuthorityCode(None) != "4326"
            or not dem.GetSpatialRef().IsSame(water.GetSpatialRef())):
        raise ValueError("Expected co-registered north-up GLO-30 and water rasters in EPSG:4326")
    dy = -sy * 111170
    dx = sx * 111320 * math.cos(math.radians(north + h * sy * 0.5))
    if min(dx, dy) < 5:
        raise ValueError("Unsupported sample spacing for regional relief")
    halo = math.ceil(max(RADII) / min(dx, dy))
    out = gdal.GetDriverByName("GTiff").Create(str(path), w, h, 3, gdal.GDT_Byte, options=[
        "TILED=YES", "COMPRESS=DEFLATE", "PREDICTOR=2", "PHOTOMETRIC=RGB", "BIGTIFF=IF_SAFER"])
    out.SetProjection(dem.GetProjection())
    out.SetGeoTransform(transform)
    out.SetMetadataItem("ROCKY_USAGE", "synthetic-relief-v1")
    out.SetMetadataItem("ROCKY_RADII_M", ",".join(map(str, RADII)))
    src = dem.GetRasterBand(1)
    for y in range(0, h, BLOCK):
        for x in range(0, w, BLOCK):
            cols, rows = min(BLOCK, w - x), min(BLOCK, h - y)
            left, top = max(x - halo, 0), max(y - halo, 0)
            window = left, top, min(w, x + cols + halo) - left, min(h, y + rows + halo) - top
            samples = src.ReadAsArray(*window, buf_type=gdal.GDT_Float32)
            samples[src.GetMaskBand().ReadAsArray(*window) == 0] = np.nan
            z = np.full((rows + 2 * halo, cols + 2 * halo), np.nan, dtype=np.float32)
            i, j = top - y + halo, left - x + halo
            z[i:i + window[3], j:j + window[2]] = samples
            fine, broad = relief_block(z, halo, dx, dy)
            mask = np.isin(water.ReadAsArray(x, y, cols, rows), (1, 2, 3))
            for index, values in enumerate((fine, broad, mask.astype(np.uint8) * 255), 1):
                out.GetRasterBand(index).WriteArray(values, x, y)
    if out.BuildOverviews("AVERAGE", [2, 4, 8, 16, 32, 64]) != gdal.CE_None:
        raise ValueError("Could not build filtered relief levels")
    out.FlushCache()


def main():
    """Publish a versioned visual derivative only after source verification and successful overview construction."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    gdal.UseExceptions()
    manifest = json.loads((args.package / "manifest.json").read_text(encoding="utf-8"))
    dem, water = (args.package / name for name in ("DEM.tif", "WBM.tif"))
    for source in (dem, water):
        if digest(source) != manifest["sha256"][source.name]:
            raise ValueError(f"Package hash mismatch for {source.name}")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.output.exists():
        raise FileExistsError(args.output)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as temp:
        path = Path(temp) / "relief.tif"
        build_texture(gdal.Open(str(dem)), gdal.Open(str(water)), path)
        image = gdal.Open(str(path), gdal.GA_Update)
        for source in (dem, water):
            image.SetMetadataItem("ROCKY_SHA256_" + source.stem, manifest["sha256"][source.name])
        image = None
        os.replace(path, args.output)
    print(digest(args.output), args.output)


if __name__ == "__main__":
    main()
