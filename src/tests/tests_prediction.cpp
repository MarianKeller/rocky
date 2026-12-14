#include "catch.hpp"
#include <rocky/vsg/terrain/TerrainPrediction.h>
#include <limits>

using namespace ROCKY_NAMESPACE;

// Check circles on the horizontal and vertical axes without consulting any camera transform.
TEST_CASE("Terrain prediction preserves coverage behind a moving aircraft", "[terrain][prediction]")
{
    const vsg::dvec3 here(6378137.0, 0.0, 0.0);
    const auto focus = TerrainPrediction::create(here, {0.0, 40.0, 0.0}, 8.0);
    REQUIRE(focus);
    for (unsigned i = 0; i < 360; ++i)
    {
        const double a = i * 0.017453292519943295;
        const vsg::dvec3 delta(0.0, 120.0 * std::cos(a), 120.0 * std::sin(a));
        CHECK(focus->intersects(here + delta, 30.0, 60.0));
        CHECK(focus->intersectsChart(here + delta, 40.0, 81.0));
        CHECK(focus->intersectsChart(focus->endpoint() + delta, 40.0, 81.0));
        CHECK(focus->intersects(focus->endpoint() + delta, 30.0, 60.0));
    }
    CHECK(focus->distanceSquared(here + vsg::dvec3(0, 240, 40)) == Approx(1600.0));
    CHECK(focus->distanceSquared(here + vsg::dvec3(0, -60, 0)) == Approx(3600.0));
    CHECK(focus->distanceSquared(here + vsg::dvec3(0, 350, 0)) == Approx(900.0));
    CHECK_FALSE(focus->intersects(here + vsg::dvec3(0, 0, 200), 30.0, 1e9));
}

// Degenerate and untrusted fixes must never expand the entire quadtree.
TEST_CASE("Prediction rejects nonfinite fixes and caps travel independently of LOD", "[terrain][prediction]")
{
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CHECK_FALSE(TerrainPrediction::create({nan, 0, 0}, {}, 1.0));
    CHECK_FALSE(TerrainPrediction::create({}, {0, inf, 0}, 2.0));
    CHECK_FALSE(TerrainPrediction::create({}, {0, 0, 300}, 2.0));
    CHECK_FALSE(TerrainPrediction::create({}, {}, nan));
    CHECK_FALSE(TerrainPrediction::create({}, {}, 31.0));
    CHECK_FALSE(TerrainPrediction::create({}, {}, -1.0));
    const auto longTrack = TerrainPrediction::create({}, {200, 0, 0}, 30.0);
    REQUIRE(longTrack);
    CHECK(longTrack->endpoint().x == Approx(2000.0));
    // At 60 degrees latitude, spherical Mercator represents 1 ground metre by 2 projected metres.
    const auto projected = TerrainPrediction::create({}, {400, 0, 0}, 30.0, 2.0);
    REQUIRE(projected);
    CHECK(projected->endpoint().x == Approx(4000.0));
    CHECK_FALSE(TerrainPrediction::create({}, {502, 0, 0}, 1.0, 2.0));
    CHECK_FALSE(TerrainPrediction::create({}, {}, 1.0, nan));
    CHECK_FALSE(TerrainPrediction::create({}, {}, 1.0, 0.0));
    const auto parked = TerrainPrediction::create({}, {}, 2.0);
    REQUIRE(parked);
    CHECK(parked->distanceSquared({0, 3, 4}) == Approx(25.0));
    CHECK_FALSE(parked->intersects({nan, 0, 0}, 1, 1));
    CHECK_FALSE(parked->intersects({}, 1, inf));
    CHECK_FALSE(parked->intersects({}, inf, 1));
    CHECK_FALSE(parked->intersects({}, 1, 0));
    // At coarse levels, one tile radius around the protected disk is sufficient on the chart.
    CHECK(parked->intersectsChart({15100, 0, 0}, 10000, 5100));
    CHECK_FALSE(parked->intersectsChart({15101, 0, 0}, 10000, 5100));
    CHECK_FALSE(parked->intersectsChart({401, 0, 0}, 100, 5100));
    CHECK_FALSE(parked->intersectsChart({}, 1, inf));
}
