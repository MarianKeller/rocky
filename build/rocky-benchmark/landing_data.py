#!/usr/bin/env python3
"""Prepare a bounded, unsigned, development-only obstacle and landing inventory from local sources."""

import argparse
import csv
from datetime import datetime, timezone
import hashlib
import io
import json
import math
import os
from pathlib import Path
import re
import tempfile
import xml.etree.ElementTree as ET
import zipfile


MIB = 1024 * 1024
FORMAT = "rocky-landing-1"
MAX_BYTES = 16 * MIB
MAX_RECORDS = {"obstacles": 32768, "landings": 4096}
MAX_PART_VERTICES = 1024
MAX_VERTICES = 262144
API = "https://api.core.openaip.net/api"
FOCA = "https://data.geo.admin.ch/api/stac/v1/collections/ch.bazl.luftfahrthindernis"
AIXM = "{http://www.aixm.aero/schema/5.1}"
GML = "{http://www.opengis.net/gml/3.2}"
MEMBER = "{http://www.aixm.aero/schema/5.1/message}hasMember"


def number(value, lower, upper):
    """Reject booleans, invalid units converted to strings, non-finite numbers and implausible magnitudes."""
    if type(value) not in (int, float) or not lower <= value <= upper or not math.isfinite(value):
        raise ValueError(f"Expected a finite value between {lower} and {upper}")
    return value


def label(value):
    """Keep identifiers and labels bounded and printable without changing their identity."""
    if not isinstance(value, str) or not value.strip() or not value.isprintable() or len(value.encode()) > 128:
        raise ValueError("Invalid or oversized inventory label")
    return value


def position(lon, lat):
    """Validate longitude first, latitude second, both in decimal degrees."""
    return number(lon, -180, 180), number(lat, -90, 90)


def inside(bounds, lon, lat):
    """Include point features on the boundary of the selected non-wrapping region."""
    west, south, east, north = bounds
    return west <= lon <= east and south <= lat <= north


def landing(identity, name, kind, lon, lat, height, length, width, heading, surface, direction):
    """Create an inspection point without inferring usable width, slope, approach or suitability."""
    for value, lower, upper in ((height, -1000, 10000), (length, 0, 20000), (width, 0, 2000), (heading, 0, 360)):
        if value is not None:
            number(value, lower, upper)
    return dict(id=label(identity), name=label(name), kind=kind, lon=lon, lat=lat, height_m=height,
                length_m=length, width_m=width, heading_deg=heading, surface=surface, direction=direction,
                slope_percent=None, assessed_width_m=None, approach_assessed=False, eligible=False)


def api_metres(field, minimum, maximum, datum=None):
    """Accept only openAIP metre quantities with the expected vertical reference when applicable."""
    if type(field["unit"]) is not int or field["unit"] != 0:
        raise ValueError("Unexpected openAIP unit")
    if datum is not None and (type(field["referenceDatum"]) is not int or field["referenceDatum"] != datum):
        raise ValueError("Unexpected openAIP unit or reference datum")
    return number(field["value"], minimum, maximum)


def api_attribute(record, key, expected):
    """Keep optional source annotations scalar so they cannot introduce arbitrary JSON subtrees."""
    value = record.get(key)
    if value is not None and type(value) is not expected:
        raise ValueError(f"Unexpected openAIP attribute type for {key}")
    return label(value) if isinstance(value, str) else value


