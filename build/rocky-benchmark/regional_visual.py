"""Prepare display-only global-geodetic MBTiles for the offline regional trial."""

from contextlib import closing
import json
import math
from pathlib import Path
import sqlite3
import struct
import zlib

import numpy as np
from osgeo import gdal


HEIGHT_SIZES = (33, 65, 129, 257)
RELIEF_SIZES = (128, 256)
MAX_TILES = 16384


def raster(path, height):
    """Open the expected north-up evaluation raster without modifying its vertical reference."""
    data = gdal.Open(str(path))
    if data is None:
        raise ValueError(f"Unable to open raster: {path}")
    if data.GetDriver().ShortName != "GTiff" or {Path(name).resolve() for name in data.GetFileList()} != {path.resolve()}:
        raise ValueError(f"Visual sources must be self-contained GeoTIFFs: {path}")
    srs = data.GetSpatialRef()
    west, dx, rx, north, ry, dy = data.GetGeoTransform()
    if (srs is None or srs.GetAuthorityCode(None) != ("4979" if height else "4326") or
            not all(map(math.isfinite, (west, north, dx, dy))) or rx or ry or dx <= 0 or dy >= 0):
        raise ValueError(f"Unexpected raster datum or orientation: {path}")
    if height:
        band = data.GetRasterBand(1)
        if (data.RasterCount != 1 or band.DataType != gdal.GDT_Float32 or
                band.GetScale() not in (None, 1) or band.GetOffset() not in (None, 0) or
                band.GetUnitType().lower() not in ("", "m", "metre", "meter")):
            raise ValueError("Visual elevation must contain unscaled Float32 WGS84 ellipsoidal metres")
    elif (data.RasterCount != 3 or data.GetMetadataItem("ROCKY_USAGE") != "synthetic-relief-v1" or
          any(data.GetRasterBand(i).DataType != gdal.GDT_Byte for i in range(1, 4))):
        raise ValueError("Expected the three byte channels from prepare-relief.py")
    return data


def tile_rectangle(bounds, zoom):
    """Return the half-open XYZ rectangle intersecting a WGS84 bounds envelope."""
    west, south, east, north = bounds
    step = 180.0 / (1 << zoom)
    return (max(0, math.floor((west + 180.0) / step)),
            max(0, math.floor((90.0 - north) / step)),
            min(2 << zoom, math.ceil((east + 180.0) / step)),
            min(1 << zoom, math.ceil((90.0 - south) / step)))


def tile_bounds(zoom, x, y):
    """Return global-geodetic tile edges for the Rocky 2-by-1 geographic root."""
    step = 180.0 / (1 << zoom)
    return (x * step - 180.0, 90.0 - (y + 1) * step, (x + 1) * step - 180.0, 90.0 - y * step)


def png_chunk(kind, data):
    """Build one standard PNG chunk and its checksum."""
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def png(pixels):
    """Encode interleaved byte RGB or RGBA rows without color-space transforms."""
    rows, cols, channels = pixels.shape
    # Sub filtering improves repetitive relief and elevation rows while preserving all channel bytes.
    filtered = np.empty((rows, 1 + cols * channels), dtype=np.uint8)
    filtered[:, 0] = 1
    filtered[:, 1:channels + 1] = pixels[:, 0]
    np.subtract(pixels[:, 1:], pixels[:, :-1], out=filtered[:, channels + 1:].reshape(rows, cols - 1, channels))
    header = struct.pack(">IIBBBBB", cols, rows, 8, 2 if channels == 3 else 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header) +
            png_chunk(b"IDAT", zlib.compress(filtered.tobytes(), 6)) + png_chunk(b"IEND", b""))


def resample(dataset, extent, size, height):
    """Resample using bounded GDAL scratch and preserve the source height values' vertical reference."""
    if height:
        west, south, east, north = extent
        # GDAL's pixel centers coincide with the endpoint-inclusive elevation posts.
        border = (east - west) / (size - 1) / 2
        extent = (west - border, south - border, east + border, north + border)
    options = dict(format="MEM", outputBounds=extent, width=size, height=size, resampleAlg="bilinear",
                   srcSRS="EPSG:4326", dstSRS="EPSG:4326", warpMemoryLimit=16, errorThreshold=0)
    if height:
        target = gdal.Warp("", dataset, outputType=gdal.GDT_Float32, dstNodata=float("nan"), **options)
    else:
        target = gdal.Warp("", dataset, dstAlpha=True, **options)
    if target is None:
        raise ValueError(f"Resampling failed for visual tile {extent}")
    result = target.ReadAsArray()
    if result is None or result.shape != ((size, size) if height else (4, size, size)):
        raise ValueError(f"Unexpected visual tile result for {extent}")
    return result


