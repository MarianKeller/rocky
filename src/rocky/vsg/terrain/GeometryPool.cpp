/**
 * rocky c++
 * Copyright 2025 Pelican Mapping
 * MIT License
 */
#include "GeometryPool.h"
#include <rocky/vsg/VSGUtils.h>

#include <chrono>
#include <limits>
#include <vsg/core/Exception.h>
#include <vsg/vk/Context.h>

#undef LC
#define LC "[GeometryPool] "

using namespace ROCKY_NAMESPACE;
using namespace ROCKY_NAMESPACE::detail;

namespace ROCKY_NAMESPACE
{
    namespace
    {
        //! Visits the geometry referenced by a newly built root group or a pager quad.
        class CollectSharedGeometry : public vsg::Visitor
        {
        public:
            std::vector<SharedGeometry*> geometries;

            //! Includes geometries under masked scene branches, as VSG's compile traversal does.
            CollectSharedGeometry() { overrideMask = vsg::MASK_ALL; }

            //! Traverses container nodes without invoking render-time terrain traversal.
            void apply(vsg::Object& object) override { object.traverse(*this); }

            //! Collects the terrain owner; other geometry remains the ordinary VSG compiler's responsibility.
            void apply(vsg::Geometry& geometry) override
            {
                if (auto* shared = geometry.cast<SharedGeometry>())
                    geometries.push_back(shared);
            }
        };

        //! Exposes immutable array storage to one upload without sharing VSG's mutable modification metadata.
        template<typename Array>
        vsg::ref_ptr<Array> uploadArray(const vsg::ref_ptr<Array>& storage)
        {
            return Array::create(storage, 0u, storage->stride(), static_cast<std::uint32_t>(storage->size()));
        }

        //! Raises a VSG compilation error without publishing any bindings from the current upload.
        void checkGeometryUpload(VkResult result, const char* message)
        {
            if (result != VK_SUCCESS)
                throw vsg::Exception{message, result};
        }

        //! Submits all new terrain buffers for one logical device and checks their completion.
        void submitGeometryUpload(vsg::Context& upload)
        {
            const auto graphicsQueue = upload.graphicsQueue;
            auto pool = vsg::CommandPool::create(
                upload.device, graphicsQueue->queueFamilyIndex(), VK_COMMAND_POOL_CREATE_TRANSIENT_BIT);
            auto commands = pool->allocate();
            const VkCommandBuffer buffer = *commands;
            VkCommandBufferBeginInfo begin{};
            begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            checkGeometryUpload(vkBeginCommandBuffer(buffer, &begin), "Could not begin the terrain geometry upload");
            for (const auto& command : upload.commands)
                command->record(*commands);
            VkMemoryBarrier visible{};
            visible.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            visible.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            visible.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
            vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                0, 1, &visible, 0, nullptr, 0, nullptr);
            checkGeometryUpload(vkEndCommandBuffer(buffer), "Could not end the terrain geometry upload");