def api_features(data, bounds):
    """Select openAIP obstacle points and one representative active land runway per aerodrome."""
    if data["source"] != API:
        raise ValueError("Expected an openAIP Core API snapshot")
    for country, collections in data["countries"].items():
        for layer in ("obstacles", "airports"):
            for record in collections[layer]:
                geometry = record["geometry"]
                if record["country"] != country or geometry["type"] != "Point":
                    raise ValueError("Inconsistent openAIP country or position")
                lon, lat = position(*geometry["coordinates"])
                if not inside(bounds, lon, lat):
                    continue
                identity = "openaip:" + label(record["_id"])
                name = label(record["name"])
                source_height = api_metres(record["elevation"], -500, 10000, 1)
                geoid = record.get("elevationGeoid")
                hae = None
                if geoid:
                    hae = number(geoid["hae"], -600, 11000)
                    undulation = number(geoid["geoidHeight"], -150, 150)
                    if abs(source_height + undulation - hae) > 1.5:
                        raise ValueError(f"Inconsistent rounded openAIP elevation for {identity}")
                classification = record["type"]
                if type(classification) is not int or not 0 <= classification <= (4 if layer == "obstacles" else 13):
                    raise ValueError("Invalid openAIP feature type")
                if layer == "obstacles":
                    agl = api_metres(record["height"], 0, 3000, 0) if record.get("height") else None
                    # The schema does not establish whether the reference elevation is the obstacle base or top.
                    yield layer, dict(id=label(identity), name=name, classification=f"openAIP:{classification}",
                                      kind="point", points=[[lon, lat, None]], reported_hae_m=hae,
                                      reported_agl_m=agl, source_elevation_m=source_height,
                                      horizontal_uncertainty_m=None, vertical_uncertainty_m=None,
                                      radius_m=None, extent_resolved=False, osm_id=api_attribute(record, "osmId", str))
                    continue
                if classification not in (0, 1, 2, 3, 5, 6, 9, 11, 12, 13):
                    continue
                runways = [r for r in record.get("runways", []) if r["operations"] == 0
                           and not r.get("takeOffOnly") and 4 not in r["surface"]["composition"]]
                if not runways:
                    continue
                runway = max(runways, key=lambda r: r["mainRunway"])
                dimensions = runway["dimension"]
                length = api_metres(dimensions["length"], 0, 20000) or None
                width = api_metres(dimensions["width"], 0, 2000) or None
                heading = number(runway["trueHeading"], 0, 360) % 360
                surface = "openAIP:" + ",".join(str(code) for code in runway["surface"]["composition"])
                item = landing(identity, name, "aerodrome", lon, lat, hae, length, width, heading,
                               label(surface), label(runway["designator"]))
                item.update(private=api_attribute(record, "private", bool), ppr=api_attribute(record, "ppr", bool),
                            runway_id=api_attribute(runway, "_id", str),
                            source_elevation_m=source_height, classification=f"openAIP:{classification}")
                yield "landings", item


def cup_angle(text, latitude):
    """Decode fixed-width SeeYou degrees and decimal minutes with an explicit axis and hemisphere."""
    pattern = r"([0-9]{2})([0-9]{2}\.[0-9]+)([NS])" if latitude else r"([0-9]{3})([0-9]{2}\.[0-9]+)([EW])"
    match = re.fullmatch(pattern, text)
    if not match or float(match[2]) >= 60:
        raise ValueError("Invalid CUP angle")
    return (int(match[1]) + float(match[2]) / 60) * (-1 if match[3] in "SW" else 1)


def cup_distance(text, elevation=False):
    """Convert explicit CUP metres or feet, preserving unknown dimensions and unresolved elevation datum."""
    if not text:
        return None
    match = re.fullmatch(r"(-?[0-9]+(?:\.[0-9]+)?)(m|ft)", text.lower())
    if not match:
        raise ValueError("Missing or unsupported CUP distance unit")
    metres = number(float(match[1]) * (0.3048 if match[2] == "ft" else 1), -500 if elevation else 0, 20000)
    return metres if elevation or metres else None


def cup_features(raw, bounds):
    """Extract only style 3 outlanding points from an authorized UTF-8 CUP file, stopping before tasks."""
    rows = csv.DictReader(io.StringIO(raw.decode("utf-8-sig"), newline=""), strict=True)
    required = {"name", "code", "country", "lat", "lon", "elev", "style", "rwdir", "rwlen"}
    if not rows.fieldnames or not required.issubset(rows.fieldnames) or len(set(rows.fieldnames)) != len(rows.fieldnames):
        raise ValueError("Expected a SeeYou CUP header")
    for row in rows:
        if row["name"] == "-----Related Tasks-----":
            break
        if None in row or None in row.values():
            raise ValueError(f"Malformed CUP row {rows.line_num}")
        if row["name"] == "version=" and not row["style"]:
            continue
        if int(row["style"]) != 3:
            continue
        lon, lat = position(cup_angle(row["lon"], False), cup_angle(row["lat"], True))
        if not inside(bounds, lon, lat):
            continue
        direction = row["rwdir"] or None
        if direction is not None:
            if not re.fullmatch(r"[0-9]{1,3}", direction):
                raise ValueError("Invalid CUP runway direction")
            number(int(direction), 0, 360)
        key = json.dumps([row["country"], row["code"], row["name"], lon, lat], ensure_ascii=False)
        item = landing("cup:" + hashlib.sha256(key.encode()).hexdigest()[:32], row["name"], "outlanding",
                       lon, lat, None, cup_distance(row["rwlen"]), cup_distance(row.get("rwwidth")),
                       None, None, direction)
        item.update(source_elevation_m=cup_distance(row["elev"], True), source_datum="unspecified")
        yield "landings", item


