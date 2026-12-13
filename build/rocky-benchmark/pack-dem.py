#!/usr/bin/env python3
"""Pack an unfilled EPSG:4979 raster into independently addressable elevation blocks."""

import argparse
import math
import os
from pathlib import Path
import struct
import tempfile

import numpy as np
from osgeo import gdal


BLOCK = 128
CELL = 16
PAGE = 4096
HEADER = struct.Struct("<8s4I4dI4x")
INDEX = np.dtype([("minimum", "<f4"), ("maximum", "<f4"), ("valid", "<u4"), ("reserved", "<u4")])


def source_window(dataset, bounds):
    """Returns the source pixel window and grid spacing, preserving grid alignment."""
    west, dx, rx, north, ry, dy = dataset.GetGeoTransform()
    if not all(map(math.isfinite, (west, dx, rx, north, ry, dy))) or dx <= 0 or dy >= 0 or rx or ry:
        raise ValueError("The source must use a regular west-to-east, north-to-south grid")
    width, height = dataset.RasterXSize, dataset.RasterYSize
    dy = -dy
    if bounds is None:
        return 0, 0, width, height, west + dx / 2, north - dy / 2, dx, dy
    left, bottom, right, top = bounds
    if not all(map(math.isfinite, bounds)) or not left < right or not bottom < top:
        raise ValueError("Expected finite, increasing crop bounds")
    x0 = max(0, math.floor((left - west) / dx))
    y0 = max(0, math.floor((north - top) / dy))
    x1 = min(width, math.ceil((right - west) / dx))
    y1 = min(height, math.ceil((north - bottom) / dy))
    if x0 >= x1 or y0 >= y1:
        raise ValueError("The source does not cover the requested bounds")
    return x0, y0, x1 - x0, y1 - y0, west + (x0 + 0.5) * dx, north - (y0 + 0.5) * dy, dx, dy


def quality_layers(folder, source):
    """Opens the native Copernicus masks only when every post matches the elevation grid."""
    layers = [gdal.Open(str(folder / f"{name}.tif")) for name in ("EDM", "FLM", "HEM")]
    horizontal = source.GetSpatialRef()
    horizontal.DemoteTo2D()
    for layer in layers:
        srs = layer.GetSpatialRef()
        if (layer.RasterXSize != source.RasterXSize or layer.RasterYSize != source.RasterYSize or
                not srs or not srs.IsSame(horizontal) or
                not np.allclose(layer.GetGeoTransform(), source.GetGeoTransform(), rtol=0, atol=1e-12)):
            raise ValueError("Quality grids must match the native elevation posts")
    return layers


