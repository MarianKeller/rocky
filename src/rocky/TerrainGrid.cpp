/**
 * rocky c++
 * Copyright 2026 Pelican Mapping
 * MIT License
 */
#include "TerrainGrid.h"
#include "BenchmarkTrace.h"
#include "Log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <optional>
#include <vector>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace ROCKY_NAMESPACE;

namespace
{
    constexpr char magic[8] = {'R', 'K', 'D', 'E', 'M', '0', '2', 0};
    constexpr char qualityMagic[8] = {'R', 'K', 'D', 'E', 'M', '0', '3', 0};
    constexpr std::uint32_t blockSize = 128;
    constexpr std::uint32_t cellSize = 16;
    constexpr std::uint32_t cellsPerSide = blockSize / cellSize;
    constexpr std::uint32_t cellsPerBlock = cellsPerSide * cellsPerSide;
    constexpr std::uint64_t blockSamples = blockSize * blockSize;
    constexpr std::uint64_t blockBytes = blockSamples * sizeof(float);
    constexpr std::uint64_t qualityBytes = blockSamples * sizeof(std::uint16_t);
    constexpr std::size_t indexBytes = 16;
    constexpr std::size_t cellIndexBytes = cellsPerBlock * indexBytes;
    constexpr double degreesToRadians = 0.017453292519943295;
    constexpr std::uint64_t headerBytes = 64;
    constexpr std::uint64_t pageAlignment = 4096;
    constexpr double sampleTolerance = 1e-8; // Angular-to-grid roundoff, in sample units.

#if defined(__aarch64__) && defined(__ARM_NEON)
    //! Maximum of an inclusive rectangle inside one resident block, at least four columns wide.
    //! Rank IEEE binary32 by unsigned keys so a signaling NaN never enters a floating-point operation.
    float maximumFourWide(const unsigned char* block, std::uint32_t x0, std::uint32_t x1,
        std::uint32_t first, std::uint32_t last) noexcept
    {
        constexpr std::uint32_t sign = 0x80000000u;
        constexpr std::uint32_t infinity = 0x7f800000u;
        auto ranks = vdupq_n_u32(0);
        auto magnitudes = vdupq_n_u32(0);
        for (auto y = first; y <= last; ++y)
        {
            const auto* row = block + y * blockSize * sizeof(float);
            // Overlap only the last vector to handle a short tail. Never read a post outside the box.
            const auto end = x1 - 3;
            for (auto x = x0; ; x = std::min(x + 4, end))
            {
                const auto bits = vreinterpretq_u32_u8(vld1q_u8(row + x * sizeof(float)));
                magnitudes = vmaxq_u32(magnitudes, vandq_u32(bits, vdupq_n_u32(~sign)));
                // Complement negative values to reverse their order. Move nonnegatives above them.
                const auto negative = vcltq_s32(vreinterpretq_s32_u32(bits), vdupq_n_s32(0));
                ranks = vmaxq_u32(ranks, veorq_u32(bits, vorrq_u32(negative, vdupq_n_u32(sign))));
                if (x == end) break;
            }
        }
        if (vmaxvq_u32(magnitudes) >= infinity) return std::numeric_limits<float>::quiet_NaN();
        const auto rank = vmaxvq_u32(ranks);
        const auto bits = (rank & sign) ? rank ^ sign : ~rank;
        float maximum;
        std::memcpy(&maximum, &bits, sizeof(maximum));
        return maximum;
    }
#endif

    //! Decodes an unaligned little-endian field on supported little-endian hosts.
    template<typename T>
    T read(const unsigned char* src) noexcept
    {
        T value;
        std::memcpy(&value, src, sizeof(value));
        return value;
    }

    //! Snaps roundoff at an exact sample center before deriving interpolation weights.
    double snap(double index) noexcept
    {
        const double integer = std::round(index);
        return std::abs(index - integer) <= sampleTolerance ? integer : index;
    }

    //! Touches intersecting memory pages without making the compiler elide the reads.
    void warmRange(const volatile unsigned char* data, std::uint64_t bytes) noexcept
    {
        for (std::uint64_t i = 0; i < bytes; i += pageAlignment)
            (void)data[i];
        (void)data[bytes - 1];
    }
}

struct TerrainGrid::Mapping
{
    const unsigned char* bytes = nullptr;
    std::size_t length = 0;

    std::size_t directory = 0, mapped = 0;
    std::uint64_t capacity = 0;
#ifndef _WIN32
    int descriptor = -1;

    // A caller never holds two of these locks. A collision waits for the current read to finish
    // before replacing either view of a group of consecutive source blocks.
    struct Stripe
    {
        std::mutex guard;
        const unsigned char* data = nullptr;
        const unsigned char* quality = nullptr;
        std::uint64_t first = 0;
        std::size_t count = 0;
        std::uint64_t hits = 0, misses = 0, evictions = 0, failures = 0;

        //! Retire both planes before reusing this fixed slot. A failed unmap forbids further admission.
        bool retire() noexcept
        {
            if (data && munmap(const_cast<unsigned char*>(data), count * blockBytes) != 0) return false;
            data = nullptr;
            if (quality && munmap(const_cast<unsigned char*>(quality), count * qualityBytes) != 0) return false;
            quality = nullptr;
            count = 0;
            return true;
        }

        //! The grid owns all stripes and outlives every read guard.
        ~Stripe() { retire(); }
    };

    std::unique_ptr<Stripe[]> stripes;
    std::size_t stripeCount = 0, blocksPerStripe = 0;
    std::uint64_t blocks = 0, qualityOffset = 0;

    //! Pin a pair of height/quality ranges. A mapping failure yields an empty view, never stale bytes.
    BlockView pin(std::uint64_t block, const unsigned char* index, const unsigned char* cells) const noexcept
    {
        const auto group = block / blocksPerStripe;
        const auto first = group * blocksPerStripe;
        auto& slot = stripes[group % stripeCount];
        std::unique_lock lock(slot.guard);
        if (slot.data && slot.first == first && (!qualityOffset || slot.quality))
            ++slot.hits;
        else
        {
            ++slot.misses;
            if (slot.count) ++slot.evictions;
            if (!slot.retire())
            {
                ++slot.failures;
                return {};
            }
            slot.first = first;
            slot.count = std::min<std::size_t>(blocksPerStripe, blocks - first);
            const auto view = [&](std::uint64_t plane, std::uint64_t stride) -> const unsigned char*
            {
                const auto offset = static_cast<off_t>(plane + first * stride);
                auto* address = mmap(nullptr, slot.count * stride, PROT_READ, MAP_PRIVATE, descriptor, offset);
                return address == MAP_FAILED ? nullptr : static_cast<const unsigned char*>(address);
            };
            slot.data = view(directory, blockBytes);
            if (slot.data && qualityOffset) slot.quality = view(qualityOffset, qualityBytes);
            if (!slot.data || (qualityOffset && !slot.quality))
            {
                ++slot.failures;
                slot.retire();
                return {};
            }
        }
        const auto i = block - first;
        return {index, cells, slot.data + i * blockBytes, slot.quality ? slot.quality + i * qualityBytes : nullptr,
            std::move(lock)};
    }
#endif

