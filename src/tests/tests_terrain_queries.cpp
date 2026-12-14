/** rocky c++; Copyright 2026 Pelican Mapping; MIT License */
#include "catch.hpp"
#include <rocky/CartographyCache.h>
#include <rocky/TerrainGrid.h>
#include <rocky/VectorTileLayer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <thread>
#include <vector>
#ifdef __linux__
#include <unistd.h>
#endif

using namespace ROCKY_NAMESPACE;

namespace
{
    constexpr unsigned width = 258, height = 130;
    constexpr unsigned blockSide = 128, cellSide = 16, cellsPerSide = blockSide / cellSide;
    constexpr unsigned blocksX = 3, blocksY = 2, blockCount = blocksX * blocksY;
    constexpr std::size_t headerBytes = 64, recordBytes = 16, pageBytes = 4096;
    constexpr std::size_t postsPerBlock = blockSide * blockSide, cellsPerBlock = cellsPerSide * cellsPerSide;
    constexpr std::uint64_t qualityBlockBytes =
        postsPerBlock * (sizeof(float) + sizeof(std::uint16_t)) + (1 + cellsPerBlock) * recordBytes;
    constexpr double west = 11.123456, north = 47.234567, dx = 1.0 / 7200.0, dy = 1.0 / 3600.0;
    constexpr float missing = std::numeric_limits<float>::quiet_NaN();

    struct Post
    {
        float elevation;
        unsigned editing = 1, filling = 1;
        bool heightError = true;
    };

    //! Returns an analytic terrain post, including an isolated peak, a void and a quality-rejected post.
    Post postAt(unsigned x, unsigned y)
    {
        if (x == 128 && y == 18) return {9000.0f, 2, 3, true};
        if (x == 18 && y == 17) return {missing, 0, 0, false};
        if (x == 128 && y == 34) return {missing, 3, 2, false};
        return {2.0f * x - 3.0f * y - 100.0f};
    }

    //! Converts a fractional column in the fixture to longitude.
    double longitude(double column) { return west + column * dx; }

    //! Converts a fractional row in the fixture to latitude.
    double latitude(double row) { return north - row * dy; }

    //! Converts grid indices increasing east and south to geographic bounds.
    TerrainGrid::Bounds box(double left, double top, double right, double bottom)
    {
        return {longitude(left), latitude(bottom), longitude(right), latitude(top)};
    }

    struct Summary
    {
        float minimum = std::numeric_limits<float>::infinity(), maximum = -minimum;
        std::uint32_t count = 0, flags = 0;

        //! Includes source quality even when the producer omitted the elevation.
        void add(const Post& post)
        {
            flags |= (1u << post.editing) | (1u << (14 + post.filling)) | (1u << (30 + post.heightError));
            if (std::isfinite(post.elevation))
            {
                minimum = std::min(minimum, post.elevation);
                maximum = std::max(maximum, post.elevation);
                ++count;
            }
        }
    };

    //! Scans known native posts without consulting the pack's precomputed block or cell index.
    Summary scan(unsigned left, unsigned top, unsigned right, unsigned bottom)
    {
        Summary summary;
        for (auto y = top; y <= bottom; ++y)
            for (auto x = left; x <= right; ++x)
                summary.add(postAt(x, y));
        return summary;
    }

    //! Encodes an IEEE float or a fixed-width integer as little-endian fixture bytes.
    template<typename T>
    void writeField(std::vector<char>& bytes, std::size_t offset, T value)
    {
        std::array<unsigned char, sizeof(T)> data{};
        std::memcpy(data.data(), &value, sizeof(value));
        const std::uint16_t endianMarker = 1;
        if (*reinterpret_cast<const unsigned char*>(&endianMarker) != 1)
            std::reverse(data.begin(), data.end());
        std::memcpy(bytes.data() + offset, data.data(), data.size());
    }

    //! Encodes one documented RKDEM02/RKDEM03 summary record.
    void writeSummary(std::vector<char>& bytes, std::size_t offset, const Summary& summary, bool quality)
    {
        writeField(bytes, offset, summary.minimum);
        writeField(bytes, offset + 4, summary.maximum);
        writeField(bytes, offset + 8, summary.count);
        writeField(bytes, offset + 12, quality ? summary.flags : std::uint32_t{0});
    }

