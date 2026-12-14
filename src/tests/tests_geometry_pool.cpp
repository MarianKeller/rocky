#include "catch.hpp"

#include <rocky/vsg/terrain/GeometryPool.h>

using namespace ROCKY_NAMESPACE;

TEST_CASE("Terrain geometry persists after tile retirement and distinguishes mesh layouts", "[terrain][geometry]")
{
    const Profile profile("global-geodetic");
    const TileKey first(2, 0, 1, profile);
    const TileKey sameRow(2, 1, 1, profile);
    const TileKey otherRow(2, 0, 2, profile);
    GeometryPool pool(profile.srs().geocentricSRS());
    pool.enabled = true;
    auto context = VSGContextFactory::create(vsg::Viewer::create());
    GeometryPool::Settings settings;

    auto original = pool.getPooledGeometry(first, settings, nullptr);
    REQUIRE(original);
    vsg::observer_ptr<SharedGeometry> observed(original);
    original.reset();
    pool.sweep(context.get());
    auto reused = pool.getPooledGeometry(sameRow, settings, nullptr);
    REQUIRE(reused == observed.ref_ptr());
    REQUIRE(pool.getPooledGeometry(otherRow, settings, nullptr) != reused);

    settings.skirtRatio = 0.02f;
    const auto skirt = pool.getPooledGeometry(first, settings, nullptr);
    REQUIRE(skirt);
    REQUIRE(skirt != reused);
    REQUIRE(skirt->indexArray->size() > reused->indexArray->size());
    settings.skirtRatio = 0.04f;
    const auto deeperSkirt = pool.getPooledGeometry(first, settings, nullptr);
    REQUIRE(deeperSkirt);
    REQUIRE(deeperSkirt != skirt);
    REQUIRE(deeperSkirt->indexArray != skirt->indexArray);
    REQUIRE(deeperSkirt->indexArray->storage() == skirt->indexArray->storage());

    settings.morphing = true;
    const auto morph = pool.getPooledGeometry(first, settings, nullptr);
    REQUIRE(morph);
    REQUIRE(morph != deeperSkirt);
    REQUIRE(morph->arrays.size() == deeperSkirt->arrays.size() + 2);

    const auto stats = pool.stats();
    REQUIRE(stats.hits == 1);
    REQUIRE(stats.misses == 5);
    REQUIRE(stats.creations == 5);
    REQUIRE(stats.entries == 5);
    REQUIRE(stats.peakRetainedBytes == stats.retainedBytes);
    REQUIRE(stats.evictions == 0);
}

TEST_CASE("Terrain geometry pressure preserves active entries and defers disposal", "[terrain][geometry]")
{
    const Profile profile("global-geodetic");
    const TileKey first(3, 0, 1, profile);
    const TileKey second(3, 0, 2, profile);
    const TileKey third(3, 0, 3, profile);
    const GeometryPool::Settings settings;
    GeometryPool reference(SRS::ECEF);
    reference.enabled = true;
    REQUIRE(reference.getPooledGeometry(first, settings, nullptr));
    const auto budget = 2 * reference.stats().retainedBytes;
    REQUIRE(budget > 0);

    GeometryPool pool(SRS::ECEF, budget);
    pool.enabled = true;
    auto context = VSGContextFactory::create(vsg::Viewer::create());
    std::vector<vsg::ref_ptr<vsg::Object>> deferred;
    context.get()->disposer = [&](auto geometry) { deferred.push_back(std::move(geometry)); };
    const auto pinned = pool.getPooledGeometry(first, settings, nullptr);
    auto inactive = pool.getPooledGeometry(second, settings, nullptr);
    REQUIRE(inactive);
    vsg::observer_ptr<SharedGeometry> observed(inactive);
    inactive.reset();
    REQUIRE(pool.getPooledGeometry(third, settings, nullptr));
    REQUIRE(pool.stats().retainedBytes == budget);
    REQUIRE(pool.stats().entries == 2);

    pool.sweep(context.get());
    REQUIRE(deferred.size() == 1);
    REQUIRE(deferred.front().get() == observed.ref_ptr().get());
    REQUIRE(pool.getPooledGeometry(first, settings, nullptr) == pinned);
    REQUIRE(pool.getPooledGeometry(third, settings, nullptr));
    const auto stats = pool.stats();
    REQUIRE(stats.hits == 1);
    REQUIRE(stats.creations == 4);
    REQUIRE(stats.evictions == 1);
    REQUIRE(stats.retainedBytes == budget);
    REQUIRE(stats.peakRetainedBytes == budget);
}
