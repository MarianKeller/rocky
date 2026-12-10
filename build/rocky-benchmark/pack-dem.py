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


def write_blocks(out, band, x0, y0, width, height, west, north, dx, dy):
    """Writes page-aligned Float32 blocks and their exact valid-sample extrema."""
    nx, ny = (width + BLOCK - 1) // BLOCK, (height + BLOCK - 1) // BLOCK
    index = np.zeros((ny, nx), dtype=INDEX)
    cells_per_side = BLOCK // CELL
    cell_index = np.zeros((ny, nx, cells_per_side, cells_per_side), dtype=INDEX)
    out.write(HEADER.pack(b"RKDEM02\0", width, height, BLOCK, 4979, west, north, dx, dy, CELL))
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


def pack(source, output, bounds=None):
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
    window = source_window(dataset, bounds)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        staged = Path(temp) / "data"
        with staged.open("wb") as out:
            write_blocks(out, band, *window)
            out.flush()
            os.fsync(out.fileno())
        os.link(staged, output)


def main():
    """Parses the analysis source, target pack and optional geographic crop."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--bounds", type=float, nargs=4, metavar=("WEST", "SOUTH", "EAST", "NORTH"))
    args = parser.parse_args()
    pack(args.source, args.output, args.bounds)


if __name__ == "__main__":
    main()