    //! Creates a native-resolution RKDEM02 or RKDEM03 fixture from synthetic terrain without GDAL.
    std::vector<char> makePack(bool quality)
    {
        constexpr auto cellOffset = headerBytes + blockCount * recordBytes;
        constexpr auto indexEnd = cellOffset + blockCount * cellsPerBlock * recordBytes;
        constexpr auto dataOffset = (indexEnd + pageBytes - 1) / pageBytes * pageBytes;
        constexpr auto qualityOffset = dataOffset + blockCount * postsPerBlock * sizeof(float);
        std::vector<char> bytes(qualityOffset + (quality ? blockCount * postsPerBlock * sizeof(std::uint16_t) : 0));
        std::memcpy(bytes.data(), quality ? "RKDEM03" : "RKDEM02", 8);
        writeField(bytes, 8, std::uint32_t{width});
        writeField(bytes, 12, std::uint32_t{height});
        writeField(bytes, 16, std::uint32_t{blockSide});
        writeField(bytes, 20, std::uint32_t{4979});
        writeField(bytes, 24, west);
        writeField(bytes, 32, north);
        writeField(bytes, 40, dx);
        writeField(bytes, 48, dy);
        writeField(bytes, 56, std::uint32_t{cellSide});

        for (unsigned block = 0; block < blockCount; ++block)
        {
            const auto left = block % blocksX * blockSide;
            const auto top = block / blocksX * blockSide;
            Summary blockSummary;
            std::array<Summary, cellsPerBlock> cellSummaries{};
            for (unsigned y = 0; y < blockSide; ++y)
            {
                for (unsigned x = 0; x < blockSide; ++x)
                {
                    const auto postIndex = block * postsPerBlock + y * blockSide + x;
                    if (left + x >= width || top + y >= height)
                    {
                        writeField(bytes, dataOffset + postIndex * sizeof(float), missing);
                        continue;
                    }
                    const auto post = postAt(left + x, top + y);
                    blockSummary.add(post);
                    cellSummaries[y / cellSide * cellsPerSide + x / cellSide].add(post);
                    writeField(bytes, dataOffset + postIndex * sizeof(float), post.elevation);
                    if (quality)
                    {
                        const auto code = static_cast<std::uint16_t>(
                            post.editing | (post.filling << 4) | (post.heightError << 8));
                        writeField(bytes, qualityOffset + postIndex * sizeof(code), code);
                    }
                }
            }
            writeSummary(bytes, headerBytes + block * recordBytes, blockSummary, quality);
            for (std::size_t cell = 0; cell < cellsPerBlock; ++cell)
                writeSummary(bytes, cellOffset + (block * cellsPerBlock + cell) * recordBytes,
                    cellSummaries[cell], quality);
        }
        return bytes;
    }

    struct TerrainFiles
    {
        std::filesystem::path directory;

        //! Reserves a test directory atomically so concurrent runs cannot share fixture files.
        TerrainFiles()
        {
            static std::atomic<unsigned> sequence{0};
            const auto parent = std::filesystem::temp_directory_path();
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            do
            {
                directory = parent / ("rocky-terrain-test-" + std::to_string(stamp) + "-" + std::to_string(sequence++));
            } while (!std::filesystem::create_directory(directory));
        }

        //! Removes the test directory after all mapped fixture handles fall out of scope.
        ~TerrainFiles()
        {
            std::error_code error;
            std::filesystem::remove_all(directory, error);
        }

        //! Persists a complete binary fixture and checks the write before opening the map.
        std::filesystem::path write(const char* name, const std::vector<char>& bytes) const
        {
            const auto path = directory / name;
            std::ofstream out(path, std::ios::binary);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            out.close();
            REQUIRE(out.good());
            return path;
        }

        //! Maps the quality-bearing terrain fixture for a test.
        TerrainGrid::Ptr open() const
        {
            auto result = TerrainGrid::open(write("terrain.dem", makePack(true)));
            REQUIRE(result.ok());
            return result.release();
        }
    };

    //! Waits for publication rather than imposing a worker-speed expectation on the test.
    std::shared_ptr<const TerrainGridCache::Snapshot> waitForGeneration(const TerrainGridCache& cache,
        std::uint64_t after)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do
        {
            auto snapshot = cache.snapshot();
            if (snapshot && snapshot->generation > after)
                return snapshot;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return {};
    }

    //! Waits for the worker to classify a submitted request without assuming a scheduling delay.
    template<typename Predicate>
    bool waitForCacheStats(const TerrainGridCache& cache, Predicate complete)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do
        {
            if (complete(cache.stats())) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }
}

