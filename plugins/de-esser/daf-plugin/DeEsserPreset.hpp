// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
// De-Esser's user preset record and file reader, shared by the editor and its tests.
#pragma once

#include "DeEsserParams.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <utility>

struct DeUserPreset
{
    std::string name, path;
    float vals[kParamCount] = {};
};

inline bool deParsePresetValue(const std::string& line, std::size_t valueStart, uint32_t param, float& out)
{
    std::istringstream field(line.substr(valueStart));
    field.imbue(std::locale::classic());
    double d = 0.0;
    field >> d;
    if (field.fail() || !std::isfinite(d)) return false;
    char trailing = '\0';
    if (field >> trailing) return false;
    // Reject conversion overflow before narrowing; domain clamping stays the
    // same as the host parameter path.
    if (d < -std::numeric_limits<float>::max() || d > std::numeric_limits<float>::max()) return false;
    out = deNormalizeParamValue(param, (float)d);
    return true;
}

// The writer emits every preset parameter. Require all of them, each once,
// before publishing the preset: a missing or corrupt field filled in with a
// default would load a different sound under the saved name.
inline bool deReadUserPresetFile(const std::filesystem::path& path, DeUserPreset& up)
{
    std::ifstream input(path);
    if (!input)
        return false;
    DeUserPreset parsed = up;
    for (uint32_t i = 0; i < kParamCount; ++i) parsed.vals[i] = kDeParams[i].def;
    bool seen[kParamCount] = {};
    bool seenName = false;
    std::string line;
    while (std::getline(input, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        if (key == "name")
        {
            if (seenName) return false;
            seenName = true;
            parsed.name = line.substr(eq + 1);
            continue;
        }
        for (uint32_t i = 0; i < kParamCount; ++i)
            if (deIsPresetParam(i) && key == kDeParams[i].id)
            {
                if (seen[i] || !deParsePresetValue(line, eq + 1, i, parsed.vals[i])) return false;
                seen[i] = true;
                break;
            }
    }
    if (input.bad()) return false;
    for (uint32_t i = 0; i < kParamCount; ++i)
        if (deIsPresetParam(i) && !seen[i]) return false;
    up = std::move(parsed);
    return true;
}