    //! Reserve a fixed number of independent source windows. Keep the validation directory continuously mapped.
    bool configure(std::size_t offset, std::uint64_t count, bool quality, std::uint64_t limit)
    {
        directory = offset;
        if (!limit || length <= limit)
        {
            capacity = length;
            return true;
        }
#ifdef _WIN32
        (void)count;
        (void)quality;
        return false;
#else
        const auto pageSize = sysconf(_SC_PAGESIZE);
        const auto stride = blockBytes + (quality ? qualityBytes : 0);
        if (pageSize <= 0 || limit < offset + stride) return false;
        const auto page = static_cast<std::size_t>(pageSize);
        if (offset % page || blockBytes % page || (quality && qualityBytes % page)) return false;
        // The initial mapping covers only the header. No payload address is read before size validation.
        if (munmap(const_cast<unsigned char*>(bytes), mapped) != 0) return false;
        bytes = nullptr;
        auto* index = mmap(nullptr, offset, PROT_READ, MAP_PRIVATE, descriptor, 0);
        if (index == MAP_FAILED) return false;
        bytes = static_cast<const unsigned char*>(index);
        mapped = offset;
        blocks = count;
        qualityOffset = quality ? offset + blocks * blockBytes : 0;
        const auto available = static_cast<std::size_t>((limit - offset) / stride);
        blocksPerStripe = std::min<std::size_t>(8, available);
        stripeCount = available / blocksPerStripe;
        capacity = offset + stripeCount * blocksPerStripe * stride;
        stripes.reset(new (std::nothrow) Stripe[stripeCount]);
        return stripes != nullptr;
#endif
    }

    //! Probe just the header for a segmented source. Keep its file descriptor tied to this exact package.
    bool open(const std::filesystem::path& path, std::uint64_t limit)
    {
#ifdef _WIN32
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size;
        if (GetFileSizeEx(file, &size) && size.QuadPart >= static_cast<std::int64_t>(headerBytes) &&
            std::uint64_t(size.QuadPart) <= std::numeric_limits<std::size_t>::max())
        {
            length = static_cast<std::size_t>(size.QuadPart);
            if (limit && length > limit)
            {
                CloseHandle(file);
                return false;
            }
            const HANDLE view = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
            if (view)
            {
                bytes = static_cast<const unsigned char*>(MapViewOfFile(view, FILE_MAP_READ, 0, 0, 0));
                CloseHandle(view);
            }
        }
        CloseHandle(file);
#else
        const int file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (file < 0) return false;
        struct stat info{};
        if (fstat(file, &info) == 0 && S_ISREG(info.st_mode) && info.st_size >= 0 &&
            std::uint64_t(info.st_size) >= headerBytes &&
            std::uint64_t(info.st_size) <= std::numeric_limits<std::size_t>::max())
        {
            length = static_cast<std::size_t>(info.st_size);
            mapped = limit && length > limit ? headerBytes : length;
            const auto view = mmap(nullptr, mapped, PROT_READ, MAP_PRIVATE, file, 0);
            if (view != MAP_FAILED) bytes = static_cast<const unsigned char*>(view);
        }
        if (bytes && mapped != length) descriptor = file;
        else close(file);
#endif
        return bytes != nullptr;
    }

    //! Releases the view even when validation fails.
    ~Mapping()
    {
#ifdef _WIN32
        if (bytes) UnmapViewOfFile(bytes);
#else
        if (bytes) munmap(const_cast<unsigned char*>(bytes), mapped);
        if (descriptor >= 0) close(descriptor);
#endif
    }
};

TerrainGrid::TerrainGrid() = default;
TerrainGrid::~TerrainGrid() = default;

Result<TerrainGrid::Ptr>
TerrainGrid::open(const std::filesystem::path& path)
{
    return open(path, 0);
}

//! Read and validate metadata before exposing any sample payload or sharing the grid with workers.
Result<TerrainGrid::Ptr>
TerrainGrid::open(const std::filesystem::path& path, std::uint64_t mappingLimitBytes)
{
    static_assert(sizeof(float) == 4 && sizeof(double) == 8);
    static_assert(std::numeric_limits<float>::is_iec559 && std::numeric_limits<double>::is_iec559);
    static_assert(sizeof(BlockIndex) == indexBytes);
    constexpr std::uint32_t endianTest = 1;
    if (*reinterpret_cast<const unsigned char*>(&endianTest) != 1)
        return Failure(Failure::ConfigurationError, "Elevation packs require a little-endian host");

    auto grid = std::shared_ptr<TerrainGrid>(new TerrainGrid());
    grid->_mapping = std::make_unique<Mapping>();
    if (!grid->_mapping->open(path, mappingLimitBytes))
        return Failure(Failure::ResourceUnavailable, "Cannot map the elevation pack: " + path.u8string());
    const auto* raw = grid->_mapping->bytes;
    const bool quality = std::memcmp(raw, qualityMagic, sizeof(qualityMagic)) == 0;
    if ((!quality && std::memcmp(raw, magic, sizeof(magic)) != 0) ||
        read<std::uint32_t>(raw + 16) != blockSize || read<std::uint32_t>(raw + 20) != 4979 ||
        read<std::uint32_t>(raw + 56) != cellSize)
        return Failure(Failure::ConfigurationError, "Unsupported elevation pack header");

    grid->_width = read<std::uint32_t>(raw + 8);
    grid->_height = read<std::uint32_t>(raw + 12);
    grid->_west = read<double>(raw + 24);
    grid->_north = read<double>(raw + 32);
    grid->_dx = read<double>(raw + 40);
    grid->_dy = read<double>(raw + 48);
    if (grid->_width == 0 || grid->_height == 0 ||
        !std::isfinite(grid->_dx) || grid->_dx < 1e-10 || !std::isfinite(grid->_dy) || grid->_dy < 1e-10)
        return Failure(Failure::ConfigurationError, "Invalid elevation grid size or spacing");
    const auto coverage = grid->bounds();
    if (!(coverage.west >= -180.0 && coverage.east <= 180.0 &&
        coverage.south >= -90.0 && coverage.north <= 90.0))
        return Failure(Failure::ConfigurationError, "Elevation grid coordinates are outside WGS84");

    grid->_scaleX = 1.0 / grid->_dx;
    grid->_scaleY = 1.0 / grid->_dy;
    grid->_blocksX = (grid->_width - 1) / blockSize + 1;
    const auto blocksY = (grid->_height - 1) / blockSize + 1;
    const auto blocks = std::uint64_t(grid->_blocksX) * blocksY;
    const auto cellsOffset = headerBytes + blocks * sizeof(BlockIndex);
    const auto indexEnd = cellsOffset + blocks * cellsPerBlock * sizeof(BlockIndex);
    const auto offset = ((indexEnd + pageAlignment - 1) / pageAlignment) * pageAlignment;
    const auto length = grid->_mapping->length;
    const auto stride = blockBytes + (quality ? qualityBytes : 0);
    if (offset >= length || (length - offset) / stride != blocks || (length - offset) % stride != 0)
        return Failure(Failure::ConfigurationError, "Elevation pack size disagrees with its grid");
    if (!grid->_mapping->configure(static_cast<std::size_t>(offset), blocks, quality, mappingLimitBytes))
        return Failure(Failure::ResourceUnavailable, "Cannot reserve the requested DEM source mapping");
    raw = grid->_mapping->bytes;
    grid->_hasQuality = quality;
    if (grid->_mapping->capacity == length)
    {
        grid->_data = raw + offset;
        grid->_quality = quality ? grid->_data + blocks * blockBytes : nullptr;
    }
    grid->_index = raw + headerBytes;
    grid->_cells = raw + cellsOffset;

    for (std::uint64_t block = 0; block < blocks; ++block)
    {
        const auto index = grid->blockIndex(block);
        const auto columns = std::min(blockSize, grid->_width - std::uint32_t(block % grid->_blocksX) * blockSize);
        const auto rows = std::min(blockSize, grid->_height - std::uint32_t(block / grid->_blocksX) * blockSize);
        const Quality flags{index.reserved};
        const bool validFlags = quality ? flags.editingCodes() && flags.fillingCodes() && (flags.bits >> 30) :
            flags.bits == 0;
        if (!validFlags || index.valid > columns * rows ||
            (index.valid && !(std::isfinite(index.minimum) && std::isfinite(index.maximum) &&
                index.minimum <= index.maximum)))
            return Failure(Failure::ConfigurationError, "Invalid elevation pack block index");
    }
    return Ptr(std::move(grid));
}