TEST_CASE("Native terrain samples preserve positive-weight heights and source quality", "[terrain-grid]")
{
    const TerrainFiles files;
    const auto grid = files.open();
    TerrainGrid::Quality quality;

    // At an exact post the void immediately to its south has zero weight.
    CHECK(grid->sample(longitude(18), latitude(16), quality) == -112.0f);
    CHECK(quality.editingCodes() == (1u << 1));
    CHECK(quality.hasHeightError());
    CHECK(std::isnan(grid->sample(longitude(18), latitude(16.5))));
    CHECK(std::isnan(grid->sample(longitude(18), latitude(16.5), quality)));
    CHECK(quality.editingCodes() == ((1u << 0) | (1u << 1)));
    CHECK(quality.fillingCodes() == ((1u << 0) | (1u << 1)));
    CHECK_FALSE(quality.hasHeightError());

    const auto interpolated = grid->sample(longitude(127.5), latitude(17.5), quality);
    CHECK(std::abs(interpolated - 2327.0f) <= 0.001f);
    CHECK(quality.editingCodes() == ((1u << 1) | (1u << 2)));
    CHECK(quality.fillingCodes() == ((1u << 1) | (1u << 3)));
    CHECK(quality.edited());
    CHECK(quality.filled());
    CHECK(quality.hasHeightError());

    CHECK(grid->sample(longitude(257), latitude(129)) == 27.0f);
    CHECK(std::isnan(grid->sample(longitude(258), latitude(129), quality)));
    CHECK(quality.bits == 0u);
    CHECK(std::isnan(grid->sample(std::numeric_limits<double>::quiet_NaN(), latitude(0))));
}

TEST_CASE("Terrain extrema match a native-post scan and retain the interpolation border", "[terrain-grid]")
{
    const TerrainFiles files;
    const auto grid = files.open();
    // Exercise whole blocks, complete index cells and individual edge posts in a single query.
    const auto expected = scan(11, 0, 257, 129);
    const auto extent = grid->extrema(box(11, 0, 257, 129));
    CHECK(extent.contained);
    CHECK_FALSE(extent.complete());
    CHECK(extent.total == 247u * 130u);
    CHECK(extent.valid == expected.count);
    CHECK(extent.minimum == expected.minimum);
    CHECK(extent.maximum == expected.maximum);
    CHECK(extent.quality.bits == expected.flags);

    const auto betweenPosts = box(127.25, 17.25, 127.75, 17.75);
    const auto centers = grid->extrema(betweenPosts);
    CHECK(centers.contained);
    CHECK(centers.total == 0u);
    CHECK(std::isnan(centers.maximum));
    const auto footprint = grid->footprintExtrema(betweenPosts);
    CHECK(footprint.complete());
    CHECK(footprint.total == 4u);
    CHECK(footprint.minimum == 100.0f);
    CHECK(footprint.maximum == 9000.0f);

    const auto rejectedBorder = grid->footprintExtrema(box(127.25, 33.25, 127.75, 33.75));
    CHECK(rejectedBorder.contained);
    CHECK_FALSE(rejectedBorder.complete());
    CHECK(rejectedBorder.total == 4u);
    CHECK(rejectedBorder.valid == 3u);
    CHECK(rejectedBorder.quality.interpolated());
    CHECK_FALSE(rejectedBorder.quality.hasHeightError());

    const auto clipped = grid->footprintExtrema(box(-0.5, 0, 1, 0));
    CHECK_FALSE(clipped.contained);
    CHECK_FALSE(clipped.complete());
    CHECK(clipped.total == 2u);
    CHECK(clipped.valid == 2u);
    for (const auto invalid : {box(1, 1, 0, 0), box(259, 1, 260, 2),
        box(0, 0, std::numeric_limits<double>::infinity(), 2)})
    {
        const auto rejected = grid->footprintExtrema(invalid);
        CHECK_FALSE(rejected.contained);
        CHECK(rejected.total == 0u);
        CHECK(std::isnan(rejected.minimum));
    }
}

TEST_CASE("Terrain packs preserve legacy heights and reject inconsistent records", "[terrain-grid]")
{
    const TerrainFiles files;
    auto legacy = TerrainGrid::open(files.write("legacy.dem", makePack(false)));
    REQUIRE(legacy.ok());
    TerrainGrid::Quality quality;
    CHECK(legacy.value()->sample(longitude(128), latitude(18), quality) == 9000.0f);
    CHECK(quality.bits == 0u);

    auto bytes = makePack(true);
    bytes.pop_back();
    const auto truncated = TerrainGrid::open(files.write("truncated.dem", bytes));
    REQUIRE(truncated.failed());
    CHECK(truncated.error().type == Failure::ConfigurationError);

    bytes = makePack(true);
    writeField(bytes, headerBytes + 8, std::uint32_t{blockSide * blockSide + 1});
    const auto corrupt = TerrainGrid::open(files.write("invalid-count.dem", bytes));
    REQUIRE(corrupt.failed());
    CHECK(corrupt.error().type == Failure::ConfigurationError);
}