            auto fence = vsg::Fence::create(upload.device);
            VkSubmitInfo submission{};
            submission.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submission.commandBufferCount = 1;
            submission.pCommandBuffers = &buffer;
            checkGeometryUpload(graphicsQueue->submit(submission, fence), "Could not submit the terrain geometry upload");
            checkGeometryUpload(fence->wait(std::numeric_limits<std::uint64_t>::max()), "Terrain geometry upload failed");
        }
    }

    //! Serializes only overlapping cold geometry builds, reserving their bindings through upload completion.
    class GeometryCompileBatch
    {
    public:
        //! Establishes a common lock order for this subgraph and overlapping pager requests.
        explicit GeometryCompileBatch(std::vector<SharedGeometry*> geometries) :
            _geometries(std::move(geometries))
        {
            std::sort(_geometries.begin(), _geometries.end(), std::less<SharedGeometry*>{});
            _geometries.erase(std::unique(_geometries.begin(), _geometries.end()), _geometries.end());
            _locks.reserve(_geometries.size());
        }

        //! Creates a per-device draw using the existing VSG memory pools and buffer copy commands.
        void stage(SharedGeometry& geometry, vsg::Context& context)
        {
            if (!std::binary_search(_geometries.begin(), _geometries.end(), &geometry, std::less<SharedGeometry*>{}))
                throw vsg::Exception{"Terrain geometry was missing from its compile batch", VK_ERROR_UNKNOWN};
            lockColdGeometry();
            if (geometry.compiledFor(context))
                return;
            const auto id = context.deviceID;
            auto& upload = _uploads[id];
            if (!context.graphicsQueue || (upload &&
                upload->graphicsQueue->queueFamilyIndex() != context.graphicsQueue->queueFamilyIndex()))
                throw vsg::Exception{"Terrain geometry compile needs one graphics queue family per device",
                    VK_ERROR_INITIALIZATION_FAILED};
            for (const auto& pending : _pending)
                if (pending.source == &geometry && pending.device == id)
                    return;

            if (!upload)
            {
                upload = vsg::Context::create(context);
                upload->transferTask.reset();
            }
            auto draw = vsg::Geometry::create();
            draw->firstBinding = geometry.firstBinding;
            vsg::DataList arrays;
            arrays.reserve(geometry.arrays.size());
            for (const auto& array : geometry.arrays)
                arrays.emplace_back(uploadArray(array->data.cast<vsg::vec3Array>()));
            draw->assignArrays(arrays);
            draw->assignIndices(uploadArray(geometry.indexArray));
            draw->commands = geometry.commands;
            auto buffers = draw->arrays;
            buffers.push_back(draw->indices);
            if (!vsg::createBufferAndTransferData(*upload, buffers,
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE))
            {
                throw vsg::Exception{"Could not stage terrain geometry buffers", VK_ERROR_OUT_OF_DEVICE_MEMORY};
            }
            draw->compile(*upload);
            _pending.push_back({&geometry, id, std::move(draw)});
        }

        //! Installs immutable draws only after every device upload has succeeded.
        void publish()
        {
            for (const auto* geometry : _geometries)
            {
                const auto ready = std::any_of(geometry->_publishedDraws.begin(), geometry->_publishedDraws.end(),
                    [](const auto& draw) { return draw.load(std::memory_order_acquire) != nullptr; });
                if (!ready && std::none_of(_pending.begin(), _pending.end(),
                    [geometry](const PendingDraw& pending) { return pending.source == geometry; }))
                {
                    throw vsg::Exception{"Terrain geometry did not compile for an active device",
                        VK_ERROR_INITIALIZATION_FAILED};
                }
            }
            for (auto& upload : _uploads)
                if (upload)
                    submitGeometryUpload(*upload);
            for (auto& pending : _pending)
            {
                auto& owner = pending.source->_deviceDraws[pending.device];
                owner = std::move(pending.draw);
                pending.source->_queueFamilies[pending.device] =
                    _uploads[pending.device]->graphicsQueue->queueFamilyIndex();
                pending.source->_publishedDraws[pending.device].store(owner.get(), std::memory_order_release);
            }
        }

    private:
        //! Acquires locks only after VSG leases a compiler, avoiding inversion with direct viewer compiles.
        void lockColdGeometry()
        {
            if (_locked)
                return;
            for (auto geometry : _geometries)
            {
                const auto ready = std::all_of(geometry->_publishedDraws.begin(), geometry->_publishedDraws.end(),
                    [](const auto& draw) { return draw.load(std::memory_order_acquire) != nullptr; });
                if (!ready)
                    _locks.emplace_back(geometry->_compileMutex);
            }
            _locked = true;
        }

        struct PendingDraw
        {
            SharedGeometry* source;
            std::uint32_t device;
            vsg::ref_ptr<vsg::Geometry> draw;
        };
        std::vector<SharedGeometry*> _geometries;
        std::vector<std::unique_lock<std::mutex>> _locks;
        std::array<vsg::ref_ptr<vsg::Context>, VSG_MAX_DEVICES> _uploads;
        std::vector<PendingDraw> _pending;
        bool _locked = false;
    };

    namespace
    {
        thread_local GeometryCompileBatch* compileBatch = nullptr;

        //! Exposes one batch to VSG's synchronous visitor without leaking thread state on failure.
        struct ActiveGeometryCompile
        {
            GeometryCompileBatch* previous;

            //! Exposes the current batch during the synchronous VSG compile traversal.
            explicit ActiveGeometryCompile(GeometryCompileBatch& batch) : previous(compileBatch) { compileBatch = &batch; }

            //! Restores the compiler thread's previous batch when traversal ends or throws.
            ~ActiveGeometryCompile() { compileBatch = previous; }
        };
    }
}

SharedGeometry::SharedGeometry()
{
    for (auto& draw : _publishedDraws)
        draw.store(nullptr, std::memory_order_relaxed);
}