//! Count actual spans once per stripe, including the permanently addressable source directory.
TerrainGrid::MappingStats
TerrainGrid::mappingStats() const
{
    MappingStats stats;
    if (!_mapping) return stats;
    stats.fileBytes = _mapping->length;
    stats.indexBytes = _mapping->directory;
    stats.capacityBytes = _mapping->capacity;
    stats.mappedBytes = stats.fileBytes;
#ifndef _WIN32
    stats.mappedBytes = _mapping->mapped;
    for (std::size_t i = 0; i < _mapping->stripeCount; ++i)
    {
        const auto& slot = _mapping->stripes[i];
        std::lock_guard lock(_mapping->stripes[i].guard);
        if (slot.data) stats.mappedBytes += slot.count * blockBytes;
        if (slot.quality) stats.mappedBytes += slot.count * qualityBytes;
        stats.hits += slot.hits;
        stats.misses += slot.misses;
        stats.evictions += slot.evictions;
        stats.failures += slot.failures;
    }
#endif
    return stats;
}

TerrainGrid::Bounds
TerrainGrid::bounds() const noexcept
{
    return {_west + _xOffset * _dx, _north - (_yOffset + _height - 1) * _dy,
        _west + (_xOffset + _width - 1) * _dx, _north - _yOffset * _dy};
}

float
TerrainGrid::at(std::uint32_t x, std::uint32_t y) const noexcept
{
    const auto block = std::uint64_t(y / blockSize) * _blocksX + x / blockSize;
    const auto sample = (y % blockSize) * blockSize + x % blockSize;
    const auto view = blockView(block);
    return view.data ? read<float>(view.data + sample * sizeof(float)) : std::numeric_limits<float>::quiet_NaN();
}

TerrainGrid::BlockIndex
TerrainGrid::blockIndex(std::uint64_t block) const noexcept
{
    // A summary-only query must never touch a height or quality page.
    return read<BlockIndex>(_index ? _index + block * indexBytes : blockView(block).index);
}

TerrainGrid::BlockView
TerrainGrid::blockView(std::uint64_t block) const noexcept
{
    if (_blockSlots)
    {
        const auto* base = _blockArena + _blockSlots[block] * _blockStride;
        const auto* cells = base + indexBytes;
        const auto* data = cells + cellIndexBytes;
        return {base, cells, data, _hasQuality ? data + blockBytes : nullptr};
    }
#ifndef _WIN32
    if (_mapping && _mapping->stripes)
        return _mapping->pin(block, _index + block * indexBytes, _cells + block * cellIndexBytes);
#endif
    return {_index + block * indexBytes, _cells + block * cellIndexBytes, _data + block * blockBytes,
        _hasQuality ? _quality + block * qualityBytes : nullptr};
}

std::size_t
TerrainGrid::blockStorageBytes() const noexcept
{
    return indexBytes + cellIndexBytes + blockBytes + (_hasQuality ? qualityBytes : 0);
}

float
TerrainGrid::sample(double lon, double lat) const noexcept
{
    SampleCursor cursor;
    return samplePost(snap((lon - _west) * _scaleX) - _xOffset, snap((_north - lat) * _scaleY) - _yOffset, cursor);
}

bool
TerrainGrid::sampleRow(double west, double east, double lat, float* row, unsigned count) const noexcept
{
    if (!row || count < 2 || count > 1024 || !std::isfinite(lat) || !(east >= west) || !std::isfinite(east - west))
        return false;
    const double dx = (east - west) / (count - 1);
    const double y = snap((_north - lat) * _scaleY) - _yOffset;
    // Bound a mapped stripe lease even for rows much finer than the underlying terrain.
    for (unsigned first = 0; first < count; first += 32)
    {
        SampleCursor cursor;
        const unsigned end = std::min(first + 32, count);
        for (unsigned i = first; i < end; ++i)
        {
            const double lon = i == count - 1 ? east : west + i * dx;
            row[i] = samplePost(snap((lon - _west) * _scaleX) - _xOffset, y, cursor);
        }
    }
    return true;
}