TEST_CASE("A resident terrain window keeps its apron and precision within the byte limit", "[terrain-grid][cache]")
{
    const TerrainFiles files;
    auto source = files.open();
    const auto requested = box(255.5, 127.5, 255.5, 127.5);
    const auto undersized = source->loadWindow(requested, 4 * qualityBlockBytes - 1);
    REQUIRE(undersized.failed());
    CHECK(undersized.error().type == Failure::ResourceUnavailable);
    CHECK(source->loadWindow(box(-0.5, 0, 0, 0), 4 * qualityBlockBytes).failed());
    const auto warm = source->warm(requested);
    CHECK(warm > 0);
    CHECK(source->warm(box(-2, 0, -1, 0)) == 0);
    auto loaded = source->loadWindow(requested, 4 * qualityBlockBytes);
    REQUIRE(loaded.ok());
    const auto window = loaded.release();
    TerrainGrid::Quality original, resident;
    const auto heightAtSeam = source->sample(longitude(255.5), latitude(127.5), original);
    CHECK(std::abs(heightAtSeam - 28.5f) <= 0.001f);
    CHECK(window->footprintExtrema(requested).complete());
    source.reset();
    REQUIRE(std::filesystem::remove(files.directory / "terrain.dem"));
    CHECK(window->sample(longitude(255.5), latitude(127.5), resident) == heightAtSeam);
    CHECK(resident.bits == original.bits);
    CHECK(std::isnan(window->sample(longitude(127), latitude(128))));
}

TEST_CASE("Terrain cache preserves pinned generations across refill and destruction", "[terrain-grid][cache]")
{
    const TerrainFiles files;
    const auto source = files.open();
    REQUIRE(TerrainGridCache::create(source, 2 * qualityBlockBytes - 1).failed());
    auto created = TerrainGridCache::create(source, 2 * qualityBlockBytes);
    REQUIRE(created.ok());
    auto cache = created.release();
    CHECK(cache->reservedBytes() == 2 * qualityBlockBytes);
    CHECK_FALSE(cache->snapshot());

    cache->prefetch(longitude(10), latitude(10));
    auto first = waitForGeneration(*cache, 0);
    REQUIRE(first);
    CHECK(first->populatedBytes == qualityBlockBytes);
    const auto oldGrid = std::weak_ptr<const TerrainGrid>(first->grid);

    cache->prefetch(longitude(160), latitude(10));
    const auto second = waitForGeneration(*cache, first->generation);
    REQUIRE(second);
    CHECK(second->populatedBytes == qualityBlockBytes);
    CHECK(first->grid->sample(longitude(10), latitude(10)) == -110.0f);
    CHECK(std::isnan(second->grid->sample(longitude(10), latitude(10))));

    TerrainGrid::Quality mappedQuality, cachedQuality;
    const auto mapped = source->sample(longitude(128), latitude(18), mappedQuality);
    CHECK(second->grid->sample(longitude(128), latitude(18), cachedQuality) == mapped);
    CHECK(cachedQuality.bits == mappedQuality.bits);

    cache->prefetch(longitude(257), latitude(10));
    CHECK(cache->snapshot() == second); // Both generations still hold their slots.
    first.reset();
    const auto third = waitForGeneration(*cache, second->generation);
    REQUIRE(third);
    CHECK(oldGrid.expired());
    CHECK(third->grid->sample(longitude(257), latitude(10)) == 384.0f);
    cache.reset();
    CHECK(second->grid->sample(longitude(128), latitude(18), cachedQuality) == mapped);
    CHECK(cachedQuality.bits == mappedQuality.bits);
    CHECK(third->grid->sample(longitude(257), latitude(10)) == 384.0f);
}

