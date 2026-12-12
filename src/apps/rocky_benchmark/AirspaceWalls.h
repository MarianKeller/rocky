#pragma once

#include <rocky/SRS.h>
#include <vsg/nodes/Group.h>

#include <filesystem>
#include <functional>
#include <string>

struct AirspaceCue
{
    std::string name, state;
};

//! Replay-thread query taking longitude, latitude, ellipsoidal ground and eye heights, and a discontinuity flag.
using AirspaceQuery = std::function<AirspaceCue(double, double, double, double, bool)>;

//! Loads a preprocessed regional overlay for the given geocentric world before the viewer is realized.
vsg::ref_ptr<vsg::Node> makeAirspaceWalls(const rocky::SRS& world, const std::filesystem::path& path,
    AirspaceQuery& query);
