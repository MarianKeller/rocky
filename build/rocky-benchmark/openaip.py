"""Download and materialize the openAIP Core API snapshot used by the Rocky benchmark."""

import concurrent.futures
from datetime import datetime, timezone
import json
import math
import os
import tempfile
import time
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode
from urllib.request import Request, urlopen

from osgeo import ogr, osr


API = "https://api.core.openaip.net/api"
COUNTRIES = ("DE", "CH", "AT")
POINT_RADII_M = {"airports": 100, "navaids": 70, "reporting-points": 55, "obstacles": 25, "hotspots": 40}
COLLECTIONS = ("airspaces", *POINT_RADII_M)
ATTRIBUTION = {"text": "Aeronautical data by openAIP", "href": "https://www.openaip.net/"}
LICENSE_URL = "https://creativecommons.org/licenses/by-nc/4.0/"


def get_page(endpoint, country, page, key):
    """Fetches a page with bounded retries, keeping the key out of URLs and the snapshot."""
    query = urlencode({"country": country, "page": page, "limit": 1000})
    request = Request(f"{API}/{endpoint}?{query}", headers={"User-Agent": "Rocky offline benchmark"})
    request.add_unredirected_header("x-openaip-api-key", key)
    for attempt in range(4):
        try:
            with urlopen(request, timeout=30) as response:
                return json.load(response)
        except HTTPError as error:
            if attempt == 3 or (error.code != 429 and not 500 <= error.code < 600):
                raise RuntimeError(f"openAIP {country}/{endpoint} page {page}: HTTP {error.code}") from None
            delay = error.headers.get("Retry-After", "")
            time.sleep(min(60, int(delay)) if delay.isdecimal() else 2**attempt)
        except (URLError, TimeoutError) as error:
            if attempt == 3:
                raise RuntimeError(f"openAIP {country}/{endpoint} page {page}: {error}") from None
            time.sleep(2**attempt)


def download_collection(endpoint, country, key):
    """Checks pagination and IDs before using a country's complete collection."""
    page = 1
    records = {}
    total = None
    while True:
        response = get_page(endpoint, country, page, key)
        if total is None:
            total = response["totalCount"]
        if response["page"] != page or response["totalCount"] != total:
            raise RuntimeError(f"openAIP {country}/{endpoint} changed during download. Retry the snapshot.")
        for item in response["items"]:
            source_id = item["_id"]
            if source_id in records or item.get("country") != country:
                raise RuntimeError(f"Unexpected openAIP record {source_id} in {country}/{endpoint}")
            records[source_id] = item
        if not response.get("nextPage"):
            if len(records) != total:
                raise RuntimeError(f"openAIP {country}/{endpoint}: downloaded {len(records)} of {total} records")
            return list(records.values())
        if response["nextPage"] != page + 1 or page >= response["totalPages"]:
            raise RuntimeError(f"Unexpected openAIP pagination for {country}/{endpoint}")
        page += 1


