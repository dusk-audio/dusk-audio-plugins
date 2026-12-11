// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// DeEsserPresetTest - the user preset reader accepts exactly what the editor
// writes and rejects a damaged file whole, and the parameter table keeps the
// properties the plugin and the editor rely on.

#include "DeEsserPreset.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace
{
int failures = 0;

void check(bool ok, const char* what)
{
    if (!ok)
    {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}

// Under the working directory (the build tree, under ctest); removed at the end.
std::filesystem::path scratchDir()
{
    std::error_code ec;
    const auto dir = std::filesystem::current_path() / "DeEsserPresetTest-scratch";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::string completeBody()
{
    return "name=Bright Vocal\n"
           "threshold=-24.5\n"
           "ess_depth=8\n"
           "ess_freq=5600\n"
           "hi_enabled=0\n"
           "hi_depth=4\n"
           "hi_freq=11000\n"
           "attack=2.5\n";
}

bool readText(const std::filesystem::path& dir, const char* file, const std::string& body, DeUserPreset& out)
{
    const auto path = dir / file;
    {
        std::ofstream f(path, std::ios::binary);
        f << body;
    }
    out = DeUserPreset{};
    out.name = "stem";
    out.path = path.string();
    return deReadUserPresetFile(path, out);
}

void testTable()
{
    for (uint32_t i = 0; i < kParamCount; ++i)
    {
        const DeParam& p = kDeParams[i];
        check(p.min < p.max, "every range is ordered");
        check(p.def >= p.min && p.def <= p.max, "every default lies in its range");
        check(deNormalizeParamValue(i, p.def) == p.def, "every default survives normalisation");
    }
    check(!deIsPresetParam(kParamListenEss) && !deIsPresetParam(kParamListenHi),
          "listen is monitoring, not preset content");
    check(!deIsPresetParam(kParamBypass), "bypass is not preset content");
    for (uint32_t i = 0; i < kParamCount; ++i)
        if (deIsOutputParam(i))
            check(!deIsPresetParam(i), "meters are not preset content");
    // Outputs last: DAF's LV2 preset export closes the port list early when an
    // output parameter comes before an input one.
    bool seenOutput = false, inputAfterOutput = false;
    for (uint32_t i = 0; i < kParamCount; ++i)
    {
        if (deIsOutputParam(i)) seenOutput = true;
        else if (seenOutput) inputAfterOutput = true;
    }
    check(!inputAfterOutput, "every output parameter follows every input parameter");
    check(deNormalizeParamValue(kParamHiEnabled, 0.4f) == 0.0f
          && deNormalizeParamValue(kParamHiEnabled, 0.6f) == 1.0f, "switches snap to 0 or 1");
    check(deNormalizeParamValue(kParamEssFreq, 1.0e9f) == kDeParams[kParamEssFreq].max,
          "values clamp into range");
}

void testReader()
{
    const auto dir = scratchDir();
    DeUserPreset up;

    check(readText(dir, "ok.depreset", completeBody(), up), "a complete file reads");
    check(up.name == "Bright Vocal", "the stored name wins over the file stem");
    check(up.vals[kParamThreshold] == -24.5f && up.vals[kParamEssFreq] == 5600.0f
          && up.vals[kParamHiEnabled] == 0.0f && up.vals[kParamAttack] == 2.5f,
          "values read as written");

    std::string crlf;
    for (char c : completeBody())
    {
        if (c == '\n') crlf += '\r';
        crlf += c;
    }
    check(readText(dir, "crlf.depreset", crlf, up) && up.name == "Bright Vocal" && up.vals[kParamAttack] == 2.5f,
          "a file with CRLF line ends reads the same");

    std::string missing = completeBody();
    missing.erase(missing.find("attack="));
    check(!readText(dir, "missing.depreset", missing, up), "a file missing a setting is rejected");

    check(!readText(dir, "dup.depreset", completeBody() + "ess_depth=3\n", up), "a repeated setting is rejected");
    check(!readText(dir, "junk.depreset",
                    "name=x\nthreshold=-24.5dB\ness_depth=8\ness_freq=5600\nhi_enabled=0\n"
                    "hi_depth=4\nhi_freq=11000\nattack=2.5\n", up),
          "a value with trailing junk is rejected");
    check(!readText(dir, "nan.depreset",
                    "name=x\nthreshold=nan\ness_depth=8\ness_freq=5600\nhi_enabled=0\n"
                    "hi_depth=4\nhi_freq=11000\nattack=2.5\n", up),
          "a non-finite value is rejected");

    DeUserPreset clamped;
    check(readText(dir, "range.depreset",
                   "name=x\nthreshold=-200\ness_depth=8\ness_freq=5600\nhi_enabled=0.7\n"
                   "hi_depth=4\nhi_freq=11000\nattack=2.5\n", clamped)
          && clamped.vals[kParamThreshold] == kDeParams[kParamThreshold].min
          && clamped.vals[kParamHiEnabled] == 1.0f,
          "out-of-range values clamp as the host path does");

    check(readText(dir, "extra.depreset", completeBody() + "listen_ess=1\nfuture_key=3\n", up)
          && up.vals[kParamListenEss] == 0.0f,
          "keys that are not preset content are ignored");

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}
} // namespace

int main()
{
    testTable();
    testReader();
    if (failures == 0)
        std::printf("DeEsserPresetTest: all checks passed\n");
    else
        std::printf("DeEsserPresetTest: %d check(s) FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}
