#pragma once

#include <rocky/GDALElevationLayer.h>
#include <rocky/GDALImageLayer.h>

#ifdef ROCKY_HAS_GDAL

#include "ChartAtlasChecksum.h"
#include <rocky/Log.h>
#include <cpl_string.h>
#include <gdal.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace rocky_replay
{
    //! Selects WGS84 bounds and a trusted source revision for an offline visual trial.
    struct PreparedVisualOptions
    {
        double west, south, east, north;
        unsigned maxLevel;
        std::string sourceRevision;
        unsigned halo = 0;
    };

    //! Counts backend cache activity before the stock layer's tile processing.
    struct PreparedVisualStats
    {
        std::uint64_t hits = 0, misses = 0, readBytes = 0, errors = 0, entries = 0, indexBytes = 0;
    };

    namespace prepared_visual
    {
        inline constexpr std::array<char, 8> version{'R', 'K', 'V', 'I', 'S', '0', '1', '\0'};
        inline constexpr unsigned maxLevel = 18, maxTileSide = 257;
        inline constexpr std::size_t maxRecords = 8192, maxIdentityBytes = 64 * 1024;
        inline constexpr std::uint64_t maxTileBytes = maxTileSide * maxTileSide * 8ull;

        //! Native little-endian trial header. The payload precedes the compact sorted index.
        struct Header
        {
            std::array<char, 8> magic = version;
            std::uint64_t identitySize = 0, identityHash = 0, indexOffset = 0, indexCount = 0, indexHash = 0;
        };

        //! One tile's source coordinates, image state and key-bound payload checksum.
        struct Record
        {
            std::uint64_t offset = 0;
            std::uint32_t level = 0, x = 0, y = 0, format = 0, bytes = 0;
            float noData = 0.0f, minimum = 0.0f, maximum = 0.0f;
            std::uint64_t checksum = 0;

            //! Orders records by full source tile coordinates in the archive's single profile.
            auto key() const { return std::tie(level, x, y); }
        };

        static_assert(std::is_trivially_copyable_v<Header> && sizeof(Header) == 48);
        static_assert(std::is_trivially_copyable_v<Record> && sizeof(Record) == 48 && offsetof(Record, checksum) == 40);
        static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4);

        //! Supports the native record byte order used by the target and preparation host.
        inline bool supportedByteOrder()
        {
            const std::uint16_t one = 1;
            return *reinterpret_cast<const unsigned char*>(&one) == 1;
        }

        //! Verifies coordinates against the geographic 2-by-1 root and this format's maximum level.
        inline bool validKey(unsigned level, unsigned x, unsigned y)
        {
            return level <= maxLevel && x < (2u << level) && y < (1u << level);
        }

        //! Requires the same tile geometry even when the profile's usual comparison allows a tolerance.
        inline bool sameGrid(const rocky::Profile& left, const rocky::Profile& right)
        {
            if (left != right)
                return false;
            const auto& a = left.extent();
            const auto& b = right.extent();
            return a.xmin() == b.xmin() && a.ymin() == b.ymin() && a.width() == b.width() && a.height() == b.height();
        }

        //! Returns the stock Image layout size without indexing that class with unverified file data.
        inline std::uint32_t bytesPerPixel(unsigned format)
        {
            constexpr std::array<std::uint32_t, rocky::Image::NUM_PIXEL_FORMATS> sizes{1, 1, 2, 2, 3, 3, 4, 4, 2, 4, 8};
            return format < sizes.size() ? sizes[format] : 0;
        }

        //! Binds the payload to the source key, file position, format and sample interpretation.
        inline std::uint64_t recordChecksum(const Record& record, const void* pixels)
        {
            const std::array<std::uint64_t, 2> parts{
                chartAtlasChecksum(&record, offsetof(Record, checksum)), chartAtlasChecksum(pixels, record.bytes)};
            return chartAtlasChecksum(parts.data(), sizeof(parts));
        }

        //! Reconstructs Image metadata that the stock allocation constructor leaves at its defaults.
        class TileImage final : public rocky::Image
        {
        public:
            //! Allocates one already validated tile in the format expected by the GDAL caller.
            TileImage(unsigned side, const Record& record)
                : Image(static_cast<PixelFormat>(record.format), side, side, 1)
            {
                _noDataValue = record.noData;
                _minValue = record.minimum;
                _maxValue = record.maximum;
            }
        };

        //! Pins a regular archive file and provides bounded reads at validated offsets.
        class ArchiveFile
        {
        public:
            //! Rejects special files before opening. Linux also checks the opened descriptor after the path check.
            explicit ArchiveFile(const std::filesystem::path& path)
            {
                if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path)))
                    throw std::runtime_error("prepared visual archive must be a regular file");