float
TerrainGrid::samplePost(double x, double y, SampleCursor& cursor) const noexcept
{
    constexpr auto missing = std::numeric_limits<float>::quiet_NaN();
    if (!(x >= 0 && y >= 0 && x <= _width - 1 && y <= _height - 1)) return missing;
    const auto x0 = static_cast<std::uint32_t>(x), y0 = static_cast<std::uint32_t>(y);
    const auto fx = static_cast<float>(x - x0), fy = static_cast<float>(y - y0);
    const auto x1 = x0 + (fx > 0.0f), y1 = y0 + (fy > 0.0f);
    // Most bilinear footprints fit one block. Hold the source lease once for all four reads.
    if (x0 / blockSize == x1 / blockSize && y0 / blockSize == y1 / blockSize)
    {
        const auto block = std::uint64_t(y0 / blockSize) * _blocksX + x0 / blockSize;
        auto& view = cursor.view;
        if (!view.data || cursor.block != block)
        {
            view = {}; // The next block can map to the same non-recursive stripe.
            view = blockView(block);
            if (!view.data) return missing;
            cursor.block = block;
        }
        const auto value = [&](std::uint32_t column, std::uint32_t row)
        {
            const auto offset = ((row % blockSize) * blockSize + column % blockSize) * sizeof(float);
            return read<float>(view.data + offset);
        };
        return (value(x0, y0) + fx * (value(x1, y0) - value(x0, y0))) * (1.0f - fy) +
            (value(x0, y1) + fx * (value(x1, y1) - value(x0, y1))) * fy;
    }
    cursor.view = {};
    const auto a = at(x0, y0), b = at(x1, y0), c = at(x0, y1), d = at(x1, y1);
    return (a + fx * (b - a)) * (1.0f - fy) + (c + fx * (d - c)) * fy;
}

float
TerrainGrid::sample(double lon, double lat, Quality& quality) const noexcept
{
    const auto area = footprintExtrema({lon, lat, lon, lat});
    quality = area.quality;
    return area.complete() ? sample(lon, lat) : std::numeric_limits<float>::quiet_NaN();
}

bool
TerrainGrid::window(Bounds box, Window& result, bool& contained, bool apron) const noexcept
{
    contained = false;
    if (!std::isfinite(box.west) || !std::isfinite(box.east) ||
        !std::isfinite(box.south) || !std::isfinite(box.north) || box.west > box.east || box.south > box.north)
        return false;
    const auto x0 = snap((box.west - _west) * _scaleX) - _xOffset;
    const auto x1 = snap((box.east - _west) * _scaleX) - _xOffset;
    const auto y0 = snap((_north - box.north) * _scaleY) - _yOffset;
    const auto y1 = snap((_north - box.south) * _scaleY) - _yOffset;
    const auto left = std::max(0.0, apron ? std::floor(x0) : std::ceil(x0));
    const auto top = std::max(0.0, apron ? std::floor(y0) : std::ceil(y0));
    const auto right = std::min(double(_width - 1), apron ? std::ceil(x1) : std::floor(x1));
    const auto bottom = std::min(double(_height - 1), apron ? std::ceil(y1) : std::floor(y1));
    contained = x0 >= 0 && y0 >= 0 && x1 <= _width - 1 && y1 <= _height - 1;
    if (right < left || bottom < top) return false;
    result = {std::uint32_t(left), std::uint32_t(top), std::uint32_t(right), std::uint32_t(bottom)};
    return true;
}

TerrainGrid::Extrema
TerrainGrid::extrema(Bounds box) const noexcept
{
    Window area;
    bool contained;
    if (!window(box, area, contained, false))
    {
        Extrema empty;
        empty.contained = contained;
        return empty;
    }
    return summarize(area, contained);
}

TerrainGrid::Extrema
TerrainGrid::footprintExtrema(Bounds box) const noexcept
{
    Window area;
    bool contained;
    if (!window(box, area, contained, true))
    {
        Extrema empty;
        empty.contained = contained;
        return empty;
    }
    return summarize(area, contained);
}

float
TerrainGrid::previewMaximum(Bounds box) const noexcept
{
    constexpr auto unknown = std::numeric_limits<float>::quiet_NaN();
    Window area;
    bool contained;
    if (!window(box, area, contained, true) || !contained) return unknown;

    // For narrow swept paths the cell borders dominate. Scan those small RAM footprints directly.
    // Keep the hierarchy for large rectangles and mapped files to avoid extra storage reads.
    if (_mapping || area.x1 - area.x0 >= 2 * cellSize || area.y1 - area.y0 >= 2 * cellSize)
    {
        const auto result = summarize(area, true);
        return result.complete() ? result.maximum : unknown;
    }

    auto maximum = -std::numeric_limits<float>::infinity();
    for (auto by = area.y0 / blockSize; by <= area.y1 / blockSize; ++by)
    {
        const auto top = by * blockSize;
        const auto first = std::max(area.y0, top) - top;
        const auto last = std::min(area.y1 - top, blockSize - 1);
        for (auto bx = area.x0 / blockSize; bx <= area.x1 / blockSize; ++bx)
        {
            const auto view = blockView(std::uint64_t(by) * _blocksX + bx);
            if (!view.data) return unknown;
            const auto left = bx * blockSize;
            const auto x0 = std::max(area.x0, left) - left;
            const auto x1 = std::min(area.x1 - left, blockSize - 1);
#if defined(__aarch64__) && defined(__ARM_NEON)
            if (x1 - x0 >= 3)
            {
                const auto h = maximumFourWide(view.data, x0, x1, first, last);
                if (!std::isfinite(h)) return unknown;
                maximum = std::max(maximum, h);
                continue;
            }
#endif
            for (auto y = first; y <= last; ++y)
            {
                const auto* row = view.data + y * blockSize * sizeof(float);
                for (auto x = x0; x <= x1; ++x)
                {
                    const auto h = read<float>(row + x * sizeof(float));
                    if (!std::isfinite(h)) return unknown;
                    maximum = std::max(maximum, h);
                }
            }
        }
    }
    return maximum;
}

TerrainGrid::Extrema
TerrainGrid::summarize(Window area, bool contained) const noexcept
{
    Extrema result;
    result.contained = contained;
    result.total = std::uint64_t(area.x1 - area.x0 + 1) * (area.y1 - area.y0 + 1);
    auto minimum = std::numeric_limits<float>::infinity(), maximum = -minimum;
    const auto firstX = area.x0 / blockSize, lastX = area.x1 / blockSize;
    const auto firstY = area.y0 / blockSize, lastY = area.y1 / blockSize;
    // Aggregate the interior first. Its extrema and provenance often prove that an entire
    // clipped border contributes only a known count, even for an oblique, distant horizon.
    const auto inspect = [&](std::uint32_t bx, std::uint32_t by)
    {
        const auto top = by * blockSize;
        const auto bottom = top + std::min(blockSize, _height - top) - 1;
        const auto left = bx * blockSize;
        const auto right = left + std::min(blockSize, _width - left) - 1;
        const auto block = std::uint64_t(by) * _blocksX + bx;
        const auto index = blockIndex(block);
        if (index.valid == 0 && !_hasQuality) return;
        if (area.x0 <= left && right <= area.x1 && area.y0 <= top && bottom <= area.y1)
        {
            result.quality.bits |= index.reserved;
            if (!index.valid) return;
            result.valid += index.valid;
            minimum = std::min(minimum, index.minimum);
            maximum = std::max(maximum, index.maximum);
            return;
        }

        // A single invalid post or a new source code requires a finer check. Never credit a
        // partial aggregate with an extremum or provenance bit outside the requested rectangle.
        if (index.valid == (right - left + 1) * (bottom - top + 1) &&
            (index.reserved & ~result.quality.bits) == 0 && minimum <= index.minimum && maximum >= index.maximum)
        {
            result.valid += (std::min(right, area.x1) - std::max(left, area.x0) + 1) *
                (std::min(bottom, area.y1) - std::max(top, area.y0) + 1);
            return;
        }
        BlockIndex partial{minimum, maximum, 0, result.quality.bits};
        accumulateCells(block, {left, top, right, bottom}, area, partial);
        result.quality.bits = partial.reserved;
        result.valid += partial.valid;
        minimum = partial.minimum;
        maximum = partial.maximum;
    };
    for (auto by = firstY + 1; by < lastY; ++by)
        for (auto bx = firstX + 1; bx < lastX; ++bx)
            inspect(bx, by);
    for (auto by = firstY + 1; by < lastY; ++by)
    {
        inspect(firstX, by);
        if (lastX != firstX) inspect(lastX, by);
    }
    for (auto bx = firstX; bx <= lastX; ++bx)
    {
        inspect(bx, firstY);
        if (lastY != firstY) inspect(bx, lastY);
    }
    if (result.valid) { result.minimum = minimum; result.maximum = maximum; }
    return result;
}

