#!/usr/bin/env python3
"""Compile local OSM and openAIP data to an offline color cache for the RK3588 demo."""

import argparse
import gzip
import io
import json
import math
import os
from pathlib import Path
import sqlite3
import tempfile

import cairo
from osgeo import gdal, ogr, osr

import openaip
from icao_chart import Chart


WORLD = math.pi * 6378137.0
SIZE = 256
PAINT = (
    ("ocean", "fill", "#91bfd1", None),
    ("land", "fill", "#b1c59c", ("kind", "forest")),
    ("water_polygons", "fill", "#91bfd1", None),
    ("water_lines", "line", "#5899b1", None),
    ("streets", "line", "#ba9572", None),
    ("streets", "line", "#8d8984", ("rail", True)),
    ("boundaries", "line", "#77717b", ("admin_level", 2)),
)


def color(ctx, value, alpha=1.0):
    """Sets the Cairo paint color from the source style's RGB literal."""
    ctx.set_source_rgba(*(int(value[i:i + 2], 16) / 255 for i in (1, 3, 5)), alpha)


def paths(ctx, shape, point):
    """Appends polygon rings and line strings in local texture coordinates, preserving holes."""
    kind = shape.GetGeometryName()
    if kind in ("LINEARRING", "LINESTRING"):
        coords = shape.GetPoints()
        if coords:
            ctx.move_to(*point(*coords[0][:2]))
            for x, y, *_ in coords[1:]:
                ctx.line_to(*point(x, y))
            if kind == "LINEARRING":
                ctx.close_path()
    else:
        for i in range(shape.GetGeometryCount()):
            paths(ctx, shape.GetGeometryRef(i), point)


def draw_osm(ctx, blob, z, x, y, point):
    """Paints the selected Shortbread source layers in the demo style."""
    if not blob:
        return
    data = gzip.decompress(blob) if blob.startswith(b"\x1f\x8b") else blob
    uri = "/vsimem/rocky-map-colors.pbf"
    gdal.FileFromMemBuffer(uri, data)
    try:
        ds = gdal.OpenEx(uri, gdal.OF_VECTOR, ["MVT"], [f"X={x}", f"Y={y}", f"Z={z}", "CLIP=NO", "METADATA_FILE="])
        for name, mode, paint, field in PAINT:
            layer = ds.GetLayerByName(name)
            if layer is None:
                continue
            layer.ResetReading()
            field_index = layer.GetLayerDefn().GetFieldIndex(field[0]) if field else -1
            if field and field_index < 0:
                continue
            color(ctx, paint)
            ctx.set_line_width(1.05)
            for feature in layer:
                if field and feature.GetField(field_index) != field[1]:
                    continue
                shape = feature.GetGeometryRef()
                if shape is None:
                    continue
                paths(ctx, shape, point)
                if mode == "fill":
                    ctx.fill()
                else:
                    ctx.stroke()
        ds = None
    finally:
        gdal.Unlink(uri)


def draw_aviation(ctx, dataset, transform, point, bounds, z):
    """Paints locally sourced airspace and point symbols over the basemap at useful regional scales."""
    if not dataset or z < 7:
        return
    for name in ("airspaces", "airports", "navaids", "reporting_points", "obstacles", "hotspots"):
        threshold = {"airspaces": 7, "airports": 8, "navaids": 9, "reporting_points": 10, "obstacles": 11, "hotspots": 11}
        if z < threshold[name]:
            continue
        layer = dataset.GetLayerByName(name)
        layer.SetSpatialFilterRect(*bounds)
        for feature in layer:
            shape = feature.GetGeometryRef().Clone()
            shape.Transform(transform)
            if name == "airspaces":
                paths(ctx, shape, point)
                color(ctx, "#4689ab", 0.045)
                ctx.fill_preserve()
                color(ctx, "#225d87", 0.72)
                ctx.set_line_width(0.9)
                ctx.stroke()
            else:
                cx, cy = point(shape.GetX(), shape.GetY())
                color(ctx, "#244e7a" if name != "obstacles" else "#963a30")
                ctx.arc(cx, cy, 2.8 if name == "airports" else 1.8, 0, math.tau)
                ctx.fill()


