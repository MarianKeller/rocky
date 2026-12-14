#pragma once

#include <rocky/Utils.h>
#include <filesystem>

namespace rocky_tests
{
    //! Native board tests load staged resources. Local builds use shaders from the checkout being tested.
    inline std::filesystem::path resourceRoot()
    {
        if (const auto root = ROCKY_NAMESPACE::detail::getEnvVar("ROCKY_TEST_RESOURCE_ROOT"))
            return *root;
        return std::filesystem::path(__FILE__).parent_path().parent_path() / "rocky/vsg";
    }
}
