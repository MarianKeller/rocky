/** rocky c++; Copyright 2026 Pelican Mapping; MIT License */
#include "catch.hpp"
#include <rocky/GlideLandings.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <fstream>

using namespace ROCKY_NAMESPACE;

namespace
{
    using JSON = nlohmann::json;
    using ObstacleStatus = GlideLandings::ObstacleStatus;
    using LandingStatus = GlideLandings::Status;
    using Reason = GlideLandings::Reason;
    constexpr std::int64_t startUtc = 1'700'000'000, endUtc = startUtc + 3600;

    //! Returns synthetic evidence for an independently reviewed release. No operational provider is represented.
    GlideLandings::Verification verification()
    {
        return {"fixture-release", startUtc, endUtc, true, true};
    }

    //! Defines a test layout whose cable crosses the package with both endpoints outside it.
    JSON document()
    {
        const JSON source = {{"id", "synthetic"}, {"sha256", std::string(64, 'a')}, {"provider", "Test survey"}};
        const JSON cable = {
            {"id", "cable-1"}, {"name", "Crossing cable"}, {"source", "synthetic"}, {"kind", "line"},
            {"points", {{9.9, 47.5, 500.0}, {11.1, 47.5, 520.0}}}, {"extent_resolved", true},
            {"extent_bounds", {9.9, 47.5, 11.1, 47.5}}, {"maximum_hae_m", 530.0},
            {"radius_m", 0.0}, {"horizontal_uncertainty_m", 10.0}, {"vertical_uncertainty_m", 8.0}
        };
        const JSON tower = {
            {"id", "tower-1"}, {"name", "Tower"}, {"source", "synthetic"}, {"kind", "point"},
            {"points", {{10.55, 47.60, 780.0}}}, {"extent_resolved", true},
            {"radius_m", 100.0}, {"horizontal_uncertainty_m", 50.0}, {"vertical_uncertainty_m", 10.0}
        };
        const JSON field = {
            {"id", "field-1"}, {"name", "Test field"}, {"source", "synthetic"}, {"kind", "outlanding"},
            {"lon", 10.50}, {"lat", 47.40}, {"height_m", 420.0}, {"length_m", 600.0}, {"width_m", 50.0},
            {"footprint_maximum_hae_m", 426.0}, {"assessed_length_m", 520.0}, {"assessed_width_m", 42.0},
            {"slope_percent", -1.5},
            {"slope_uncertainty_percent", 0.5}, {"horizontal_uncertainty_m", 5.0}, {"vertical_uncertainty_m", 5.0},
            {"heading_deg", 90.0}, {"surface", "grass"}, {"water_free", true}, {"eligible", true},
            {"approach_assessed", true}, {"footprint_bounds", {10.45, 47.39, 10.55, 47.41}},
            {"approach_bounds", {10.4, 47.30, 10.65, 47.43}}
        };
        return {
            {"format", "rocky-landing-1"}, {"height_crs", "EPSG:4979"}, {"bounds", {10, 47, 11, 48}},
            {"qualification", "Q3"}, {"coverage", "verified"}, {"sources", JSON::array({source})},
            {"obstacle_coverage_exclusions", {{10.80, 47.70, 10.90, 47.80}}},
            {"obstacles", JSON::array({cable, tower})}, {"landings", JSON::array({field})}
        };
    }

    //! Loads a synthetic fixture from the same exact byte string the test authorizes.
    GlideLandings::Ptr verified(const JSON& input)
    {
        auto value = GlideLandings::openVerified(input.dump(), verification());
        INFO((value.failed() ? value.error().message : ""));
        REQUIRE(value.ok());
        return value.release();
    }

    //! Captures independent route information for the fixture's published true runway direction.
    GlideLandings::Arrival arrival()
    {
        return {"field-1", "fixture-release", GlideLandings::Reach::Verified, true,
            550.0, 600.0, 95.0, 2.0, 3.0, 4.0, 2.0, true, startUtc, endUtc + 60, startUtc + 300};
    }

    //! Returns explicit performance limits for this synthetic airframe and surveyed grass strip.
    GlideLandings::Criteria criteria()
    {
        return {500.0, 30.0, 3.0, 7.0, 6.0, 10.0, 100.0, 150.0, {"grass"}};
    }

    struct TestFile
    {
        std::filesystem::path directory;