#ifdef __linux__
                const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
                if (fd < 0)
                    throw std::runtime_error("cannot open prepared visual archive");
                struct stat info{};
                if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0)
                {
                    ::close(fd);
                    throw std::runtime_error("prepared visual archive must be a regular file");
                }
                _fd = fd;
                _size = static_cast<std::uint64_t>(info.st_size);
#else
                _stream.open(path, std::ios::binary);
                _stream.seekg(0, std::ios::end);
                const auto length = _stream.tellg();
                if (length < 0)
                    throw std::runtime_error("cannot open prepared visual archive");
                _size = static_cast<std::uint64_t>(length);
#endif
            }

            ArchiveFile(const ArchiveFile&) = delete;
            ArchiveFile& operator=(const ArchiveFile&) = delete;

            //! Releases the pinned Linux descriptor. The portable stream closes itself.
            ~ArchiveFile()
            {
#ifdef __linux__
                ::close(_fd);
#endif
            }

            //! Returns the file length observed at open, which bounds all archive reads.
            std::uint64_t size() const { return _size; }

            //! Reads a span without changing the Linux descriptor position, or locks the portable stream.
            std::size_t readAt(std::uint64_t offset, char* target, std::size_t count)
            {
                if (offset > _size || count > _size - offset)
                    return 0;
#ifdef __linux__
                std::size_t copied = 0;
                while (copied < count)
                {
                    const auto result = ::pread(_fd, target + copied, count - copied, static_cast<off_t>(offset + copied));
                    if (result > 0)
                        copied += static_cast<std::size_t>(result);
                    else if (result == 0 || errno != EINTR)
                        break;
                }
                return copied;
#else
                std::lock_guard<std::mutex> lock(_mutex);
                _stream.clear();
                _stream.seekg(static_cast<std::streamoff>(offset));
                _stream.read(target, static_cast<std::streamsize>(count));
                return static_cast<std::size_t>(_stream.gcount());
#endif
            }

        private:
            std::uint64_t _size = 0;
#ifdef __linux__
            int _fd = -1;
#else
            std::ifstream _stream;
            std::mutex _mutex;
