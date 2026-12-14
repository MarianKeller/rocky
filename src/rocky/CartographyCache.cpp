/**
 * rocky c++
 * MIT License
 */
#include "CartographyCache.h"
#include "VectorTileLayer.h"

#include <list>
#include <limits>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <variant>

using namespace ROCKY_NAMESPACE;

namespace
{
    struct Key
    {
        enum class Type { Image, Artwork, Decoded };
        TileLayerCacheKey tile;
        Type type;
        std::optional<double> zoom;
        unsigned archive = 0;
        std::string uri;

        //! Distinguishes source imagery, composed imagery and vector style revisions.
        bool operator==(const Key& rhs) const
        {
            return tile == rhs.tile && type == rhs.type && zoom == rhs.zoom && archive == rhs.archive && uri == rhs.uri;
        }
    };

    struct Hash
    {
        //! Hashes the complete cache key. Equality still resolves collisions.
        std::size_t operator()(const Key& key) const
        {
            auto seed = std::hash<TileLayerCacheKey>{}(key.tile);
            detail::hashCombine(seed, std::size_t(key.type));
            if (key.zoom) detail::hashCombine(seed, std::hash<double>{}(*key.zoom));
            if (key.archive) detail::hashCombine(seed, key.archive);
            if (!key.uri.empty()) detail::hashCombine(seed, std::hash<std::string>{}(key.uri));
            return seed;
        }
    };

    //! Charges the allocated artwork, including the nested contour and polygon buffers.
    std::size_t vectorBytes(const VectorTile& tile)
    {
        std::size_t bytes = sizeof(tile) + tile.shapes.capacity() * sizeof(VectorTile::Shape) +
            tile.sourceResidency.capacity() * sizeof(std::shared_ptr<const void>);
        const auto contours = [](const auto& rings) {
            std::size_t size = rings.capacity() * sizeof(typename std::decay_t<decltype(rings)>::value_type);
            for (const auto& ring : rings) size += ring.capacity() * sizeof(glm::dvec2);
            return size;
        };
        for (const auto& shape : tile.shapes)
        {
            bytes += contours(shape.contours) + shape.polygons.capacity() * sizeof(decltype(shape.polygons)::value_type);
            for (const auto& polygon : shape.polygons) bytes += contours(polygon);
        }
        // The archive charge comes from the source and need not correspond to a local allocation.
        const auto limit = std::numeric_limits<std::size_t>::max();
        return tile.sourceBytes > limit - bytes ? limit : bytes + tile.sourceBytes;
    }

    //! Includes the image bytes retained indirectly by a reprojection mosaic.
    std::size_t imageBytes(const Image& image)
    {
        std::size_t bytes = sizeof(Image) + image.sizeInBytes();
        if (auto mosaic = dynamic_cast<const Mosaic*>(&image))
            for (const auto& source : mosaic->dependencies)
                if (source) bytes += imageBytes(*source);
        return bytes;
    }
}

struct CartographyCache::Impl
{
    using Clock = std::chrono::steady_clock;
    using Artwork = std::shared_ptr<const VectorTile>;
    using Value = std::variant<GeoImage, Artwork, std::shared_ptr<const void>>;

    struct Entry
    {
        Value tile;
        std::size_t bytes;
        bool speculative;
        std::list<Key>::iterator order;
        Clock::time_point lastDemand;
    };

    std::mutex mutex;
    Stats current;
    std::list<Key> warm, demand;
    std::size_t warmBytes = 0;
    std::unordered_map<Key, Entry, Hash> tiles;

    //! Updates counters and recency under the mutex, promoting useful speculative entries.
    void touch(Entry& entry, bool speculative)
    {
        if (speculative)
            return;
        entry.lastDemand = Clock::now();
        ++current.demandHits;
        if (entry.speculative)
        {
            ++current.prefetchHits;
            warmBytes -= entry.bytes;
            demand.splice(demand.begin(), warm, entry.order);
            entry.speculative = false;
        }
        else
            demand.splice(demand.begin(), demand, entry.order);
    }

    //! Looks up a tile without retaining the cache lock while the caller works with it.
    template<class T>
    T get(const Key& key, bool speculative)
    {
        std::scoped_lock lock(mutex);
        const auto i = tiles.find(key);
        if (i == tiles.end())
        {
            ++(speculative ? current.speculativeMisses : current.foregroundMisses);
            return {};
        }
        ++(speculative ? current.speculativeHits : current.foregroundHits);
        touch(i->second, speculative);
        return std::get<T>(i->second.tile);
    }

