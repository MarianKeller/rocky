/**
 * rocky c++
 * Copyright 2025 Pelican Mapping
 * MIT License
 */
#include "TerrainTileModelFactory.h"
#include "Map.h"
#include "ElevationLayer.h"
#include "ImageLayer.h"

#define LC "[TerrainTileModelFactory] "

using namespace ROCKY_NAMESPACE;

//.........................................................................


TerrainTileModel
TerrainTileModelFactory::createTileModel(const Map* map, const TileKey& key, const IOOptions& io) const
{
    // Make a new model:
    TerrainTileModel model;
    model.key = key;
    model.revision = map->revision();

    // assemble all the components:
    addColorLayers(model, map, key, io);

    unsigned border = 0u;
    addElevation(model, map, key, io);

    return model;
}

namespace
{
    // return: true if fallback occurred, false if not.
    bool addImageLayer(const TileKey& startingKey, std::shared_ptr<ImageLayer> layer, bool fallback, TerrainTileModel& model, const IOOptions& io)
    {
        GeoImage geoimage;
        Status status;
        bool fell_back = false;

        TileKey key = startingKey;
        if (fallback)
        {
            while(key.valid() && !geoimage.valid())
            {
                auto r = layer->createTile(key, io);
                if (r.ok())
                {
                    geoimage = r.release();
                }
                else
                {
                    status = r.error();
                    key.makeParent();
                    fell_back = true;
                }
            }
        }
        else
        {
            auto r = layer->createTile(key, io);
            if (r.ok())
                geoimage = r.release();
            else
                status = r.error();
        }

        if (geoimage.valid())
        {
            auto& m = model.colorLayers.emplace_back();
            m.layer = layer;
            m.revision = layer->revision();
            m.image = geoimage;
            m.key = key;
        }

        // ResourceUnavailable just means the driver could not produce data
        // for the tilekey; it is not an actual read error.
        else if (status.failed())
        {
            if (status.error().type != Failure::ResourceUnavailable &&
                status.error().type != Failure::OperationCanceled)
            {
                Log()->warn("Problem getting data from \"" + layer->name + "\" : " + status.error().string());
            }
        }

        return fell_back;
    }
}

void
TerrainTileModelFactory::addColorLayers(TerrainTileModel& model, const Map* map, const TileKey& key, const IOOptions& io) const
{
    struct Candidate {
        ImageLayer::Ptr layer;
        TileKey key;
    };

    int order = 0;

    // fetch the candidate layers:
    auto layers = map->layers<ImageLayer>([&](auto layer) { 
        return layer->status().ok(); } );

    // first collect the image layers that have intersecting data.
    std::vector<Candidate> candidates;
    bool mayHaveData = false;

    for (auto layer : layers)
    {
        auto bestKey = layer->bestAvailableTileKey(key);
        if (bestKey.valid())
        {
            candidates.emplace_back(Candidate{ layer, bestKey });
            mayHaveData = mayHaveData || bestKey == key;
        }
    }

    if (mayHaveData)
    {
        constexpr bool no_fallback = false;
        constexpr bool yes_fallback = true;

        if (candidates.size() == 1)
        {
            // if only one layer intersects we will not need to composite
            // so just get the raw data for this key if there is any.
            addImageLayer(candidates.front().key, candidates.front().layer, no_fallback, model, io);
        }

        else if (candidates.size() > 1)
        {
            unsigned num_fallbacks = 0;

            for (auto c : candidates)
            {
                if (addImageLayer(c.key, c.layer, yes_fallback, model, io))
                {
                    ++num_fallbacks;
                }
            }

            // now composite them (unless ALL tiles were fallbacks)
            if (compositeColorLayers && num_fallbacks < candidates.size() && model.colorLayers.size() > 1)
            {
                auto& base_image = model.colorLayers.front().image;
                TerrainTileModel::Tile tile = model.colorLayers.front();

                auto comp_image = Image::create(Image::R8G8B8A8_UNORM,
                    base_image.image()->width(), base_image.image()->height());

                comp_image->fill(glm::fvec4(0, 0, 0, 0));

                GeoImage image(comp_image, key.extent());
                std::vector<GeoImage> sources;
                std::vector<float> opacities;
                for (auto& i : model.colorLayers)
                {
                    sources.emplace_back(std::move(i.image));
                    auto* imagelayer = dynamic_cast<const ImageLayer*>(i.layer.get());
                    opacities.emplace_back(imagelayer ? imagelayer->opacity.value() : 1.0f);
                }

                image.composite(sources, opacities);

                TerrainTileModel::ColorLayer layer;
                layer.key = key;
                layer.revision = tile.revision;
                layer.matrix = tile.matrix;
                layer.image = image;

                model.colorLayers.clear();
                model.colorLayers.emplace_back(std::move(layer));
            }

            else if (model.colorLayers.size() == 1 && model.colorLayers.front().key != key)
            {
                // on the off chance that we fell back on a layer, and it ended up
                // being the only layer, throw it out.
                model.colorLayers.clear();
            }
        }
    }
}