def aixm_metres(element, tag, minimum=0):
    """Keep nil AIXM measurements unknown and reject unrecognized units."""
    child = element.find(AIXM + tag)
    if child is None or child.text is None:
        return None
    if child.get("uom") != "M":
        raise ValueError(f"Unexpected AIXM unit for {tag}")
    return number(float(child.text), minimum, 20000)


def swiss_features(structure, bounds):
    """Retain complete Swiss parts including spans crossing the crop with both supports outside it."""
    uid = label(structure.findtext(GML + "identifier"))
    slices = structure.findall(AIXM + "timeSlice/" + AIXM + "VerticalStructureTimeSlice")
    if len(slices) != 1 or slices[0].findtext(AIXM + "interpretation") != "BASELINE":
        raise ValueError("Expected one Swiss AIXM baseline")
    base = slices[0]
    period = base.find(AIXM + "featureLifetime/" + GML + "TimePeriod")
    if period is None:
        raise ValueError("Missing Swiss feature lifetime")
    radius = aixm_metres(base, "radius")
    west, south, east, north = bounds
    for index, part in enumerate(base.findall(AIXM + "part/" + AIXM + "VerticalStructurePart")):
        geometries = [child for child in part.iter() if child.tag.startswith(AIXM + "Elevated")]
        if len(geometries) != 1 or geometries[0].get("srsName") != "urn:ogc:def:crs:OGC:1.3:CRS84":
            raise ValueError("Unsupported Swiss obstacle geometry or axis order")
        shape = geometries[0]
        kinds = {AIXM + "ElevatedPoint": "point", AIXM + "ElevatedCurve": "line", AIXM + "ElevatedSurface": "polygon"}
        kind = kinds[shape.tag]
        coordinates = shape.findall(".//" + GML + ("pos" if kind == "point" else "posList"))
        if len(coordinates) != 1 or any(node.get("srsDimension", "2") != "2" for node in shape.iter()):
            raise ValueError("Unsupported compound Swiss obstacle geometry")
        values = coordinates[0].text.split()
        if len(values) % 2 or not 2 <= len(values) <= 2 * MAX_PART_VERTICES:
            raise ValueError("Invalid Swiss obstacle coordinate count")
        points = [position(float(x), float(y)) for x, y in zip(values[::2], values[1::2])]
        if (kind == "point" and len(points) != 1) or (kind == "line" and len(points) < 2) or (
                kind == "polygon" and (len(points) < 4 or points[0] != points[-1])):
            raise ValueError("Incomplete Swiss obstacle geometry")
        accuracy = aixm_metres(shape, "horizontalAccuracy")
        # A broad-phase crop for Switzerland, including known radius and position accuracy.
        pad = ((radius or 0) + (accuracy or 0)) / 70000
        xs, ys = zip(*points)
        if max(xs) < west - pad or min(xs) > east + pad or max(ys) < south - pad or min(ys) > north + pad:
            continue
        item = dict(id=label(f"foca:{uid}:{index}"), name=label(base.findtext(AIXM + "name")),
                    classification=label(base.findtext(AIXM + "type")), kind=kind,
                    points=[[x, y, None] for x, y in points], radius_m=radius, extent_resolved=False,
                    source_datum=shape.findtext(AIXM + "verticalDatum") or None,
                    source_elevation_m=aixm_metres(shape, "elevation", -500),
                    source_vertical_extent_m=aixm_metres(part, "verticalExtent"),
                    source_horizontal_accuracy_m=accuracy, source_vertical_accuracy_m=aixm_metres(shape, "verticalAccuracy"),
                    horizontal_uncertainty_m=None, vertical_uncertainty_m=None,
                    starts=period.findtext(GML + "beginPosition") or None, ends=period.findtext(GML + "endPosition") or None)
        yield "obstacles", item