def tile(blob, dataset, transform, z, x, y, chart=None, interactive=False):
    """Renders a complete Mercator tile, including a small search buffer for edge symbols."""
    span = 2 * WORLD / (1 << z)
    west, north = -WORLD + x * span, WORLD - y * span

    def point(easting, northing):
        """Maps meters to texel coordinates from the top left of this tile."""
        return (easting - west) * SIZE / span, (north - northing) * SIZE / span

    surface = cairo.ImageSurface(cairo.FORMAT_RGB24, SIZE, SIZE)
    ctx = cairo.Context(surface)
    ctx.set_fill_rule(cairo.FILL_RULE_EVEN_ODD)
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.set_line_cap(cairo.LINE_CAP_ROUND)
    color(ctx, "#dfd7bd")
    ctx.paint()
    draw_osm(ctx, blob, z, x, y, point)
    if chart is not None and not interactive:
        chart.draw(ctx, z, x, y)
    elif not interactive:
        pad = span * 4 / SIZE
        bounds = ((west - pad) * 180 / WORLD, math.degrees(math.atan(math.sinh(math.pi * (north - span - pad) / WORLD))),
                  (west + span + pad) * 180 / WORLD, math.degrees(math.atan(math.sinh(math.pi * (north + pad) / WORLD))))
        draw_aviation(ctx, dataset, transform, point, bounds, z)
    stream = io.BytesIO()
    surface.write_to_png(stream)
    return stream.getvalue()


def geographic_coverage(packs):
    """Converts package tile rectangles to geographic bounds for Rocky's coverage index."""
    for pack in packs:
        for z, left, top, right, bottom in pack["coverage"]:
            scale = 1 << z
            south, north = (math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * y / scale))))
                            for y in (bottom + 1, top))
            yield [z, 360 * left / scale - 180, south, 360 * (right + 1) / scale - 180, north]