def write_blocks(out, band, x0, y0, width, height, west, north, dx, dy, quality=None, reject_edm=(), reject_flm=()):
    """Writes page-aligned Float32 blocks and their exact valid-sample extrema."""
    nx, ny = (width + BLOCK - 1) // BLOCK, (height + BLOCK - 1) // BLOCK
    index = np.zeros((ny, nx), dtype=INDEX)
    cells_per_side = BLOCK // CELL
    cell_index = np.zeros((ny, nx, cells_per_side, cells_per_side), dtype=INDEX)
    magic = b"RKDEM03\0" if quality else b"RKDEM02\0"
    out.write(HEADER.pack(magic, width, height, BLOCK, 4979, west, north, dx, dy, CELL))
    data_offset = ((HEADER.size + index.nbytes + cell_index.nbytes + PAGE - 1) // PAGE) * PAGE
    out.seek(data_offset)
    mask = band.GetMaskBand() if not band.GetMaskFlags() & (gdal.GMF_ALL_VALID | gdal.GMF_NODATA) else None
    nodata = band.GetNoDataValue()
    strip = np.empty((BLOCK, nx * BLOCK), dtype="<f4")
    for row in range(ny):
        y = row * BLOCK
        rows = min(BLOCK, height - y)
        strip.fill(np.nan)
        samples = band.ReadAsArray(x0, y0 + y, width, rows)
        valid = np.isfinite(samples)
        if nodata is not None:
            valid &= samples != nodata
        if mask is not None:
            valid &= mask.ReadAsArray(x0, y0 + y, width, rows) != 0
        if quality:
            edit, fill, error = (layer.ReadAsArray(x0, y0 + y, width, rows) for layer in quality)
            if edit.dtype != np.uint8 or fill.dtype != np.uint8 or np.any(edit > 13) or np.any(fill > 15):
                raise ValueError("Unsupported Copernicus editing or filling code")
            known = np.isfinite(error) & (error >= 0)
            valid &= (edit != 0) & (fill != 0)
            if reject_edm:
                valid &= ~np.isin(edit, reject_edm)
            if reject_flm:
                valid &= ~np.isin(fill, reject_flm)
            # Keep raw codes even at rejected posts. Summary bits include only real posts, never padding.
            codes = np.zeros(strip.shape, dtype="<u2")
            codes[:rows, :width] = edit.astype("<u2") | (fill.astype("<u2") << 4) | (known.astype("<u2") << 8)
            flags = np.zeros(strip.shape, dtype="<u4")
            flags[:rows, :width] = ((1 << edit.astype("<u4")) | (1 << (14 + fill.astype("<u4"))) |
                                    (1 << (30 + known.astype("<u4"))))
            summary = flags.reshape(cells_per_side, CELL, nx, cells_per_side, CELL)
            cell_index["reserved"][row] = np.bitwise_or.reduce(summary, axis=(1, 4)).transpose(1, 0, 2)
            index["reserved"][row] = np.bitwise_or.reduce(cell_index["reserved"][row], axis=(1, 2))
            out.seek(data_offset + nx * ny * BLOCK**2 * 4 + row * nx * BLOCK**2 * 2)
            out.write(codes.reshape(BLOCK, nx, BLOCK).transpose(1, 0, 2).tobytes())
            out.seek(data_offset + row * nx * BLOCK**2 * 4)
        strip[:rows, :width] = np.where(valid, samples, np.nan)
        blocks = strip.reshape(BLOCK, nx, BLOCK).transpose(1, 0, 2).copy()
        cells = blocks.reshape(nx, cells_per_side, CELL, cells_per_side, CELL)
        present = np.isfinite(cells)
        cell_index["minimum"][row] = np.min(cells, axis=(2, 4), where=present, initial=np.inf)
        cell_index["maximum"][row] = np.max(cells, axis=(2, 4), where=present, initial=-np.inf)
        cell_index["valid"][row] = present.sum(axis=(2, 4))
        index["minimum"][row] = cell_index["minimum"][row].min(axis=(1, 2))
        index["maximum"][row] = cell_index["maximum"][row].max(axis=(1, 2))
        index["valid"][row] = cell_index["valid"][row].sum(axis=(1, 2))
        out.write(blocks.tobytes())
    out.seek(HEADER.size)
    out.write(index.tobytes())
    out.write(cell_index.tobytes())


def pack(source, output, bounds=None, quality=None, reject_edm=(), reject_flm=()):
    """Validates datum and provenance, and publishes a complete pack atomically."""
    gdal.UseExceptions()
    if output.exists():
        raise FileExistsError(output)
    dataset = gdal.Open(str(source))
    spatial_ref = dataset.GetSpatialRef()
    if not spatial_ref or spatial_ref.GetAuthorityCode(None) != "4979":
        raise ValueError("Source elevations must already be WGS84 ellipsoidal metres (EPSG:4979)")
    if dataset.GetMetadataItem("ROCKY_USAGE") or dataset.GetMetadataItem("ROCKY_FILL_RADIUS_PIXELS"):
        raise ValueError("Visual-only DEMs may contain invented elevations")
    band = dataset.GetRasterBand(1)
    if band.DataType != gdal.GDT_Float32 or band.GetScale() not in (None, 1) or band.GetOffset() not in (None, 0):
        raise ValueError("Source must contain unscaled Float32 heights in metres")
    if band.GetUnitType().lower() not in ("", "m", "metre", "meter"):
        raise ValueError("Source band units must be metres")
    if (reject_edm or reject_flm) and not quality:
        raise ValueError("Source quality filtering requires aligned Copernicus masks")
    layers = quality_layers(quality, dataset) if quality else None
    window = source_window(dataset, bounds)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        staged = Path(temp) / "data"
        with staged.open("wb") as out:
            write_blocks(out, band, *window, quality=layers, reject_edm=reject_edm, reject_flm=reject_flm)
            out.flush()
            os.fsync(out.fileno())
        os.link(staged, output)


def main():
    """Parses the analysis source, target pack and optional geographic crop."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--bounds", type=float, nargs=4, metavar=("WEST", "SOUTH", "EAST", "NORTH"))
    parser.add_argument("--copernicus-quality", type=Path, help="Directory containing aligned EDM, FLM and HEM")
    parser.add_argument("--reject-edm", type=int, action="append", choices=range(1, 14), default=[])
    parser.add_argument("--reject-flm", type=int, action="append", choices=range(1, 16), default=[])
    args = parser.parse_args()
    pack(args.source, args.output, args.bounds, args.copernicus_quality, args.reject_edm, args.reject_flm)


if __name__ == "__main__":
    main()