#ifdef __linux__
TEST_CASE("A capped terrain source keeps block seams and worker snapshots intact under eviction", "[terrain-grid][cache]")
{
    const TerrainFiles files;
    const auto path = files.write("striped.dem", makePack(true));
    constexpr auto capacity = 2 * pageBytes + postsPerBlock * (sizeof(float) + sizeof(std::uint16_t));
    REQUIRE(TerrainGrid::open(path, capacity - 1).failed());
    auto opened = TerrainGrid::open(path, capacity);
    if (sysconf(_SC_PAGESIZE) > static_cast<long>(2 * pageBytes))
    {
        // The small fixture's directory ends before the first legal payload mapping boundary.
        CHECK(opened.failed());
        return;
    }
    REQUIRE(opened.ok());
    const auto source = opened.release();
    const auto before = source->mappingStats();
    CHECK(before.indexBytes == 2 * pageBytes);
    CHECK(before.mappedBytes == before.indexBytes);
    CHECK(before.capacityBytes == capacity);
    CHECK(before.fileBytes > capacity);

    const auto seam = box(255.5, 127.5, 255.5, 127.5);
    REQUIRE(source->warm(seam) > 0);
    auto detached = source->loadWindow(seam, 4 * qualityBlockBytes);
    REQUIRE(detached.ok());
    CHECK(detached.value()->sample(longitude(255.5), latitude(127.5)) == 28.5f);
    CHECK_FALSE(source->footprintExtrema(box(17, 16, 19, 18)).complete());

    auto created = TerrainGridCache::create(source, 2 * blockCount * qualityBlockBytes);
    REQUIRE(created.ok());
    const auto cache = created.release();
    cache->prefetch(longitude(128), latitude(64));
    std::atomic<bool> correct{true};
    // Readers collide on the sole slot, including reads on opposite sides of both block boundaries.
    auto sample = [&]()
    {
        for (unsigned i = 0; i < 50; ++i)
        {
            TerrainGrid::Quality quality;
            const auto peak = source->sample(longitude(127.5), latitude(17.5), quality);
            const auto corner = source->sample(longitude(255.5), latitude(127.5));
            if (peak != 2327.0f || !quality.edited() || !quality.filled() || corner != 28.5f) correct = false;
        }
    };
    std::thread reader(sample);
    sample();
    reader.join();
    CHECK(correct.load());
    const auto pin = waitForGeneration(*cache, 0);
    REQUIRE(pin);
    CHECK(pin->grid->sample(longitude(128), latitude(18)) == 9000.0f);
    const auto after = source->mappingStats();
    CHECK(after.evictions > 0);
    CHECK(after.failures == 0);
    CHECK(after.mappedBytes == capacity);
}
#endif

TEST_CASE("A staged DEM stays private until a matching position fix arrives", "[terrain-grid][cache]")
{
    const TerrainFiles files;
    const auto source = files.open();
    constexpr auto budget = 2 * qualityBlockBytes;
    auto created = TerrainGridCache::create(source, budget);
    REQUIRE(created.ok());
    const auto cache = created.release();
    cache->prefetch(longitude(10), latitude(10));
    auto original = waitForGeneration(*cache, 0);
    REQUIRE(original);
    cache->stage(longitude(257), latitude(10));
    const auto staged = waitForCacheStats(*cache, [](const auto& stats) { return stats.stagedWindows == 1; });
    REQUIRE(staged);
    CHECK(cache->snapshot() == original);
    CHECK(cache->gridFor(box(257, 10, 257, 10)) == source);
    CHECK(cache->stats().generations == 1);
    CHECK(cache->stats().residentBytes == budget);

    SECTION("promote at the first matching block without copying or waiting for the worker")
    {
        cache->prefetch(longitude(256), latitude(11));
        const auto active = cache->snapshot();
        REQUIRE(active);
        CHECK(active->generation == original->generation + 1);
        CHECK(active->grid->sample(longitude(257), latitude(10)) == 384.0f);
        CHECK(original->grid->sample(longitude(10), latitude(10)) == -110.0f);
        CHECK(cache->stats().promotedWindows == 1);
        CHECK(cache->stats().loadedBlocks == 2);
    }

    SECTION("a changed destination can reuse the prediction slot while the current reader stays pinned")
    {
        cache->prefetch(longitude(128), latitude(10));
        const auto active = waitForGeneration(*cache, original->generation);
        REQUIRE(active);
        CHECK(active->grid->sample(longitude(128), latitude(10)) == 126.0f);
        CHECK(cache->stats().discardedWindows == 1);
        CHECK(cache->stats().promotedWindows == 0);
        CHECK(cache->stats().peakResidentBytes == budget);
    }
}