def render(dataset, extent, size, height):
    """Build a Terrarium or RGBA tile, preserving unknown height and absent material."""
    values = resample(dataset, extent, size, height)
    if height:
        valid = np.isfinite(values)
        if not valid.any():
            return None
        if np.any((values[valid] < -9998) | (values[valid] > 32767)):
            raise ValueError("Visual elevation is outside the evaluation Terrarium range")
        # Quantization of valid values is at most 1/512 metre before runtime RGB conversion.
        scaled = np.where(valid, np.rint((values.astype(np.float64) + 32768.0) * 256), 0).astype(np.uint32)
        pixels = np.stack((scaled >> 16, scaled >> 8, scaled), axis=-1).astype(np.uint8)
    else:
        if not values[3].any():
            return None
        pixels = np.moveaxis(values, 0, -1)
    return png(pixels)


def archive(path, dataset, bounds, levels, size, height):
    """Create one Rocky geodetic MBTiles archive with PNG rows and no live sidecar journal."""
    counts = {}
    with closing(sqlite3.connect(path)) as database:
        database.execute("PRAGMA cache_size=-16384")
        database.execute("CREATE TABLE metadata (name TEXT PRIMARY KEY, value TEXT NOT NULL)")
        database.execute("CREATE TABLE tiles (zoom_level INTEGER, tile_column INTEGER, tile_row INTEGER,"
                         " tile_data BLOB NOT NULL, PRIMARY KEY (zoom_level, tile_column, tile_row)) WITHOUT ROWID")
        for zoom, (x0, y0, x1, y1) in levels.items():
            count = 0
            for y in range(y0, y1):
                for x in range(x0, x1):
                    tile = render(dataset, tile_bounds(zoom, x, y), size, height)
                    if tile is None:
                        continue
                    tms_row = (1 << zoom) - 1 - y
                    database.execute("INSERT INTO tiles VALUES (?, ?, ?, ?)", (zoom, x, tms_row, tile))
                    count += 1
            if count:
                counts[zoom] = count
            database.commit()
        if not counts:
            raise ValueError(f"No visual coverage in requested tiles for {path.name}")
        values = {"name": "Regional visual elevation" if height else "Regional relief and water",
                  "format": "png", "profile": json.dumps("global-geodetic"), "type": "overlay",
                  "bounds": ",".join(str(value) for value in bounds), "minzoom": min(counts), "maxzoom": max(counts)}
        database.executemany("INSERT INTO metadata VALUES (?, ?)", values.items())
        database.commit()
        if database.execute("PRAGMA quick_check").fetchone() != ("ok",):
            raise ValueError(f"Visual tile archive did not pass SQLite's structural check: {path.name}")
    return counts


def prepare(elevation, relief, output, bounds, zoom, height_size, relief_size):
    """Compile the two bounded regional tile pyramids and return the provenance and layer settings."""
    west, south, east, north = bounds
    low, high = zoom
    if not (west < east and south < north and 0 <= low <= high <= 18):
        raise ValueError("Expected positive-area bounds and increasing visual zooms within 0 through 18")
    levels = {z: tile_rectangle(bounds, z) for z in range(low, high + 1)}
    if sum((x1 - x0) * (y1 - y0) for x0, y0, x1, y1 in levels.values()) > MAX_TILES:
        raise ValueError("Visual pyramid exceeds the regional tile budget")
    gdal.UseExceptions()
    gdal.SetCacheMax(32 * 1024 * 1024)
    heights = archive(output / "elevation.mbtiles", raster(elevation, True), bounds, levels, height_size, True)
    material = archive(output / "relief.mbtiles", raster(relief, False), bounds, levels, relief_size, False)
    provenance = {"visual_format": "rocky-global-geodetic-mbtiles-1", "gdal_version": gdal.VersionInfo(),
                  "elevation": {"tile_size": height_size, "tiles": heights, "encoding": "terrarium", "epsg": 4979},
                  "relief": {"tile_size": relief_size, "tiles": material, "encoding": "rgba", "epsg": 4326}}
    layers = [
        {"type": "MBTilesElevation", "name": "Regional visual elevation", "uri": "elevation.mbtiles",
         "encoding": "terrarium", "tileSize": height_size, "maxDataLevel": max(heights)},
        {"type": "MBTilesImage", "name": "Regional relief and water", "uri": "relief.mbtiles",
         "tileSize": relief_size, "maxDataLevel": max(material)},
    ]
    return provenance, layers
