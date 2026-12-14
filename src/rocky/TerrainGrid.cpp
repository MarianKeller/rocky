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
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <optional>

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
    constexpr double degreesToRadians = 0.017453292519943295;
    constexpr std::uint64_t headerBytes = 64;
    constexpr std::uint64_t pageAlignment = 4096;
    constexpr double sampleTolerance = 1e-8; // Angular-to-grid roundoff, in sample units.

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
}

struct TerrainGrid::Mapping
{
    const unsigned char* bytes = nullptr;
    std::size_t length = 0;

    //! Opens a read-only view, releasing OS handles independently of the view's lifetime.
    bool open(const std::filesystem::path& path)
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
            const auto view = mmap(nullptr, length, PROT_READ, MAP_PRIVATE, file, 0);
            if (view != MAP_FAILED) bytes = static_cast<const unsigned char*>(view);
        }
        close(file);
#endif
        return bytes != nullptr;
    }

    //! Releases the view even when validation fails.
    ~Mapping()
    {
        if (!bytes) return;
#ifdef _WIN32
        UnmapViewOfFile(bytes);
#else
        munmap(const_cast<unsigned char*>(bytes), length);
#endif
    }
};

TerrainGrid::TerrainGrid() = default;
TerrainGrid::~TerrainGrid() = default;

Result<TerrainGrid::Ptr>
TerrainGrid::open(const std::filesystem::path& path)
{
    static_assert(sizeof(float) == 4 && sizeof(double) == 8);
    static_assert(std::numeric_limits<float>::is_iec559 && std::numeric_limits<double>::is_iec559);
    static_assert(sizeof(BlockIndex) == 16);
    constexpr std::uint32_t endianTest = 1;
    if (*reinterpret_cast<const unsigned char*>(&endianTest) != 1)
        return Failure(Failure::ConfigurationError, "Elevation packs require a little-endian host");

    auto grid = std::shared_ptr<TerrainGrid>(new TerrainGrid());
    grid->_mapping = std::make_unique<Mapping>();
    if (!grid->_mapping->open(path))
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
    grid->_data = raw + offset;
    grid->_quality = quality ? grid->_data + blocks * blockBytes : nullptr;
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
    const auto sample = block * blockSamples + (y % blockSize) * blockSize + x % blockSize;
    return read<float>(_data + sample * sizeof(float));
}

TerrainGrid::BlockIndex
TerrainGrid::blockIndex(std::uint64_t block) const noexcept
{
    return read<BlockIndex>(_index + block * sizeof(BlockIndex));
}