TEST_CASE("A small startup DEM publication expands within the original arena", "[terrain-grid][cache]")
{
    const TerrainFiles files;
    const auto source = files.open();
    constexpr auto budget = 4 * qualityBlockBytes;
    auto created = TerrainGridCache::create(source, budget);
    REQUIRE(created.ok());
    const auto cache = created.release();
    cache->prefetch(longitude(10), latitude(10), qualityBlockBytes);
    const auto full = waitForGeneration(*cache, 1);
    REQUIRE(full);
    CHECK(full->generation == 2);
    CHECK(full->loadedBlocks == 1);
    CHECK(full->reusedBlocks == 1);
    CHECK(full->populatedBytes == 2 * qualityBlockBytes);
    CHECK(cache->reservedBytes() == budget);
    CHECK(cache->stats().loadedBlocks == 2);
    CHECK(full->grid->sample(longitude(10), latitude(10)) == -110.0f);
    CHECK(full->grid->sample(longitude(128), latitude(18)) == 9000.0f);
}

TEST_CASE("Clipped DEM summaries agree with independent scans on each side of a seam", "[terrain-grid]")
{
    const TerrainFiles files;
    const auto source = files.open();
    // Includes single rows, one-column strips, clipped invalid cells and the last truncated blocks.
    for (const auto x0 : {0u, 7u, 120u, 128u, 255u})
    {
        for (const auto y0 : {0u, 16u, 33u, 127u, 128u})
        {
            for (const auto x1 : {15u, 127u, 128u, 255u, 257u})
            {
                if (x1 < x0) continue;
                for (const auto y1 : {16u, 127u, 128u, 129u})
                {
                    if (y1 < y0) continue;
                    const auto expected = scan(x0, y0, x1, y1);
                    const auto actual = source->footprintExtrema(box(x0, y0, x1, y1));
                    CHECK(actual.total == (x1 - x0 + 1) * (y1 - y0 + 1));
                    CHECK(actual.valid == expected.count);
                    CHECK(actual.quality.bits == expected.flags);
                    CHECK(actual.minimum == expected.minimum);
                    CHECK(actual.maximum == expected.maximum);
                }
            }
        }
    }
}

TEST_CASE("Clearance maxima include fractional borders across resident block seams", "[terrain-grid]")
{
    const TerrainFiles files;
    const auto source = files.open();
    auto loaded = source->loadWindow(box(0, 0, width - 1, height - 1), blockCount * qualityBlockBytes);
    REQUIRE(loaded.ok());
    const auto window = loaded.release();
    // Independently enumerate the contributing posts on both sides of the short-scan threshold.
    for (const auto x : {0u, 16u, 104u, 126u, 127u, 128u, 214u, 255u})
    {
        for (const auto y : {0u, 15u, 17u, 33u, 110u, 127u, 128u})
        {
            for (const auto span : {1u, 2u, 7u, 16u, 31u, 32u, 45u})
            {
                const auto right = std::min(width - 1, x + span);
                const auto bottom = std::min(height - 1, y + span);
                const auto expected = scan(x, y, right, bottom);
                const auto area = box(x + 0.25, y + 0.25, right - 0.25, bottom - 0.25);
                for (const auto* grid : {source.get(), window.get()})
                {
                    const auto value = grid->previewMaximum(area);
                    if (expected.count == (right - x + 1) * (bottom - y + 1))
                        CHECK(value == expected.maximum);
                    else
                        CHECK(std::isnan(value));
                }
            }
        }
    }
    CHECK(std::isnan(window->previewMaximum(box(-0.1, 0, 2, 1))));
    CHECK(std::isnan(window->previewMaximum(box(0, 0, width, height))));
    CHECK(std::isnan(window->previewMaximum(box(18, 17, 18, 17))));
    CHECK(window->previewMaximum(box(128, 18, 128, 18)) == 9000.0f);
}

