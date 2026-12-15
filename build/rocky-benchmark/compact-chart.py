#!/usr/bin/env python3
"""Prepare an offline evaluation copy of a PNG chart MBTiles with compact overviews."""

import argparse
from contextlib import closing, contextmanager
import hashlib
from itertools import zip_longest
import json
import os
from pathlib import Path
import sqlite3
import struct
import tempfile
import zlib

import numpy as np
from osgeo import gdal

from regional_visual import png_chunk


PNG = b"\x89PNG\r\n\x1a\n"
SIZE = 256
MAX_SIDE = 1024
MAX_OVERVIEW_ZOOM = 10
MAX_TILE_BYTES = 8 * 1024 * 1024
KEY = struct.Struct(">III")
ORDERED_TILES = ("SELECT zoom_level,tile_column,tile_row,CASE WHEN length(tile_data)<=?"
                 " THEN tile_data END FROM tiles ORDER BY zoom_level,tile_column,tile_row")
COLOR_METADATA = {b"cHRM", b"gAMA", b"iCCP", b"sRGB", b"tEXt", b"zTXt", b"iTXt"}


def fingerprint(path):
    """Hash a local artifact in fixed chunks."""
    digest = hashlib.sha256()
    size = 0
    with path.open("rb") as stream:
        while chunk := stream.read(1024 * 1024):
            size += len(chunk)
            digest.update(chunk)
    return {"bytes": size, "sha256": digest.hexdigest()}


@contextmanager
def readonly(path):
    """Open a frozen database without letting SQLite create or change source-side files."""
    if not path.is_file() or any(Path(str(path) + suffix).exists() for suffix in ("-journal", "-wal", "-shm")):
        raise ValueError(f"Expected a frozen MBTiles file without a journal: {path}")
    with closing(sqlite3.connect(path.resolve().as_uri() + "?mode=ro&immutable=1", uri=True)) as db:
        db.execute("PRAGMA cache_size=-8192")
        db.execute("PRAGMA mmap_size=0")
        db.execute("PRAGMA temp_store=FILE")
        db.execute("PRAGMA trusted_schema=OFF")
        yield db


def shape(blob):
    """Check PNG signature, declared dimensions, scalar layout and header checksum before decoding."""
    if (not isinstance(blob, bytes) or len(blob) < 33 or not blob.startswith(PNG) or
            blob[8:16] != b"\0\0\0\x0dIHDR" or zlib.crc32(blob[12:29]) != int.from_bytes(blob[29:33], "big")):
        raise ValueError("Invalid or oversized chart PNG")
    width, height, depth, color, compression, filtering, interlace = struct.unpack_from(">IIBBBBB", blob, 16)
    if (width != height or not 1 <= width <= MAX_SIDE or depth != 8 or color not in (0, 2, 3, 4, 6)
            or compression or filtering or interlace not in (0, 1)):
        raise ValueError("Expected square, 8-bit chart PNGs up to 1024 pixels per side")
    return width, color


def color_metadata(blob):
    """Keep the color interpretation and textual attributes of transformed PNGs."""
    position = 33
    retained = bytearray()
    saw_data = False
    while position + 12 <= len(blob):
        size, kind = struct.unpack_from(">I4s", blob, position)
        end = position + 12 + size
        if end > len(blob):
            break
        if kind == b"IDAT":
            saw_data = True
        if kind == b"IEND" and saw_data and size == 0 and end == len(blob):
            return bytes(retained)
        if kind == b"tRNS":
            raise ValueError("Resize expects an explicit alpha channel for transparent PNGs")
        if kind in COLOR_METADATA:
            crc = int.from_bytes(blob[end - 4:end], "big")
            if zlib.crc32(blob[position + 4:end - 4]) != crc:
                raise ValueError("Invalid chart PNG metadata checksum")
            retained.extend(blob[position:end])
        position = end
    raise ValueError("Incomplete chart PNG pixel stream")