void
TerrainGrid::accumulateCells(std::uint64_t block, Window full, Window area, BlockIndex& result) const noexcept
{
    const auto x0 = std::max(area.x0, full.x0) - full.x0, x1 = std::min(area.x1, full.x1) - full.x0;
    const auto y0 = std::max(area.y0, full.y0) - full.y0, y1 = std::min(area.y1, full.y1) - full.y0;
    // On a bounded mapping the block and cell directories stay resident. Resolve a payload
    // lease only when some partial cell cannot be answered from those summaries alone.
    auto data = _cells ? BlockView{} : blockView(block);
    const auto* cells = _cells ? _cells + block * cellIndexBytes : data.cells;
    for (auto cy = y0 / cellSize; cy <= y1 / cellSize; ++cy)
    {
        const auto top = cy * cellSize, bottom = std::min(top + cellSize - 1, full.y1 - full.y0);
        for (auto cx = x0 / cellSize; cx <= x1 / cellSize; ++cx)
        {
            const auto left = cx * cellSize, right = std::min(left + cellSize - 1, full.x1 - full.x0);
            const auto cell = read<BlockIndex>(cells + (cy * cellsPerSide + cx) * sizeof(BlockIndex));
            if (cell.valid == 0 && !_hasQuality) continue;
            if (x0 <= left && right <= x1 && y0 <= top && bottom <= y1)
            {
                result.reserved |= cell.reserved;
                if (!cell.valid) continue;
                result.valid += cell.valid;
                result.minimum = std::min(result.minimum, cell.minimum);
                result.maximum = std::max(result.maximum, cell.maximum);
                continue;
            }
            if (cell.valid == (right - left + 1) * (bottom - top + 1) &&
                (cell.reserved & ~result.reserved) == 0 && result.minimum <= cell.minimum && result.maximum >= cell.maximum)
            {
                result.valid += (std::min(right, x1) - std::max(left, x0) + 1) *
                    (std::min(bottom, y1) - std::max(top, y0) + 1);
                continue;
            }
            if (!data.data)
            {
                data = blockView(block);
                if (!data.data) return; // Any unexamined contribution remains missing.
            }
            for (auto y = std::max(y0, top); y <= std::min(y1, bottom); ++y)
            {
                const auto* row = data.data + y * blockSize * sizeof(float);
                for (auto x = std::max(x0, left); x <= std::min(x1, right); ++x)
                {
                    if (data.quality)
                    {
                        const auto i = y * blockSize + x;
                        const auto code = read<std::uint16_t>(data.quality + i * sizeof(std::uint16_t));
                        result.reserved |= (1u << (code & 15)) | (1u << (14 + ((code >> 4) & 15))) |
                            (1u << (30 + ((code >> 8) & 1)));
                    }
                    const auto value = read<float>(row + x * sizeof(float));
                    if (!std::isfinite(value)) continue;
                    ++result.valid;
                    result.minimum = std::min(result.minimum, value);
                    result.maximum = std::max(result.maximum, value);
                }
            }
        }
    }
}

std::uint64_t
TerrainGrid::warm(Bounds box) const noexcept
{
    Window area;
    bool contained;
    if (!window(box, area, contained, true)) return 0;
    std::uint64_t bytes = 0;
    for (auto by = area.y0 / blockSize; by <= area.y1 / blockSize; ++by)
    {
        const auto first = std::uint64_t(by) * _blocksX + area.x0 / blockSize;
        const auto blocks = area.x1 / blockSize - area.x0 / blockSize + 1;
        if (!_data)
        {
            for (std::uint64_t i = first; i < first + blocks; ++i)
            {
                const auto view = blockView(i);
                if (!view.data) return bytes;
                warmRange(view.cells, cellIndexBytes);
                warmRange(view.data, blockBytes);
                if (view.quality) warmRange(view.quality, qualityBytes);
            }
        }
        else
        {
            const auto view = blockView(first);
            warmRange(view.cells, blocks * cellIndexBytes);
            warmRange(view.data, blocks * blockBytes);
            if (view.quality) warmRange(view.quality, blocks * qualityBytes);
        }
        bytes += blocks * (cellIndexBytes + blockBytes + (_hasQuality ? qualityBytes : 0));
    }
    return bytes;
}

Result<TerrainGrid::Ptr>
TerrainGrid::loadWindow(Bounds box, std::uint64_t maxBytes) const
{
    Window area;
    bool contained;
    if (!window(box, area, contained, true) || !contained)
        return Failure(Failure::ResourceUnavailable, "A resident window requires complete grid bounds coverage");
    const auto blockX = area.x0 / blockSize, blockY = area.y0 / blockSize;
    const Window rectangle{blockX, blockY, area.x1 / blockSize, area.y1 / blockSize};
    const auto blocks = std::uint64_t(rectangle.x1 - blockX + 1) * (rectangle.y1 - blockY + 1);
    const auto bytesPerBlock = blockStorageBytes();
    if (blocks > std::min(maxBytes, std::uint64_t(std::numeric_limits<std::size_t>::max())) / bytesPerBlock)
        return Failure(Failure::ResourceUnavailable, "The resident elevation window exceeds its memory budget");

    try
    {
        auto grid = std::shared_ptr<TerrainGrid>(new TerrainGrid());
        grid->_storage.reset(new unsigned char[blocks * bytesPerBlock]);
        if (!copyBlocks(rectangle, *grid))
            return Failure(Failure::ResourceUnavailable, "Cannot read an elevation source block");
        return Ptr(std::move(grid));
    }
    catch (const std::bad_alloc&)
    {
        return Failure(Failure::ResourceUnavailable, "Cannot allocate the resident elevation window");
    }
}