TEST_CASE("Moving terrain windows reuse overlapping blocks within a fixed arena", "[terrain-grid][cache]")
{
    const TerrainFiles files;
    const auto source = files.open();
    constexpr auto budget = 4 * qualityBlockBytes;
    auto created = TerrainGridCache::create(source, budget);
    REQUIRE(created.ok());
    auto cache = created.release();
    CHECK(cache->reservedBytes() == budget);
    CHECK(cache->stats().metadataBytes > 0);
    CHECK(cache->stats().residentBytes == 0);
    CHECK(cache->gridFor(box(10, 10, 10, 10)) == source);

    cache->prefetch(longitude(10), latitude(10));
    auto first = waitForGeneration(*cache, 0);
    REQUIRE(first);
    const auto firstGeneration = first->generation;
    const auto firstPreparation = first->preparationNanoseconds;
    CHECK(first->grid->previewMaximum(box(127.25, 17.25, 127.75, 17.75)) == 9000.0f);
    CHECK(std::isnan(first->grid->previewMaximum(box(127.25, 33.25, 127.75, 33.75))));
    CHECK(first->loadedBlocks == 2);
    CHECK(first->reusedBlocks == 0);
    auto firstGrid = cache->gridFor(box(10, 10, 10, 10));
    REQUIRE(firstGrid == first->grid);
    first.reset();

    cache->prefetch(longitude(257), latitude(10));
    const auto second = waitForGeneration(*cache, firstGeneration);
    REQUIRE(second);
    CHECK(second->loadedBlocks == 1);
    CHECK(second->reusedBlocks == 1);
    CHECK(second->populatedBytes == 2 * qualityBlockBytes);
    CHECK(cache->stats().residentBytes == 3 * qualityBlockBytes);
    CHECK(firstGrid->sample(longitude(10), latitude(10)) == -110.0f);
    CHECK(cache->gridFor(box(10, 10, 10, 10)) == source);
    const auto seam = box(255.5, 17.5, 255.5, 17.5);
    CHECK(second->grid->warm(seam) == source->warm(seam));
    auto clone = second->grid->loadWindow(seam, 2 * qualityBlockBytes);
    REQUIRE(clone.ok());
    TerrainGrid::Quality referenceQuality, residentQuality;
    const auto sample = source->sample(longitude(255.5), latitude(17.5), referenceQuality);
    CHECK(clone.value()->sample(longitude(255.5), latitude(17.5), residentQuality) == sample);
    CHECK(residentQuality.bits == referenceQuality.bits);

    cache->prefetch(longitude(257), latitude(10));
    const auto warmHit = waitForCacheStats(*cache, [](const auto& stats) { return stats.prefetchHits == 1; });
    REQUIRE(warmHit);
    CHECK(cache->snapshot() == second);
    cache->prefetch(longitude(257), latitude(129));
    const auto deferred = waitForCacheStats(*cache, [](const auto& stats) { return stats.deferredPrefetches == 1; });
    REQUIRE(deferred);
    CHECK(cache->snapshot() == second);
    CHECK(firstGrid->sample(longitude(10), latitude(10)) == -110.0f);
    firstGrid.reset();
    const auto third = waitForGeneration(*cache, second->generation);
    REQUIRE(third);
    CHECK(third->loadedBlocks == 2);
    CHECK(third->reusedBlocks == 0);
    CHECK(third->grid->sample(longitude(257), latitude(129)) == 27.0f);

    cache->prefetch(longitude(257), latitude(10));
    const auto returned = waitForGeneration(*cache, third->generation);
    REQUIRE(returned);
    CHECK(returned->loadedBlocks == 0);
    CHECK(returned->reusedBlocks == 2);
    CHECK(returned->grid->sample(longitude(255.5), latitude(17.5), residentQuality) == sample);
    CHECK(residentQuality.bits == referenceQuality.bits);
    const auto stats = cache->stats();
    CHECK(stats.budgetBytes == budget);
    CHECK(stats.reservedBytes == budget);
    CHECK(stats.residentBytes == budget);
    CHECK(stats.peakResidentBytes == budget);
    CHECK(stats.generations == 4);
    CHECK(stats.loadedBlocks == 5);
    CHECK(stats.reusedBlocks == 3);
    CHECK(stats.evictedBlocks == 1);
    CHECK(stats.residentHits == 1);
    CHECK(stats.mappedMisses == 2);
    CHECK(stats.prefetchMisses == 4);
    CHECK(stats.preparationNanoseconds == firstPreparation + second->preparationNanoseconds +
        third->preparationNanoseconds + returned->preparationNanoseconds);
    CHECK(stats.maxPreparationNanoseconds >= returned->preparationNanoseconds);
    cache.reset();
    CHECK(second->grid->sample(longitude(257), latitude(10)) == 384.0f);
    CHECK(third->grid->sample(longitude(257), latitude(129)) == 27.0f);
}

