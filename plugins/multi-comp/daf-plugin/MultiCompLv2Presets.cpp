// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// Build tool. DAF's manifest supplies the preset names and links to these
// resources. A complete state here would overwrite the host's other controls.
#include "DafPluginInfo.h"
#include "MultiCompProgramPresets.hpp"

#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    std::ofstream out(argv[1]);
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<float>::max_digits10)
        << "@prefix lv2: <http://lv2plug.in/ns/lv2core#> .\n"
           "@prefix pset: <http://lv2plug.in/ns/ext/presets#> .\n";
    for (uint32_t i = 0; i < multicompp::kFactoryPresets.size(); ++i)
    {
        out << "\n<" DAF_PLUGIN_URI "#preset" << std::setfill('0') << std::setw(3) << i + 1 << ">\n";
        const char* separator = "    lv2:port ";
        multicompp::applyFactoryPresetToHostParameters(i, [&](int index, float value) {
            out << separator << "[ lv2:symbol \"";
            multicompp::resolveParameter(index,
                [&](const multicompp::Param& d) { out << d.id; },
                [&](const multicompp::BandParam& d, int band) { out << d.id << '_' << band; });
            out << "\" ; pset:value " << value << " ]";
            separator = ",\n             ";
        });
        out << " .\n";
    }
    out.close();
    return out ? 0 : 1;
}