def snapshot(path):
    """Reuses a complete cached snapshot, or downloads and atomically publishes a new one."""
    if path.is_file():
        return json.loads(path.read_text(encoding="utf-8"))
    key = os.environ.get("OPENAIP_API_KEY", "").strip()
    if not key:
        raise RuntimeError("Set OPENAIP_API_KEY to download the openAIP snapshot")
    tasks = [(endpoint, country) for endpoint in COLLECTIONS for country in COUNTRIES]
    result = {"source": API, "downloaded_utc": datetime.now(timezone.utc).isoformat(),
              "countries": {country: {} for country in COUNTRIES}}
    with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
        pending = {pool.submit(download_collection, endpoint, country, key): (endpoint, country)
                   for endpoint, country in tasks}
        for future in concurrent.futures.as_completed(pending):
            endpoint, country = pending[future]
            records = future.result()
            print(f"openAIP {country} {endpoint}: {len(records)} records", flush=True)
            result["countries"][country][endpoint] = records
    with tempfile.NamedTemporaryFile(mode="w", dir=path.parent, encoding="utf-8", delete=False) as stream:
        temporary = stream.name
        try:
            json.dump(result, stream, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
            stream.close()
            os.replace(temporary, path)
        finally:
            if os.path.exists(temporary):
                os.unlink(temporary)
    return result


def create_layer(dataset, name, reference, geometry_type):
    """Creates an indexed GeoPackage layer with the provider identifiers used by the benchmark."""
    layer = dataset.CreateLayer(name, reference, geometry_type, options=["SPATIAL_INDEX=YES"])
    for field in ("source_id", "name", "country", "category", "kind", "icao", "icao_class"):
        layer.CreateField(ogr.FieldDefn(field, ogr.OFTString))
    return layer


def write_feature(layer, record, endpoint, geometry):
    """Writes one geometry with stable identifiers and the style attributes."""
    feature = ogr.Feature(layer.GetLayerDefn())
    attributes = {"source_id": record["_id"], "country": record["country"], "category": endpoint,
                  "name": record.get("name"), "kind": record.get("type"),
                  "icao": record.get("icaoCode"), "icao_class": record.get("icaoClass")}
    for name, value in attributes.items():
        if value is not None:
            feature.SetField(name, str(value))
    feature.SetGeometry(geometry)
    layer.CreateFeature(feature)


def append_polygons(source, target):
    """Copies polygon members of an OGR geometry, discarding collapsed repair remnants."""
    kind = source.GetGeometryName()
    if kind == "POLYGON":
        target.AddGeometry(source)
    elif kind in ("MULTIPOLYGON", "GEOMETRYCOLLECTION"):
        for index in range(source.GetGeometryCount()):
            append_polygons(source.GetGeometryRef(index), target)


def marker(point, radius):
    """Creates a small polygon glyph around the unchanged openAIP point for the fill renderer."""
    lon, lat = point.GetX(), point.GetY()
    dy = math.degrees(radius / 6371008.8)
    dx = dy / math.cos(math.radians(lat))
    ring = ogr.Geometry(ogr.wkbLinearRing)
    for vertex in range(12):
        angle = math.tau * vertex / 12
        ring.AddPoint_2D(lon + dx * math.cos(angle), lat + dy * math.sin(angle))
    ring.CloseRings()
    shape = ogr.Geometry(ogr.wkbPolygon)
    shape.AddGeometry(ring)
    return shape


def prepare_vectors(data, output):
    """Writes the true airspace polygons and points, plus polygon glyphs for point styling."""
    ogr.UseExceptions()
    reference = osr.SpatialReference()
    reference.ImportFromEPSG(4326)
    reference.SetAxisMappingStrategy(osr.OAMS_TRADITIONAL_GIS_ORDER)
    dataset = ogr.GetDriverByName("GPKG").CreateDataSource(str(output))
    airspaces = create_layer(dataset, "airspaces", reference, ogr.wkbMultiPolygon)
    points = {endpoint: create_layer(dataset, endpoint.replace("-", "_"), reference, ogr.wkbPoint)
              for endpoint in POINT_RADII_M}
    markers = create_layer(dataset, "markers", reference, ogr.wkbPolygon)
    counts = {}
    dataset.StartTransaction()
    for country in COUNTRIES:
        counts[country] = {}
        for endpoint in COLLECTIONS:
            records = data["countries"][country][endpoint]
            counts[country][endpoint] = len(records)
            for record in records:
                source = ogr.CreateGeometryFromJson(json.dumps(record["geometry"]))
                if source is None or source.IsEmpty():
                    raise ValueError(f"Missing geometry in openAIP record {record['_id']}")
                source.FlattenTo2D()
                if endpoint == "airspaces":
                    shape = ogr.Geometry(ogr.wkbMultiPolygon)
                    append_polygons(source if source.IsValid() else source.MakeValid(), shape)
                    if shape.IsEmpty():
                        raise ValueError(f"Missing polygon in openAIP airspace {record['_id']}")
                    write_feature(airspaces, record, endpoint, shape)
                else:
                    if source.GetGeometryName() != "POINT":
                        raise ValueError(f"Expected a point in openAIP record {record['_id']}")
                    write_feature(points[endpoint], record, endpoint, source)
                    write_feature(markers, record, endpoint, marker(source, POINT_RADII_M[endpoint]))
    dataset.CommitTransaction()
    for layer in (airspaces, *points.values(), markers):
        if not layer.GetFeatureCount():
            raise RuntimeError(f"Empty openAIP layer: {layer.GetName()}")
    return counts
