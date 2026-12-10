#!/usr/bin/env python3
"""Prepare a visual-only GEM-15 height pyramid, leaving numerical source files untouched."""

import argparse
from pathlib import Path
import subprocess
import tempfile

from osgeo import gdal


def prepare(source, output, overview, radius, bounds=None, round_metres=False):
    """Fills bounded visual voids before generating overviews and atomically publishing the COG."""
    gdal.UseExceptions()
    if output.exists():
        raise FileExistsError(output)
    if source.resolve() == output.resolve():
        raise ValueError("Render output must be separate from the source DEM")
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        scratch = Path(temp)
        work = scratch / "render.tif"
        result = scratch / "result.tif"
        window = [] if bounds is None else ["-projwin", str(bounds[0]), str(bounds[3]), str(bounds[2]), str(bounds[1])]
        subprocess.run(["gdal_translate", "-q", "-ovr", overview, *window, "-of", "GTiff",
                        "-co", "TILED=YES", "-co", "BIGTIFF=IF_SAFER", source, work], check=True)
        data = gdal.Open(str(work), gdal.GA_Update)
        band = data.GetRasterBand(1)
        if band.GetNoDataValue() is None:
            raise ValueError("A source NoData value is required to identify visual voids")
        if gdal.FillNodata(band, None, radius, 1, ["TEMP_FILE_DRIVER=MEM"]) != gdal.CE_None:
            raise RuntimeError(f"Could not fill visual voids in {source}")
        data.SetMetadataItem("ROCKY_USAGE", "Rendering only. Contains interpolated elevations.")
        data.SetMetadataItem("ROCKY_FILL_RADIUS_PIXELS", str(radius))
        encoding = ["-co", "PREDICTOR=FLOATING_POINT"]
        if round_metres:
            low, high = band.ComputeRasterMinMax(False)
            nodata = band.GetNoDataValue()
            if not (-32768 <= low <= high <= 32767 and -32768 <= nodata <= 32767 and nodata == int(nodata)):
                raise ValueError("The DEM elevations and NoData marker must fit signed 16-bit integers")
            if low - 0.5 <= nodata <= high + 0.5:
                raise ValueError("Rounding could collide with the NoData marker")
            data.SetMetadataItem("ROCKY_ELEVATION_QUANTIZATION_METRES", "1")
            encoding = ["-ot", "Int16", "-co", "PREDICTOR=STANDARD"]
        band = data = None
        subprocess.run(["gdal_translate", "-q", "-of", "COG", "-co", "COMPRESS=DEFLATE",
                        *encoding, "-co", "BLOCKSIZE=256",
                        "-co", "RESAMPLING=AVERAGE", "-co", "NUM_THREADS=4", work, result], check=True)
        result.rename(output)


def main():
    """Parses the source COG, desired source resolution and visual interpolation radius."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--overview", default="NONE", help="GDAL overview index (zero-based), or NONE")
    parser.add_argument("--radius", type=int, default=32, help="Maximum fill distance in selected-source pixels")
    parser.add_argument("--bounds", type=float, nargs=4, metavar=("WEST", "SOUTH", "EAST", "NORTH"),
                        help="Optional crop in the source COG coordinates")
    parser.add_argument("--round-metres", action="store_true", help="Use a whole-metre signed 16-bit visual raster")
    args = parser.parse_args()
    if args.radius < 1:
        parser.error("--radius must be positive")
    if args.bounds and not (args.bounds[0] < args.bounds[2] and args.bounds[1] < args.bounds[3]):
        parser.error("--bounds must describe a nonempty rectangle")
    prepare(args.source, args.output, args.overview, args.radius, args.bounds, args.round_metres)


if __name__ == "__main__":
    main()