bool
SharedGeometry::compiledFor(const vsg::Context& context) const
{
    if (!_publishedDraws[context.deviceID].load(std::memory_order_acquire))
        return false;
    if (!context.graphicsQueue || _queueFamilies[context.deviceID] != context.graphicsQueue->queueFamilyIndex())
        throw vsg::Exception{"Terrain geometry was compiled for a different graphics queue family",
            VK_ERROR_INITIALIZATION_FAILED};
    return true;
}

void
SharedGeometry::compile(vsg::Context& context)
{
    if (compiledFor(context))
        return;
    if (compileBatch)
    {
        compileBatch->stage(*this, context);
    }
    else
    {
        // A generic viewer compile can encounter terrain during window or view reconfiguration.
        GeometryCompileBatch standalone({this});
        standalone.stage(*this, context);
        standalone.publish();
    }
}

void
SharedGeometry::record(vsg::CommandBuffer& commandBuffer) const
{
    const auto device = commandBuffer.deviceID;
    const auto draw = _publishedDraws[device].load(std::memory_order_acquire);
    if (draw && _queueFamilies[device] == commandBuffer.getCommandPool()->queueFamilyIndex)
        draw->record(commandBuffer);
}

vsg::CompileResult
ROCKY_NAMESPACE::compileTerrainGeometry(vsg::ref_ptr<vsg::Object> graph, VSGContext context)
{
    try
    {
        CollectSharedGeometry collector;
        graph->accept(collector);
        GeometryCompileBatch batch(std::move(collector.geometries));
        ActiveGeometryCompile active(batch);
        auto result = context->compile(graph);
        if (result)
            batch.publish();
        return result;
    }
    catch (const vsg::Exception& error)
    {
        vsg::CompileResult result;
        result.result = error.result;
        result.message = error.message;
        return result;
    }
    catch (const std::bad_alloc&)
    {
        vsg::CompileResult result;
        result.result = VK_ERROR_OUT_OF_HOST_MEMORY;
        result.message = "Could not allocate terrain compile resources";
        return result;
    }
}

GeometryPool::GeometryPool(const SRS& renderingSRS, std::size_t retainedByteLimit) :
    _renderingSRS(renderingSRS),
    _shareWgs84Rows(renderingSRS.definition() == SRS::ECEF.definition() ||
        renderingSRS.definition() == SRS::WGS84.geocentricSRS().definition()),
    _retainedByteLimit(retainedByteLimit)
{
    // activate debugging mode
    if (isEnvVarSet("ROCKY_DEBUG_REX_GEOMETRY_POOL"))
    {
        debug = true;
    }

    if (isEnvVarSet("ROCKY_NO_GEOMETRY_POOL"))
    {
        enabled = false;
        Log()->info(LC "Geometry pool disabled (environment)");
    }
}

GeometryPool::~GeometryPool()
{
#ifdef ROCKY_DEBUG_MEMCHECK
    Log()->debug("~GeometryPool");
#endif
}

vsg::ref_ptr<SharedGeometry>
GeometryPool::getPooledGeometry(const TileKey& tileKey, const Settings& settings, Cancelable* progress) const
{
    const auto geomKey = createKeyForTileKey(tileKey, settings);
    const bool cache = enabled && _retainedByteLimit > 0;
    detail::ScopedGate<GeometryKey> gatelock(_keygate, geomKey, [cache]() { return cache; });
    {
        std::scoped_lock lock(_mutex);
        const auto i = cache ? _sharedGeometries.find(geomKey) : _sharedGeometries.end();
        if (i != _sharedGeometries.end())
        {
            ++_stats.hits;
            _age.splice(_age.end(), _age, i->second.age);
            return i->second.geometry;
        }
        ++_stats.misses;
    }

    const auto start = std::chrono::steady_clock::now();
    auto out = createGeometry(tileKey, settings, progress);
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count();
    ROCKY_SOFT_ASSERT_AND_RETURN(out && out->indices, nullptr);

    // Include the index payload per Geometry because VSG uploads each Geometry's buffer infos together.
    std::size_t bytes = out->indexArray->dataSize();
    for (const auto& array : out->arrays)
        bytes += array->data->dataSize();

    std::scoped_lock lock(_mutex);
    ++_stats.creations;
    _stats.preparationNanoseconds += static_cast<std::uint64_t>(elapsed);
    _stats.maxPreparationNanoseconds = std::max(_stats.maxPreparationNanoseconds, static_cast<std::uint64_t>(elapsed));
    if (cache && !out->hasConstraints && bytes <= _retainedByteLimit)
    {
        if (bytes <= _retainedByteLimit - _stats.retainedBytes && _sharedGeometries.size() < _entryLimit)
        {
            const auto age = _age.insert(_age.end(), geomKey);
            try
            {
                _sharedGeometries.emplace(geomKey, Entry{out, bytes, age});
            }
            catch (...)
            {
                _age.erase(age);
                throw;
            }
            _stats.retainedBytes += bytes;
            _stats.peakRetainedBytes = std::max(_stats.peakRetainedBytes, _stats.retainedBytes);
        }
        else
        {
            // This tile still owns its geometry. Only retention after tile release is optional.
            _requestedBytes = std::max(_requestedBytes, bytes);
        }
    }
    return out;
}

