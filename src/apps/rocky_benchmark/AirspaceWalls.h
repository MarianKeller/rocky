#pragma once

#include <rocky/SRS.h>
#include <vsg/nodes/Group.h>
#include <vsg/io/Path.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

struct AirspaceCue
{
    std::string name, state, floor;
};

struct SyntheticMark
{
    std::string id, name, kind;
    double lon, lat, ground;
    vsg::dvec3 world;
};

//! Replay-thread query taking longitude, latitude, ellipsoidal ground and eye heights, and a discontinuity flag.
using AirspaceQuery = std::function<AirspaceCue(double, double, double, double, bool)>;

struct AirspaceGeometryStats
{
    std::size_t meshes = 0;
    std::size_t retainedBytes = 0;
    std::uint64_t preparationNanoseconds = 0;
};

//! Loads a preprocessed regional overlay for the given geocentric world before the viewer is realized.
//! The scene owns the immutable geometry. Stats account for vertex and index payload shared across frames.
vsg::ref_ptr<vsg::Node> makeAirspaceWalls(const rocky::SRS& world, const std::filesystem::path& path,
    AirspaceQuery& query, std::vector<SyntheticMark>& marks, bool showBaseDistance, const vsg::Paths& paths,
    AirspaceGeometryStats* geometryStats = nullptr);
