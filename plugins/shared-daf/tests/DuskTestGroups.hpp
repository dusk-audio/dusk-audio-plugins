// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
#pragma once

#include <cstdio>
#include <initializer_list>
#include <string>

namespace DuskTests
{
// Both whole-suite and CTest runs use this exact list. Include the count in
// each selector so an added group without a CMake update fails the build gate.
inline bool runGroups(int argc, char** argv, std::initializer_list<void (*)()> groups)
{
    unsigned index = 0;
    for (const auto group : groups)
    {
        ++index;
        if (argc == 1)
            group();
        else if (argc == 2 && argv[1] == "--group=" + std::to_string(index) + "/" + std::to_string(groups.size()))
        {
            group();
            return true;
        }
    }
    if (argc == 1 && groups.size() != 0)
        return true;
    std::fprintf(stderr, "Expected --group=N/%zu with N from 1 to %zu\n", groups.size(), groups.size());
    return false;
}
}
