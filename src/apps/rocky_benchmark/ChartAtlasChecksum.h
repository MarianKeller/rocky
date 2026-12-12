#pragma once

#include <cstdint>
#include <cstddef>

//! Detects accidental payload corruption before the atlas is made visible to the GPU.
inline std::uint64_t chartAtlasChecksum(const void* bytes, std::size_t count)
{
    auto* data = static_cast<const std::uint8_t*>(bytes);
    std::uint64_t value = 14695981039346656037ull;
    for (std::size_t i = 0; i < count; ++i)
        value = (value ^ data[i]) * 1099511628211ull;
    return value;
}
