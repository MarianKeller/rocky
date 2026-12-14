/** rocky c++; Copyright 2026 Pelican Mapping; MIT License */
#include "GlideLandings.h"
#include "rtree.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <set>
#include <stdexcept>

using namespace ROCKY_NAMESPACE;

namespace
{
    using JSON = nlohmann::json;
    using Bounds = GlideLandings::Bounds;
    constexpr std::size_t maxBytes = 16u * 1024u * 1024u;
    constexpr std::size_t maxObstacles = 32768, maxFields = 4096, maxSources = 64, maxExclusions = 4096;
    constexpr unsigned maxDepth = 16;
    constexpr double radians = 0.017453292519943295;

    //! Checks a finite numeric value without treating boolean or null JSON values as measurements.
    double number(const JSON& value, double minimum, double maximum)
    {
        if (!value.is_number()) throw std::invalid_argument("Expected a landing package measurement");
        const auto result = value.get<double>();
        if (!(result >= minimum && result <= maximum)) throw std::invalid_argument("Invalid landing package measurement");
        return result;
    }

    //! Reads a nullable numeric quantity, preserving absence as unknown.
    std::optional<double> optionalNumber(const JSON& row, const char* key, double minimum, double maximum)
    {
        const auto entry = row.find(key);
        if (entry == row.end() || entry->is_null()) return {};
        return number(*entry, minimum, maximum);
    }

    //! Validates bounded UTF-8 strings after the JSON parser checks the encoding.
    std::string label(const JSON& value, std::size_t maxLength)
    {
        const auto& text = value.get_ref<const std::string&>();
        const auto control = [](unsigned char ch) { return ch < 0x20 || ch == 0x7f; };
        const auto space = [](char ch) { return ch == ' '; };
        if (text.empty() || text.size() > maxLength || std::all_of(text.begin(), text.end(), space) ||
            std::any_of(text.begin(), text.end(), control))
            throw std::invalid_argument("Invalid or oversized landing package text");
        return text;
    }

    //! Reads a nullable label without inferring a source category or designation.
    std::string optionalLabel(const JSON& row, const char* key, std::size_t maxLength = 128)
    {
        const auto entry = row.find(key);
        if (entry == row.end() || entry->is_null()) return {};
        return label(*entry, maxLength);
    }

    //! Checks WGS84 bounds and permits degenerate closed rectangles for point or line queries.
    bool valid(Bounds box) noexcept
    {
        return box.west >= -180.0 && box.west <= box.east && box.east <= 180.0 &&
            box.south >= -90.0 && box.south <= box.north && box.north <= 90.0;
    }

    //! Tests whether the closed outer rectangle contains every point of the inner rectangle.
    bool contains(Bounds outer, Bounds inner) noexcept
    {
        return outer.west <= inner.west && outer.south <= inner.south && outer.east >= inner.east &&
            outer.north >= inner.north;
    }

    //! Decodes four WGS84 limits, rejecting antimeridian-wrapping rectangles.
    Bounds readBounds(const JSON& input)
    {
        if (!input.is_array() || input.size() != 4) throw std::invalid_argument("Expected four landing bounds");
        const Bounds box{number(input[0], -180.0, 180.0), number(input[1], -90.0, 90.0),
            number(input[2], -180.0, 180.0), number(input[3], -90.0, 90.0)};
        if (!valid(box)) throw std::invalid_argument("Unordered or wrapping landing bounds");
        return box;
    }

    //! Reads an optional entire footprint or approach envelope for field evidence.
    std::optional<Bounds> optionalBounds(const JSON& row, const char* key)
    {
        const auto entry = row.find(key);
        if (entry == row.end() || entry->is_null()) return {};
        return readBounds(*entry);
    }

    //! Caps parser depth and number of nodes, and rejects duplicate object members before building the index.
    JSON parseDocument(std::string_view bytes)
    {
        std::array<std::set<std::string>, maxDepth + 1> keys;
        std::size_t nodes = 0;
        const auto guard = [&](int depth, JSON::parse_event_t event, const JSON& value) {
            if (depth < 0 || depth >= static_cast<int>(maxDepth))
                throw std::invalid_argument("Landing package nesting limit exceeded");
            const auto level = static_cast<std::size_t>(depth);
            if (event == JSON::parse_event_t::object_start) keys[level + 1].clear();
            if (event == JSON::parse_event_t::key && !keys[level].insert(value.get_ref<const std::string&>()).second)
                throw std::invalid_argument("Duplicate landing package member");
            if (event == JSON::parse_event_t::array_start || event == JSON::parse_event_t::object_start ||
                event == JSON::parse_event_t::value)
            {
                if (++nodes > 2'000'000) throw std::invalid_argument("Landing package node limit exceeded");
            }
            return true;
        };
        return JSON::parse(bytes.begin(), bytes.end(), guard);
    }