GeometryKey
GeometryPool::createKeyForTileKey(const TileKey& key, const Settings& settings) const
{
    GeometryKey out;
    out.tile = key;
    out.size = settings.tileSize;
    out.skirtRatio = std::max(0.0f, settings.skirtRatio);
    out.morphing = settings.morphing;
    const auto& source = key.profile.srs();
    if (_shareWgs84Rows && source.definition() == SRS::WGS84.definition())
        out.tile.x = 0;
    else if (source.definition() == _renderingSRS.definition() && source.isProjected())
        out.tile.x = out.tile.y = 0;
    return out;
}

int
GeometryPool::getNumSkirtElements(
    const Settings& settings) const
{
    return settings.skirtRatio > 0.0f ? (settings.tileSize-1) * 4 * 6 : 0;
}

#define addSkirtDataForIndex(P, INDEX, HEIGHT) \
{ \
    verts->set(P, verts->at(INDEX)); \
    normals->set(P, normals->at(INDEX)); \
    uvs->set(P, uvs->at(INDEX)); \
    uvs->at(P).z = (float)((int)uvs->at(P).z | VERTEX_SKIRT); \
    if ( neighbors ) neighbors->set(P, neighbors->at(INDEX)); \
    if ( neighborNormals ) neighborNormals->set(P, neighborNormals->at(INDEX)); \
    ++P; \
    verts->set(P, verts->at(INDEX) - (normals->at(INDEX)*(HEIGHT))); \
    normals->set(P, normals->at(INDEX)); \
    uvs->set(P, uvs->at(INDEX)); \
    uvs->at(P).z = (float)((int)uvs->at(P).z | VERTEX_SKIRT); \
    if ( neighbors ) neighbors->set(P, neighbors->at(INDEX) - (normals->at(INDEX)*(HEIGHT))); \
    if ( neighborNormals ) neighborNormals->set(P, neighborNormals->at(INDEX)); \
    ++P; \
}

#define addSkirtTriangles(P, INDEX0, INDEX1) \
{ \
    indices->set(P++, (INDEX0));   \
    indices->set(P++, (INDEX0)+1); \
    indices->set(P++, (INDEX1));   \
    indices->set(P++, (INDEX1));   \
    indices->set(P++, (INDEX0)+1); \
    indices->set(P++, (INDEX1)+1); \
}

vsg::ref_ptr<vsg::ushortArray>
GeometryPool::getIndices(const Settings& settings) const
{
    if (!enabled)
        return createIndices(settings);

    vsg::ref_ptr<vsg::ushortArray> topology;
    {
        std::scoped_lock lock(_mutex);
        if (_defaultIndicesSettings.tileSize == settings.tileSize &&
            (_defaultIndicesSettings.skirtRatio > 0.0f) == (settings.skirtRatio > 0.0f))
            topology = _defaultIndices.ref_ptr();
        if (!topology)
        {
            topology = createIndices(settings);
            _defaultIndicesSettings = settings;
            _defaultIndices = topology;
        }
    }

    // VSG updates the modification count when scheduling an upload. Each geometry needs its own
    // count so compiling one mesh does not invalidate another mesh with the same index topology.
    return vsg::ushortArray::create(topology, 0u, sizeof(std::uint16_t), static_cast<std::uint32_t>(topology->size()));
}