void
TerrainGrid::describeWindow(Window area, TerrainGrid& destination) const noexcept
{
    const auto columns = area.x1 - area.x0 + 1, rows = area.y1 - area.y0 + 1;
    destination._blocksX = columns;
    destination._width = std::uint32_t(std::min(std::uint64_t(_width) - area.x0 * blockSize,
        std::uint64_t(columns) * blockSize));
    destination._height = std::uint32_t(std::min(std::uint64_t(_height) - area.y0 * blockSize,
        std::uint64_t(rows) * blockSize));
    destination._xOffset = _xOffset + area.x0 * blockSize;
    destination._yOffset = _yOffset + area.y0 * blockSize;
    destination._west = _west;
    destination._north = _north;
    destination._dx = _dx;
    destination._dy = _dy;
    destination._scaleX = _scaleX;
    destination._scaleY = _scaleY;
    destination._hasQuality = _hasQuality;
}

bool
TerrainGrid::copyBlocks(Window area, TerrainGrid& destination) const noexcept
{
    describeWindow(area, destination);
    const auto columns = area.x1 - area.x0 + 1, rows = area.y1 - area.y0 + 1;
    const auto blocks = std::uint64_t(columns) * rows;
    auto* index = destination._storage.get();
    auto* cells = index + blocks * indexBytes;
    auto* data = cells + blocks * cellIndexBytes;
    destination._index = index;
    destination._cells = cells;
    destination._data = data;
    auto* quality = _hasQuality ? data + blocks * blockBytes : nullptr;
    destination._quality = quality;
    for (std::uint64_t row = 0; row < rows; ++row)
    {
        const auto run = _data ? columns : 1u;
        for (std::uint32_t column = 0; column < columns; column += run)
        {
            const auto source = blockView((area.y0 + row) * _blocksX + area.x0 + column);
            if (!source.data) return false;
            const auto dest = row * columns + column;
            std::memcpy(index + dest * indexBytes, source.index, run * indexBytes);
            std::memcpy(cells + dest * cellIndexBytes, source.cells, run * cellIndexBytes);
            std::memcpy(data + dest * blockBytes, source.data, run * blockBytes);
            if (quality) std::memcpy(quality + dest * qualityBytes, source.quality, run * qualityBytes);
        }
    }
    return true;
}

struct TerrainGridCache::State
{
    static constexpr std::size_t unavailable = std::numeric_limits<std::size_t>::max();
    // Sharing blocks lets several readers hold distinct windows without reserving another copy per reader.
    static constexpr std::size_t generationLimit = 8;

    struct Block
    {
        std::uint64_t source = 0;
        unsigned references = 0;
    };

    struct Generation
    {
        std::unique_ptr<TerrainGrid> grid;
        std::unique_ptr<std::size_t[]> slots;
        std::size_t count = 0;
    };

    struct RequestedBlock
    {
        std::uint64_t source;
        std::size_t slot;
        bool copy;
    };

    struct Request
    {
        double lon = 0.0, lat = 0.0;
        bool missed = false, deferred = false, stage = false;
        std::size_t initialBlocks = 0;
    };

    std::mutex mutex;
    std::condition_variable changed;
    std::unique_ptr<unsigned char[]> arena;
    std::vector<Block> blocks;
    std::array<Generation, generationLimit> generations;
    std::vector<std::size_t> lookup;
    std::vector<RequestedBlock> requested;
    Request pending;
    TerrainGrid::Window currentArea{}, stagedArea{};
    const std::size_t stride, windowCapacity;
    std::size_t allocated = 0, referenced = 0;
    std::uint64_t requestSerial = 0, releaseSerial = 0;
    Stats counters;
    std::atomic<std::uint64_t> residentHits{0}, mappedMisses{0};
    bool hasPending = false;
    bool stopping = false;

    //! Reserves fixed memory for unique blocks and the bounded set of immutable window descriptors.
    State(std::size_t arenaCapacity, std::size_t windowBlocks, std::size_t bytesPerBlock, std::uint64_t budgetBytes) :
        arena(new unsigned char[arenaCapacity * bytesPerBlock]), blocks(arenaCapacity), stride(bytesPerBlock),
        windowCapacity(windowBlocks)
    {
        lookup.reserve(arenaCapacity);
        requested.reserve(windowCapacity);
        for (auto& generation : generations)
        {
            generation.grid.reset(new TerrainGrid());
            generation.slots.reset(new std::size_t[windowCapacity]);
            generation.grid->_blockArena = arena.get();
            generation.grid->_blockSlots = generation.slots.get();
            generation.grid->_blockStride = stride;
        }
        counters.budgetBytes = budgetBytes;
        counters.reservedBytes = arenaCapacity * stride;
        counters.metadataBytes = sizeof(State) + sizeof(TerrainGridCache) + blocks.capacity() * sizeof(Block) +
            lookup.capacity() * sizeof(std::size_t) + requested.capacity() * sizeof(RequestedBlock) +
            generationLimit * (sizeof(TerrainGrid) + windowCapacity * sizeof(std::size_t));
    }

    //! Partitions the requested rectangle into reusable and missing blocks. Only the worker changes the lookup keys.
    void plan(TerrainGrid::Window area, std::uint32_t sourceColumns)
    {
        lookup.clear();
        for (std::size_t slot = 0; slot < allocated; ++slot)
            lookup.push_back(slot);
        std::sort(lookup.begin(), lookup.end(), [&](std::size_t a, std::size_t b) {
            return blocks[a].source < blocks[b].source;
        });
        requested.clear();
        for (auto y = area.y0; y <= area.y1; ++y)
        {
            for (auto x = area.x0; x <= area.x1; ++x)
            {
                const auto source = std::uint64_t(y) * sourceColumns + x;
                const auto candidate = std::lower_bound(lookup.begin(), lookup.end(), source,
                    [&](std::size_t slot, std::uint64_t key) { return blocks[slot].source < key; });
                const bool missing = candidate == lookup.end() || blocks[*candidate].source != source;
                requested.push_back({source, missing ? unavailable : *candidate, missing});
            }
        }
    }