def decode_png(blob, path, side, channels):
    """Decode a checked PNG through GDAL's PNG driver into bounded planar byte pixels."""
    gdal.FileFromMemBuffer(path, blob)
    try:
        raster = gdal.OpenEx(path, gdal.OF_RASTER | gdal.OF_READONLY, allowed_drivers=["PNG"])
        if (raster is None or raster.RasterXSize != side or raster.RasterYSize != side or
                raster.RasterCount != channels):
            raise ValueError("Unexpected PNG dimensions or channels after decoding")
        pixels = raster.ReadAsArray()
        if pixels is None or pixels.dtype != np.uint8 or pixels.shape != (channels, side, side):
            raise ValueError("Unexpected chart PNG sample layout")
        return pixels
    finally:
        raster = None
        gdal.Unlink(path)


def resample(pixels):
    """Lanczos-downsample in tile space, premultiplying RGBA to avoid transparent-color halos."""
    channels, side, _ = pixels.shape
    if channels == 4:
        work = pixels.astype(np.float32)
        work[:3] *= work[3] / 255.0
    else:
        work = pixels
    sample_type = gdal.GDT_Float32 if channels == 4 else gdal.GDT_Byte
    raster = gdal.GetDriverByName("MEM").Create("", side, side, channels, sample_type)
    raster.WriteArray(work)
    result = raster.ReadAsArray(buf_xsize=SIZE, buf_ysize=SIZE, resample_alg=gdal.GRIORA_Lanczos)
    if result is None or result.shape != (channels, SIZE, SIZE):
        raise ValueError("Chart overview resampling did not return the requested grid")
    if channels == 4:
        alpha = result[3].clip(0, 255)
        rgb = result[:3].clip(0, alpha)
        np.divide(rgb * 255.0, alpha, out=rgb, where=alpha > 0)
        rounded_alpha = np.rint(alpha)
        result = np.rint(np.concatenate((np.where(rounded_alpha > 0, rgb, 0), rounded_alpha[None])))
    return result.astype(np.uint8, copy=False)


def encode_png(pixels, metadata):
    """Encode byte-perfect PNG pixels with a Sub filter and a fast zlib compression level."""
    channels = pixels.shape[0]
    interleaved = np.ascontiguousarray(np.moveaxis(pixels, 0, -1))
    filtered = np.empty((SIZE, 1 + SIZE * channels), dtype=np.uint8)
    filtered[:, 0] = 1
    filtered[:, 1:channels + 1] = interleaved[:, 0]
    np.subtract(interleaved[:, 1:], interleaved[:, :-1], out=filtered[:, channels + 1:].reshape(SIZE, SIZE - 1, channels))
    header = struct.pack(">IIBBBBB", SIZE, SIZE, 8, 2 if channels == 3 else 6, 0, 0, 0)
    return (PNG + png_chunk(b"IHDR", header) + metadata +
            png_chunk(b"IDAT", zlib.compress(filtered, 1)) + png_chunk(b"IEND", b""))


def tiles(db):
    """Stream valid global Web Mercator TMS keys and cap the bytes read per row."""
    previous = None
    for z, x, y, blob in db.execute(ORDERED_TILES, (MAX_TILE_BYTES,)):
        key = z, x, y
        if (any(type(n) is not int for n in key) or not 0 <= z <= 22 or
                not (0 <= x < (1 << z) and 0 <= y < (1 << z)) or (previous is not None and key <= previous)):
            raise ValueError(f"Invalid or duplicate chart tile key: {key}")
        previous = key
        yield key, blob


def overview(key, side, zoom):
    """Select only oversized raster tiles at the explicitly requested overview zooms."""
    return zoom[0] <= key[0] <= zoom[1] and side > SIZE