float
TerrainGrid::sample(double lon, double lat) const noexcept
{
    constexpr auto missing = std::numeric_limits<float>::quiet_NaN();
    const double x = snap((lon - _west) * _scaleX) - _xOffset;
    const double y = snap((_north - lat) * _scaleY) - _yOffset;
    if (!(x >= 0 && y >= 0 && x <= _width - 1 && y <= _height - 1)) return missing;
    const auto x0 = static_cast<std::uint32_t>(x), y0 = static_cast<std::uint32_t>(y);
    const auto fx = static_cast<float>(x - x0), fy = static_cast<float>(y - y0);
    const auto x1 = x0 + (fx > 0.0f), y1 = y0 + (fy > 0.0f);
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

TerrainGrid::Extrema
TerrainGrid::summarize(Window area, bool contained) const noexcept
{
    Extrema result;
    result.contained = contained;
    result.total = std::uint64_t(area.x1 - area.x0 + 1) * (area.y1 - area.y0 + 1);
    auto minimum = std::numeric_limits<float>::infinity(), maximum = -minimum;
    for (auto by = area.y0 / blockSize; by <= area.y1 / blockSize; ++by)
    {
        const auto top = by * blockSize;
        const auto bottom = top + std::min(blockSize, _height - top) - 1;
        for (auto bx = area.x0 / blockSize; bx <= area.x1 / blockSize; ++bx)
        {
            const auto left = bx * blockSize;
            const auto right = left + std::min(blockSize, _width - left) - 1;
            const auto block = std::uint64_t(by) * _blocksX + bx;
            const auto index = blockIndex(block);
            if (index.valid == 0 && !_quality) continue;
            if (area.x0 <= left && right <= area.x1 && area.y0 <= top && bottom <= area.y1)
            {
                result.quality.bits |= index.reserved;
                if (!index.valid) continue;
                result.valid += index.valid;
                minimum = std::min(minimum, index.minimum);
                maximum = std::max(maximum, index.maximum);
                continue;
            }

            BlockIndex partial{minimum, maximum, 0, 0};
            accumulateCells(block, {left, top, right, bottom}, area, partial);
            result.quality.bits |= partial.reserved;
            result.valid += partial.valid;
            minimum = partial.minimum;
            maximum = partial.maximum;
        }
    }
    if (result.valid) { result.minimum = minimum; result.maximum = maximum; }
    return result;
}

void
TerrainGrid::accumulateCells(std::uint64_t block, Window full, Window area, BlockIndex& result) const noexcept
{
    const auto x0 = std::max(area.x0, full.x0) - full.x0, x1 = std::min(area.x1, full.x1) - full.x0;
    const auto y0 = std::max(area.y0, full.y0) - full.y0, y1 = std::min(area.y1, full.y1) - full.y0;
    const auto* index = _cells + block * cellsPerBlock * sizeof(BlockIndex);
    const auto* heights = _data + block * blockBytes;
    for (auto cy = y0 / cellSize; cy <= y1 / cellSize; ++cy)
    {
        const auto top = cy * cellSize, bottom = std::min(top + cellSize - 1, full.y1 - full.y0);
        for (auto cx = x0 / cellSize; cx <= x1 / cellSize; ++cx)
        {
            const auto left = cx * cellSize, right = std::min(left + cellSize - 1, full.x1 - full.x0);
            const auto cell = read<BlockIndex>(index + (cy * cellsPerSide + cx) * sizeof(BlockIndex));
            if (cell.valid == 0 && !_quality) continue;
            if (x0 <= left && right <= x1 && y0 <= top && bottom <= y1)
            {
                result.reserved |= cell.reserved;
                if (!cell.valid) continue;
                result.valid += cell.valid;
                result.minimum = std::min(result.minimum, cell.minimum);
                result.maximum = std::max(result.maximum, cell.maximum);
                continue;
            }
            for (auto y = std::max(y0, top); y <= std::min(y1, bottom); ++y)
            {
                const auto* row = heights + y * blockSize * sizeof(float);
                for (auto x = std::max(x0, left); x <= std::min(x1, right); ++x)
                {
                    if (_quality)
                    {
                        const auto i = block * blockSamples + y * blockSize + x;
                        const auto code = read<std::uint16_t>(_quality + i * sizeof(std::uint16_t));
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
        const auto count = (area.x1 / blockSize - area.x0 / blockSize + 1) * blockBytes;
        const auto cellBytes = (area.x1 / blockSize - area.x0 / blockSize + 1) * cellsPerBlock * sizeof(BlockIndex);
        const volatile unsigned char* cells = _cells + first * cellsPerBlock * sizeof(BlockIndex);
        const volatile unsigned char* data = _data + first * blockBytes;
        for (std::uint64_t i = 0; i < cellBytes; i += pageAlignment)
            (void)cells[i];
        (void)cells[cellBytes - 1];
        for (std::uint64_t i = 0; i < count; i += pageAlignment)
            (void)data[i];
        (void)data[count - 1];
        if (_quality)
        {
            const volatile unsigned char* flags = _quality + first * qualityBytes;
            for (std::uint64_t i = 0; i < count / 2; i += pageAlignment)
                (void)flags[i];
            bytes += count / 2;
        }
        bytes += count + cellBytes;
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
    const auto bytesPerBlock = sizeof(BlockIndex) * (1 + cellsPerBlock) + blockBytes + (_quality ? qualityBytes : 0);
    if (blocks > std::min(maxBytes, std::uint64_t(std::numeric_limits<std::size_t>::max())) / bytesPerBlock)
        return Failure(Failure::ResourceUnavailable, "The resident elevation window exceeds its memory budget");

    try
    {
        auto grid = std::shared_ptr<TerrainGrid>(new TerrainGrid());
        grid->_storage.reset(new unsigned char[blocks * bytesPerBlock]);
        copyBlocks(rectangle, *grid);
        return Ptr(std::move(grid));
    }
    catch (const std::bad_alloc&)
    {
        return Failure(Failure::ResourceUnavailable, "Cannot allocate the resident elevation window");
    }
}

void
TerrainGrid::copyBlocks(Window area, TerrainGrid& destination) const noexcept
{
    const auto columns = area.x1 - area.x0 + 1, rows = area.y1 - area.y0 + 1;
    const auto blocks = std::uint64_t(columns) * rows;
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

    auto* index = destination._storage.get();
    auto* cells = index + blocks * sizeof(BlockIndex);
    auto* data = cells + blocks * cellsPerBlock * sizeof(BlockIndex);
    destination._index = index;
    destination._cells = cells;
    destination._data = data;
    auto* quality = _quality ? data + blocks * blockBytes : nullptr;
    destination._quality = quality;
    for (std::uint64_t row = 0; row < rows; ++row)
    {
        const auto source = (area.y0 + row) * _blocksX + area.x0;
        const auto dest = row * columns;
        std::memcpy(index + dest * sizeof(BlockIndex), _index + source * sizeof(BlockIndex),
            std::size_t(columns) * sizeof(BlockIndex));
        std::memcpy(cells + dest * cellsPerBlock * sizeof(BlockIndex), _cells + source * cellsPerBlock * sizeof(BlockIndex),
            std::size_t(columns) * cellsPerBlock * sizeof(BlockIndex));
        std::memcpy(data + dest * blockBytes, _data + source * blockBytes, std::size_t(columns) * blockBytes);
        if (quality)
            std::memcpy(quality + dest * qualityBytes, _quality + source * qualityBytes, std::size_t(columns) * qualityBytes);
    }
}

struct TerrainGridCache::State
{
    std::mutex mutex;
    std::condition_variable changed;
    std::array<std::unique_ptr<TerrainGrid>, 2> slots;
    std::array<bool, 2> pinned{};
    std::optional<std::array<double, 2>> pending;
    std::size_t slotBytes = 0;
    bool stopping = false;

    //! Reclaims an unpublished slot after its last generation owner releases it.
    void release(std::size_t slot)
    {
        {
            std::lock_guard lock(mutex);
            pinned[slot] = false;
        }
        changed.notify_one();
    }
};

TerrainGridCache::TerrainGridCache(TerrainGrid::Ptr source, std::size_t slotBytes) :
    _source(std::move(source)),
    _state(std::make_shared<State>())
{
    _state->slotBytes = slotBytes;
    for (auto& slot : _state->slots)
    {
        slot.reset(new TerrainGrid());
        // Reserve storage now. Each page is touched by the worker when it first holds DEM data.
        slot->_storage.reset(new unsigned char[slotBytes]);
    }
}

Result<TerrainGridCache::Ptr>
TerrainGridCache::create(TerrainGrid::Ptr source, std::uint64_t budgetBytes)
{
    const auto bytesPerBlock = sizeof(TerrainGrid::BlockIndex) * (1 + cellsPerBlock) + blockBytes +
        (source && source->_quality ? qualityBytes : 0);
    const auto slotBytes = budgetBytes / 2;
    if (!source || slotBytes < bytesPerBlock || slotBytes > std::numeric_limits<std::size_t>::max())
        return Failure(Failure::ConfigurationError, "A DEM cache needs a source and space for at least two blocks");

    try
    {
        auto cache = Ptr(new TerrainGridCache(std::move(source), static_cast<std::size_t>(slotBytes)));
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
    return std::uint64_t(_state->slotBytes) * _state->slots.size();
}

void
TerrainGridCache::prefetch(double lon, double lat)
{
    const auto area = _source->bounds();
    if (!(lon >= area.west && lon <= area.east && lat >= area.south && lat <= area.north))
        return;

    {
        std::lock_guard lock(_state->mutex);
        _state->pending = {{lon, lat}};
    }
    _state->changed.notify_one();
}

std::shared_ptr<const TerrainGridCache::Snapshot>
TerrainGridCache::snapshot() const noexcept
{
    return std::atomic_load_explicit(&_active, std::memory_order_acquire);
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
    const auto centerX = static_cast<std::uint32_t>(std::clamp((lon - grid._west) * grid._scaleX - grid._xOffset,
        0.0, double(grid._width - 1))) / blockSize;
    const auto centerY = static_cast<std::uint32_t>(std::clamp((grid._north - lat) * grid._scaleY - grid._yOffset,
        0.0, double(grid._height - 1))) / blockSize;
    const auto left = std::min(centerX - std::min(centerX, columns / 2), countX - columns);
    const auto top = std::min(centerY - std::min(centerY, rows / 2), countY - rows);
    return {left, top, left + columns - 1, top + rows - 1};
}

void
TerrainGridCache::populate()
{
    const auto state = _state;
    const auto bytesPerBlock = sizeof(TerrainGrid::BlockIndex) * (1 + cellsPerBlock) + blockBytes +
        (_source->_quality ? qualityBytes : 0);
    std::uint64_t generation = 0;
    TerrainGrid::Window previous{};
    for (;;)
    {
        std::unique_lock lock(state->mutex);
        state->changed.wait(lock, [&] {
            return state->stopping || (state->pending && (!state->pinned[0] || !state->pinned[1]));
        });
        if (state->stopping) return;
        auto& pending = state->pending;
        if (!pending) continue;
        const auto [lon, lat] = *pending;
        pending.reset();
        const std::size_t index = state->pinned[0] ? 1 : 0;
        lock.unlock();

        // Leave the cached window in place across normal movements inside its middle half.
        if (auto active = snapshot())
        {
            const auto area = active->grid->bounds();
            const auto dx = (area.east - area.west) * 0.25, dy = (area.north - area.south) * 0.25;
            if (lon >= area.west + dx && lon <= area.east - dx && lat >= area.south + dy && lat <= area.north - dy)
                continue;
        }
        const auto area = blocksAround(lon, lat, state->slotBytes / bytesPerBlock);
        if (generation && area.x0 == previous.x0 && area.x1 == previous.x1 &&
            area.y0 == previous.y0 && area.y1 == previous.y1)
            continue;

        // Only this worker acquires slots. A separate shared ownership record for each generation
        // prevents a weak reference to an old generation from observing a slot after reuse.
        lock.lock();
        if (state->stopping) return;
        state->pinned[index] = true;
        lock.unlock();
        try
        {
            const TerrainGrid::Ptr pin(state->slots[index].get(),
                [state, index](const TerrainGrid*) { state->release(index); });
            {
                detail::BenchmarkScope trace("dem_resident_prefetch");
                _source->copyBlocks(area, *state->slots[index]);
            }
            const auto bytes = std::uint64_t(area.x1 - area.x0 + 1) * (area.y1 - area.y0 + 1) * bytesPerBlock;
            auto next = std::make_shared<const Snapshot>(Snapshot{pin, generation + 1, bytes});
            std::atomic_store_explicit(&_active, std::move(next), std::memory_order_release);
            ++generation;
            previous = area;
        }
        catch (const std::bad_alloc&)
        {
            // The pin's deleter has released the slot. Keep serving the last successful generation.
            Log()->warn("Could not publish the DEM cache window");
        }
    }
}