    //! Reserves the whole request under the mutex. An exhausted arena keeps the last publication intact.
    std::size_t reserve()
    {
        const auto slot = std::find_if(generations.begin(), generations.end(), [](const auto& item) {
            return item.count == 0;
        });
        if (slot == generations.end()) return unavailable;

        std::size_t missing = 0, additionalReferences = 0;
        for (const auto& block : requested)
        {
            if (block.copy) ++missing;
            else if (blocks[block.slot].references == 0) ++additionalReferences;
        }
        if (missing + additionalReferences > blocks.size() - referenced) return unavailable;

        // Pin retained blocks before choosing eviction candidates, including matches from older generations.
        for (const auto& block : requested)
            if (!block.copy && blocks[block.slot].references++ == 0) ++referenced;

        std::size_t firstFree = 0;
        for (auto& block : requested)
        {
            if (block.copy)
            {
                if (allocated < blocks.size()) block.slot = allocated++;
                else
                {
                    while (blocks[firstFree].references != 0) ++firstFree;
                    block.slot = firstFree++;
                    ++counters.evictedBlocks;
                }
                blocks[block.slot] = {block.source, 1};
                ++referenced;
            }
            slot->slots[slot->count++] = block.slot;
        }
        return static_cast<std::size_t>(slot - generations.begin());
    }

    //! Unpins all references once the generation's last grid owner releases it. Idle blocks remain reusable.
    void release(std::size_t index)
    {
        {
            std::lock_guard lock(mutex);
            auto& generation = generations[index];
            for (std::size_t i = 0; i < generation.count; ++i)
                if (--blocks[generation.slots[i]].references == 0) --referenced;
            generation.count = 0;
            ++releaseSerial;
        }
        changed.notify_one();
    }
};

TerrainGridCache::TerrainGridCache(TerrainGrid::Ptr source, std::size_t windowBlocks, std::uint64_t budgetBytes) :
    _source(std::move(source))
{
    const auto sourceRows = (_source->_height - 1) / blockSize + 1;
    const auto sourceBlocks = std::uint64_t(_source->_blocksX) * sourceRows;
    const auto capacity = static_cast<std::size_t>(std::min<std::uint64_t>(2 * windowBlocks, sourceBlocks));
    _state = std::make_shared<State>(capacity, std::min(windowBlocks, capacity),
        _source->blockStorageBytes(), budgetBytes);
}

Result<TerrainGridCache::Ptr>
TerrainGridCache::create(TerrainGrid::Ptr source, std::uint64_t budgetBytes)
{
    if (!source || budgetBytes / 2 < source->blockStorageBytes() || budgetBytes > std::numeric_limits<std::size_t>::max())
        return Failure(Failure::ConfigurationError, "A DEM cache needs a source and space for at least two blocks");

    try
    {
        const auto windowBlocks = static_cast<std::size_t>(budgetBytes / 2 / source->blockStorageBytes());
        auto cache = Ptr(new TerrainGridCache(std::move(source), windowBlocks, budgetBytes));
        cache->_worker = std::thread([instance = cache.get()] { instance->populate(); });
        return cache;
    }
    catch (const std::exception& e)
    {
        return Failure(Failure::ResourceUnavailable, std::string("Cannot start the DEM cache: ") + e.what());
    }
}

TerrainGridCache::~TerrainGridCache()
{
    {
        std::lock_guard lock(_state->mutex);
        _state->stopping = true;
    }
    _state->changed.notify_one();
    if (_worker.joinable())
        _worker.join();
}

std::uint64_t
TerrainGridCache::reservedBytes() const noexcept
{
    return _state->counters.reservedBytes;
}

TerrainGridCache::Stats
TerrainGridCache::stats() const
{
    std::lock_guard lock(_state->mutex);
    auto result = _state->counters;
    result.residentHits = _state->residentHits.load(std::memory_order_relaxed);
    result.mappedMisses = _state->mappedMisses.load(std::memory_order_relaxed);
    return result;
}

void
TerrainGridCache::prefetch(double lon, double lat)
{
    prefetch(lon, lat, 0);
}

//! A small first publication can support the local query while the worker fills out the surrounding area.
void
TerrainGridCache::prefetch(double lon, double lat, std::uint64_t initialBytes)
{
    const auto area = _source->bounds();
    if (!(lon >= area.west && lon <= area.east && lat >= area.south && lat <= area.north))
        return;

    std::shared_ptr<const Snapshot> retiring;
    {
        std::lock_guard lock(_state->mutex);
        if (_staged)
        {
            const auto target = blocksAround(lon, lat, _state->windowCapacity);
            const auto& ready = _state->stagedArea;
            if (target.x0 == ready.x0 && target.y0 == ready.y0 && target.x1 == ready.x1 && target.y1 == ready.y1)
            {
                _state->currentArea = ready;
                ++_state->counters.generations;
                ++_state->counters.promotedWindows;
                ++_state->counters.prefetchHits;
                retiring = std::atomic_exchange_explicit(&_active, std::move(_staged), std::memory_order_acq_rel);
                return; // retiring releases the former active generation after the lock leaves scope.
            }
            retiring = std::move(_staged);
            ++_state->counters.discardedWindows;
        }
        _state->pending = {lon, lat};
        const auto count = initialBytes / _state->stride;
        if (count < _state->windowCapacity)
            _state->pending.initialBlocks = static_cast<std::size_t>(count);
        _state->hasPending = true;
        ++_state->requestSerial;
    }
    _state->changed.notify_one();
}

//! A stage request cannot displace a queued position fix or allocate a second block arena.
void
TerrainGridCache::stage(double lon, double lat)
{
    const auto area = _source->bounds();
    if (!(lon >= area.west && lon <= area.east && lat >= area.south && lat <= area.north))
        return;

    std::shared_ptr<const Snapshot> retiring;
    {
        std::lock_guard lock(_state->mutex);
        if (_state->hasPending || !_state->counters.generations) return;
        if (_staged)
        {
            retiring = std::move(_staged);
            ++_state->counters.discardedWindows;
        }
        _state->pending = {lon, lat, false, false, true};
        _state->hasPending = true;
        ++_state->requestSerial;
    }
    _state->changed.notify_one();
}

std::shared_ptr<const TerrainGridCache::Snapshot>
TerrainGridCache::snapshot() const noexcept
{
    return std::atomic_load_explicit(&_active, std::memory_order_acquire);
}

TerrainGrid::Ptr
TerrainGridCache::gridFor(TerrainGrid::Bounds box) const noexcept
{
    if (const auto active = snapshot())
    {
        const auto cover = active->grid->bounds();
        if (box.west >= cover.west && box.east <= cover.east && box.south >= cover.south && box.north <= cover.north &&
            box.west <= box.east && box.south <= box.north)
        {
            _state->residentHits.fetch_add(1, std::memory_order_relaxed);
            return active->grid;
        }
    }
    _state->mappedMisses.fetch_add(1, std::memory_order_relaxed);
    return _source;
}