vsg::ref_ptr<vsg::ushortArray>
GeometryPool::createIndices(const Settings& settings) const
{
    // Attempt to calculate the number of verts in the surface geometry.
    bool needsSkirt = settings.skirtRatio > 0.0f;
    uint32_t tileSize = std::max(settings.tileSize, 2u);

    unsigned numVertsInSurface = (tileSize*tileSize);
    unsigned numVertsInSkirt = needsSkirt ? (tileSize - 1) * 2u * 4u : 0;
    unsigned numIndicesInSurface = (tileSize - 1) * (tileSize - 1) * 6;
    unsigned numIncidesInSkirt = getNumSkirtElements(settings);
    unsigned numIndices = numIndicesInSurface + numIncidesInSkirt;

    auto indices = vsg::ushortArray::create(numIndices);

    // tessellate the surface:
    unsigned p = 0;
    for (unsigned j = 0; j < tileSize - 1; ++j)
    {
        for (unsigned i = 0; i < tileSize - 1; ++i)
        {
            int i00 = j * tileSize + i;
            int i01 = i00 + tileSize;
            int i10 = i00 + 1;
            int i11 = i01 + 1;

            indices->set(p++, i01);
            indices->set(p++, i00);
            indices->set(p++, i11);

            indices->set(p++, i00);
            indices->set(p++, i10);
            indices->set(p++, i11);
        }
    }

    if (needsSkirt)
    {
        // add the elements for the skirt:
        int skirtBegin = numVertsInSurface;
        int skirtEnd = skirtBegin + numVertsInSkirt;
        int i;
        for (i = skirtBegin; i < (int)skirtEnd - 3; i += 2)
        {
            addSkirtTriangles(p, i, i + 2);
        }
        addSkirtTriangles(p, i, skirtBegin);
    }

    return indices;
}

namespace
{
    struct Locator
    {
        GeoExtent tile_extent;
        SRSOperation tile_to_world;

        Locator(const GeoExtent& extent, const SRS& worldSRS)
        {
            tile_extent = extent;
            tile_to_world = tile_extent.srs().to(worldSRS);
        }

        template<typename DVEC3>
        inline DVEC3 unitToWorld(const DVEC3& unit) const
        {
            // unit to tile:
            DVEC3 tile(
                unit.x * tile_extent.width() + tile_extent.xmin(),
                unit.y * tile_extent.height() + tile_extent.ymin(),
                unit.z);

            DVEC3 world;
            tile_to_world(tile, world);

            return world;
        }
    };

    inline void expandSphereToInclude(vsg::dsphere& sphere, const vsg::dvec3& p)
    {
        auto dv = p - sphere.center;
        double r = length(dv);
        if (r > sphere.radius) {
            double dr = 0.5 * (r - sphere.radius);
            sphere.center += dv * (dr / r);
            sphere.radius += dr;
        }
    }
}