    //! Checks a SHA-256 identity as lowercase hexadecimal, without interpreting it as authentication.
    bool digestText(const std::string& value)
    {
        return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
        });
    }

    //! Inflates a non-wrapping WGS84 envelope by a conservative horizontal error radius in metres.
    Bounds padded(Bounds box, double metres) noexcept
    {
        // 110 km/degree bounds the minimum geodetic meridional metric from below on WGS84.
        const auto latPad = metres / 110000.0;
        box.south = std::max(-90.0, std::nextafter(box.south - latPad, -91.0));
        box.north = std::min(90.0, std::nextafter(box.north + latPad, 91.0));
        const auto polarLimit = std::max(std::abs(box.south), std::abs(box.north));
        const auto lonPad = metres / (110000.0 * std::cos(polarLimit * radians));
        if (polarLimit == 90.0 || box.east - box.west >= 180.0 || box.west - lonPad <= -180.0 ||
            box.east + lonPad >= 180.0)
        {
            box.west = -180.0;
            box.east = 180.0;
        }
        else
        {
            box.west = std::nextafter(box.west - lonPad, -180.0);
            box.east = std::nextafter(box.east + lonPad, 180.0);
        }
        return box;
    }

    //! Makes a conservative WGS84 bounding rectangle for the reported geometry and horizontal error.
    Bounds envelope(const GlideLandings::Obstacle& obstacle, Bounds regional) noexcept
    {
        if (!obstacle.extentResolved || !obstacle.horizontalUncertaintyM || !obstacle.radiusM)
            return regional; // With no finite footprint bound, this hazard can invalidate any regional query.
        const auto padding = *obstacle.radiusM + *obstacle.horizontalUncertaintyM;
        if (obstacle.extent) return padded(*obstacle.extent, padding);
        if (obstacle.kind != "point") return regional;

        const auto& point = obstacle.points.front();
        return padded({point.lon, point.lat, point.lon, point.lat}, padding);
    }

    //! Returns the highest qualified upper bound, preserving any unbounded height or footprint as unknown.
    std::optional<double> upperHeight(const GlideLandings::Obstacle& obstacle) noexcept
    {
        if (!obstacle.extentResolved || !obstacle.horizontalUncertaintyM || !obstacle.radiusM ||
            !obstacle.verticalUncertaintyM) return {};
        if (obstacle.kind != "point" && (!obstacle.extent || !obstacle.maximumHAE)) return {};
        auto top = obstacle.maximumHAE.value_or(-std::numeric_limits<double>::infinity());
        for (const auto& point : obstacle.points)
        {
            if (point.heightHAE) top = std::max(top, *point.heightHAE);
        }
        if (!std::isfinite(top)) return {};
        return top + *obstacle.verticalUncertaintyM;
    }

    //! Checks one named operating-profile numeric limit without permitting an unspecified default.
    bool finiteNonnegative(double value) noexcept { return std::isfinite(value) && value >= 0.0; }
}

struct GlideLandings::Data
{
    Verification authorization;
    Bounds bounds{};
    std::vector<Source> sources;
    std::vector<Obstacle> preview;
    std::vector<Field> fields;
    std::vector<std::optional<double>> maxima;
    RTree<std::size_t, double, 2> index;
    RTree<unsigned, double, 2> excluded;

    //! The host supplies UTC already adjusted for its uncertainty and verified against both interval edges.
    bool current(std::int64_t now) const noexcept
    {
        return now >= authorization.effectiveFromUtc && now < authorization.effectiveUntilUtc;
    }
};

GlideLandings::GlideLandings(std::unique_ptr<Data> data) : _data(std::move(data)) {}
GlideLandings::~GlideLandings() = default;