def swiss_archive(raw, bounds, metadata):
    """Stream FOCA's ZIP in memory-bounded chunks, checking its XML digest before publication."""
    with zipfile.ZipFile(io.BytesIO(raw)) as archive:
        names = archive.namelist()
        documents = [name for name in names if name.endswith(".aixm.xml")]
        if len(documents) != 1 or len(names) != 2:
            raise ValueError("Expected Swiss AIXM and SHA-512 entries")
        name = documents[0]
        checksum = name + ".sha512"
        if archive.getinfo(name).file_size > 1024 * MIB or archive.getinfo(checksum).file_size > 256:
            raise ValueError("Oversized Swiss AIXM archive")
        expected = archive.read(checksum).decode("utf-8-sig").strip()
        digest = hashlib.sha512()
        parser = ET.XMLPullParser(events=("start", "end"))
        root = None
        previous = b""
        metadata.update(edition=label(name), structures=0, structures_without_parts=0)
        with archive.open(name) as stream:
            while chunk := stream.read(256 * 1024):
                if b"\0" in chunk or b"<!DOCTYPE" in previous + chunk:
                    raise ValueError("Expected UTF-8 Swiss XML without a document type")
                previous = chunk[-8:]
                digest.update(chunk)
                parser.feed(chunk)
                for event, element in parser.read_events():
                    if root is None:
                        root = element
                        if root.tag != "{http://www.aixm.aero/schema/5.1/message}AIXMBasicMessage":
                            raise ValueError("Expected a Swiss AIXM 5.1 message")
                    if event != "end" or element.tag != MEMBER:
                        continue
                    if len(element) != 1 or element[0].tag != AIXM + "VerticalStructure":
                        raise ValueError("Unexpected Swiss AIXM member")
                    metadata["structures"] += 1
                    if element.find(".//" + AIXM + "VerticalStructurePart") is None:
                        metadata["structures_without_parts"] += 1
                    yield from swiss_features(element[0], bounds)
                    root.clear()
        parser.close()
        if not metadata["structures"] or digest.hexdigest() != expected.lower():
            raise ValueError("Empty or damaged Swiss obstacle inventory")


def read_source(path, limit):
    """Hash and process the same bounded input bytes, regardless of subsequent changes to the path."""
    with path.open("rb") as stream:
        data = stream.read(limit + 1)
    if not data or len(data) > limit:
        raise ValueError(f"Empty or oversized inventory input: {path.name}")
    return data


def unique_fields(pairs):
    """Reject duplicate fields in an openAIP snapshot."""
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError("Duplicate JSON field")
    return result