vsg::ref_ptr<SharedGeometry>
GeometryPool::createGeometry(const TileKey& tileKey, const Settings& settings, Cancelable* progress) const
{
    // Establish a local reference frame for the tile:
    GeoPoint centroid = tileKey.extent().centroid().transform(_renderingSRS);

    glm::dmat4 world2local = glm::inverse(_renderingSRS.topocentricToWorldMatrix(centroid));

    // Attempt to calculate the number of verts in the surface geometry.
    bool needsSkirt = settings.skirtRatio > 0.0f;

    auto tileSize = settings.tileSize;
    const uint32_t numVertsInSurface    = (tileSize*tileSize);
    const uint32_t numVertsInSkirt      = needsSkirt ? (tileSize-1)*2u * 4u : 0;
    const uint32_t numVerts             = numVertsInSurface + numVertsInSkirt;
    //const uint32_t numIndiciesInSurface = (tileSize-1) * (tileSize-1) * 6;
    //const uint32_t numIncidesInSkirt    = getNumSkirtElements(settings);

    ROCKY_TODO("GLenum mode = gpuTessellation ? GL_PATCHES : GL_TRIANGLES;");

    vsg::dsphere tileBound;

    // the initial vertex locations:
    auto verts = vsg::vec3Array::create(numVerts);
    auto normals = vsg::vec3Array::create(numVerts);
    auto uvs = vsg::vec3Array::create(numVerts);

    vsg::ref_ptr<vsg::vec3Array> neighbors;
    vsg::ref_ptr<vsg::vec3Array> neighborNormals;

    if (settings.morphing == true)
    {
        neighbors = vsg::vec3Array::create(numVerts);
        neighborNormals = vsg::vec3Array::create(numVerts);
    }

    if (true) // no mesh constraints
    {
        glm::dvec3 unit;
        glm::dvec3 world;
        glm::dvec3 local;
        glm::dvec3 world_plus_one;
        glm::dvec3 normal;

        Locator locator(tileKey.extent(), _renderingSRS);

        for (unsigned row = 0; row < tileSize; ++row)
        {
            float ny = (float)row / (float)(tileSize - 1);
            for (unsigned col = 0; col < tileSize; ++col)
            {
                float nx = (float)col / (float)(tileSize - 1);
                unsigned i = row * tileSize + col;

                unit = { nx, ny, 0.0 };
                world = locator.unitToWorld(unit);
                local = world2local * world;
                verts->set(i, vsg::vec3(local.x, local.y, local.z));

                expandSphereToInclude(tileBound, to_vsg(local));

                // Use the Z coord as a type marker
                float marker = VERTEX_VISIBLE;
                uvs->set(i, vsg::vec3(nx, ny, marker));

                unit.z = 1.0;
                world_plus_one = locator.unitToWorld(unit);
                normal = glm::normalize((world2local*world_plus_one) - local);
                normals->set(i, vsg::vec3(normal.x, normal.y, normal.z));

                // Morph towards the corresponding coarser-grid post, which this traversal has already written.
                if (neighbors)
                {
                    const auto neighbor = (row & ~1u) * tileSize + (col & ~1u);
                    neighbors->set(i, verts->at(neighbor));
                    neighborNormals->set(i, normals->at(neighbor));
                }
            }
        }

        if (needsSkirt)
        {
            // calculate the skirt extrusion height
            float height = (float)tileBound.radius * settings.skirtRatio;

            // Normal tile skirt first:
            unsigned skirtIndex = numVertsInSurface; // verts->size();

            // first, create all the skirt verts, normals, and texcoords.
            for (int c = 0; c < (int)tileSize - 1; ++c)
                addSkirtDataForIndex(skirtIndex, c, height); //south

            for (int r = 0; r < (int)tileSize - 1; ++r)
                addSkirtDataForIndex(skirtIndex, r*tileSize + (tileSize - 1), height); //east

            for (int c = tileSize - 1; c > 0; --c)
                addSkirtDataForIndex(skirtIndex, (tileSize - 1)*tileSize + c, height); //north

            for (int r = tileSize - 1; r > 0; --r)
                addSkirtDataForIndex(skirtIndex, r*tileSize, height); //west
        }

        auto indices = getIndices(settings);

        // the geometry:
        auto geom = SharedGeometry::create();

        vsg::DataList arrays = { verts, normals, uvs };
        
        if (neighbors)
            arrays.emplace_back(neighbors);

        if (neighborNormals)
            arrays.emplace_back(neighborNormals);

        geom->assignArrays(arrays);

        geom->assignIndices(indices);

        geom->commands.push_back(
            vsg::DrawIndexed::create(
                indices->size(), // index count
                1,               // instance count
                0,               // first index
                0,               // vertex offset
                0));             // first instance

        // maintain for calculating proxy geometries
        geom->verts = verts;
        geom->normals = normals;
        geom->uvs = uvs;
        geom->indexArray = indices;

        return geom;
    }
}

void
GeometryPool::clear()
{
    std::scoped_lock lock(_mutex);
    _sharedGeometries.clear();
    _age.clear();
    _defaultIndices.reset();
    _stats.retainedBytes = 0;
    _requestedBytes = 0;
}

void
GeometryPool::sweep(VSGContext context)
{
    std::vector<vsg::ref_ptr<SharedGeometry>> retired;
    {
        std::scoped_lock lock(_mutex);
        if (_requestedBytes == 0)
            return;

        // Free spare capacity in batches; ordinary frame updates do not walk the cache.
        retired.reserve(_sharedGeometries.size());
        const auto bytesToFree = std::max(_requestedBytes, _retainedByteLimit / 4u);
        const auto entriesToKeep = _sharedGeometries.size() < _entryLimit ? _entryLimit : _entryLimit * 3u / 4u;
        for (auto age = _age.begin(); age != _age.end() &&
            (_retainedByteLimit - _stats.retainedBytes < bytesToFree || _sharedGeometries.size() >= entriesToKeep);)
        {
            const auto entry = _sharedGeometries.find(*age);
            if (entry->second.geometry->referenceCount() > 1)
            {
                ++age;
                continue;
            }
            retired.emplace_back(std::move(entry->second.geometry));
            _stats.retainedBytes -= entry->second.bytes;
            ++_stats.evictions;
            _sharedGeometries.erase(entry);
            age = _age.erase(age);
        }
        _requestedBytes = 0;
    }

    for (auto& geometry : retired)
        context->dispose(std::move(geometry));
}

GeometryPool::Stats
GeometryPool::stats() const
{
    std::scoped_lock lock(_mutex);
    auto result = _stats;
    result.entries = _sharedGeometries.size();
    return result;
}