Result<GlideLandings::Ptr>
GlideLandings::open(const std::filesystem::path& path)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size == 0 || size > maxBytes)
        return Failure(Failure::ResourceUnavailable, "Landing package is missing or exceeds the input budget");
    try
    {
        std::ifstream in(path, std::ios::binary);
        std::string bytes(static_cast<std::size_t>(size), '\0');
        if (!in.read(bytes.data(), static_cast<std::streamsize>(size)) || in.peek() != std::char_traits<char>::eof() ||
            in.bad())
            return Failure(Failure::ResourceUnavailable, "Could not read the complete landing package");
        return decode(bytes, {});
    }
    catch (const std::bad_alloc&)
    {
        return Failure(Failure::ResourceUnavailable, "Could not reserve landing package input storage");
    }
}

Result<GlideLandings::Ptr>
GlideLandings::openVerified(std::string_view bytes, Verification verification)
{
    if (verification.revision.empty() || verification.revision.size() > 128 ||
        verification.effectiveFromUtc <= 0 || verification.effectiveUntilUtc <= verification.effectiveFromUtc ||
        (!verification.obstacleBounds && !verification.outlanding))
        return Failure(Failure::ConfigurationError, "Incomplete independent landing package authorization");
    return decode(bytes, std::move(verification));
}