        //! Creates an isolated path for the public offline reader.
        TestFile()
        {
            static std::atomic<unsigned> sequence{0};
            const auto temp = std::filesystem::temp_directory_path();
            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            do
            {
                directory = temp / ("rocky-landing-test-" + std::to_string(now) + "-" + std::to_string(sequence++));
            } while (!std::filesystem::create_directory(directory));
        }

        //! Removes only the files under this test's isolated directory.
        ~TestFile()
        {
            std::error_code error;
            std::filesystem::remove_all(directory, error);
        }

        //! Writes a complete local fixture before returning its path to the loader.
        std::filesystem::path write(const JSON& payload) const
        {
            const auto path = directory / "landing.json";
            std::ofstream out(path, std::ios::binary);
            out << payload.dump();
            out.close();
            REQUIRE(out.good());
            return path;
        }
    };
}

TEST_CASE("Landing inventory inspection never upgrades unauthenticated or Q0 evidence", "[glide][landings]")
{
    auto input = document();
    const TestFile file;
    const auto local = GlideLandings::open(file.write(input));
    REQUIRE(local.ok());
    const auto& preview = local.value();
    REQUIRE(preview->fields().size() == 1);
    CHECK_FALSE(preview->fields().front().eligible);
    CHECK(preview->sources().front().id == "synthetic");
    CHECK(preview->previewObstacles().size() == 2);
    CHECK(preview->revision().empty());
    CHECK(preview->obstacles({10.1, 47.1, 10.2, 47.2}, startUtc).status == ObstacleStatus::UnverifiedCoverage);
    CHECK(preview->assess(0, criteria(), arrival(), startUtc).reason == Reason::UnverifiedPackage);

    input["qualification"] = "Q0";
    input["coverage"] = "unknown";
    const auto q0 = verified(input);
    CHECK_FALSE(q0->fields().front().eligible);
    CHECK(q0->obstacles({10.1, 47.1, 10.2, 47.2}, startUtc).status == ObstacleStatus::UnverifiedCoverage);
    CHECK(q0->assess(0, criteria(), arrival(), startUtc).status == LandingStatus::Unknown);
}

TEST_CASE("Indexed obstacle bounds include crossing spans and reject unknown coverage", "[glide][landings]")
{
    const auto input = document();
    const auto data = verified(input);
    const auto cable = data->obstacles({10.2, 47.49, 10.3, 47.51}, startUtc);
    CHECK(cable.status == ObstacleStatus::Known);
    REQUIRE(cable.maximumHAE);
    CHECK(*cable.maximumHAE == 538.0);
    const auto expanded = data->obstacles({10.551, 47.6002, 10.552, 47.6003}, startUtc + 1);
    REQUIRE(expanded.maximumHAE);
    CHECK(*expanded.maximumHAE == 790.0);

    const auto empty = data->obstacles({10.1, 47.1, 10.2, 47.2}, endUtc - 1);
    CHECK(empty.status == ObstacleStatus::Known);
    CHECK_FALSE(empty.maximumHAE);
    CHECK(empty.intersecting == 0);
    CHECK(data->obstacles({10.7, 47.69, 10.8, 47.70}, startUtc).status == ObstacleStatus::UnverifiedCoverage);
    CHECK(data->obstacles({9.9, 47.1, 10.2, 47.2}, startUtc).status == ObstacleStatus::UnverifiedCoverage);
    CHECK(data->obstacles({10.2, 47.1, 10.1, 47.2}, startUtc).status == ObstacleStatus::InvalidFootprint);
    CHECK(data->obstacles({10.1, 47.1, 10.2, 47.2}, endUtc).status == ObstacleStatus::InvalidCurrency);

    auto unbounded = input;
    unbounded["obstacles"][0]["maximum_hae_m"] = nullptr;
    auto incomplete = verified(unbounded);
    const auto unknown = incomplete->obstacles({10.2, 47.49, 10.3, 47.51}, startUtc);
    CHECK(unknown.status == ObstacleStatus::UnresolvedHazard);
    CHECK_FALSE(unknown.maximumHAE);
    CHECK(incomplete->obstacles({10.1, 47.1, 10.2, 47.2}, startUtc).status == ObstacleStatus::Known);
    unbounded["obstacles"][0]["extent_bounds"] = nullptr;
    incomplete = verified(unbounded);
    CHECK(incomplete->obstacles({10.1, 47.1, 10.2, 47.2}, startUtc).status == ObstacleStatus::UnresolvedHazard);
}