TerrainGrid::Window
TerrainGridCache::blocksAround(double lon, double lat, std::uint64_t capacity) const noexcept
{
    const auto& grid = *_source;
    const auto countX = grid._blocksX, countY = (grid._height - 1) / blockSize + 1;
    const double eastStep = grid._dx * std::max(1e-6, std::cos(lat * degreesToRadians));
    const double idealX = std::sqrt(static_cast<double>(capacity) * grid._dy / eastStep);
    const auto maxColumns = double(std::min<std::uint64_t>(countX, capacity));
    const auto columns = static_cast<std::uint32_t>(std::clamp(idealX, 1.0, maxColumns));
    const auto rows = static_cast<std::uint32_t>(std::min<std::uint64_t>(countY, capacity / columns));
    // Select the same side of an exact block seam as sample() and footprintExtrema().
    const auto x = snap((lon - grid._west) * grid._scaleX) - grid._xOffset;
    const auto y = snap((grid._north - lat) * grid._scaleY) - grid._yOffset;
    const auto centerX = static_cast<std::uint32_t>(std::clamp(x,
        0.0, double(grid._width - 1))) / blockSize;
    const auto centerY = static_cast<std::uint32_t>(std::clamp(y,
        0.0, double(grid._height - 1))) / blockSize;
    const auto left = std::min(centerX - std::min(centerX, columns / 2), countX - columns);
    const auto top = std::min(centerY - std::min(centerY, rows / 2), countY - rows);
    return {left, top, left + columns - 1, top + rows - 1};
}

void
TerrainGridCache::populate()
{
    using Clock = std::chrono::steady_clock;
    const auto state = _state;
    bool extending = false;
    for (;;)
    {
        std::unique_lock lock(state->mutex);
        state->changed.wait(lock, [&] { return state->stopping || state->hasPending; });
        if (state->stopping) return;
        auto request = state->pending;
        const auto serial = state->requestSerial;
        const auto generation = state->counters.generations;
        const auto previous = state->currentArea;
        state->hasPending = false;
        lock.unlock();

        const auto start = Clock::now();
        const auto lon = request.lon, lat = request.lat;
        bool centered = false;
        // Leave the cached window in place across normal movements inside its middle half.
        if (auto active = snapshot())
        {
            const auto area = active->grid->bounds();
            const auto dx = (area.east - area.west) * 0.25, dy = (area.north - area.south) * 0.25;
            centered = lon >= area.west + dx && lon <= area.east - dx && lat >= area.south + dy && lat <= area.north - dy;
        }
        const bool initial = generation == 0 && request.initialBlocks != 0;
        const auto capacity = initial ? request.initialBlocks : state->windowCapacity;
        const auto area = centered && !request.stage && !extending ? previous : blocksAround(lon, lat, capacity);
        if (generation && area.x0 == previous.x0 && area.x1 == previous.x1 &&
            area.y0 == previous.y0 && area.y1 == previous.y1)
        {
            lock.lock();
            ++state->counters.prefetchHits;
            continue;
        }

        state->plan(area, _source->_blocksX);
        lock.lock();
        if (state->stopping) return;
        if (!request.missed)
        {
            ++state->counters.prefetchMisses;
            request.missed = true;
        }
        const auto slot = state->reserve();
        if (slot == State::unavailable)
        {
            if (!request.deferred)
            {
                ++state->counters.deferredPrefetches;
                request.deferred = true;
            }
            if (!state->hasPending)
            {
                state->pending = request;
                state->hasPending = true;
                const auto release = state->releaseSerial;
                state->changed.wait(lock, [&] {
                    return state->stopping || release != state->releaseSerial || serial != state->requestSerial;
                });
            }
            continue;
        }
        lock.unlock();

        auto& destination = state->generations[slot];
        _source->describeWindow(area, *destination.grid);
        std::uint64_t loaded = 0;
        bool failed = false;
        {
            std::optional<detail::BenchmarkScope> trace;
            try
            {
                trace.emplace("dem_resident_prefetch");
            }
            catch (const std::bad_alloc&)
            {
                // Optional trace initialization must not interrupt a reserved preparation.
            }
            for (const auto& block : state->requested)
            {
                if (!block.copy) continue;
                const auto view = _source->blockView(block.source);
                if (!view.data)
                {
                    failed = true;
                    break;
                }
                auto* address = state->arena.get() + block.slot * state->stride;
                std::memcpy(address, view.index, indexBytes);
                std::memcpy(address + indexBytes, view.cells, cellIndexBytes);
                std::memcpy(address + indexBytes + cellIndexBytes, view.data, blockBytes);
                if (view.quality)
                    std::memcpy(address + indexBytes + cellIndexBytes + blockBytes, view.quality, qualityBytes);
                ++loaded;
            }
        }
        if (failed)
        {
            // The sole cache writer owns all new slots. Discard even partial copies before releasing the pins.
            for (const auto& block : state->requested)
                if (block.copy) state->blocks[block.slot].source = std::numeric_limits<std::uint64_t>::max();
            state->release(slot);
            continue;
        }
        const auto reused = std::uint64_t(destination.count) - loaded;
        const auto elapsed = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
        {
            std::lock_guard guard(state->mutex);
            state->counters.loadedBlocks += loaded;
            state->counters.residentBytes = state->allocated * state->stride;
            state->counters.peakResidentBytes = std::max(state->counters.peakResidentBytes, state->counters.residentBytes);
        }
        try
        {
            // Give each publication its own ownership identity, even when reusing the grid descriptor.
            const TerrainGrid::Ptr pin(destination.grid.get(), [state, slot](const TerrainGrid*) { state->release(slot); });
            const auto bytes = destination.count * state->stride;
            auto next = std::make_shared<const Snapshot>(Snapshot{pin, generation + 1, bytes, loaded, reused, elapsed});
            std::shared_ptr<const Snapshot> retiring;
            {
                std::lock_guard guard(state->mutex);
                state->counters.reusedBlocks += reused;
                state->counters.preparationNanoseconds += elapsed;
                state->counters.maxPreparationNanoseconds = std::max(state->counters.maxPreparationNanoseconds, elapsed);
                // A request arriving during speculative I/O supersedes it. Never install a prediction
                // as current here. Only a matching position fix on the producer may do so.
                if (request.stage)
                {
                    if (state->requestSerial == serial)
                    {
                        state->stagedArea = area;
                        _staged = std::move(next);
                        ++state->counters.stagedWindows;
                    }
                    else ++state->counters.discardedWindows;
                }
                else
                {
                    ++state->counters.generations;
                    state->currentArea = area;
                    extending = initial;
                    // Continue only if a newer fix did not supersede this request during I/O.
                    if (initial && !state->hasPending)
                    {
                        state->pending = {lon, lat};
                        state->hasPending = true;
                        ++state->requestSerial;
                    }
                    retiring = std::atomic_exchange_explicit(&_active, std::move(next), std::memory_order_acq_rel);
                }
            }
        }
        catch (const std::bad_alloc&)
        {
            // The pin's deleter has released the descriptor. Newly loaded blocks remain reusable.
            Log()->warn("Could not publish the DEM cache window");
        }
    }
}