Result<GlideLandings::Ptr>
GlideLandings::decode(std::string_view bytes, Verification verification)
{
    if (bytes.empty() || bytes.size() > maxBytes)
        return Failure(Failure::ConfigurationError, "Invalid landing package input size");
    try
    {
        const auto document = parseDocument(bytes);
        if (!document.is_object() || document.at("format") != "rocky-landing-1" || document.at("height_crs") != "EPSG:4979")
            throw std::invalid_argument("Unsupported landing package schema or height frame");
        auto data = std::make_unique<Data>();
        data->bounds = readBounds(document.at("bounds"));
        if (data->bounds.west == data->bounds.east || data->bounds.south == data->bounds.north)
            throw std::invalid_argument("Landing package region must have positive area");
        if (document.at("qualification") == "Q3" && document.at("coverage") == "verified")
            data->authorization = std::move(verification);

        const auto& sources = document.at("sources");
        const auto& obstacles = document.at("obstacles");
        const auto& fields = document.at("landings");
        if (!sources.is_array() || sources.empty() || sources.size() > maxSources ||
            !obstacles.is_array() || obstacles.size() > maxObstacles || !fields.is_array() || fields.size() > maxFields)
            throw std::invalid_argument("Invalid landing package inventory counts");

        std::set<std::string> sourceIds, identities;
        data->sources.reserve(sources.size());
        for (const auto& entry : sources)
        {
            Source source{label(entry.at("id"), 128), label(entry.at("sha256"), 64),
                optionalLabel(entry, "provider", 512), optionalLabel(entry, "license", 512)};
            if (!digestText(source.digest) || !sourceIds.insert(source.id).second)
                throw std::invalid_argument("Invalid or duplicate landing source identity");
            data->sources.emplace_back(std::move(source));
        }
        const auto checkIdentity = [&](const std::string& id, const std::string& source) {
            if (sourceIds.find(source) == sourceIds.end() || !identities.insert(id).second)
                throw std::invalid_argument("Unknown source or duplicate landing record");
        };

        if (data->authorization.obstacleBounds)
        {
            const auto& exclusions = document.at("obstacle_coverage_exclusions");
            if (!exclusions.is_array() || exclusions.size() > maxExclusions)
                throw std::invalid_argument("Missing or oversized obstacle coverage exclusions");
            for (const auto& excluded : exclusions)
            {
                const auto box = readBounds(excluded);
                const double low[]{box.west, box.south}, high[]{box.east, box.north};
                data->excluded.Insert(low, high, 1u);
            }
        }

        data->preview.reserve(obstacles.size());
        if (data->authorization.obstacleBounds) data->maxima.reserve(obstacles.size());
        std::size_t totalPoints = 0;
        for (const auto& entry : obstacles)
        {
            Obstacle item;
            item.id = label(entry.at("id"), 128);
            item.name = label(entry.at("name"), 128);
            item.source = label(entry.at("source"), 128);
            item.kind = label(entry.at("kind"), 128);
            checkIdentity(item.id, item.source);
            item.radiusM = optionalNumber(entry, "radius_m", 0, 20000);
            item.horizontalUncertaintyM = optionalNumber(entry, "horizontal_uncertainty_m", 0, 20000);
            item.verticalUncertaintyM = optionalNumber(entry, "vertical_uncertainty_m", 0, 20000);
            item.extent = optionalBounds(entry, "extent_bounds");
            item.maximumHAE = optionalNumber(entry, "maximum_hae_m", -1000, 30000);
            item.extentResolved = entry.at("extent_resolved").get<bool>();
            const auto& points = entry.at("points");
            if (!points.is_array() || points.size() > 1024 ||
                (item.kind == "point" ? points.size() != 1 : item.kind == "line" ? points.size() < 2 :
                    item.kind != "polygon" || points.size() < 4))
                throw std::invalid_argument("Invalid obstacle geometry");
            totalPoints += points.size();
            if (totalPoints > 262144) throw std::invalid_argument("Too many obstacle vertices");
            item.points.reserve(points.size());
            for (const auto& point : points)
            {
                if (!point.is_array() || point.size() != 3) throw std::invalid_argument("Invalid obstacle position");
                Position coordinate{number(point[0], -180, 180), number(point[1], -90, 90), {}};
                if (!point[2].is_null()) coordinate.heightHAE = number(point[2], -1000, 30000);
                if (item.extent && !contains(*item.extent, {coordinate.lon, coordinate.lat, coordinate.lon, coordinate.lat}))
                    throw std::invalid_argument("Obstacle coordinate outside its asserted extent");
                item.points.push_back(coordinate);
            }
            if (item.kind == "polygon" && (item.points.front().lon != item.points.back().lon ||
                item.points.front().lat != item.points.back().lat))
                throw std::invalid_argument("Unclosed obstacle polygon");
            if (data->authorization.obstacleBounds)
            {
                const auto box = envelope(item, data->bounds);
                const double low[]{box.west, box.south}, high[]{box.east, box.north};
                data->index.Insert(low, high, data->preview.size());
                data->maxima.push_back(upperHeight(item));
            }
            data->preview.emplace_back(std::move(item));
        }

        data->fields.reserve(fields.size());
        for (const auto& entry : fields)
        {
            Field field;
            field.id = label(entry.at("id"), 128);
            field.name = label(entry.at("name"), 128);
            field.source = label(entry.at("source"), 128);
            field.kind = label(entry.at("kind"), 128);
            checkIdentity(field.id, field.source);
            if (field.kind != "aerodrome" && field.kind != "outlanding")
                throw std::invalid_argument("Unrecognized landing field kind");
            field.position = {number(entry.at("lon"), -180, 180), number(entry.at("lat"), -90, 90),
                optionalNumber(entry, "height_m", -1000, 10000)};
            const auto lon = field.position.lon, lat = field.position.lat;
            if (!contains(data->bounds, {lon, lat, lon, lat})) throw std::invalid_argument("Field outside regional bounds");
            field.lengthM = optionalNumber(entry, "length_m", 0, 20000);
            field.widthM = optionalNumber(entry, "width_m", 0, 2000);
            field.assessedLengthM = optionalNumber(entry, "assessed_length_m", 0, 20000);
            field.assessedWidthM = optionalNumber(entry, "assessed_width_m", 0, 2000);
            field.headingDegrees = optionalNumber(entry, "heading_deg", 0, 360);
            field.slopePercent = optionalNumber(entry, "slope_percent", -100, 100);
            field.slopeUncertaintyPercent = optionalNumber(entry, "slope_uncertainty_percent", 0, 100);
            field.horizontalUncertaintyM = optionalNumber(entry, "horizontal_uncertainty_m", 0, 20000);
            field.verticalUncertaintyM = optionalNumber(entry, "vertical_uncertainty_m", 0, 20000);
            field.footprint = optionalBounds(entry, "footprint_bounds");
            field.approach = optionalBounds(entry, "approach_bounds");
            field.footprintMaximumHAE = optionalNumber(entry, "footprint_maximum_hae_m", -1000, 30000);
            field.surface = optionalLabel(entry, "surface");
            field.direction = optionalLabel(entry, "direction");
            field.eligible = entry.at("eligible").get<bool>() && data->authorization.outlanding;
            field.approachAssessed = entry.at("approach_assessed").get<bool>() && data->authorization.outlanding;
            field.waterFree = entry.value("water_free", false);
            data->fields.emplace_back(std::move(field));
        }
        return Ptr(new GlideLandings(std::move(data)));
    }
    catch (const std::bad_alloc&)
    {
        return Failure(Failure::ResourceUnavailable, "Could not allocate landing package storage");
    }
    catch (const std::exception& e)
    {
        return Failure(Failure::ConfigurationError, e.what());
    }
}