def write_package(output, bounds, snapshot=None, swiss=None, cup=None):
    """Build and atomically publish one Q0 sidecar, returning its digest and inventory for the parent manifest."""
    west, south, east, north = bounds
    position(west, south)
    position(east, north)
    if not west < east or not south < north:
        raise ValueError("Expected increasing west, south, east and north bounds without wrapping")
    if output.resolve() in (p.resolve() for p in (snapshot, swiss, cup) if p is not None):
        raise ValueError("Inventory output must differ from its sources")
    document = dict(format=FORMAT, height_crs="EPSG:4979", bounds=bounds, qualification="Q0",
                    coverage="unknown", sources=[], obstacles=[], landings=[])
    identities = set()
    vertices = 0

    def collect(source, raw, metadata, features):
        """Check each bounded record and preserve the source identity on every selected part."""
        nonlocal vertices
        metadata.update(id=source, sha256=hashlib.sha256(raw).hexdigest(), counts=dict(obstacles=0, landings=0),
                        qualification="Q0", coverage="unknown", review_deadline_utc=None)
        document["sources"].append(metadata)
        for layer, feature in features:
            if len(document[layer]) >= MAX_RECORDS[layer]:
                raise ValueError(f"Too many {layer}, reduce the region")
            if layer == "obstacles":
                vertices += len(feature["points"])
                if vertices > MAX_VERTICES:
                    raise ValueError("Too many obstacle vertices, reduce the region")
            if feature["id"] in identities:
                raise ValueError(f"Duplicate feature {feature['id']}")
            identities.add(feature["id"])
            document[layer].append(dict(feature, source=source))
            metadata["counts"][layer] += 1

    if snapshot:
        raw = read_source(snapshot, 64 * MIB)
        data = json.loads(raw, object_pairs_hook=unique_fields)
        snapshot_time = label(data["downloaded_utc"])
        if datetime.fromisoformat(snapshot_time.replace("Z", "+00:00")).utcoffset() != timezone.utc.utcoffset(None):
            raise ValueError("Expected a UTC timestamp for the openAIP snapshot")
        collect("openaip", raw, dict(provider="openAIP", url=API, snapshot_utc=snapshot_time,
                                     license="https://creativecommons.org/licenses/by-nc/4.0/",
                                     attribution="Aeronautical data by openAIP https://www.openaip.net/",
                                     upstream="OpenStreetMap contributors https://www.openstreetmap.org/copyright",
                                     transform="Regional point selection, reported HAE only, obstacle tops unresolved"),
                api_features(data, bounds))
    if swiss:
        raw = read_source(swiss, 64 * MIB)
        metadata = dict(provider="FOCA / skyguide", url=FOCA, license="Proprietary, aviation use only",
                        transform="CRS84 parts selected by envelope, source elevations retained without conversion")
        collect("foca", raw, metadata, swiss_archive(raw, bounds, metadata))
    if cup:
        raw = read_source(cup, 8 * MIB)
        collect("cup", raw, dict(provider="Local SeeYou CUP", license="Rights must be checked with the supplier",
                                 transform="Style 3, degrees and minutes to degrees, metric lengths, unresolved datum"),
                cup_features(raw, bounds))
    if not identities:
        raise ValueError("No matching records, an empty inventory does not establish coverage")
    for key in MAX_RECORDS:
        document[key].sort(key=lambda row: row["id"])
    encoded = (json.dumps(document, ensure_ascii=False, allow_nan=False, separators=(",", ":")) + "\n").encode()
    if len(encoded) > MAX_BYTES:
        raise ValueError("Landing sidecar exceeds 16 MiB, reduce the region")
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = tempfile.NamedTemporaryFile(dir=output.parent, delete=False)
    try:
        with temporary:
            temporary.write(encoded)
        os.replace(temporary.name, output)
    finally:
        Path(temporary.name).unlink(missing_ok=True)
    return dict(uri=output.name, format=FORMAT, sha256=hashlib.sha256(encoded).hexdigest(), bytes=len(encoded),
                qualification="Q0", bounds=bounds, sources=document["sources"],
                counts={key: len(document[key]) for key in MAX_RECORDS})


def add_options(parser):
    """Share optional offline inputs between standalone conversion and the DACH package build."""
    parser.add_argument("--landing-bounds", type=float, nargs=4, metavar=("WEST", "SOUTH", "EAST", "NORTH"),
                        help="Build Q0 landing.json for this longitude/latitude region")
    parser.add_argument("--swiss-obstacles", type=Path, help="Local Swiss FOCA AIXM ZIP including SHA-512")
    parser.add_argument("--outlandings-cup", type=Path, help="Authorized local UTF-8 SeeYou CUP, style 3")


def main():
    """Convert existing local inputs without network requests or access to API credentials."""
    parser = argparse.ArgumentParser(description=__doc__)
    add_options(parser)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--openaip", type=Path, help="Local openaip-dach.json Core API snapshot")
    args = parser.parse_args()
    if not args.landing_bounds or not (args.openaip or args.swiss_obstacles or args.outlandings_cup):
        parser.error("Provide --landing-bounds and at least one local inventory source")
    summary = write_package(args.output, args.landing_bounds, args.openaip, args.swiss_obstacles, args.outlandings_cup)
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