def create_database(source, output, zoom, vsi):
    """Stream tiles in spatial key order and track exactly which encoded and decoded bytes to verify."""
    payloads, resized, coordinates = hashlib.sha256(), hashlib.sha256(), hashlib.sha256()
    counts = {}
    with readonly(source) as original, closing(sqlite3.connect(output)) as db:
        found = set()
        for kind, name in original.execute("SELECT type,name FROM sqlite_schema WHERE name NOT LIKE 'sqlite_%'"):
            if kind == "index":
                continue
            if kind != "table" or name not in ("metadata", "tiles"):
                raise ValueError("Expected a flat chart MBTiles archive with metadata and tiles tables")
            found.add(name)
        if found != {"metadata", "tiles"}:
            raise ValueError("Expected a flat chart MBTiles archive with metadata and tiles tables")
        if original.execute("SELECT value FROM metadata WHERE name='format'").fetchall() != [("png",)]:
            raise ValueError("Expected PNG chart MBTiles metadata")
        db.execute("PRAGMA cache_size=-8192")
        db.execute("PRAGMA temp_store=FILE")
        db.execute("CREATE TABLE metadata(name TEXT PRIMARY KEY, value TEXT)")
        db.execute("CREATE TABLE tiles(zoom_level INTEGER, tile_column INTEGER, tile_row INTEGER,"
                   " tile_data BLOB NOT NULL, PRIMARY KEY(zoom_level,tile_column,tile_row)) WITHOUT ROWID")
        db.executemany("INSERT INTO metadata VALUES (?,?)", original.execute("SELECT name,value FROM metadata ORDER BY name"))
        for key, blob in tiles(original):
            side, color = shape(blob)
            row = counts.setdefault(key[0], {"tiles": 0, "resized": 0, "source_tile_bytes": 0, "derived_tile_bytes": 0})
            row["tiles"] += 1
            row["source_tile_bytes"] += len(blob)
            encoded = blob
            address = KEY.pack(*key)
            if overview(key, side, zoom):
                if color not in (2, 6):
                    raise ValueError(f"Resize expects RGB or RGBA chart PNG at {key}")
                metadata = color_metadata(blob)
                pixels = resample(decode_png(blob, vsi, side, 3 if color == 2 else 4))
                encoded = encode_png(pixels, metadata)
                resized.update(address + hashlib.sha256(pixels).digest())
                row["resized"] += 1
            row["derived_tile_bytes"] += len(encoded)
            coordinates.update(address)
            payloads.update(address + hashlib.sha256(encoded).digest())
            db.execute("INSERT INTO tiles VALUES (?,?,?,?)", (*key, encoded))
            if (row["tiles"] % 256) == 0:
                db.commit()
        db.commit()
    if not counts or not any(row["resized"] for row in counts.values()):
        raise ValueError("No oversized overview tiles found in the selected zoom range")
    return counts, coordinates.hexdigest(), payloads.hexdigest(), resized.hexdigest()


def verify_database(source, output, zoom, vsi, expected):
    """Read back ordered keys, metadata, unchanged blobs, hashes and decoded changed pixels."""
    _, expected_coordinates, expected_payloads, expected_resized = expected
    payloads, resized, coordinates = hashlib.sha256(), hashlib.sha256(), hashlib.sha256()
    with readonly(source) as original, readonly(output) as db:
        if db.execute("PRAGMA quick_check").fetchone() != ("ok",):
            raise ValueError("Compact chart did not pass SQLite's structural check")
        original_meta = original.execute("SELECT name,value FROM metadata ORDER BY name")
        result_meta = db.execute("SELECT name,value FROM metadata ORDER BY name")
        for first, second in zip_rows(original_meta, result_meta):
            if first != second:
                raise ValueError("Compact chart metadata differs from its source")
        for (original_key, blob), (key, encoded) in zip_rows(tiles(original), tiles(db)):
            if original_key != key:
                raise ValueError("Compact chart tile coverage differs from its source")
            side, color = shape(blob)
            actual_side, actual_color = shape(encoded)
            address = KEY.pack(*key)
            if overview(key, side, zoom):
                if actual_side != SIZE or actual_color != color or color_metadata(blob) != color_metadata(encoded):
                    raise ValueError(f"Incorrect compact chart output at {key}")
                pixels = decode_png(encoded, vsi, SIZE, 3 if color == 2 else 4)
                resized.update(address + hashlib.sha256(pixels).digest())
            elif encoded != blob:
                raise ValueError(f"Untouched chart tile differs from its source at {key}")
            coordinates.update(address)
            payloads.update(address + hashlib.sha256(encoded).digest())
    if (coordinates.hexdigest(), payloads.hexdigest(), resized.hexdigest()) != (
            expected_coordinates, expected_payloads, expected_resized):
        raise ValueError("Compact chart readback hashes differ from the prepared output")