TEST_CASE("Cartography cache isolates layer revisions, style inputs and provider archives", "[cartography-cache][cache]")
{
    CartographyCache cache(64 * 1024);
    const TileKey tile(1, 0, 0, Profile("global-geodetic"));
    const TileLayerCacheKey key{tile, 12, 3};
    const TileLayerCacheKey nextRevision{tile, 12, 4};
    const TileLayerCacheKey otherLayer{tile, 13, 3};
    const TileLayerCacheKey native{tile, 12, 3, true};
    const auto artwork = std::make_shared<const VectorTile>();
    const auto replacement = std::make_shared<const VectorTile>();
    CHECK(cache.store(key, 7.25, artwork, true) == artwork);
    CHECK(cache.vector(key, 7.25, true) == artwork);
    CHECK_FALSE(cache.vector(key, 7.5, false));
    CHECK_FALSE(cache.vector(key, std::nullopt, false));
    CHECK_FALSE(cache.vector(nextRevision, 7.25, false));
    CHECK_FALSE(cache.vector(otherLayer, 7.25, false));
    CHECK_FALSE(cache.vector(native, 7.25, false));
    CHECK(cache.stats().demandHits == 0u);
    CHECK(cache.store(key, 7.25, replacement, false) == artwork);
    CHECK(cache.vector(key, 7.25, false) == artwork);
    const auto promoted = cache.stats();
    CHECK(promoted.tiles == 1u);
    CHECK(promoted.prefetched == 1u);
    CHECK(promoted.prefetchHits == 1u);
    CHECK(promoted.demandHits == 2u);

    const auto decoded = std::make_shared<const int>(4);
    CHECK(cache.storeDecoded(key, 2, "local-a", decoded, sizeof(int), false) == decoded);
    CHECK(cache.decoded(key, 2, "local-a", false) == decoded);
    CHECK_FALSE(cache.decoded(key, 1, "local-a", false));
    CHECK_FALSE(cache.decoded(key, 2, "local-b", false));
    CHECK_FALSE(cache.decoded(nextRevision, 2, "local-a", false));
    CHECK(cache.vector(key, 7.25, false) == artwork);
    CHECK(cache.stats().tiles == 2u);
}

TEST_CASE("Cartography cache evicts speculative imagery within the shared byte budget", "[cartography-cache][cache]")
{
    const Profile profile("global-geodetic");
    const TileKey firstTile(1, 0, 0, profile), secondTile(1, 1, 0, profile);
    const TileLayerCacheKey firstKey{firstTile, 12, 3}, secondKey{secondTile, 12, 3};
    const auto firstImage = Image::create(Image::R8G8B8A8_UNORM, 2, 2);
    const auto secondImage = Image::create(Image::R8G8B8A8_UNORM, 2, 2);
    const GeoImage first(firstImage, firstTile.extent()), second(secondImage, secondTile.extent());
    const auto decoded = std::make_shared<const int>(4);

    // Measure the public accounting charge so this test works with different standard-library object sizes.
    CartographyCache probe(64 * 1024);
    CHECK(probe.store(firstKey, first, false).image() == firstImage);
    const auto imageCharge = probe.stats().bytes;
    REQUIRE(imageCharge >= firstImage->sizeInBytes());
    CHECK(probe.storeDecoded(firstKey, 1, "native", decoded, sizeof(int), false) == decoded);
    const auto budget = probe.stats().bytes;
    REQUIRE(budget > imageCharge);

    CartographyCache undersized(imageCharge - 1);
    CHECK(undersized.store(firstKey, first, false).image() == firstImage);
    CHECK_FALSE(undersized.image(firstKey, false));
    CHECK(undersized.stats().bytes == 0u);

    GeoImage held;
    {
        CartographyCache cache(budget);
        CHECK(cache.store(firstKey, first, true).image() == firstImage);
        CHECK(cache.storeDecoded(firstKey, 1, "native", decoded, sizeof(int), false) == decoded);
        CHECK(cache.stats().bytes == budget);
        // A speculative image larger than all the warm data cannot evict recent demand.
        const auto overflow = std::make_shared<VectorTile>();
        overflow->sourceBytes = std::numeric_limits<std::size_t>::max();
        cache.store(secondKey, std::nullopt, overflow, true);
        CHECK_FALSE(cache.vector(secondKey, std::nullopt, false));
        cache.storeDecoded(secondKey, 1, "native", decoded, imageCharge, true);
        CHECK(cache.stats().rejected == 2);
        CHECK(cache.stats().evictions == 0);
        held = cache.image(firstKey, true);
        CHECK(cache.stats().speculativeHits == 1);
        CHECK(cache.store(secondKey, second, false).image() == secondImage);
        CHECK_FALSE(cache.image(firstKey, false));
        CHECK(cache.image(secondKey, false).image() == secondImage);
        CHECK(cache.decoded(firstKey, 1, "native", false) == decoded);
        CHECK(cache.stats().bytes == budget);
        CHECK(cache.stats().tiles == 2u);
        CHECK(cache.stats().evictions == 1);
        CHECK(cache.stats().foregroundHits == 2);
        CHECK(cache.stats().foregroundMisses == 2);
    }
    CHECK(held.image() == firstImage);
    CHECK(held.extent() == firstTile.extent());
}
