/** rocky c++; Copyright 2026 Pelican Mapping; MIT License */
#pragma once

#include <rocky/TerrainGrid.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ROCKY_NAMESPACE
{
    //! Immutable regional landing and obstacle data. Concurrent queries allocate no storage and perform no I/O.
    class ROCKY_EXPORT GlideLandings
    {
    public:
        using Ptr = std::shared_ptr<const GlideLandings>;
        using Bounds = TerrainGrid::Bounds;
        static constexpr double unknown = std::numeric_limits<double>::quiet_NaN();

        struct Verification
        {
            std::string revision;
            std::int64_t effectiveFromUtc = 0, effectiveUntilUtc = 0; // UTC epoch seconds, end exclusive.
            bool obstacleBounds = false, outlanding = false;
        };

        struct Source
        {
            std::string id, digest, provider, license;
        };

        struct Position
        {
            double lon, lat;
            std::optional<double> heightHAE;
        };

        struct Obstacle
        {
            std::string id, name, source, kind;
            std::vector<Position> points;
            std::optional<double> radiusM, horizontalUncertaintyM, verticalUncertaintyM;
            std::optional<Bounds> extent;
            std::optional<double> maximumHAE;
            bool extentResolved = false;
        };

        struct Field
        {
            std::string id, name, source, kind, surface, direction;
            Position position;
            std::optional<double> lengthM, widthM, assessedLengthM, assessedWidthM, headingDegrees, slopePercent;
            std::optional<double> slopeUncertaintyPercent;
            std::optional<double> footprintMaximumHAE; // Survey maximum across the usable area before vertical uncertainty.
            std::optional<double> horizontalUncertaintyM, verticalUncertaintyM;
            std::optional<Bounds> footprint, approach;
            bool eligible = false, approachAssessed = false, waterFree = false;
        };

        enum class ObstacleStatus { Known, InvalidFootprint, UnverifiedCoverage, InvalidCurrency, UnresolvedHazard };
        struct ObstacleBounds
        {
            ObstacleStatus status = ObstacleStatus::UnverifiedCoverage;
            std::optional<double> maximumHAE; // Absent with Known means verified empty. Includes vertical uncertainty.
            std::size_t intersecting = 0;     // Number of intersecting conservative envelopes examined.
        };

        struct Criteria
        {
            double minimumLengthM = unknown, minimumWidthM = unknown, maximumSlopePercent = unknown;
            double maximumCrosswindMps = unknown, maximumTailwindMps = unknown;
            double maximumHeadingErrorDegrees = unknown, arrivalReserveM = unknown, approachReserveM = unknown;
            std::vector<std::string> surfaces; // Authorized surface classes for this operating profile.
        };

        enum class Reach { Unknown, Unreachable, Verified };
        struct Arrival
        {
            std::string_view fieldId, packageRevision; // Bind independent route evidence to this field and release.
            Reach reach = Reach::Unknown;
            bool approachVerified = false; // Includes swept clearance and current approach restrictions.
            double lowerArrivalHeightHAE = unknown, lowerApproachHeightHAE = unknown;
            double headingDegrees = unknown, headingUncertaintyDegrees = unknown;
            double windEastMps = unknown, windNorthMps = unknown, windUncertaintyMps = unknown;
            bool windQualified = false; // Source, age, domain and uncertainty are accepted by the operating profile.
            // Intersection of route, approach and weather evidence intervals, including time uncertainty.
            std::int64_t validFromUtc = 0, validUntilUtc = 0; // Half-open UTC seconds.
            std::int64_t latestLandingUtc = 0; // Conservative end of the landing maneuver.
        };

        enum class Status { Unknown, Rejected, Suitable };
        enum class Reason
        {
            None, UnknownField, UnverifiedPackage, InvalidCurrency, FieldEvidence, WaterOrUnknownSurface,
            UnapprovedSurface, InvalidCriteria, Dimensions, Slope, UnknownReach, Unreachable, UnknownApproach,
            UnresolvedObstacles, Heading, UnknownWind, Wind, UnknownHeight, HeightReserve
        };

        struct Assessment
        {
            Status status = Status::Unknown;
            Reason reason = Reason::UnverifiedPackage;
            double usableLengthM = unknown, usableWidthM = unknown, crosswindUpperMps = unknown;
            double tailwindUpperMps = unknown, marginM = unknown;
        };

        //! Opens an offline file for inspection. The file's claims alone cannot authorize an operational use.
        static Result<Ptr> open(const std::filesystem::path&);

        //! Opens the exact bytes independently authenticated by the host for the stated revision, scope and UTC interval.
        //! The host verifies the DQR, signature, contents, dependencies and time uncertainty before calling.
        static Result<Ptr> openVerified(std::string_view authenticatedBytes, Verification);

        //! Releases the immutable data and spatial indices after the last outstanding owner.
        ~GlideLandings();

        //! Lists record metadata for display. A listed field does not imply suitability.
        const std::vector<Field>& fields() const noexcept;

        //! Lists obstacle source records, including geometry with unresolved heights or extents.
        const std::vector<Obstacle>& previewObstacles() const noexcept;

        //! Reports the source identities and rights metadata carried in the package.
        const std::vector<Source>& sources() const noexcept;

        //! Returns the installed authorization identity, empty for an untrusted preview.
        std::string_view revision() const noexcept;

        //! True only inside the independently authorized obstacle interval, exclusive of the end instant.
        bool obstaclesCurrent(std::int64_t utcSeconds) const noexcept;

        //! Bounds every obstacle envelope intersecting a closed WGS84 rectangle, or reports why this is unknown.
        ObstacleBounds obstacles(Bounds, std::int64_t utcSeconds) const noexcept;

        //! Checks a field against separately validated route evidence and the operating profile's limits.
        Assessment assess(std::size_t field, const Criteria&, const Arrival&, std::int64_t utcSeconds) const noexcept;

    private:
        struct Data;

        //! Takes exclusive ownership of validated package data and indices for immutable publication.
        explicit GlideLandings(std::unique_ptr<Data>);

        //! Parses bounded input and builds obstacle and exclusion indices once, on the caller's worker.
        static Result<Ptr> decode(std::string_view, Verification);

        std::unique_ptr<const Data> _data;
    };
}