def zip_rows(left, right):
    """Stream two ordered row sets together and reject differing cardinality."""
    for first, second in zip_longest(left, right):
        if first is None or second is None:
            raise ValueError("Compact chart readback differs in row count")
        yield first, second


def build(source, output, zoom, pin):
    """Publish a verified database and reproducible derivation record in a fresh directory."""
    if output.exists() or output.is_symlink() or not (0 <= zoom[0] <= zoom[1] <= MAX_OVERVIEW_ZOOM):
        raise ValueError("Expected a fresh output directory and ordered overview zooms from 0 to 10")
    if source.suffix.lower() != ".mbtiles" or not source.is_file():
        raise ValueError("Expected a local regular MBTiles input")
    gdal.UseExceptions()
    gdal.SetCacheMax(16 * 1024 * 1024)
    before = fingerprint(source)
    if pin is not None and pin != before["sha256"]:
        raise ValueError("Chart source digest differs from the trusted pin")
    with tempfile.TemporaryDirectory(prefix=".compact-chart-", dir=output.parent) as temp:
        stage = Path(temp)
        db = stage / source.name
        vsi = f"/vsimem/rocky-chart-{stage.name}.png"
        result = create_database(source, db, zoom, vsi)
        verify_database(source, db, zoom, vsi, result)
        if fingerprint(source) != before:
            raise ValueError("Chart source changed during preparation")
        counts, coordinates, payloads, resized = result
        report = {"schema": 1, "usage": "visual chart performance evaluation",
                  "source": {"file": source.name, **before}, "output": {"file": db.name, **fingerprint(db)},
                  "resampling": "Lanczos with premultiplied RGBA", "codec": "PNG Sub / zlib level 1",
                  "gdal_version": gdal.VersionInfo(), "overview_zoom": zoom, "new_side_px": SIZE,
                  "tile_counts": counts, "keys_sha256": coordinates, "ordered_payloads_sha256": payloads,
                  "resized_pixels_sha256": resized}
        (stage / "compact-chart.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        for name in (db, stage / "compact-chart.json"):
            with name.open("rb+") as stream:
                os.fsync(stream.fileno())
        if output.exists() or output.is_symlink():
            raise FileExistsError(output)
        stage.rename(output)
    print(output / source.name, report["output"]["sha256"])
    print(f"Resized {sum(row['resized'] for row in counts.values())} of {sum(row['tiles'] for row in counts.values())} tiles")


def main():
    """Run offline chart compaction against a supplied frozen source and new output directory."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path, help="New directory for the derivative and its report")
    parser.add_argument("--zoom", type=int, nargs=2, default=(6, MAX_OVERVIEW_ZOOM), metavar=("LOW", "HIGH"))
    parser.add_argument("--source-sha256", help="Trusted SHA-256 of the source MBTiles file")
    args = parser.parse_args()
    try:
        build(args.source, args.output, args.zoom, args.source_sha256)
    except (OSError, RuntimeError, sqlite3.Error, ValueError) as error:
        parser.exit(1, f"compact-chart: {error}\n")


if __name__ == "__main__":
    main()
