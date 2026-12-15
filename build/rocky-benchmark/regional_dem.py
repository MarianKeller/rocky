"""Pack, verify and extract bounded regional RKDEM evaluation blocks."""

from array import array
import hashlib
import math
import os
import struct
import sys
import time
import zlib
from dataclasses import asdict, dataclass


BLOCK = 128
CELL = 16
PAGE = 4096
HEADER = struct.Struct("<8s4I4dI4x")
SUMMARY = struct.Struct("<ffII")
CELLS_BYTES = (BLOCK // CELL) ** 2 * SUMMARY.size
HEIGHT_BYTES = BLOCK ** 2 * 4
QUALITY_BYTES = BLOCK ** 2 * 2
RECORD = struct.Struct("<QI32s32s")
MAX_INDEX_BYTES = 16 * 1024 * 1024
MAX_ENCODED_EXTRA = 128
ENCODINGS = ("raw", "zlib")
MAGIC = {2: b"RKDEM02\0", 3: b"RKDEM03\0"}


def read_at(stream, offset, size):
    """Read exactly one bounded span from this worker's file or report truncation."""
    stream.seek(offset)
    data = stream.read(size)
    if len(data) != size:
        raise ValueError(f"Truncated {stream.name} at byte {offset}")
    return data


def aligned(offset):
    """Round a nonnegative RKDEM directory extent to its recorded page alignment."""
    return (offset + PAGE - 1) // PAGE * PAGE


def intersection(left, right):
    """Return the common half-open block rectangle, with possibly empty axes."""
    return (max(left[0], right[0]), max(left[1], right[1]),
            min(left[2], right[2]), min(left[3], right[3]))


def coordinates(rect):
    """Yield source block coordinates in the physical package order."""
    for y in range(rect[1], rect[3]):
        for x in range(rect[0], rect[2]):
            yield x, y


@dataclass(frozen=True)
class Grid:
    """Describe the registered source grid and its RKDEM representation."""

    version: int
    width: int
    height: int
    west: float
    north: float
    dx: float
    dy: float

    def __post_init__(self):
        """Validate grid geometry before offsets or allocations use it."""
        if (type(self.version) is not int or self.version not in MAGIC or
                any(type(n) is not int or not 1 <= n < 2 ** 32 for n in (self.width, self.height)) or
                any(type(n) not in (int, float) or not math.isfinite(n)
                    for n in (self.west, self.north, self.dx, self.dy)) or
                min(self.dx, self.dy) < 1e-10 or self.west < -180 or self.north > 90 or
                self.west + (self.width - 1) * self.dx > 180 or self.north - (self.height - 1) * self.dy < -90):
            raise ValueError("Invalid RKDEM grid")

    @classmethod
    def from_header(cls, header):
        """Decode a legacy header with the supported layout and vertical reference."""
        magic, width, height, block, epsg, west, north, dx, dy, cell = HEADER.unpack(header)
        version = next((version for version, value in MAGIC.items() if magic == value), None)
        if version is None or block != BLOCK or epsg != 4979 or cell != CELL:
            raise ValueError("Expected an EPSG:4979 RKDEM02 or RKDEM03 source")
        return cls(version, width, height, west, north, dx, dy)

    def header(self):
        """Encode an equivalent header for the stock TerrainGrid reader."""
        return HEADER.pack(MAGIC[self.version], self.width, self.height, BLOCK, 4979,
                           self.west, self.north, self.dx, self.dy, CELL)

    def rectangle(self):
        """Return the grid's complete half-open block rectangle."""
        return (0, 0, (self.width + BLOCK - 1) // BLOCK, (self.height + BLOCK - 1) // BLOCK)

    def footprint(self):
        """Return the west, south, east and north limits of registered sample centers."""
        return (self.west, self.north - (self.height - 1) * self.dy,
                self.west + (self.width - 1) * self.dx, self.north)

    def blocks_for_bounds(self, bounds):
        """Snap source-covered geographic bounds outward and include the interpolation neighbors."""
        west, south, east, north = bounds
        left, bottom, right, top = self.footprint()
        if not (left <= west < east <= right and bottom <= south < north <= top):
            raise ValueError("Requested bounds must fall within the source sample footprint")
        first_x = math.floor((west - self.west) / self.dx)
        first_y = math.floor((self.north - north) / self.dy)
        last_x = math.ceil((east - self.west) / self.dx)
        last_y = math.ceil((self.north - south) / self.dy)
        return intersection((first_x // BLOCK, first_y // BLOCK, last_x // BLOCK + 1, last_y // BLOCK + 1),
                            self.rectangle())

    def crop(self, rect):
        """Keep the original registration and original partial outer blocks in a crop."""
        x0, y0, x1, y1 = (i * BLOCK for i in rect)
        return Grid(self.version, min(self.width, x1) - x0, min(self.height, y1) - y0,
                    self.west + x0 * self.dx, self.north - y0 * self.dy, self.dx, self.dy)

    def block_bytes(self):
        """Return the fixed decoded record size including extrema and quality bytes."""
        return SUMMARY.size + CELLS_BYTES + HEIGHT_BYTES + (QUALITY_BYTES if self.version == 3 else 0)


def checked_rect(value, footprint):
    """Validate a nonempty half-open integer rectangle contained in the given footprint."""
    if (not isinstance(value, (list, tuple)) or len(value) != 4 or
            any(type(n) is not int for n in value) or not (value[0] < value[2] and value[1] < value[3]) or
            tuple(value) != intersection(value, footprint)):
        raise ValueError("Invalid regional DEM block rectangle")
    return tuple(value)


def count(rect):
    """Return the number of records in a validated nonempty block rectangle."""
    return (rect[2] - rect[0]) * (rect[3] - rect[1])


class Source:
    """Read one block at a time from the separate planes of an installed legacy RKDEM file."""

    def __init__(self, stream):
        """Check layout and size and retain the caller-owned input stream."""
        self.stream = stream
        self.grid = Grid.from_header(read_at(stream, 0, HEADER.size))
        rect = self.grid.rectangle()
        self.columns = rect[2]
        self.blocks = count(rect)
        self.cells = HEADER.size + self.blocks * SUMMARY.size
        self.heights = aligned(self.cells + self.blocks * CELLS_BYTES)
        self.quality = self.heights + self.blocks * HEIGHT_BYTES
        expected = self.quality + (self.blocks * QUALITY_BYTES if self.grid.version == 3 else 0)
        if os.fstat(stream.fileno()).st_size != expected:
            raise ValueError("RKDEM file size disagrees with source grid")

    def block(self, x, y):
        """Return the source block summary, cell summaries, heights and optional quality codes."""
        key = y * self.columns + x
        spans = [(HEADER.size + key * SUMMARY.size, SUMMARY.size),
                 (self.cells + key * CELLS_BYTES, CELLS_BYTES),
                 (self.heights + key * HEIGHT_BYTES, HEIGHT_BYTES)]
        if self.grid.version == 3:
            spans.append((self.quality + key * QUALITY_BYTES, QUALITY_BYTES))
        return b"".join(read_at(self.stream, offset, size) for offset, size in spans)


def audit_summaries(grid, x, y, raw):
    """Recompute all extrema, valid counts and provenance masks directly from the decoded posts."""
    heights = array("f")
    quality = array("H")
    if heights.itemsize != 4 or quality.itemsize != 2:
        raise ValueError("This host does not support RKDEM summary auditing")
    height_start = SUMMARY.size + CELLS_BYTES
    heights.frombytes(raw[height_start:height_start + HEIGHT_BYTES])
    if grid.version == 3:
        quality.frombytes(raw[height_start + HEIGHT_BYTES:])
    if sys.byteorder != "little":
        heights.byteswap()
        quality.byteswap()
    columns = min(BLOCK, grid.width - x * BLOCK)
    rows = min(BLOCK, grid.height - y * BLOCK)
    cell_results = []
    for cy in range(0, BLOCK, CELL):
        for cx in range(0, BLOCK, CELL):
            valid = []
            flags = 0
            for row in range(cy, cy + CELL):
                for column in range(cx, cx + CELL):
                    offset = row * BLOCK + column
                    value = heights[offset]
                    code = quality[offset] if quality else 0
                    if row >= rows or column >= columns:
                        if not math.isnan(value) or code:
                            raise ValueError(f"Populated padding in DEM block ({x}, {y})")
                        continue
                    if quality:
                        edit, fill, known = code & 15, (code >> 4) & 15, (code >> 8) & 1
                        if code > 0x1FF or edit > 13 or (math.isfinite(value) and (not edit or not fill)):
                            raise ValueError(f"Invalid provenance code in DEM block ({x}, {y})")
                        flags |= (1 << edit) | (1 << (14 + fill)) | (1 << (30 + known))
                    if math.isfinite(value):
                        valid.append(value)
                    elif not math.isnan(value):
                        raise ValueError(f"Infinite post in DEM block ({x}, {y})")
            observed = (min(valid, default=math.inf), max(valid, default=-math.inf), len(valid), flags)
            actual = SUMMARY.unpack_from(raw, SUMMARY.size * (1 + len(cell_results)))
            if actual != observed:
                raise ValueError(f"DEM cell summary differs from posts in block ({x}, {y}), cell ({cx}, {cy})")
            cell_results.append(observed)
    flags = 0
    for cell in cell_results:
        flags |= cell[3]
    block = (min(cell[0] for cell in cell_results), max(cell[1] for cell in cell_results),
             sum(cell[2] for cell in cell_results), flags)
    if SUMMARY.unpack_from(raw) != block:
        raise ValueError(f"DEM block summary differs from posts in block ({x}, {y})")


def pack(source, directory, encoding, core, apron):
    """Write contiguous blocks and an ordered authenticated-index input into a staged directory."""
    if encoding not in ENCODINGS or not 0 <= apron <= 8:
        raise ValueError("Invalid DEM encoding or apron")
    full = source.grid.rectangle()
    core = checked_rect(core, full)
    stored = intersection((core[0] - apron, core[1] - apron, core[2] + apron, core[3] + apron), full)
    if count(stored) * RECORD.size > MAX_INDEX_BYTES:
        raise ValueError("DEM index exceeds the regional budget. Use a smaller region.")
    index_digest = hashlib.sha256()
    payload_digest = hashlib.sha256()
    with (directory / "blocks.bin").open("xb") as payload, (directory / "index.bin").open("xb") as index:
        offset = 0
        for x, y in coordinates(stored):
            raw = source.block(x, y)
            encoded = raw if encoding == "raw" else zlib.compress(raw, 6)
            if len(encoded) > len(raw) + MAX_ENCODED_EXTRA:
                raise ValueError("Compressed DEM block exceeds the read limit")
            decoded_hash = hashlib.sha256(raw).digest()
            encoded_hash = decoded_hash if encoding == "raw" else hashlib.sha256(encoded).digest()
            record = RECORD.pack(offset, len(encoded), encoded_hash, decoded_hash)
            payload.write(encoded)
            index.write(record)
            index_digest.update(record)
            payload_digest.update(encoded)
            offset += len(encoded)
        for stream in (payload, index):
            stream.flush()
            os.fsync(stream.fileno())
    return {"grid": asdict(source.grid), "epsg": 4979, "core": core, "stored": stored, "encoding": encoding,
            "payload_bytes": offset, "index_sha256": index_digest.hexdigest(),
            "payload_sha256": payload_digest.hexdigest()}


class Reader:
    """Hold an immutable authenticated block directory and a worker-owned payload stream."""

    def __init__(self, directory, metadata):
        """Validate pinned metadata and authenticate the complete ordered index."""
        if metadata["epsg"] != 4979 or metadata["encoding"] not in ENCODINGS:
            raise ValueError("Unsupported regional DEM encoding or datum")
        self.grid = Grid(**metadata["grid"])
        self.stored = checked_rect(metadata["stored"], self.grid.rectangle())
        self.core = checked_rect(metadata["core"], self.stored)
        self.encoding = metadata["encoding"]
        self.size = self.grid.block_bytes()
        self.columns = self.stored[2] - self.stored[0]
        self.payload_path = directory / "blocks.bin"
        self.payload_sha256 = metadata["payload_sha256"]
        size = count(self.stored) * RECORD.size
        if size > MAX_INDEX_BYTES:
            raise ValueError("Regional DEM index exceeds its byte budget")
        with (directory / "index.bin").open("rb") as stream:
            self.index = stream.read(size + 1)
        if len(self.index) != size or hashlib.sha256(self.index).hexdigest() != metadata["index_sha256"]:
            raise ValueError("Regional DEM index size or digest mismatch")
        offset = 0
        for recorded, length, encoded, decoded in RECORD.iter_unpack(self.index):
            if (recorded != offset or length <= 0 or length > self.size + MAX_ENCODED_EXTRA or
                    (self.encoding == "raw" and (length != self.size or encoded != decoded))):
                raise ValueError("Invalid regional DEM block offset or size")
            offset += length
        if (type(metadata["payload_bytes"]) is not int or offset != metadata["payload_bytes"] or
                offset != self.payload_path.stat().st_size):
            raise ValueError("Regional DEM payload size disagrees with its index")

    def record(self, x, y):
        """Look up one authenticated record using its original source-block coordinates."""
        x0, y0, x1, y1 = self.stored
        if not (x0 <= x < x1 and y0 <= y < y1):
            raise ValueError(f"Unknown regional DEM block ({x}, {y})")
        address = ((y - y0) * self.columns + x - x0) * RECORD.size
        return RECORD.unpack_from(self.index, address)

    def block(self, stream, x, y, stats=None, payload_digest=None):
        """Bound the read and lossless decode, then check the full decoded block before returning it."""
        offset, length, encoded_hash, decoded_hash = self.record(x, y)
        start = time.perf_counter_ns() if stats is not None else 0
        encoded = read_at(stream, offset, length)
        after_read = time.perf_counter_ns() if stats is not None else 0
        if hashlib.sha256(encoded).digest() != encoded_hash:
            raise ValueError(f"Regional DEM encoded block digest mismatch ({x}, {y})")
        before_decode = time.perf_counter_ns() if stats is not None else 0
        raw = encoded
        if self.encoding == "zlib":
            decoder = zlib.decompressobj()
            raw = decoder.decompress(encoded, self.size + 1)
            if not decoder.eof or decoder.unused_data or decoder.unconsumed_tail:
                raise ValueError(f"Invalid compressed DEM block ({x}, {y})")
        after_decode = time.perf_counter_ns() if stats is not None else 0
        if len(raw) != self.size or (self.encoding != "raw" and hashlib.sha256(raw).digest() != decoded_hash):
            raise ValueError(f"Regional DEM block digest mismatch ({x}, {y})")
        if payload_digest is not None:
            payload_digest.update(encoded)
        if stats is not None:
            stats["blocks"] += 1
            stats["read_bytes"] += length
            stats["decoded_bytes"] += len(raw)
            stats["read_ns"] += after_read - start
            stats["decode_ns"] += after_decode - before_decode
            stats["verify_ns"] += before_decode - after_read + time.perf_counter_ns() - after_decode
        return raw

    def verify(self, source=None, audit=False):
        """Read every block and optionally check all its planes against legacy source bytes."""
        if source is not None and source.grid != self.grid:
            raise ValueError("Regional DEM source grid mismatch")
        payload_digest = hashlib.sha256()
        with self.payload_path.open("rb") as stream:
            for x, y in coordinates(self.stored):
                raw = self.block(stream, x, y, payload_digest=payload_digest)
                if source is not None and raw != source.block(x, y):
                    raise ValueError(f"Regional DEM block differs from the source ({x}, {y})")
                if audit:
                    audit_summaries(self.grid, x, y, raw)
        if payload_digest.hexdigest() != self.payload_sha256:
            raise ValueError("Regional DEM payload digest mismatch")

    def extract(self, output, rect):
        """Stage a stock RKDEM with equivalent samples and summaries for this rectangle."""
        selected = checked_rect(rect or self.stored, self.stored)
        grid = self.grid.crop(selected)
        blocks = count(selected)
        cells = HEADER.size + blocks * SUMMARY.size
        heights = aligned(cells + blocks * CELLS_BYTES)
        quality = heights + blocks * HEIGHT_BYTES
        with self.payload_path.open("rb") as stream:
            output.write(grid.header())
            for block, (x, y) in enumerate(coordinates(selected)):
                raw = self.block(stream, x, y)
                c = SUMMARY.size
                h = c + CELLS_BYTES
                q = h + HEIGHT_BYTES
                planes = [(HEADER.size + block * SUMMARY.size, raw[:c]),
                          (cells + block * CELLS_BYTES, raw[c:h]),
                          (heights + block * HEIGHT_BYTES, raw[h:q])]
                if grid.version == 3:
                    planes.append((quality + block * QUALITY_BYTES, raw[q:]))
                for offset, data in planes:
                    output.seek(offset)
                    output.write(data)


def compatible(left, right, left_info, right_info):
    """Reject ambiguous ownership and differing authenticated apron blocks at a shared edge."""
    ax0, ay0, ax1, ay1 = left.core
    bx0, by0, bx1, by1 = right.core
    if left.grid != right.grid:
        physical_a = left.grid.crop(left.core).footprint()
        physical_b = right.grid.crop(right.core).footprint()
        # Treat one sample of spacing beyond the last post as adjacent even across incompatible grids.
        dx = max(left.grid.dx, right.grid.dx) + 1e-10
        dy = max(left.grid.dy, right.grid.dy) + 1e-10
        if (physical_a[2] + dx < physical_b[0] or physical_b[2] + dx < physical_a[0] or
                physical_a[3] + dy < physical_b[1] or physical_b[3] + dy < physical_a[1]):
            return
        raise ValueError("Adjacent regional DEMs use incompatible grids")
    if ax1 < bx0 or bx1 < ax0 or ay1 < by0 or by1 < ay0:
        return
    if left_info["edition"] != right_info["edition"]:
        raise ValueError("Adjacent regional DEMs use incompatible editions")
    if max(ax0, bx0) < min(ax1, bx1) and max(ay0, by0) < min(ay1, by1):
        raise ValueError("Regional DEM core coverage overlaps")
    seam = intersection(left.stored, right.stored)
    for core in (left.core, right.core):
        edge = intersection(core, seam)
        if edge[0] >= edge[2] or edge[1] >= edge[3]:
            raise ValueError("Adjacent regional DEMs require an apron into both cores")
    for x, y in coordinates(seam):
        if left.record(x, y)[3] != right.record(x, y)[3]:
            raise ValueError(f"Regional DEM apron differs at block ({x}, {y})")