def prepare(config, output, render_dem, chart=None, interactive=False):
    """Builds one derived MBTiles cache for the selected packages and writes a matching offline map."""
    gdal.UseExceptions()
    ogr.UseExceptions()
    archive = output.with_suffix(".mbtiles")
    features = output.with_suffix(".features.geojson")
    if output.exists() or archive.exists() or (interactive and features.exists()):
        raise FileExistsError(output)
    document = json.loads(config.read_text(encoding="utf-8"))
    layers = document["map"]["layers"]
    packs = layers[0]["sourceBindings"]["osm"]["archives"]
    aviation = next((layer for layer in layers[1:] if layer.get("name") == "openAIP"), None)
    avi_ds, transform = None, None
    title = "Local OSM and openAIP colors"
    if chart is None:
        if aviation is None:
            raise ValueError("The legacy color style requires an openAIP layer in the input map")
        avi_path = (config.parent / aviation["sourceBindings"]["airspaces"]["uri"]).resolve(strict=True)
        avi_ds = ogr.Open(str(avi_path))
        geodetic, mercator = osr.SpatialReference(), osr.SpatialReference()
        geodetic.ImportFromEPSG(4326)
        mercator.ImportFromEPSG(3857)
        geodetic.SetAxisMappingStrategy(osr.OAMS_TRADITIONAL_GIS_ORDER)
        transform = osr.CoordinateTransformation(geodetic, mercator)
    else:
        title = "OSM and openAIP VFR (" + ", ".join(chart.source["countries"]) + ")"
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        db_path = Path(temp) / "map.mbtiles"
        with sqlite3.connect(db_path) as db:
            db.executescript("CREATE TABLE metadata(name TEXT PRIMARY KEY,value TEXT); "
                             "CREATE TABLE tiles(zoom_level INTEGER,tile_column INTEGER,tile_row INTEGER,"
                             "tile_data BLOB,PRIMARY KEY(zoom_level,tile_column,tile_row));")
            for pack in packs:
                path = (config.parent / pack["uri"]).resolve(strict=True)
                with sqlite3.connect(path.as_uri() + "?mode=ro", uri=True) as src:
                    for z, left, top, right, bottom in pack["coverage"]:
                        for y in range(top, bottom + 1):
                            tms_y = (1 << z) - 1 - y
                            for x in range(left, right + 1):
                                coord = (z, x, tms_y)
                                if db.execute("SELECT 1 FROM tiles WHERE zoom_level=? AND tile_column=? AND tile_row=?",
                                              coord).fetchone():
                                    continue
                                row = src.execute("SELECT tile_data FROM tiles WHERE zoom_level=? AND tile_column=? "
                                                  "AND tile_row=?", coord).fetchone()
                                png = tile(row and row[0], avi_ds, transform, z, x, y, chart, interactive)
                                db.execute("INSERT INTO tiles VALUES (?,?,?,?)", (*coord, png))
                print(f"Compiled {path.parent.parent.name}", flush=True)
            maximum = max(row[0] for pack in packs for row in pack["coverage"])
            minimum = min(row[0] for pack in packs for row in pack["coverage"])
            db.executemany("INSERT INTO metadata VALUES (?,?)",
                           [("name", title), ("format", "png"),
                            ("minzoom", str(minimum)), ("maxzoom", str(maximum)),
                            ("rocky_coverage", json.dumps(list(geographic_coverage(packs))))])
            if chart is not None:
                db.execute("INSERT INTO metadata VALUES (?,?)", ("rocky_aviation", json.dumps(chart.source)))
        credit = layers[0]["attribution"].copy()
        aviation_credit = aviation["attribution"] if aviation is not None else openaip.ATTRIBUTION
        credit["text"] += " | " + aviation_credit["text"]
        layers = [] if interactive else [layer for layer in layers if layer["type"] == "GDALElevation"]
        for layer in layers:
            path = config.parent / layer["uri"]
            if render_dem:
                stem = path.stem.removesuffix("-overview")
                path = render_dem / f"{stem}-render.tif"
                if stem != "gem15-dach":
                    layer["minLevel"] = 10
            layer["uri"] = os.path.relpath(path.resolve(strict=True), output.parent)
        imagery = {"type": "MBTilesImage", "name": title, "uri": archive.name, "format": "png", "attribution": credit}
        if chart is not None:
            imagery["maxDataLevel"] = maximum
            document["map"]["name"] = title + " | terrain" if layers else title
        if interactive:
            imagery["name"] = "OpenStreetMap"
            imagery["attribution"] = document["map"]["layers"][0]["attribution"]
            document["map"]["name"] = title + " | plan view"
            document["profile"] = "spherical-mercator"
            document["planFeatures"] = [{"uri": features.name, "name": "openAIP", "credit": aviation_credit["text"]}]
        layers.insert(0, imagery)
        document["map"]["layers"] = layers
        document["terrain"].setdefault("tileCacheSize", 64)
        document["terrain"].setdefault("maxLevel", 16)
        draft = Path(temp) / "map.json"
        draft.write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")
        if interactive:
            catalog = Path(temp) / "features.geojson"
            catalog.write_text(json.dumps(chart.feature_collection(), separators=(",", ":")) + "\n", encoding="utf-8")
            catalog.rename(features)
        db_path.rename(archive)
        draft.rename(output)


def main():
    """Compiles an activated local package selection to a color cache and companion map file."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("config", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--render-dem", type=Path, help="Directory of visual GEM-15 COGs")
    parser.add_argument("--icao-snapshot", type=Path, help="Pinned openAIP JSON snapshot for Annex 4 based symbology")
    parser.add_argument("--icao-country", action="append", metavar="ISO2", help="Limit aviation to this snapshot country")
    parser.add_argument("--interactive-plan", action="store_true", help="Keep aviation in a selectable plan-view catalog")
    args = parser.parse_args()
    if (args.icao_country or args.interactive_plan) and not args.icao_snapshot:
        parser.error("--icao-country and --interactive-plan require --icao-snapshot")
    chart = Chart(args.icao_snapshot, args.icao_country) if args.icao_snapshot else None
    prepare(args.config.resolve(strict=True), args.output.resolve(), args.render_dem, chart, args.interactive_plan)


if __name__ == "__main__":
    main()
