#!/usr/bin/env python3
"""Create offline synthetic vision and moving-map configurations for a visual DEM."""

import argparse
import json
import os
from pathlib import Path


GEM15 = {
    "text": "This dataset is produced by Google",
    "href": "https://developers.google.com/earth-engine/datasets/catalog/"
            "projects_climate-and-sustainability_assets_gem-15_v1_1",
}


def local_uri(asset, output):
    """Writes a portable reference to a file already installed in the benchmark data tree."""
    relative = os.path.relpath(asset.resolve(strict=True), output.resolve(strict=True))
    return Path(relative).as_posix()


def prepare(dem, output, basemap=None):
    """Uses the same DEM parameters for both views and keeps synthetic color independent of imagery."""
    elevation = {
        "type": "GDALElevation",
        "name": "GEM-15 visual terrain",
        "uri": local_uri(dem, output),
        "attribution": GEM15,
        "interpolation": "bilinear",
        "maxDataLevel": 14,
        "tileSize": 65,
    }
    terrain = {
        "tileSize": 33,
        "pixelError": 96,
        "maxLevel": 15,
        "concurrency": 4,
        "tileCacheSize": 768,
    }
    maps = {
        "synthetic.map.json": {
            "map": {"name": "GEM-15 synthetic vision", "layers": [elevation]},
            "terrain": dict(terrain, syntheticColor=True, backgroundColor="#858a8d"),
        },
    }
    if basemap is not None:
        sources = json.loads(basemap.read_text(encoding="utf-8"))["map"]["layers"]
        imagery = []
        for layer in sources:
            if layer.get("type") == "MBTilesImage":
                imagery.append(dict(layer, uri=local_uri(basemap.parent / layer["uri"], output), maxDataLevel=12))
        if not imagery:
            raise ValueError("The basemap configuration must provide a local MBTiles image layer")
        maps["moving-map.map.json"] = {
            "map": {"name": "OSM, openAIP and GEM-15 moving map", "layers": imagery + [elevation]},
            "terrain": dict(terrain, lighting=True, backgroundColor="#dfd7bd"),
        }
    for name in maps:
        if (output / name).exists():
            raise FileExistsError(output / name)
    for name, config in maps.items():
        with (output / name).open("x", encoding="utf-8") as file:
            json.dump(config, file, indent=2)
            file.write("\n")


def main():
    """Parses the regional DEM path and optional offline OSM/openAIP basemap configuration."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dem", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--basemap", type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    prepare(args.dem, args.output, args.basemap)


if __name__ == "__main__":
    main()
