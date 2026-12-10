#pragma once

#include <rocky/SRS.h>
#include <vsg/nodes/Group.h>

#include <filesystem>

//! Loads a preprocessed regional overlay for the given geocentric world before the viewer is realized.
vsg::ref_ptr<vsg::Node> makeAirspaceWalls(const rocky::SRS& world, const std::filesystem::path& path);