const std::vector<GlideLandings::Field>& GlideLandings::fields() const noexcept { return _data->fields; }
const std::vector<GlideLandings::Obstacle>& GlideLandings::previewObstacles() const noexcept { return _data->preview; }
const std::vector<GlideLandings::Source>& GlideLandings::sources() const noexcept { return _data->sources; }
std::string_view GlideLandings::revision() const noexcept { return _data->authorization.revision; }

bool GlideLandings::obstaclesCurrent(std::int64_t utcSeconds) const noexcept
{
    return _data->authorization.obstacleBounds && _data->current(utcSeconds);
}

GlideLandings::ObstacleBounds
GlideLandings::obstacles(Bounds box, std::int64_t utcSeconds) const noexcept
{
    if (!valid(box)) return {ObstacleStatus::InvalidFootprint, {}, 0};
    if (!_data->authorization.obstacleBounds || !contains(_data->bounds, box))
        return {ObstacleStatus::UnverifiedCoverage, {}, 0};
    if (!_data->current(utcSeconds)) return {ObstacleStatus::InvalidCurrency, {}, 0};
    const double low[]{box.west, box.south}, high[]{box.east, box.north};
    if (_data->excluded.Search(low, high, [](unsigned) { return false; }) != 0)
        return {ObstacleStatus::UnverifiedCoverage, {}, 0};

    ObstacleBounds result{ObstacleStatus::Known, {}, 0};
    _data->index.Search(low, high, [&](std::size_t index) {
        ++result.intersecting;
        const auto& top = _data->maxima[index];
        if (!top)
        {
            result.status = ObstacleStatus::UnresolvedHazard;
            result.maximumHAE.reset();
            return false;
        }
        if (!result.maximumHAE || *top > *result.maximumHAE) result.maximumHAE = top;
        return true;
    });
    return result;
}