    //! Inserts a strong reference, evicting speculative data before demand data.
    template<class T>
    T insert(const Key& key, const T& tile, std::size_t bytes, bool speculative)
    {
        // Release potentially large images and vector batches outside the lock after eviction.
        std::vector<Value> evicted;
        std::scoped_lock lock(mutex);
        if (auto found = tiles.find(key); found != tiles.end())
        {
            touch(found->second, speculative);
            return std::get<T>(found->second.tile);
        }
        const auto overhead = sizeof(Entry) + sizeof(Key) * 2 + 5 * sizeof(void*) + 2 * key.uri.capacity();
        if (bytes > current.budget || overhead > current.budget - bytes)
        {
            ++current.rejected;
            return tile;
        }
        bytes += overhead;
        // A failed speculative admission must not discard other prepared tiles. Recency in
        // demand is monotonic, so stop once we run into the protected working set.
        if (speculative && current.bytes > current.budget - bytes)
        {
            auto required = current.bytes - (current.budget - bytes);
            if (required > warmBytes)
            {
                required -= warmBytes;
                const auto cutoff = Clock::now() - std::chrono::seconds(3);
                for (auto it = demand.rbegin(); it != demand.rend(); ++it)
                {
                    const auto& entry = tiles.at(*it);
                    if (entry.lastDemand > cutoff)
                    {
                        ++current.rejected;
                        return tile;
                    }
                    if (entry.bytes >= required) break;
                    required -= entry.bytes;
                }
            }
        }
        while (current.bytes > current.budget - bytes)
        {
            auto& expired = warm.empty() ? demand : warm;
            auto oldest = tiles.find(expired.back());
            evicted.emplace_back(std::move(oldest->second.tile));
            if (oldest->second.speculative) warmBytes -= oldest->second.bytes;
            ++current.evictions;
            current.bytes -= oldest->second.bytes;
            tiles.erase(oldest);
            expired.pop_back();
        }
        auto& order = speculative ? warm : demand;
        order.push_front(key);
        try
        {
            tiles.emplace(key, Entry{ tile, bytes, speculative, order.begin(), Clock::now() });
        }
        catch (...)
        {
            order.pop_front();
            throw;
        }
        current.bytes += bytes;
        current.peakBytes = std::max<std::uint64_t>(current.peakBytes, current.bytes);
        if (speculative)
        {
            warmBytes += bytes;
            ++current.prefetched;
        }
        return tile;
    }
};

CartographyCache::CartographyCache(std::size_t budget) : _impl(std::make_unique<Impl>())
{
    _impl->current.budget = budget;
}

CartographyCache::~CartographyCache() = default;

GeoImage CartographyCache::image(const TileLayerCacheKey& key, bool speculative)
{
    return _impl->get<GeoImage>({key, Key::Type::Image, {}}, speculative);
}

GeoImage CartographyCache::store(const TileLayerCacheKey& key, const GeoImage& tile, bool speculative)
{
    const auto image = tile.image();
    const auto mosaic = dynamic_cast<const Mosaic*>(image.get());
    if (!image || (mosaic && mosaic->usesFallback) || (key.source && tile.extent() != key.tile.extent()))
        return tile;
    return _impl->insert({key, Key::Type::Image, {}}, tile, imageBytes(*image), speculative);
}

std::shared_ptr<const VectorTile> CartographyCache::vector(const TileLayerCacheKey& key, std::optional<double> zoom,
    bool speculative)
{
    return _impl->get<Impl::Artwork>({key, Key::Type::Artwork, zoom}, speculative);
}

std::shared_ptr<const VectorTile> CartographyCache::store(const TileLayerCacheKey& key, std::optional<double> zoom,
    std::shared_ptr<const VectorTile> tile, bool speculative)
{
    return tile ? _impl->insert({key, Key::Type::Artwork, zoom}, tile, vectorBytes(*tile), speculative) : tile;
}

std::shared_ptr<const void> CartographyCache::decoded(const TileLayerCacheKey& key, unsigned archive,
    const std::string& uri, bool speculative)
{
    return _impl->get<std::shared_ptr<const void>>({key, Key::Type::Decoded, {}, archive, uri}, speculative);
}

std::shared_ptr<const void> CartographyCache::storeDecoded(const TileLayerCacheKey& key, unsigned archive,
    const std::string& uri, const std::shared_ptr<const void>& data, std::size_t bytes, bool speculative)
{
    return data ? _impl->insert({key, Key::Type::Decoded, {}, archive, uri}, data, bytes, speculative) : data;
}

void CartographyCache::recordPreparation(std::chrono::steady_clock::time_point start)
{
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Impl::Clock::now() - start).count();
    if (ns < 0) return;
    std::scoped_lock lock(_impl->mutex);
    auto& stats = _impl->current;
    ++stats.preparations;
    stats.preparationNanoseconds += static_cast<std::uint64_t>(ns);
    stats.maxPreparationNanoseconds = std::max(stats.maxPreparationNanoseconds, static_cast<std::uint64_t>(ns));
}

CartographyCache::Stats CartographyCache::stats() const
{
    std::scoped_lock lock(_impl->mutex);
    auto result = _impl->current;
    result.tiles = _impl->tiles.size();
    return result;
}