#endif
        };

        //! Owns an immutable on-disk cache and checked index for one open layer.
        class Archive
        {
        public:
            //! Opens the complete index and checks identity, layout and record bounds before serving reads.
            Archive(const std::filesystem::path& path, const std::string& identity, unsigned side)
                : _file(path), _side(side)
            {
                Header header;
                if (!supportedByteOrder() || side < 2 || side > maxTileSide ||
                    _file.readAt(0, reinterpret_cast<char*>(&header), sizeof(header)) != sizeof(header) ||
                    header.magic != version ||
                    header.identitySize != identity.size() || header.identitySize > maxIdentityBytes ||
                    header.indexCount == 0 || header.indexCount > maxRecords)
                    throw std::runtime_error("invalid prepared visual header");
                const auto fileSize = _file.size();
                const auto payloadStart = sizeof(Header) + header.identitySize;
                if (header.indexOffset < payloadStart || header.indexOffset > fileSize ||
                    header.indexCount * sizeof(Record) != fileSize - header.indexOffset)
                    throw std::runtime_error("invalid prepared visual index range");

                std::string storedIdentity(identity.size(), '\0');
                if (_file.readAt(sizeof(header), storedIdentity.data(), storedIdentity.size()) != storedIdentity.size() ||
                    chartAtlasChecksum(storedIdentity.data(), storedIdentity.size()) != header.identityHash ||
                    storedIdentity != identity)
                    throw std::runtime_error("prepared visual source or layer settings differ");

                _records.resize(static_cast<std::size_t>(header.indexCount));
                const auto indexSize = _records.size() * sizeof(Record);
                if (_file.readAt(header.indexOffset, reinterpret_cast<char*>(_records.data()), indexSize) != indexSize ||
                    chartAtlasChecksum(_records.data(), indexSize) != header.indexHash)
                    throw std::runtime_error("prepared visual index checksum mismatch");

                auto expected = payloadStart;
                for (std::size_t i = 0; i < _records.size(); ++i)
                {
                    const auto& record = _records[i];
                    if (!validKey(record.level, record.x, record.y) ||
                        (i > 0 && !(_records[i - 1].key() < record.key())) ||
                        record.offset != expected || record.bytes == 0 || record.bytes > maxTileBytes ||
                        record.bytes != side * side * bytesPerPixel(record.format) ||
                        record.bytes > header.indexOffset - expected)
                        throw std::runtime_error("invalid prepared visual record");
                    expected += record.bytes;
                }
                if (expected != header.indexOffset)
                    throw std::runtime_error("unexpected prepared visual payload bytes");
            }

            //! Returns the immutable sorted index size for telemetry.
            std::size_t entries() const { return _records.size(); }

            //! Tests whether the allocated image shape still matches the live visual layer.
            unsigned side() const { return _side; }

            //! Reads back every staged record and rejects bad bytes or cancellation before publication.
            void verifyPayloads(const rocky::IOOptions& io)
            {
                std::vector<char> scratch(maxTileBytes);
                for (const auto& record : _records)
                {
                    if (io.canceled())
                        throw std::runtime_error("prepared visual verification canceled");
                    if (_file.readAt(record.offset, scratch.data(), record.bytes) != record.bytes ||
                        recordChecksum(record, scratch.data()) != record.checksum)
                        throw std::runtime_error("prepared visual payload checksum mismatch during staging");
                }
            }

            //! Finds the requested coordinates and reads one checked payload into its final Image buffer.
            std::shared_ptr<rocky::Image> read(
                const rocky::TileKey& key, std::uint64_t& bytesRead, bool& failed)
            {
                const auto requested = std::tie(key.level, key.x, key.y);
                const auto it = std::lower_bound(_records.begin(), _records.end(), requested,
                    [](const Record& record, const auto& query) { return record.key() < query; });
                if (it == _records.end() || it->key() != requested)
                    return {};

                auto image = std::make_shared<TileImage>(_side, *it);
                if (!image->valid() || image->sizeInBytes() != it->bytes)
                {
                    failed = true;
                    return {};
                }
                bytesRead = _file.readAt(it->offset, image->data<char>(), it->bytes);
                failed = bytesRead != it->bytes || recordChecksum(*it, image->data<unsigned char>()) != it->checksum;
                return failed ? nullptr : image;
            }

        private:
            std::vector<Record> _records;
            ArchiveFile _file;
            const unsigned _side;
        };

        //! Owns a private staging directory. A failed build never modifies the requested output.
        class Stage
        {
        public:
            //! Creates a sibling staging directory to keep the completed publication on one filesystem.
            explicit Stage(const std::filesystem::path& output) : directory(output)
            {
                directory += ".stage";
                temporaryFile = directory / "tiles";
                if (!std::filesystem::create_directory(directory))
                    throw std::runtime_error("prepared visual staging directory already exists");
            }

            //! Removes only the private temporary file and directory.
            ~Stage()
            {
                std::error_code ignored;
                std::filesystem::remove(temporaryFile, ignored);
                std::filesystem::remove(directory, ignored);
            }

            //! Gets the path of the only file owned by the stage.
            const std::filesystem::path& file() const { return temporaryFile; }

        private:
            std::filesystem::path directory;
            std::filesystem::path temporaryFile;
        };

        //! Verifies this local GeoTIFF is self-contained and records the installation's cheap identity.
        inline std::string sourceIdentity(const rocky::URI& uri)
        {
            if (uri.empty() || uri.isRemote() || uri.base().compare(0, 4, "/vsi") == 0)
                throw std::runtime_error("prepared visual source must be a local raster");
            const auto source = std::filesystem::canonical(std::filesystem::u8path(uri.full()));
            if (!std::filesystem::is_regular_file(source))
                throw std::runtime_error("prepared visual source must be a regular file");
            const auto path = source.u8string();
            const char* drivers[]{"GTiff", nullptr};
            auto* raster = GDALOpenEx(path.c_str(), GDAL_OF_RASTER | GDAL_OF_READONLY, drivers, nullptr, nullptr);
            if (!raster)
                throw std::runtime_error("prepared visual source must be a local GeoTIFF");
            auto* files = GDALGetFileList(raster);
            const bool selfContained = CSLCount(files) == 1;
            CSLDestroy(files);
            GDALClose(raster);
            if (!selfContained)
                throw std::runtime_error("prepared visual source has external dependencies");
            std::ostringstream identity;
            identity.imbue(std::locale::classic());
            identity << std::quoted(path) << ' ' << std::filesystem::file_size(source) << ' ' <<
                std::filesystem::last_write_time(source).time_since_epoch().count();
            return identity.str();
        }

        //! Computes geographic key bounds for the given level, using exclusive upper indices.
        inline std::array<unsigned, 4> keyRange(const PreparedVisualOptions& options, unsigned level)
        {
            const auto rows = 1u << level;
            const double degrees = 180.0 / rows;
            std::array<unsigned, 4> keys{
                static_cast<unsigned>(std::floor((options.west + 180.0) / degrees)),
                static_cast<unsigned>(std::floor((90.0 - options.north) / degrees)),
                std::min(rows * 2, static_cast<unsigned>(std::ceil((options.east + 180.0) / degrees))),
                std::min(rows, static_cast<unsigned>(std::ceil((90.0 - options.south) / degrees)))
            };
            // Include a fixed number of neighboring keys at every scale. Clip at the profile edges.
            keys[0] -= std::min(keys[0], options.halo);
            keys[1] -= std::min(keys[1], options.halo);
            keys[2] += std::min(2 * rows - keys[2], options.halo);
            keys[3] += std::min(rows - keys[3], options.halo);
            return keys;
        }
    }

    //! Adds an optional immutable raw-GDAL visual cache to either stock GDAL tile layer.
    template<typename Base>
    class PreparedGDALLayer : public Base
    {
        static_assert(std::is_same_v<Base, rocky::GDALElevationLayer> || std::is_same_v<Base, rocky::GDALImageLayer>);

    public:
        using Base::Base;

        //! Sets the local archive and trusted source pin before opening the layer.
        void setPreparedVisual(std::filesystem::path archive, std::string sourceRevision)
        {
            _path = std::move(archive);
            _sourceRevision = std::move(sourceRevision);
        }

        //! Captures counters without taking the tile reader lock.
        PreparedVisualStats preparedVisualStats() const
        {
            const auto entries = _entries.load(std::memory_order_relaxed);
            return {_hits.load(std::memory_order_relaxed), _misses.load(std::memory_order_relaxed),
                _readBytes.load(std::memory_order_relaxed), _errors.load(std::memory_order_relaxed),
                entries, entries * sizeof(prepared_visual::Record)};
        }

        //! Prepares exact visual GDAL results from an open layer on one offline worker.
        bool prepareVisual(const std::filesystem::path& output, const PreparedVisualOptions& options,
            const rocky::IOOptions& io, std::string& error) const
        {
            namespace pv = prepared_visual;
            try
            {
                std::shared_lock lock(this->layerStateMutex());
                if (!this->isOpen() || !pv::supportedByteOrder() ||
                    !(options.west >= -180.0 && options.west < options.east && options.east <= 180.0 &&
                      options.south >= -90.0 && options.south < options.north && options.north <= 90.0) ||
                    options.maxLevel > pv::maxLevel || options.halo > 16u)
                    throw std::runtime_error("invalid prepared visual bounds, level or source layer state");

                const auto identity = layerIdentity(options.sourceRevision);
                std::uint64_t requested = 0;
                for (unsigned level = 0; level <= options.maxLevel; ++level)
                {
                    const auto keys = pv::keyRange(options, level);
                    requested += std::uint64_t(keys[2] - keys[0]) * (keys[3] - keys[1]);
                }
                if (requested > pv::maxRecords)
                    throw std::runtime_error("prepared visual region exceeds the key budget");
                if (std::filesystem::exists(output))
                    throw std::runtime_error("prepared visual output already exists");

                pv::Stage stage(output);
                std::ofstream out(stage.file(), std::ios::binary);
                if (!out)
                    throw std::runtime_error("cannot create prepared visual staging file");
                pv::Header header;
                header.identitySize = identity.size();
                header.identityHash = chartAtlasChecksum(identity.data(), identity.size());
                out.write(reinterpret_cast<const char*>(&header), sizeof(header));
                out.write(identity.data(), static_cast<std::streamsize>(identity.size()));
                auto offset = sizeof(header) + header.identitySize;
                std::uint64_t skipped = 0;
                std::vector<pv::Record> records;
                records.reserve(static_cast<std::size_t>(requested));
                for (unsigned level = 0; level <= options.maxLevel; ++level)
                {
                    const auto keys = pv::keyRange(options, level);
                    for (unsigned x = keys[0]; x < keys[2]; ++x)
                    {
                        for (unsigned y = keys[1]; y < keys[3]; ++y)
                        {
                            if (io.canceled() || !out)
                                throw std::runtime_error("prepared visual write failed or was canceled");
                            const rocky::TileKey key(level, x, y, this->profile);
                            auto result = Base::createTileImplementation(key, io);
                            if (result.failed() || !result.value().valid())
                            {
                                ++skipped;
                                continue;
                            }
                            auto image = result.value().image();
                            const auto side = this->tileSize.value();
                            if (image->width() != side || image->height() != side || image->depth() != 1 ||
                                image->sizeInBytes() != side * side * pv::bytesPerPixel(image->pixelFormat()))
                                throw std::runtime_error("unsupported image returned by the prepared visual layer");

                            pv::Record record;
                            record.offset = offset;
                            record.level = level;
                            record.x = x;
                            record.y = y;
                            record.format = static_cast<std::uint32_t>(image->pixelFormat());
                            record.bytes = image->sizeInBytes();
                            record.noData = image->noDataValue();
                            if (record.format == rocky::HF_WRITABLE_FORMAT || record.format == rocky::HF_ENCODED_FORMAT)
                            {
                                const rocky::Heightfield heights(image);
                                record.minimum = heights.minHeight();
                                record.maximum = heights.maxHeight();
                            }
                            const auto* pixels = image->template data<char>();
                            record.checksum = pv::recordChecksum(record, pixels);
                            out.write(pixels, record.bytes);
                            offset += record.bytes;
                            records.push_back(record);
                        }
                    }
                }
                if (io.canceled() || !this->isOpen() || layerIdentity(options.sourceRevision) != identity)
                    throw std::runtime_error("prepared visual source changed or preparation was canceled");
                if (records.empty())
                    throw std::runtime_error("prepared visual skipped all " + std::to_string(skipped) + " requested keys");

                header.indexOffset = offset;
                header.indexCount = records.size();
                const auto indexSize = records.size() * sizeof(pv::Record);
                header.indexHash = chartAtlasChecksum(records.data(), indexSize);
                out.write(reinterpret_cast<const char*>(records.data()), static_cast<std::streamsize>(indexSize));
                out.seekp(0);
                out.write(reinterpret_cast<const char*>(&header), sizeof(header));
                out.close();
                if (!out)
                    throw std::runtime_error("cannot finish prepared visual archive");

                {
                    pv::Archive validation(stage.file(), identity, this->tileSize.value());
                    validation.verifyPayloads(io);
                }
                if (io.canceled())
                    throw std::runtime_error("prepared visual publication canceled");
                rocky::Log()->info("Prepared visual '{}': requested {}, verified {}, skipped {} keys",
                    this->name, requested, records.size(), skipped);
                std::filesystem::create_hard_link(stage.file(), output);
                error.clear();
                return true;
            }
            catch (const std::exception& failure)
            {
                error = failure.what();
                return false;
            }
        }

    protected:
        //! Keeps the normal GDAL setup and attaches only an archive with matching layer and source identity.
        rocky::Result<> openImplementation(const rocky::IOOptions& io) override
        {
            auto result = Base::openImplementation(io);
            if (result.ok() && !_path.empty())
            {
                try
                {
                    _archive = std::make_unique<prepared_visual::Archive>(_path, layerIdentity(_sourceRevision),
                        this->tileSize.value());
                    _layerRevision = this->revision();
                    _entries.store(_archive->entries(), std::memory_order_relaxed);
                }
                catch (const std::exception& failure)
                {
                    _errors.fetch_add(1, std::memory_order_relaxed);
                    rocky::Log()->warn("Prepared visual cache unavailable for '{}': {}", this->name, failure.what());
                }
            }
            return result;
        }

        //! Releases the archive while the layer's exclusive lifecycle lock excludes tile reads.
        void closeImplementation() override
        {
            _archive.reset();
            _entries.store(0, std::memory_order_relaxed);
            Base::closeImplementation();
        }

        //! Uses a checked cache hit or calls the original GDAL driver with the unchanged request.
        rocky::Result<rocky::GeoImage> createTileImplementation(
            const rocky::TileKey& key, const rocky::IOOptions& io) const override
        {
            if (!_path.empty() && !io.canceled() && this->status().ok())
            {
                try
                {
                    if (_archive && _layerRevision == this->revision() && _archive->side() == this->tileSize.value() &&
                        prepared_visual::validKey(key.level, key.x, key.y) &&
                        prepared_visual::sameGrid(key.profile, this->profile))
                    {
                        bool failed = false;
                        std::uint64_t bytes = 0;
                        auto image = _archive->read(key, bytes, failed);
                        _readBytes.fetch_add(bytes, std::memory_order_relaxed);
                        if (image && !io.canceled())
                        {
                            rocky::GeoImage result(image, key.extent());
                            _hits.fetch_add(1, std::memory_order_relaxed);
                            return result;
                        }
                        if (failed)
                            _errors.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                catch (const std::exception&)
                {
                    _errors.fetch_add(1, std::memory_order_relaxed);
                }
                _misses.fetch_add(1, std::memory_order_relaxed);
            }
            return Base::createTileImplementation(key, io);
        }

    private:
        //! Binds the exact opened profile, effective settings, GDAL version, source identity and caller pin.
        std::string layerIdentity(const std::string& sourceRevision) const
        {
            if (sourceRevision.empty() || sourceRevision.size() > 256 || !this->uri.has_value() ||
                this->connection.has_value() ||
                !prepared_visual::sameGrid(this->profile, rocky::Profile("global-geodetic")) ||
                this->tileSize.value() < 2 || this->tileSize.value() > prepared_visual::maxTileSide)
                throw std::runtime_error("unsupported prepared visual layer or missing source revision");
            std::ostringstream stream;
            stream.imbue(std::locale::classic());
            stream << std::quoted(prepared_visual::sourceIdentity(this->uri.value())) << ' ' <<
                std::quoted(sourceRevision) << ' ' << std::quoted(Base::to_json()) << ' ' <<
                std::quoted(this->profile.srs().definition()) << ' ' << GDALVersionInfo("VERSION_NUM") << ' ' <<
                ROCKY_VERSION_STRING << ' ' << ROCKY_VERSION_ABI << ' ' <<
                static_cast<int>(this->interpolation.value()) << ' ' << this->precise.value() << ' ' <<
                this->tileSize.value() << ' ' << this->maxDataLevel.value() << ' ' << this->subDataset.value();
            auto identity = stream.str();
            if (identity.size() > prepared_visual::maxIdentityBytes)
                throw std::runtime_error("prepared visual layer identity exceeds its byte budget");
            return identity;
        }

        std::filesystem::path _path;
        std::string _sourceRevision;
        std::unique_ptr<prepared_visual::Archive> _archive;
        rocky::Revision _layerRevision{};
        mutable std::atomic<std::uint64_t> _hits{0}, _misses{0}, _readBytes{0}, _errors{0};
        std::atomic<std::uint64_t> _entries{0};
    };

    using PreparedGDALElevationLayer = PreparedGDALLayer<rocky::GDALElevationLayer>;
    using PreparedGDALImageLayer = PreparedGDALLayer<rocky::GDALImageLayer>;
}

#endif // ROCKY_HAS_GDAL