GlideLandings::Assessment
GlideLandings::assess(std::size_t index, const Criteria& criteria, const Arrival& arrival,
    std::int64_t utcSeconds) const noexcept
{
    if (index >= _data->fields.size()) return {Status::Unknown, Reason::UnknownField};
    if (!_data->authorization.outlanding) return {Status::Unknown, Reason::UnverifiedPackage};
    if (!_data->current(utcSeconds)) return {Status::Unknown, Reason::InvalidCurrency};
    if (!finiteNonnegative(criteria.minimumLengthM) || criteria.minimumLengthM == 0.0 ||
        !finiteNonnegative(criteria.minimumWidthM) || criteria.minimumWidthM == 0.0 ||
        !finiteNonnegative(criteria.maximumSlopePercent) || !finiteNonnegative(criteria.maximumCrosswindMps) ||
        !finiteNonnegative(criteria.maximumTailwindMps) || !finiteNonnegative(criteria.maximumHeadingErrorDegrees) ||
        criteria.maximumHeadingErrorDegrees >= 90.0 || !finiteNonnegative(criteria.approachReserveM) ||
        !finiteNonnegative(criteria.arrivalReserveM) || criteria.surfaces.empty())
        return {Status::Unknown, Reason::InvalidCriteria};

    const auto& field = _data->fields[index];
    if (!field.eligible || !field.assessedLengthM || !field.assessedWidthM || !field.slopePercent ||
        !field.slopeUncertaintyPercent ||
        !field.horizontalUncertaintyM || !field.verticalUncertaintyM || !field.footprint || !field.headingDegrees)
        return {Status::Unknown, Reason::FieldEvidence};
    const auto lon = field.position.lon, lat = field.position.lat;
    const auto footprint = *field.footprint;
    if (footprint.west == footprint.east || footprint.south == footprint.north ||
        !contains(footprint, {lon, lat, lon, lat})) return {Status::Unknown, Reason::FieldEvidence};
    if (field.surface == "water") return {Status::Rejected, Reason::WaterOrUnknownSurface};
    if (field.surface.empty() || !field.waterFree) return {Status::Unknown, Reason::WaterOrUnknownSurface};
    if (std::find(criteria.surfaces.begin(), criteria.surfaces.end(), field.surface) == criteria.surfaces.end())
        return {Status::Rejected, Reason::UnapprovedSurface};

    Assessment result;
    auto answer = [&](Status status, Reason reason) {
        result.status = status;
        result.reason = reason;
        return result;
    };
    const auto length = std::min(*field.assessedLengthM, field.lengthM.value_or(*field.assessedLengthM));
    result.usableLengthM = std::max(0.0, length - 2.0 * *field.horizontalUncertaintyM);
    const auto width = std::min(*field.assessedWidthM, field.widthM.value_or(*field.assessedWidthM));
    result.usableWidthM = std::max(0.0, width - 2.0 * *field.horizontalUncertaintyM);
    if (result.usableLengthM < criteria.minimumLengthM || result.usableWidthM < criteria.minimumWidthM)
        return answer(Status::Rejected, Reason::Dimensions);
    if (std::abs(*field.slopePercent) + *field.slopeUncertaintyPercent > criteria.maximumSlopePercent)
        return answer(Status::Rejected, Reason::Slope);

    if (arrival.fieldId != std::string_view(field.id) || arrival.packageRevision != revision())
        return answer(Status::Unknown, Reason::UnknownReach);
    if (arrival.validFromUtc <= 0 || arrival.validFromUtc > utcSeconds || arrival.latestLandingUtc <= utcSeconds ||
        arrival.latestLandingUtc >= arrival.validUntilUtc || !_data->current(arrival.latestLandingUtc))
        return answer(Status::Unknown, Reason::InvalidCurrency);
    if (arrival.reach == Reach::Unreachable) return answer(Status::Rejected, Reason::Unreachable);
    if (arrival.reach != Reach::Verified) return answer(Status::Unknown, Reason::UnknownReach);
    if (!field.approachAssessed || !field.approach || !contains(*field.approach, footprint) || !arrival.approachVerified)
        return answer(Status::Unknown, Reason::UnknownApproach);
    const auto approach = padded(*field.approach, *field.horizontalUncertaintyM);
    if (obstacles(approach, utcSeconds).status != ObstacleStatus::Known)
        return answer(Status::Unknown, Reason::UnresolvedObstacles);

    if (!(arrival.headingDegrees >= 0.0 && arrival.headingDegrees <= 360.0 &&
        finiteNonnegative(arrival.headingUncertaintyDegrees))) return answer(Status::Unknown, Reason::Heading);
    const auto courseError = std::abs(std::remainder(arrival.headingDegrees - *field.headingDegrees, 360.0));
    if (courseError + arrival.headingUncertaintyDegrees > criteria.maximumHeadingErrorDegrees)
        return answer(Status::Rejected, Reason::Heading);
    if (!arrival.windQualified || !std::isfinite(arrival.windEastMps) || !std::isfinite(arrival.windNorthMps) ||
        !finiteNonnegative(arrival.windUncertaintyMps)) return answer(Status::Unknown, Reason::UnknownWind);
    const auto turn = *field.headingDegrees * radians;
    const auto east = std::sin(turn), north = std::cos(turn);
    result.crosswindUpperMps = std::abs(arrival.windEastMps * north - arrival.windNorthMps * east) +
        arrival.windUncertaintyMps;
    result.tailwindUpperMps = arrival.windEastMps * east + arrival.windNorthMps * north + arrival.windUncertaintyMps;
    if (!std::isfinite(result.crosswindUpperMps) || !std::isfinite(result.tailwindUpperMps))
        return answer(Status::Unknown, Reason::UnknownWind);
    if (result.crosswindUpperMps > criteria.maximumCrosswindMps || result.tailwindUpperMps > criteria.maximumTailwindMps)
        return answer(Status::Rejected, Reason::Wind);

    if (!field.position.heightHAE || !field.footprintMaximumHAE ||
        *field.footprintMaximumHAE < *field.position.heightHAE || !std::isfinite(arrival.lowerArrivalHeightHAE) ||
        !std::isfinite(arrival.lowerApproachHeightHAE)) return answer(Status::Unknown, Reason::UnknownHeight);
    const auto fieldUpper = *field.footprintMaximumHAE + *field.verticalUncertaintyM;
    result.marginM = std::min(arrival.lowerArrivalHeightHAE - fieldUpper - criteria.arrivalReserveM,
        arrival.lowerApproachHeightHAE - fieldUpper - criteria.approachReserveM);
    if (result.marginM < 0.0) return answer(Status::Rejected, Reason::HeightReserve);
    return answer(Status::Suitable, Reason::None);
}
