#!/usr/bin/env python3
"""Build optional lossless storage derivatives of a verified Copernicus evaluation package."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

from osgeo import gdal


def digest(path):
    """Stream a single file through SHA-256 without loading the package in memory."""
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def verify_levels(source, result):
    """Require identical sample bits, georeferencing, NoData and resolution at every pyramid level."""
    if (source.RasterCount != 1 or result.RasterCount != 1 or
            source.GetGeoTransform() != result.GetGeoTransform() or source.GetProjection() != result.GetProjection()):
        raise ValueError("Changed visual terrain grid")
    original, encoded = source.GetRasterBand(1), result.GetRasterBand(1)
    if original.GetOverviewCount() != encoded.GetOverviewCount():
        raise ValueError("Changed overview count")
    for level in range(-1, original.GetOverviewCount()):
        a, b = (original, encoded) if level < 0 else (original.GetOverview(level), encoded.GetOverview(level))
        if (a.XSize != b.XSize or a.YSize != b.YSize or a.DataType != gdal.GDT_Float32 or b.DataType != a.DataType or
                a.GetNoDataValue() != b.GetNoDataValue() or a.GetMaskFlags() != b.GetMaskFlags() or
                a.GetMaskFlags() not in (gdal.GMF_ALL_VALID, gdal.GMF_NODATA)):
            raise ValueError(f"Changed or unsupported terrain metadata at level {level}")
        # Limit each side of the comparison to 16 MiB for ordinary regional rasters.
        rows = max(1, (16 * 1024 * 1024) // (a.XSize * 4))
        for y in range(0, a.YSize, rows):
            rect = (0, y, a.XSize, min(rows, a.YSize - y))
            raw = a.ReadRaster(*rect)
            if not raw or len(raw) != rect[2] * rect[3] * 4 or raw != b.ReadRaster(*rect):
                raise ValueError(f"Terrain mismatch at level {level}, row {y}")


def visual(source, destination):
    """Apply the floating-point predictor only to the tiled visual raster, preserving the existing overviews."""
    original = gdal.Open(str(source))
    options = ["COPY_SRC_OVERVIEWS=YES", "COMPRESS=DEFLATE", "ZLEVEL=6", "PREDICTOR=3",
               "TILED=YES", "NUM_THREADS=6", "BIGTIFF=YES"]
    written = gdal.Translate(str(destination), original, format="GTiff", creationOptions=options)
    if written is None:
        raise ValueError("Cannot write visual terrain")
    written = None
    encoded = gdal.Open(str(destination))
    if encoded.GetMetadataItem("PREDICTOR", "IMAGE_STRUCTURE") != "3":
        raise ValueError("Floating-point predictor unavailable")
    verify_levels(original, encoded)


def analysis(source, destination, expected):
    """Keep RKDEM contents intact in an optional read-only Linux image and verify its decoded bytes."""
    subprocess.run(["mksquashfs", str(source), str(destination), "-b", "128K", "-comp", "zstd",
                    "-Xcompression-level", "3", "-all-root", "-noappend", "-processors", "5",
                    "-no-progress", "-mkfs-time", "0", "-all-time", "0"], check=True)
    with subprocess.Popen(["unsquashfs", "-processors", "3", "-cat", str(destination), source.name],
                          stdout=subprocess.PIPE) as unpack:
        actual = hashlib.file_digest(unpack.stdout, "sha256").hexdigest()
        if unpack.wait() or actual != expected:
            raise ValueError("Analysis DEM did not round-trip")


def prepare(package, output, include_image):
    """Stage selected derivatives next to a new output directory and publish only verified results."""
    gdal.UseExceptions()
    if output.exists():
        raise FileExistsError(output)
    manifest = (package / "manifest.json").read_bytes()
    checksums = json.loads(manifest)["sha256"]
    report = {"usage": "evaluation only", "source_manifest_sha256": hashlib.sha256(manifest).hexdigest(),
              "gdal_version": gdal.VersionInfo(), "files": {}}
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        stage = Path(temp)
        for name in (["ellipsoid.tif", "terrain.dem"] if include_image else ["ellipsoid.tif"]):
            source = package / name
            expected = checksums[name]
            if digest(source) != expected:
                raise ValueError(f"Unverified package member {name}")
            if name == "terrain.dem":
                result = stage / "terrain.squashfs"
                analysis(source, result, expected)
            else:
                result = stage / name
                visual(source, result)
            if digest(source) != expected:
                raise ValueError(f"Source changed while encoding {name}")
            report["files"][result.name] = {"source": name, "source_sha256": expected,
                                            "original_bytes": source.stat().st_size,
                                            "sha256": digest(result), "bytes": result.stat().st_size}
        if (package / "manifest.json").read_bytes() != manifest:
            raise ValueError("Package changed during conversion")
        (stage / "storage.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        stage.rename(output)


def main():
    """Convert existing local trial assets without changing the source or mounting any filesystems."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--analysis-image", action="store_true",
                        help="Also generate a Zstandard SquashFS containing terrain.dem")
    args = parser.parse_args()
    prepare(args.package.resolve(), args.output.resolve(), args.analysis_image)


if __name__ == "__main__":
    main()