bool
TerrainTileModelFactory::addElevation(TerrainTileModel& model, const Map* map, const TileKey& key, const IOOptions& io) const
{
    auto layers = map->layers<ElevationLayer>([&](auto layer) {
        return layer->status().ok(); });

    if (layers.empty())
        return false;

    // Topmost elevation wins. Read coarser sources only to fill holes in a tile that has data at this level.
    // If all sources overzoom, the scene already retains the parent's texture and its scale/bias.
    std::optional<Heightfield> combined;
    auto publish = [&](GeoImage image, const ElevationLayer& layer)
    {
        model.elevation.heightfield = std::move(image);
        model.elevation.revision = layer.revision();
        model.elevation.key = key;
    };
    std::size_t missing = 0;
    Revision revision = 0;

    for (auto iter = layers.rbegin(); iter != layers.rend() && !io.canceled(); ++iter)
    {
        const auto& layer = **iter;
        const auto bestKey = layer.bestAvailableTileKey(key);
        if (!bestKey.valid() || (bestKey != key && !combined))
            continue;

        auto result = layer.createTile(bestKey, io);
        if (result.failed())
        {
            if (result.error().type != Failure::ResourceUnavailable &&
                result.error().type != Failure::OperationCanceled)
            {
                model.elevation.failed = true;
                Log()->warn("Problem getting data from \"{}\": {}", layer.name, result.error().string());
            }
            continue;
        }

        const Heightfield heights(result->image());
        if (!combined)
        {
            std::size_t gaps = 0;
            heights.forEachHeight([&](float h) { if (h == NO_DATA_VALUE) ++gaps; });
            // An explicitly empty raster must supersede inherited coverage even if no lower layer fills it.
            if (gaps == 0)
            {
                publish(result.release(), layer);
                return true;
            }
            missing = gaps;
            revision = layer.revision();
            combined = Heightfield(heights.width(), heights.height());
            for (unsigned y = 0; y < heights.height(); ++y)
                for (unsigned x = 0; x < heights.width(); ++x)
                    combined->heightAt(x, y) = heights.heightAt(x, y);
            continue;
        }

        const auto bounds = key.extent();
        const auto source = result->extent();
        const auto scaleX = bounds.width() / source.width(), scaleY = bounds.height() / source.height();
        const auto biasX = (bounds.xmin() - source.xmin()) / source.width();
        const auto biasY = (bounds.ymin() - source.ymin()) / source.height();
        const bool differentGrid = bestKey != key ||
            heights.width() != combined->width() || heights.height() != combined->height();
        const auto dx = scaleX / std::max(1u, combined->width() - 1);
        const auto dy = scaleY / std::max(1u, combined->height() - 1);
        for (unsigned y = 0; y < combined->height(); ++y)
        {
            for (unsigned x = 0; x < combined->width(); ++x)
            {
                auto& h = combined->heightAt(x, y);
                if (h != NO_DATA_VALUE) continue;
                h = heights.supportedHeightAtUV(
                    std::clamp(float(biasX + dx * x), 0.0f, 1.0f),
                    std::clamp(float(biasY + dy * y), 0.0f, 1.0f));
                if (h != NO_DATA_VALUE)
                {
                    --missing;
                    model.elevation.filled = true;
                    model.elevation.resampled |= differentGrid;
                }
            }
        }
        if (missing == 0) break;
    }

    if (combined && !io.canceled())
    {
        combined->computeAndSetMinMax();
        model.elevation.heightfield = GeoImage(combined->encode().image, key.extent());
        model.elevation.revision = revision;
        model.elevation.key = key;
    }

    return model.elevation.heightfield;
}