TEST_CASE("Landing assessment requires independently qualified evidence and conservative limits", "[glide][landings]")
{
    const auto input = document();
    const auto data = verified(input);
    auto model = criteria();
    auto route = arrival();
    const auto suitable = data->assess(0, model, route, startUtc);
    REQUIRE(suitable.status == LandingStatus::Suitable);
    CHECK(suitable.usableLengthM == 510.0);
    CHECK(suitable.usableWidthM == 32.0);
    CHECK(suitable.crosswindUpperMps == Approx(6.0));
    CHECK(suitable.tailwindUpperMps == Approx(5.0));
    CHECK(suitable.marginM == 19.0);
    route.latestLandingUtc = endUtc;
    CHECK(data->assess(0, model, route, endUtc - 1).reason == Reason::InvalidCurrency);
    route.latestLandingUtc = endUtc - 1;
    CHECK(data->assess(0, model, route, startUtc).status == LandingStatus::Suitable);
    route.validUntilUtc = route.latestLandingUtc;
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::InvalidCurrency);
    route = arrival();
    route.latestLandingUtc = 0;
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::InvalidCurrency);
    route = arrival();
    route.validFromUtc++;
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::InvalidCurrency);
    route = arrival();
    CHECK(data->assess(0, model, route, endUtc).reason == Reason::InvalidCurrency);

    model.minimumWidthM = 33.0;
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::Dimensions);
    model = criteria();
    model.maximumSlopePercent = 1.75;
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::Slope);
    model = criteria();
    route.windEastMps = 5.0;
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::Wind);
    route = arrival();
    route.windEastMps = GlideLandings::unknown;
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::UnknownWind);
    route = arrival();
    route.windQualified = false;
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::UnknownWind);
    route = arrival();
    route.lowerApproachHeightHAE = 574.0;
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::HeightReserve);
    route = arrival();
    route.lowerArrivalHeightHAE = 526.0; // Sufficient at the reference point, insufficient at the high end.
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::HeightReserve);
    route = arrival();
    route.headingDegrees = 270.0;
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::Heading);
    route = arrival();
    route.approachVerified = false;
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::UnknownApproach);
    route = arrival();
    route.packageRevision = "obsolete";
    CHECK(data->assess(0, model, route, startUtc).reason == Reason::UnknownReach);

    auto altered = input;
    altered["landings"][0].erase("footprint_maximum_hae_m");
    CHECK(verified(altered)->assess(0, model, arrival(), startUtc).reason == Reason::UnknownHeight);
    altered["landings"][0]["footprint_maximum_hae_m"] = 419.0;
    CHECK(verified(altered)->assess(0, model, arrival(), startUtc).reason == Reason::UnknownHeight);
    altered = input;
    altered["landings"][0]["surface"] = "water";
    auto other = verified(altered);
    CHECK(other->assess(0, model, arrival(), startUtc).status == LandingStatus::Rejected);
    altered["landings"][0]["surface"] = "grass";
    altered["landings"][0]["approach_assessed"] = false;
    other = verified(altered);
    CHECK(other->assess(0, model, arrival(), startUtc).reason == Reason::UnknownApproach);
    altered["landings"][0]["approach_assessed"] = true;
    altered["obstacles"][0]["extent_resolved"] = false;
    other = verified(altered);
    CHECK(other->assess(0, model, arrival(), startUtc).reason == Reason::UnresolvedObstacles);
}

TEST_CASE("Landing packages reject duplicate or malformed spatial records", "[glide][landings]")
{
    auto input = document();
    const auto bytes = input.dump();
    CHECK(GlideLandings::openVerified("{\"format\":\"invalid\"," + bytes.substr(1), verification()).failed());
    input["obstacles"][1]["id"] = "cable-1";
    CHECK(GlideLandings::openVerified(input.dump(), verification()).failed());
    input = document();
    input["obstacles"][0]["extent_bounds"] = {10, 47.5, 10.9, 47.5};
    CHECK(GlideLandings::openVerified(input.dump(), verification()).failed());
    input = document();
    input.erase("obstacle_coverage_exclusions");
    CHECK(GlideLandings::openVerified(input.dump(), verification()).failed());
}
