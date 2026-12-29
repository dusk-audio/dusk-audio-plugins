#include "MultiCompParams.hpp"
#include "MultiCompProgramPresets.hpp"
#include "DafPluginInfo.h"

#ifndef DAF_PLUGIN_EXTRA_IO
#error "Multi-Comp must advertise its AU mono input/output layout"
#endif

#define MULTICOMP_UI_LOGIC_TEST
#include "MultiCompUI.cpp"
#undef MULTICOMP_UI_LOGIC_TEST

#define MULTICOMP_PLUGIN_LOGIC_TEST
#include "MultiCompPlugin.cpp"
#undef MULTICOMP_PLUGIN_LOGIC_TEST

#define DUSK_IMGUI_WIDGETS_LOGIC_TEST
#include "../core/MultiCompVcaLaw.hpp"
#include "../../shared-daf/ui/DuskImGuiWidgets.hpp"
#undef DUSK_IMGUI_WIDGETS_LOGIC_TEST
#include "../../shared-daf/ui/DuskVuMeterGeometry.hpp"

#include <array>
#include <cctype>
#include <clocale>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using duskaudio::MultiCompDSP;

namespace
{
// DAF prepends { DAF_PLUGIN_NUM_INPUTS, DAF_PLUGIN_NUM_OUTPUTS } to this table,
// so the entries here are the two total-port layouts narrower than the full
// sidechain one. The AU wrapper projects the full layout onto its main bus and
// deduplicates the resulting { 2, 2 } capability.
constexpr uint16_t kAdvertisedExtraIo[][2] = {DAF_PLUGIN_EXTRA_IO};
static_assert(sizeof(kAdvertisedExtraIo) / sizeof(kAdvertisedExtraIo[0]) == 2
              && kAdvertisedExtraIo[0][0] == 2 && kAdvertisedExtraIo[0][1] == 2
              && kAdvertisedExtraIo[1][0] == 1 && kAdvertisedExtraIo[1][1] == 1,
              "Multi-Comp AU extra I/O must advertise matched stereo then mono");
static_assert(DAF_PLUGIN_NUM_INPUTS == 4 && DAF_PLUGIN_NUM_OUTPUTS == 2,
              "the sidechain gate keys off an input count of 4; update it with the port count");

void require(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

int reviewFailureCount = 0;
size_t occurrences(const std::string& text, const char* needle)
{
    size_t n = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n;
    return n;
}

void reviewCheck(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message); ++reviewFailureCount; }
}

void testHostParameterTapers()
{
    const auto& compression = multicompp::kParams[static_cast<size_t>(multicompp::ParamId::VcaRatio)];
    const auto& attack = multicompp::kParams[static_cast<size_t>(multicompp::ParamId::DigitalAttack)];
    const float positions[] = {0.25f, 0.5f, 0.75f};
    // VCA Compression is a plain knob position; the measured VCA compressor law maps
    // it to the applied ratio (probe_compress_law.py: 2.37 / 4.14 / 7.51 :1).
    const float expectedRatio[] = {2.37f, 4.14f, 7.51f};
    const float expectedAttack[] = {4.93f, 49.62f, 191.66f};
    require(!multicompp::hasSkew(compression)
                && multicompp::hostMin(compression) == 0.0f
                && multicompp::hostMax(compression) == 100.0f
                && multicompp::hostToPlain(compression, 50.0f) == 50.0f,
            "VCA Compression is an untapered 0-100 knob position");
    require(multicompp::hostMin(attack) == 0.0f && multicompp::hostMax(attack) == 1.0f,
            "tapered Digital Attack is declared in normalized host space");
    require(std::isinf(duskaudio::vcaLaw::compressRatio(100.0f))
                && duskaudio::vcaLaw::compressRatio(0.0f) == 1.0f
                && std::abs(duskaudio::vcaLaw::compressPosition(4.14f) - 50.0f) < 0.05f,
            "VCA compression law is 1:1 at the start, INF at the stop, and invertible");
    for (size_t i = 0; i < 3; ++i)
    {
        require(std::abs(duskaudio::vcaLaw::compressRatio(positions[i] * 100.0f) - expectedRatio[i]) < 0.011f,
                "VCA Compression follows the measured VCA ratio law at quarter points");
        require(std::abs(multicompp::hostToPlain(attack, positions[i]) - expectedAttack[i]) < 0.011f,
                "Digital Attack follows JUCE skew at quarter points");
    }
    std::puts("host tapers: VCA Compression follows the VCA law, Digital Attack matches JUCE at 0.25/0.5/0.75");
}

void testParameterIntervals()
{
    const multicompp::Param linear = {
        "linear_interval", "Linear Interval", "", 10.0f, 20.0f, 10.0f,
        MultiCompDSP::Parameter::Mode, false, 2.0f, 1.0f};
    require(multicompp::hostToPlain(linear, 13.1f) == 14.0f,
            "linear host-to-plain mapping applies the descriptor interval");
    require(multicompp::plainToHost(linear, 13.1f) == 14.0f,
            "linear plain-to-host mapping applies the descriptor interval");

    const multicompp::Param skewed = {
        "skewed_interval", "Skewed Interval", "", 1.0f, 121.0f, 1.0f,
        MultiCompDSP::Parameter::Mode, false, 5.0f, 0.5f};
    const float expectedHost = std::pow((16.0f - skewed.min) / (skewed.max - skewed.min),
                                        skewed.skew);
    require(std::abs(multicompp::plainToHost(skewed, 14.0f) - expectedHost) < 1.0e-7f,
            "skewed plain-to-host mapping snaps before applying the unchanged taper");
    require(multicompp::hostToPlain(skewed, expectedHost) == 16.0f,
            "skewed host-to-plain mapping snaps after applying the unchanged taper");
    require(std::abs(multicompp::plainToHost(
                         skewed, multicompp::hostToPlain(skewed, expectedHost)) - expectedHost)
                <= 1.5e-8f,
            "symmetric interval snapping preserves the skewed taper round trip");
    std::puts("parameter intervals: applied symmetrically for linear and skewed mappings");
}

void testStrictStateValidationAndRoundTrip()
{
    multicompp::StateValues saved{};
    for (int i = 0; i < multicompp::kTotalParamCount; i = multicompp::nextControlParameter(i))
    {
        saved[static_cast<size_t>(i)] = multicompp::resolveParameter(i,
            [i](const multicompp::Param& d) {
                return d.integer ? (d.def == d.min ? d.max : d.min)
                    : multicompp::hostMin(d) + (multicompp::hostMax(d) - multicompp::hostMin(d))
                        * (0.1f + 0.8f * static_cast<float>((i * 37) % 101) / 100.0f);
            },
            [i](const multicompp::BandParam& d, int) {
                return d.integer ? (d.def == d.min ? d.max : d.min)
                    : multicompp::hostMin(d) + (multicompp::hostMax(d) - multicompp::hostMin(d))
                        * (0.1f + 0.8f * static_cast<float>((i * 29) % 101) / 100.0f);
            });
    }

    const std::string valid = multicompp::encodeState(saved);
    multicompp::StateValues restored{};
    require(multicompp::decodeState(valid, restored), "complete state accepted");
    require(std::memcmp(saved.data(), restored.data(), sizeof(saved)) == 0,
            "state save/restore is bit-identical for every parameter");

    auto rejectedWithoutMutation = [&](std::string invalid, const char* message) {
        multicompp::StateValues before{};
        before.fill(0.1234567f);
        const auto unchanged = before;
        require(!multicompp::decodeState(invalid, before), message);
        require(std::memcmp(before.data(), unchanged.data(), sizeof(before)) == 0,
                "rejected state changes zero parameters");
    };

    auto version2Values = saved;
    for (int i = 0; i < multicompp::kTotalParamCount; i = multicompp::nextControlParameter(i))
        version2Values[static_cast<size_t>(i)] = multicompp::resolveParameter(i,
            [&](const multicompp::Param& d) {
                return multicompp::hostToPlain(d, version2Values[static_cast<size_t>(i)]);
            },
            [&](const multicompp::BandParam& d, int) {
                return multicompp::hostToPlain(d, version2Values[static_cast<size_t>(i)]);
            });
    std::string version2 = multicompp::encodeState(version2Values);
    version2.replace(0, 3, "v=2");
    version2 += ";envelope_curve=0;saturation_mode=0";
    rejectedWithoutMutation(version2, "complete version-2 state rejected");

    // Version 3 carried `vca_ratio` (skew 0.3, host-normalized) and a
    // -38..+12 dB VCA threshold. It must still load, with the ratio converted
    // to the VCA compressor knob position that applies it and the threshold clamped.
    {
        const size_t ratioIndex = static_cast<size_t>(multicompp::ParamId::VcaRatio);
        const size_t thresholdIndex = static_cast<size_t>(multicompp::ParamId::VcaThreshold);
        auto legacyValues = saved;
        legacyValues[ratioIndex] = 0.331491f;   // 4:1 in the old normalized domain
        legacyValues[thresholdIndex] = 5.0f;    // legal in -38..+12, above the new 0 dB ceiling
        std::string version3 = multicompp::encodeState(legacyValues);
        version3.replace(0, 3, "v=3");
        version3.erase(version3.find(";bus_headroom="));
        const size_t key = version3.find("vca_compression=");
        require(key != std::string::npos, "version-4 state names vca_compression");
        version3.replace(key, std::strlen("vca_compression="), "vca_ratio=");
        multicompp::StateValues migrated{};
        require(multicompp::decodeState(version3, migrated), "version-3 VCA state still loads");
        require(std::abs(migrated[ratioIndex] - duskaudio::vcaLaw::compressPosition(4.0f)) < 0.05f,
                "version-3 vca_ratio migrates to the knob position applying the same ratio");
        require(migrated[thresholdIndex] == 0.0f,
                "version-3 vca_threshold above the VCA ceiling clamps to 0 dB");
        // A v3 payload must use its historical key and domain. Accepting the
        // v4 key would silently interpret the old normalized ratio as a new
        // compression-knob position instead of migrating it.
        std::string mixedVersion = version3;
        mixedVersion.replace(mixedVersion.find("vca_ratio="),
                             std::strlen("vca_ratio="), "vca_compression=");
        rejectedWithoutMutation(mixedVersion,
                                "version-3 state rejects the version-4 VCA key");
        // Start from the accepted version-4 state so the legacy key is the only
        // defect: legacyValues carries a threshold above the version-4 ceiling,
        // which would be rejected on its own.
        std::string version4Ratio = valid;
        version4Ratio.replace(version4Ratio.find("vca_compression="), std::strlen("vca_compression="), "vca_ratio=");
        rejectedWithoutMutation(version4Ratio, "a version-4 state naming the legacy vca_ratio key is rejected");

        const auto makeVersion3State = [&](float normalizedRatio, float thresholdDb) {
            auto values = saved;
            values[ratioIndex] = normalizedRatio;
            values[thresholdIndex] = thresholdDb;
            std::string encoded = multicompp::encodeState(values);
            encoded.replace(0, 3, "v=3");
            encoded.erase(encoded.find(";bus_headroom="));
            const size_t ratioKey = encoded.find("vca_compression=");
            require(ratioKey != std::string::npos, "version-4 state names vca_compression");
            encoded.replace(ratioKey, std::strlen("vca_compression="), "vca_ratio=");
            return encoded;
        };

        multicompp::StateValues ratio120Values{};
        const bool ratio120Loaded = multicompp::decodeState(
            makeVersion3State(1.0f, 12.0f), ratio120Values);
        const float ratio120Slope = ratio120Loaded
            ? duskaudio::vcaLaw::compressSlope(ratio120Values[ratioIndex]) : 0.0f;

        multicompp::StateValues lowerEndpointValues{};
        const bool lowerEndpointsLoaded = multicompp::decodeState(
            makeVersion3State(0.0f, -38.0f), lowerEndpointValues);
        const bool validEndpointsPreserved = ratio120Loaded && lowerEndpointsLoaded
            && ratio120Values[thresholdIndex] == 0.0f
            && lowerEndpointValues[ratioIndex] == 0.0f
            && lowerEndpointValues[thresholdIndex] == -38.0f;

        multicompp::StateValues invalidRatioDestination{};
        invalidRatioDestination.fill(0.1234567f);
        const auto invalidRatioBefore = invalidRatioDestination;
        const bool invalidRatioRejected = !multicompp::decodeState(
            makeVersion3State(-0.01f, -20.0f), invalidRatioDestination)
            && std::memcmp(invalidRatioDestination.data(), invalidRatioBefore.data(),
                           sizeof(invalidRatioDestination)) == 0;

        multicompp::StateValues invalidThresholdDestination{};
        invalidThresholdDestination.fill(0.1234567f);
        const auto invalidThresholdBefore = invalidThresholdDestination;
        const bool invalidThresholdRejected = !multicompp::decodeState(
            makeVersion3State(0.5f, 12.01f), invalidThresholdDestination)
            && std::memcmp(invalidThresholdDestination.data(), invalidThresholdBefore.data(),
                           sizeof(invalidThresholdDestination)) == 0;

        std::printf("version-3 VCA edges: 120:1 slope %.8f (expected %.8f); "
                    "valid endpoints %s; invalid ratio %s; invalid threshold %s\n",
                    static_cast<double>(ratio120Slope), 1.0 / 120.0,
                    validEndpointsPreserved ? "loaded" : "rejected",
                    invalidRatioRejected ? "rejected" : "accepted",
                    invalidThresholdRejected ? "rejected" : "accepted");
        require(ratio120Loaded && std::abs(ratio120Slope - 1.0f / 120.0f) < 1.0e-6f
                    && validEndpointsPreserved && invalidRatioRejected
                    && invalidThresholdRejected,
                "version-3 VCA migration preserves 120:1 and rejects values outside the historical ranges");
    }

    auto fractionalInteger = saved;
    fractionalInteger[static_cast<size_t>(multicompp::ParamId::Mode)] = 0.6f;
    rejectedWithoutMutation(multicompp::encodeState(fractionalInteger),
                            "fractional integer state rejected");

    std::string malformed = valid;
    const size_t ratio = malformed.find(";digital_ratio=");
    const size_t ratioEnd = malformed.find(';', ratio + 1);
    malformed.replace(ratio + std::strlen(";digital_ratio="),
                      ratioEnd - ratio - std::strlen(";digital_ratio="), "garbage");
    rejectedWithoutMutation(malformed, "malformed state rejected");

    std::string truncated = valid;
    truncated.erase(truncated.rfind(';'));
    rejectedWithoutMutation(truncated, "truncated state rejected");

    const size_t mix = valid.find(";mix=");
    const size_t mixEnd = valid.find(';', mix + 1);
    rejectedWithoutMutation(valid + valid.substr(mix, mixEnd - mix), "duplicate state key rejected");
    rejectedWithoutMutation(valid + ";unknown=0", "unknown state key rejected");
    std::puts("state validation: v2/fractional integer/malformed/truncated/duplicate/unknown rejected atomically; round-trip exact");
}

void testFactoryPresetOwnership()
{
    using ParamId = multicompp::ParamId;
    struct PresetOwnership
    {
        std::array<ParamId, 13> parameters;
        size_t parameterCount;
        bool ownsBandParameters;
    };
    const std::array<PresetOwnership, 8> expectedOwnership = {{
        {{ParamId::Mode, ParamId::Mix, ParamId::SidechainHP, ParamId::AutoMakeup,
          ParamId::OptoPeakReduction, ParamId::OptoGain, ParamId::OptoLimit}, 7, false},
        {{ParamId::Mode, ParamId::Mix, ParamId::SidechainHP, ParamId::AutoMakeup,
          ParamId::FetInput, ParamId::FetOutput, ParamId::FetAttack, ParamId::FetRelease,
          ParamId::FetRatio, ParamId::FetCurve, ParamId::FetTransient, ParamId::FetThreshold},
         12, false},
        {{ParamId::Mode, ParamId::Mix, ParamId::SidechainHP, ParamId::AutoMakeup,
          ParamId::VcaThreshold, ParamId::VcaRatio, ParamId::VcaAttack, ParamId::VcaRelease,
          ParamId::VcaOutput, ParamId::VcaOverEasy, ParamId::VcaClassicDetector}, 11, false},
        {{ParamId::Mode, ParamId::Mix, ParamId::SidechainHP, ParamId::AutoMakeup,
          ParamId::BusThreshold, ParamId::BusRatio, ParamId::BusAttack, ParamId::BusRelease,
          ParamId::BusMakeup, ParamId::BusMix, ParamId::BusHeadroom, ParamId::BusFadeRate, ParamId::BusFade}, 13, false},
        {{ParamId::Mode, ParamId::Mix, ParamId::SidechainHP, ParamId::AutoMakeup,
          ParamId::FetInput, ParamId::FetOutput, ParamId::FetAttack, ParamId::FetRelease,
          ParamId::FetBlueRatio, ParamId::FetBlueScFilter, ParamId::FetBlueHeadroom},
         11, false},
        {{ParamId::Mode, ParamId::Mix, ParamId::SidechainHP, ParamId::AutoMakeup,
          ParamId::StudioVcaThreshold, ParamId::StudioVcaRatio, ParamId::StudioVcaAttack,
          ParamId::StudioVcaRelease, ParamId::StudioVcaOutput, ParamId::StudioVcaInput,
          ParamId::StudioVcaAutoRelease}, 11, false},
        {{ParamId::Mode, ParamId::Mix, ParamId::SidechainHP, ParamId::AutoMakeup,
          ParamId::DigitalThreshold, ParamId::DigitalRatio, ParamId::DigitalKnee,
          ParamId::DigitalAttack, ParamId::DigitalRelease, ParamId::DigitalLookahead,
          ParamId::DigitalMix, ParamId::DigitalOutput, ParamId::DigitalAdaptive}, 13, false},
        {{ParamId::Mode, ParamId::Mix, ParamId::SidechainHP, ParamId::AutoMakeup,
          ParamId::Crossover1, ParamId::Crossover2, ParamId::Crossover3,
          ParamId::MbMix, ParamId::MbOutput}, 9, true},
    }};

    auto verifyPreset = [&expectedOwnership](const duskaudio::MultiCompPreset& preset) {
        std::array<float, multicompp::kTotalParamCount> values{};
        std::array<bool, multicompp::kTotalParamCount> owned{};
        values.fill(-123.0f);
        multicompp::forEachPresetParam(preset,
            [&](multicompp::CoreParameter parameter, float value) {
                const int index = multicompp::coreParamIndex(parameter);
                require(index >= 0, "preset-owned core parameter remains host-visible");
                values[static_cast<size_t>(index)] = value;
                owned[static_cast<size_t>(index)] = true;
            },
            [&](int band, int field, float value) {
                const size_t index = static_cast<size_t>(multicompp::kBandBase + band * 8 + field);
                values[index] = value;
                owned[index] = true;
            });

        auto expect = [&](multicompp::ParamId id, float expected, const char* message) {
            const size_t index = static_cast<size_t>(id);
            require(owned[index], "factory preset applies every owned parameter");
            require(values[index] == expected, message);
        };
        auto descriptorDefault = [](multicompp::ParamId id) {
            return multicompp::kParams[static_cast<size_t>(id)].def;
        };

        expect(multicompp::ParamId::Mode, static_cast<float>(preset.mode),
               "factory preset applies Mode");
        expect(multicompp::ParamId::Mix, preset.mix, "factory preset applies Mix");
        expect(multicompp::ParamId::SidechainHP, preset.sidechainHP,
               "factory preset applies Sidechain HP");
        expect(multicompp::ParamId::AutoMakeup, preset.autoMakeup ? 1.0f : 0.0f,
               "factory preset applies Auto Makeup");

        switch (preset.mode)
        {
            case 0:
                expect(multicompp::ParamId::OptoPeakReduction, preset.peakReduction,
                       "Opto preset applies Peak Reduction");
                expect(multicompp::ParamId::OptoGain, duskaudio::optoGainDbToKnob(preset.makeup),
                       "Opto preset applies Gain");
                expect(multicompp::ParamId::OptoLimit, preset.limitMode ? 1.0f : 0.0f,
                       "Opto preset applies Limit");
                break;
            case 4:
                expect(multicompp::ParamId::FetInput, -preset.threshold,
                       "FET BLUE preset applies Input");
                expect(multicompp::ParamId::FetOutput, preset.makeup,
                       "FET BLUE preset applies Output");
                expect(multicompp::ParamId::FetAttack, preset.attack,
                       "FET BLUE preset applies Attack");
                expect(multicompp::ParamId::FetRelease, preset.release,
                       "FET BLUE preset applies Release");
                expect(multicompp::ParamId::FetBlueRatio, static_cast<float>(preset.fetRatio),
                       "FET BLUE preset applies its Ratio");
                expect(multicompp::ParamId::FetBlueScFilter, 0.0f,
                       "FET BLUE preset resets SC Filter to the reference's default");
                expect(multicompp::ParamId::FetBlueHeadroom, 3.0f,
                       "FET BLUE preset resets Headroom to the reference's default");
                break;
            case 1:
                expect(multicompp::ParamId::FetInput, -preset.threshold,
                       "FET preset applies Input");
                expect(multicompp::ParamId::FetOutput, preset.makeup,
                       "FET preset applies Output");
                expect(multicompp::ParamId::FetAttack, preset.attack,
                       "FET preset applies Attack");
                expect(multicompp::ParamId::FetRelease, preset.release,
                       "FET preset applies Release");
                expect(multicompp::ParamId::FetRatio, static_cast<float>(preset.fetRatio),
                       "FET preset applies Ratio");
                expect(multicompp::ParamId::FetCurve,
                       descriptorDefault(multicompp::ParamId::FetCurve),
                       "FET preset resets Curve to its descriptor default");
                expect(multicompp::ParamId::FetTransient,
                       descriptorDefault(multicompp::ParamId::FetTransient),
                       "FET preset resets Transient to its descriptor default");
                expect(multicompp::ParamId::FetThreshold,
                       descriptorDefault(multicompp::ParamId::FetThreshold),
                       "FET preset resets Threshold to its descriptor default");
                break;
            case 2:
                expect(multicompp::ParamId::VcaThreshold, preset.threshold,
                       "VCA preset applies Threshold");
                expect(multicompp::ParamId::VcaRatio,
                       duskaudio::vcaLaw::compressPosition(preset.ratio),
                       "VCA preset applies Ratio as a VCA knob position");
                expect(multicompp::ParamId::VcaAttack, preset.attack,
                       "VCA preset applies Attack");
                expect(multicompp::ParamId::VcaRelease, preset.release,
                       "VCA preset applies Release");
                expect(multicompp::ParamId::VcaOutput, preset.makeup,
                       "VCA preset applies Output");
                expect(multicompp::ParamId::VcaOverEasy, preset.vcaOverEasy,
                       "VCA preset applies Over Easy");
                expect(multicompp::ParamId::VcaClassicDetector,
                       descriptorDefault(multicompp::ParamId::VcaClassicDetector),
                       "VCA preset resets Detector to its descriptor default");
                break;
            case 3:
                expect(multicompp::ParamId::BusThreshold, preset.threshold,
                       "Bus preset applies Threshold");
                expect(multicompp::ParamId::BusRatio,
                       static_cast<float>(preset.ratio <= 2.0f ? 0 : preset.ratio <= 4.0f ? 1 : 2),
                       "Bus preset applies Ratio");
                expect(multicompp::ParamId::BusAttack, static_cast<float>(preset.busAttack),
                       "Bus preset applies Attack");
                expect(multicompp::ParamId::BusRelease, static_cast<float>(preset.busRelease),
                       "Bus preset applies Release");
                expect(multicompp::ParamId::BusMakeup, preset.makeup,
                       "Bus preset applies Makeup");
                expect(multicompp::ParamId::BusMix, preset.mix,
                       "Bus preset applies local Mix");
                break;
            case 5:
                expect(multicompp::ParamId::StudioVcaThreshold, preset.threshold,
                       "Studio VCA preset applies Threshold");
                expect(multicompp::ParamId::StudioVcaRatio, preset.ratio,
                       "Studio VCA preset applies Ratio");
                expect(multicompp::ParamId::StudioVcaAttack, preset.attack,
                       "Studio VCA preset applies Attack");
                expect(multicompp::ParamId::StudioVcaRelease, preset.release,
                       "Studio VCA preset applies Release");
                expect(multicompp::ParamId::StudioVcaOutput, preset.makeup,
                       "Studio VCA preset applies Output");
                break;
            case 6:
                expect(multicompp::ParamId::DigitalThreshold, preset.threshold,
                       "Digital preset applies Threshold");
                expect(multicompp::ParamId::DigitalRatio, preset.ratio,
                       "Digital preset applies Ratio");
                expect(multicompp::ParamId::DigitalKnee,
                       descriptorDefault(multicompp::ParamId::DigitalKnee),
                       "Digital preset resets Knee to its descriptor default");
                expect(multicompp::ParamId::DigitalAttack, preset.attack,
                       "Digital preset applies Attack");
                expect(multicompp::ParamId::DigitalRelease, preset.release,
                       "Digital preset applies Release");
                expect(multicompp::ParamId::DigitalLookahead,
                       descriptorDefault(multicompp::ParamId::DigitalLookahead),
                       "Digital preset resets local Lookahead to its descriptor default");
                expect(multicompp::ParamId::DigitalMix,
                       descriptorDefault(multicompp::ParamId::DigitalMix),
                       "Digital preset resets local Mix to its descriptor default");
                expect(multicompp::ParamId::DigitalOutput, preset.makeup,
                       "Digital preset applies Output");
                expect(multicompp::ParamId::DigitalAdaptive,
                       descriptorDefault(multicompp::ParamId::DigitalAdaptive),
                       "Digital preset resets Adaptive Release to its descriptor default");
                break;
            case 7:
                expect(multicompp::ParamId::Crossover1,
                       descriptorDefault(multicompp::ParamId::Crossover1),
                       "Multiband preset resets Crossover 1 to its descriptor default");
                expect(multicompp::ParamId::Crossover2,
                       descriptorDefault(multicompp::ParamId::Crossover2),
                       "Multiband preset resets Crossover 2 to its descriptor default");
                expect(multicompp::ParamId::Crossover3,
                       descriptorDefault(multicompp::ParamId::Crossover3),
                       "Multiband preset resets Crossover 3 to its descriptor default");
                expect(multicompp::ParamId::MbMix,
                       descriptorDefault(multicompp::ParamId::MbMix),
                       "Multiband preset resets Mix to its descriptor default");
                expect(multicompp::ParamId::MbOutput,
                       descriptorDefault(multicompp::ParamId::MbOutput),
                       "Multiband preset resets Output to its descriptor default");
                for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
                    for (int field = 0; field < 8; ++field)
                    {
                        const size_t index = static_cast<size_t>(
                            multicompp::kBandBase + band * 8 + field);
                        require(owned[index], "Multiband preset applies every band parameter");
                        require(values[index] == multicompp::bandParam(field, band).def,
                                "Multiband preset resets band parameter to its descriptor default");
                    }
                break;
            default:
                break;
        }

        require(preset.mode >= 0 && static_cast<size_t>(preset.mode) < expectedOwnership.size(),
                "factory preset mode has an ownership table entry");
        std::array<bool, multicompp::kTotalParamCount> expected{};
        const auto& modeOwnership = expectedOwnership[static_cast<size_t>(preset.mode)];
        for (size_t i = 0; i < modeOwnership.parameterCount; ++i)
            expected[static_cast<size_t>(modeOwnership.parameters[i])] = true;
        if (modeOwnership.ownsBandParameters)
            for (int i = multicompp::kBandBase; i < multicompp::kMeterMaster; ++i)
                expected[static_cast<size_t>(i)] = true;
        require(owned == expected,
                "factory preset owns exactly the common and active-mode parameters");
    };

    for (const auto& preset : multicompp::kFactoryPresets)
        verifyPreset(preset);

    auto syntheticDigital = multicompp::kFactoryPresets.front();
    syntheticDigital.mode = 6;
    verifyPreset(syntheticDigital);
    auto syntheticMultiband = multicompp::kFactoryPresets.front();
    syntheticMultiband.mode = 7;
    verifyPreset(syntheticMultiband);

    require(multicompp::coreParamIndex(MultiCompDSP::Parameter::EnvelopeCurve) < 0
                && multicompp::coreParamIndex(MultiCompDSP::Parameter::SaturationMode) < 0,
            "JUCE-inert controls are absent from the DAF parameter table");
    std::puts("factory preset ownership: every active-mode control applied; machine/global controls untouched");
}

// Factory presets are starting points: on a track of the kind each one is for, peaking at -10 dBFS (the level the manual's
// recipes name), a preset neither buries nor blasts it, and where the manual states a depth it loads near that depth.
// The FET presets' OUTPUT positions had been copied as if they were decibels, and lost up to 34 dB here; the BUS
// presets' thresholds came from another scale, and held 11 and 23 dB of reduction.
void testFactoryPresetsSuitTheirProgramme()
{
    enum Programme { Voice, Drums, Bass, Guitar, FullMix };
    constexpr double kTau = 6.283185307179586476925, kRate = 48000.0;
    constexpr size_t kSamples = 750 * 256, kSettled = 188 * 256;   // 4 s, the first of them left out
    const auto programme = [&](Programme kind) {
        std::vector<double> x(kSamples);
        const auto harmonics = [&](double f, double t, int count, double tilt) {
            double sum = 0.0;
            for (int h = 1; h <= count; ++h) sum += std::sin(kTau * f * h * t + 0.7 * h) / std::pow(h, tilt);
            return sum;
        };
        const auto note = [](double t, double decay) { return std::min(1.0, t / 0.004) * std::exp(-t / decay); };
        const auto normalise = [](std::vector<double>& y, double peak) {
            double top = 0.0;
            for (double v : y) top = std::max(top, std::abs(v));
            for (double& v : y) v *= peak / top;
        };
        if (kind == Voice || kind == FullMix)       // sung syllables on a wandering pitch
        {
            for (size_t i = 0; i < x.size(); ++i)
            {
                const double t = static_cast<double>(i) / kRate;
                const double syllable = std::pow(0.5 - 0.5 * std::cos(kTau * 2.5 * t), 0.7) * (0.6 + 0.4 * std::sin(kTau * 0.4 * t));
                x[i] = syllable * harmonics(220.0, t + 0.0004 * std::sin(kTau * 5.0 * t), 11, 1.2);
            }
            normalise(x, 0.5);   // under the drums and the bass of the mix
        }
        if (kind == Drums || kind == FullMix)       // kick, snare and a room behind them
        {
            std::uint32_t seed = 7;
            double room = 0.0;
            for (size_t i = 0; i < x.size(); ++i)
            {
                const double t = static_cast<double>(i) / kRate, kick = std::fmod(t, 0.5), snare = std::fmod(t + 0.25, 0.5);
                seed = seed * 1664525u + 1013904223u;
                const double noise = static_cast<double>(seed >> 8) / 8388608.0 - 1.0;
                room += 0.25 * (noise - room);
                x[i] += std::exp(-kick / 0.09) * std::sin(kTau * (50.0 * kick + 2.0 * (1.0 - std::exp(-kick / 0.02))))
                      + 0.6 * std::exp(-snare / 0.05) * (0.7 * noise + std::sin(kTau * 190.0 * snare)) + 0.1 * room;
            }
        }
        if (kind == Bass || kind == FullMix)        // a plucked line
            for (size_t i = 0; i < x.size(); ++i)
            {
                const double t = static_cast<double>(i) / kRate, at = std::fmod(t, 0.375);
                const double f = 55.0 * std::pow(2.0, (static_cast<int>(t / 0.375) % 4) * 2.5 / 12.0);
                x[i] += (kind == FullMix ? 0.5 : 1.0) * note(at, 0.35) * harmonics(f, at, 6, 1.0);
            }
        if (kind == Guitar)                         // muted chords in sixteenths
            for (size_t i = 0; i < x.size(); ++i)
            {
                const double t = static_cast<double>(i) / kRate, at = std::fmod(t, 0.125);
                const double accent = static_cast<int>(t / 0.125) % 3 == 0 ? 1.0 : 0.5;
                for (double f : {164.8, 246.9, 329.6, 415.3}) x[i] += accent * note(at, 0.06) * harmonics(f, at, 6, 1.2);
            }
        normalise(x, std::pow(10.0, -10.0 / 20.0));
        return std::vector<float>(x.begin(), x.end());
    };
    // `shallow` to `deep`: the reduction the manual gives as the preset's aim (dB, averaged over the programme).
    struct Use { const char* name; Programme kind; double shallow = 0.0, deep = 100.0; };
    constexpr std::array<Use, 13> uses{{{"Smooth Opto Vocal", Voice}, {"Vocal Presence", Voice}, {"Modern Pop Control", Voice},
        {"Classic Drum Glue", Drums, 1.0, 4.0}, {"Room Nuke (FET All)", Drums}, {"Snare Snap", Drums},
        {"Rock Bass Anchor", Bass, 4.0, 8.0}, {"Vintage Pinned Bass", Bass}, {"Acoustic Strum Tamer", Guitar},
        {"Funk Rhythm Guitar", Guitar}, {"Console-Style Glue", FullMix, 1.0, 3.0}, {"Gentle Master", FullMix, 1.0, 5.0},
        {"EDM Pump (115-130 BPM)", FullMix}}};
    static_assert(uses.size() == duskaudio::kMultiCompPresets.size(), "every factory preset has its programme");
    int unfit = 0;
    for (size_t p = 0; p < uses.size(); ++p)
    {
        const auto& preset = duskaudio::kMultiCompPresets[p];
        require(std::strcmp(preset.name, uses[p].name) == 0, "the programmes follow the preset list");
        const std::vector<float> in = programme(uses[p].kind);
        // Without Auto Makeup, which would level any preset: its own output control has to fit too, for whoever turns
        // Auto Makeup off or takes an external key.
        for (const bool autoMakeup : {false, true})
        {
            if (autoMakeup && !preset.autoMakeup) continue;
            auto dsp = std::make_unique<MultiCompDSP>();
            multicompp::forEachPresetParam(preset,
                [&](multicompp::CoreParameter parameter, float value) { dsp->setParameter(parameter, value); },
                [&](int band, int field, float value) { dsp->setMultibandParameter(band, static_cast<MultiCompDSP::MultibandParameter>(field), value); });
            dsp->setParameter(multicompp::CoreParameter::AutoMakeup, autoMakeup ? 1.0f : 0.0f);
            dsp->prepare(kRate, 256);
            double before = 0.0, after = 0.0, reduction = 0.0;
            for (size_t at = 0; at + 256 <= in.size(); at += 256)
            {
                std::array<float, 256> left{}, right{};
                const float* from[] = {in.data() + at, in.data() + at};
                float* to[] = {left.data(), right.data()};
                dsp->processBlock(from, to, 2, 256);
                if (at < kSettled) continue;
                reduction -= dsp->getGainReduction() * 256.0 / static_cast<double>(kSamples - kSettled);
                for (size_t i = 0; i < 256; ++i)
                {
                    before += static_cast<double>(in[at + i]) * in[at + i];
                    after += static_cast<double>(left[i]) * left[i];
                }
            }
            const double level = 10.0 * std::log10(after / before);
            const bool fits = std::abs(level) < 6.0 && reduction >= uses[p].shallow && reduction <= uses[p].deep;
            std::printf("%-24s%s level %+5.1f dB, reduction %4.1f dB%s\n", preset.name, autoMakeup ? " Auto Makeup" : "            ",
                        level, reduction, fits ? "" : "  <-- UNFIT");
            if (!fits) ++unfit;
        }
    }
    require(unfit == 0, "every factory preset loads near its programme's level and at the depth the manual gives it");
}

void testHostProgramChangeAppliesBandParameters()
{
    auto multibandProgram = multicompp::kFactoryPresets.front();
    multibandProgram.mode = 7;
    std::array<float, multicompp::kTotalParamCount> hostValues{};
    hostValues.fill(-123.0f);

    auto setHostParameter = [&](int parameterIndex, float hostValue) {
        const bool validIndex = multicompp::isControlParameter(parameterIndex);
        require(validIndex, "host program change emits an in-range parameter index");
        if (validIndex)
            hostValues[static_cast<size_t>(parameterIndex)] = hostValue;
    };
    multicompp::applyPresetToHostParameters(multibandProgram, setHostParameter);

    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
        for (int field = 0; field < 8; ++field)
        {
            const int parameterIndex = multicompp::kBandBase + band * 8 + field;
            const auto descriptor = multicompp::bandParam(field, band);
            require(hostValues[static_cast<size_t>(parameterIndex)]
                        == multicompp::plainToHost(descriptor, descriptor.def),
                    "host program change applies every Multiband parameter in host space");
        }
    std::puts("host program change: every Multiband parameter applied in host space");
}

void testFractionalEnumUiAndDspAgreement()
{
    for (const float hostValue : {0.4f, 0.6f, 1.4f, 1.6f, 6.6f})
    {
        const auto& mode = multicompp::kParams[static_cast<size_t>(multicompp::ParamId::Mode)];
        const int dspIndex = static_cast<int>(multicompp::snapHostValue(mode, hostValue));
        const int uiIndex = multicompp::ui_detail::choiceIndex(hostValue, 8);
        require(uiIndex == dspIndex,
                "fractional enum host values select the same UI and DSP index");
    }
    std::puts("fractional enum automation: UI and DSP select the same rounded index");
}

void testEditorMirrorSeedsFromCurrentPluginState()
{
    multicompp::StateValues mirror{};
    for (int i = 0; i < multicompp::kTotalParamCount; i = multicompp::nextControlParameter(i))
        mirror[static_cast<size_t>(i)] = multicompp::resolveParameter(i,
            [](const multicompp::Param& d) { return multicompp::hostDefault(d); },
            [](const multicompp::BandParam& d, int) { return multicompp::hostDefault(d); });
    auto pluginValues = mirror;
    const auto mode = static_cast<uint32_t>(multicompp::ParamId::Mode);
    const auto fetInput = static_cast<uint32_t>(multicompp::ParamId::FetInput);
    pluginValues[mode] = 1.0f;
    pluginValues[fetInput] = 17.25f;
    multicompp::ui_detail::refreshParameterMirror(mirror,
        [&pluginValues](uint32_t index) { return pluginValues[index]; },
        static_cast<uint32_t>(multicompp::kMeterMaster));
    require(mirror[mode] == 1.0f && mirror[fetInput] == 17.25f,
            "a newly opened editor seeds its mirror from the live plugin state");
    std::puts("editor mirror seed: pre-open FET host state adopted on the first frame");
}

void testCrossoverMirrorRefreshesEveryPluginChangedValue()
{
    multicompp::StateValues values{};
    for (int i = 0; i < multicompp::kTotalParamCount; i = multicompp::nextControlParameter(i))
        values[static_cast<size_t>(i)] = multicompp::resolveParameter(i,
            [](const multicompp::Param& d) { return multicompp::hostDefault(d); },
            [](const multicompp::BandParam& d, int) { return multicompp::hostDefault(d); });
    const auto x1 = static_cast<uint32_t>(multicompp::ParamId::Crossover1);
    const auto x2 = static_cast<uint32_t>(multicompp::ParamId::Crossover2);
    const auto x3 = static_cast<uint32_t>(multicompp::ParamId::Crossover3);
    values[x1] = multicompp::plainToHost(multicompp::kParams[x1], 500.0f);
    values[x2] = multicompp::plainToHost(multicompp::kParams[x2], 300.0f);
    values[x3] = multicompp::plainToHost(multicompp::kParams[x3], 2000.0f);
    const auto staleValues = values;
    auto pluginValues = values;
    pluginValues[x2] = multicompp::plainToHost(multicompp::kParams[x2], 750.0f);
    multicompp::ui_detail::refreshCrossoverMirror(values,
        [&pluginValues](uint32_t index) { return pluginValues[index]; });
    const float staleX2 = multicompp::hostToPlain(multicompp::kParams[x2], staleValues[x2]);
    const float mirroredX2 = multicompp::hostToPlain(multicompp::kParams[x2], values[x2]);
    values[x2] = multicompp::plainToHost(multicompp::kParams[x2], 5000.0f);
    values[x3] = multicompp::plainToHost(multicompp::kParams[x3], 2000.0f);
    pluginValues = values;
    pluginValues[x3] = multicompp::plainToHost(multicompp::kParams[x3], 7500.0f);
    multicompp::ui_detail::refreshCrossoverMirror(values,
        [&pluginValues](uint32_t index) { return pluginValues[index]; });
    const float mirroredX3 = multicompp::hostToPlain(multicompp::kParams[x3], values[x3]);
    std::printf("ordered crossover mirror: stale X2 %.0f Hz; refreshed X2 %.0f Hz; sibling X3 %.0f Hz\n",
                staleX2, mirroredX2, mirroredX3);
    reviewCheck(values[x1] == pluginValues[x1]
                    && values[x2] == pluginValues[x2]
                    && values[x3] == pluginValues[x3],
                "UI mirror refreshes the plugin's full ordered crossover set");
    reviewCheck(mirroredX2 == 750.0f && mirroredX3 == 7500.0f,
                "crossover handles and readouts use the refreshed plugin values");

    // Mid-drag: the plugin still reports the pre-edit value for the handle the
    // user is holding, because only the AU wrapper writes a UI parameter change
    // through synchronously. That handle must keep the value the mouse just set
    // while its neighbours still adopt the DSP's ordering.
    values[x2] = multicompp::plainToHost(multicompp::kParams[x2], 900.0f);
    const float draggedHost = values[x2];
    pluginValues = values;
    pluginValues[x2] = multicompp::plainToHost(multicompp::kParams[x2], 750.0f);
    pluginValues[x3] = multicompp::plainToHost(multicompp::kParams[x3], 9000.0f);
    multicompp::ui_detail::refreshCrossoverMirror(values,
        [&pluginValues](uint32_t index) { return pluginValues[index]; }, x2);
    const float heldX2 = multicompp::hostToPlain(multicompp::kParams[x2], values[x2]);
    const float siblingX3 = multicompp::hostToPlain(multicompp::kParams[x3], values[x3]);
    std::printf("mid-drag mirror: held X2 %.0f Hz (plugin still says 750); sibling X3 %.0f Hz\n",
                heldX2, siblingX3);
    reviewCheck(values[x2] == draggedHost,
                "the crossover under an active drag keeps the value the mouse set");
    reviewCheck(siblingX3 == 9000.0f,
                "crossovers not being dragged still follow the plugin's ordering");
}

std::string readSiblingSource(const char* filename)
{
    std::string sourcePath = __FILE__;
    std::replace(sourcePath.begin(), sourcePath.end(), '\\', '/');
    const size_t slash = sourcePath.rfind('/');
    require(slash != std::string::npos, "plugin-layer test source path is recognisable");
    sourcePath.replace(slash + 1, std::string::npos, filename);
    std::ifstream input(sourcePath);
    require(input.good(), "reviewed source file is available to structural regression");
    std::ostringstream contents;
    contents << input.rdbuf();
    return contents.str();
}

// The parameter store keeps what the host wrote; only the read-back orders the
// three. Sweeping Crossover 1 up and back down must therefore leave Crossover 2
// exactly where it started -- if the ordering were stored, it would not.
void testCrossoverOrderingDoesNotRatchet()
{
    // What the host owns: never rewritten by the ordering.
    const float rawX1Start = 100.0f, rawX2 = 300.0f, rawX3 = 2000.0f;
    const auto atRest = multicompp::plugin_detail::orderedCrossovers(rawX1Start, rawX2, rawX3);
    const auto raised = multicompp::plugin_detail::orderedCrossovers(500.0f, rawX2, rawX3);
    const auto returned = multicompp::plugin_detail::orderedCrossovers(rawX1Start, rawX2, rawX3);
    std::printf("crossover sweep: X2 reads %.0f Hz at rest, %.0f Hz with X1 at 500, %.0f Hz back at 100\n",
                static_cast<double>(atRest[1]), static_cast<double>(raised[1]),
                static_cast<double>(returned[1]));
    reviewCheck(raised[1] > atRest[1],
                "raising Crossover 1 pushes the Crossover 2 the UI displays");
    reviewCheck(returned[1] == atRest[1] && returned[2] == atRest[2],
                "lowering Crossover 1 again returns the displayed neighbours");
}

// One case per layout ioChanged() reports: the DAF_PLUGIN_EXTRA_IO ones and
// DAF_PLUGIN_SIDECHAIN_ON_EXTRA_IO's main layouts plus a mono or stereo
// sidechain. The { 2, 2 } row is the one the output count alone could not
// express: it is stereo, so a channel-count test would have called it
// sidechain-capable and read two elements past the end of the array the host
// supplied. Ports keep their declared positions, so the absent ones read silence.
void testRunGuardsSidechainPortsPerLayout()
{
    float main = 0.1f, silent = 0.0f, sidechain = 0.8f;
    const float* monoInputs[] = {&main};
    const float* stereoInputs[] = {&main, &main};
    const float* fullInputs[] = {&main, &main, &sidechain, &sidechain};
    const float* monoKeyedMonoInputs[] = {&main, &silent, &sidechain, &silent};
    const float* monoKeyedStereoInputs[] = {&main, &silent, &sidechain, &sidechain};
    const float* stereoKeyedMonoInputs[] = {&main, &main, &sidechain, &silent};
    struct Row { const char* name; int inputs, mainChannels; const float* const* ports; int width; };
    const Row rows[] = {{"1-in mono", 1, 1, monoInputs, 0}, {"2-in stereo", 2, 2, stereoInputs, 0},
                        {"4-in stereo + stereo key", 4, 2, fullInputs, 2},
                        {"2-in mono + mono key (Logic mono track)", 2, 1, monoKeyedMonoInputs, 1},
                        {"3-in mono + stereo key", 3, 1, monoKeyedStereoInputs, 2},
                        {"3-in stereo + mono key", 3, 2, stereoKeyedMonoInputs, 1}};
    for (const Row& row : rows)
    {
        const int width = multicompp::plugin_detail::externalSidechainWidth(row.inputs, row.mainChannels, row.ports);
        std::printf("external sidechain armed: %s uses %d sidechain port(s)\n", row.name, width);
        reviewCheck(width == row.width, "each reported layout reads exactly the sidechain ports it has");
    }
}

// The mode row under a host's face mask (multiCompSetHostFaces): the allowed modes' tabs in their usual order, packed
// from the left at the usual pitch, and no tab at all for a single mode. Dusk Studio's channel strips offer Opto, FET
// Black and VCA, its buses Bus alone and its mastering chain Multiband alone.
void testModeRowFollowsHostFaces()
{
    namespace ui = multicompp::ui_detail;
    using Row = ui::ModeRowLayout;
    static_assert(!ui::kEmbeddedUi && ui::kCanvasTop == 0.0f && ui::kWindowHeight == ui::kDesignHeight
                      && DAF_UI_DEFAULT_HEIGHT == 380,
                  "the plug-in's window is the whole canvas");
    static_assert(ui::kAllModeFaces == 0xFFu && ui::allowedModeFaces(0u) == 0xFFu
                      && ui::allowedModeFaces(0xFFFFFF00u) == 0xFFu && ui::allowedModeFaces(0x107u) == 0x07u,
                  "a mask without one of the eight modes allows them all");
    const auto slots = [](uint32_t mask) {
        std::array<int, 8> row{};
        for (int mode = 0; mode < 8; ++mode) row[static_cast<size_t>(mode)] = ui::modeTabSlot(mask, mode);
        return row;
    };
    using Slots = std::array<int, 8>;
    const uint32_t strip = 0x07u, bus = 1u << 3, mastering = 1u << 7;
    reviewCheck(slots(0xFFu) == Slots{{0, 1, 2, 3, 4, 5, 6, 7}} && slots(0u) == slots(0xFFu),
                "every mode allowed: each tab in its own slot, and an empty mask is every mode");
    reviewCheck(slots(strip) == Slots{{0, 1, 2, -1, -1, -1, -1, -1}},
                "Opto, FET Black and VCA allowed: their three tabs from the left, no others");
    reviewCheck(slots(bus) == Slots{{-1, -1, -1, -1, -1, -1, -1, -1}} && slots(mastering) == slots(bus),
                "one mode allowed: no tabs");
    reviewCheck(slots(bus | mastering) == Slots{{-1, -1, -1, 0, -1, -1, -1, 1}}
                    && slots(0xFFu & ~1u) == Slots{{-1, 0, 1, 2, 3, 4, 5, 6}},
                "the allowed tabs close up to the left in mode order");
    reviewCheck(ui::modeTabSlot(0xFFu, -1) == -1 && ui::modeTabSlot(0xFFu, 8) == -1,
                "only the eight modes have tabs");
    reviewCheck(Row::tabX0(0) == Row::tabLeft && Row::tabX0(2) == Row::tabLeft + 2.0f * (Row::tabWidth + Row::tabGap)
                    && Row::tabX0(7) + Row::tabWidth < Row::autoMakeupX0,
                "a slot keeps the row's tab width and gap, and the eighth ends before AUTO MAKEUP");
    std::printf("mode row under a face mask: strip slots %d %d %d, bus tab %d, mastering tab %d\n",
                slots(strip)[0], slots(strip)[1], slots(strip)[2], slots(bus)[3], slots(mastering)[7]);
}

void testQuantisedFineStepFallsBackToRestingPrecision()
{
    const float minValue = 0.0f, maxValue = 1.0f, value = 0.0f;
    const float coordinateStep = 0.0008f * (maxValue - minValue);
    const float adjacent = std::min(maxValue, value + coordinateStep);
    const auto quantisedDisplay = [](float coordinate) {
        return std::round(60.0f + coordinate * 100.0f);
    };
    const float fineStep = std::fabs(quantisedDisplay(adjacent) - quantisedDisplay(value));
    const int decimals = duskdaf::dragDecimalPlaces(fineStep, "%.0f");
    std::printf("quantised tapered fine-step: display delta %.1f, drag decimals %d\n",
                fineStep, decimals);
    reviewCheck(decimals == 0,
                "a quantised fine-step collapse falls back to resting precision");
    reviewCheck(duskdaf::dragDecimalPlaces(0.01f, "%.1f") == 2
                    && duskdaf::dragDecimalPlaces(1.0f, "%.1f") == 1,
                "nonzero fine steps still add precision only when needed");
}

void testOptoSidechainHpUsesPhysicalDragDomain()
{
    const auto parameter = static_cast<uint32_t>(multicompp::ParamId::SidechainHP);
    const auto& descriptor = multicompp::kParams[parameter];
    const float draggedHz = duskdaf::dragKnobCoordinate(
        0.0f, -66.0f, descriptor.min, descriptor.max, false);
    const float draggedHost = multicompp::plainToHost(descriptor, draggedHz);
    const float resultingHz = multicompp::hostToPlain(descriptor, draggedHost);
    const float oldHostDrag = duskdaf::dragKnobCoordinate(
        0.0f, -66.0f, multicompp::hostMin(descriptor),
        multicompp::hostMax(descriptor), false);
    const float oldResultingHz = multicompp::hostToPlain(descriptor, oldHostDrag);

    require(multicompp::ui_detail::optoKnobUsesPlainDomainDrag(parameter)
                && !multicompp::ui_detail::optoKnobUsesPlainDomainDrag(
                    static_cast<uint32_t>(multicompp::ParamId::Mix)),
            "only the tapered Opto SC HP knob opts into physical-domain dragging");
    require(resultingHz == 165.0f && oldResultingHz == 54.0f,
            "a 66-pixel SC HP drag reaches 165 Hz instead of the old 54 Hz");
    std::printf("Opto SC HP drag: 66 px reaches %.0f Hz (old host-domain drag %.0f Hz)\n",
                resultingHz, oldResultingHz);
}

void testShippingUiHasNoDeadCrossoverDescriptor()
{
    const std::string source = readSiblingSource("MultiCompUI.cpp");
    const bool hasDeadDescriptor = source.find("const auto& d = multicompp::kParams[p];")
        != std::string::npos;
    std::printf("shipping UI dead crossover descriptor present: %s\n",
                hasDeadDescriptor ? "yes" : "no");
    reviewCheck(!hasDeadDescriptor, "shipping crossover UI has no unused descriptor variable");
}

void testShippingUiUsesConformingHeaderWithoutUtilityBands()
{
    const std::string source = readSiblingSource("MultiCompUI.cpp");
    const std::string info = readSiblingSource("DafPluginInfo.h");
    auto countText = [&source](const char* text) { return occurrences(source, text); };
    const bool drawsGlobalBand = source.find("drawGlobal(dl);") != std::string::npos;
    const bool drawsSidechainBand = source.find("drawSidechain(dl);") != std::string::npos;
    const bool hasConformingIdentity = source.find("\"MULTI-COMP\"") != std::string::npos
        && source.find("\"MC-2\"") != std::string::npos
        && source.find("\"DUSK AUDIO\"") != std::string::npos;
    const bool hasPresetActions = source.find("##mc_presetprev") != std::string::npos
        && source.find("##mc_presetnext") != std::string::npos
        && source.find("##mc_init") != std::string::npos
        && source.find("##mc_save") != std::string::npos;
    // 1120 x 380, one size for every mode (owner 2026-11-05): the default and the minimum window, where every legend
    // and value meets the readability floor.
    const bool hasCompactDefaultHeight =
        info.find("#define DAF_UI_DEFAULT_WIDTH        1120") != std::string::npos
        && info.find("#define DAF_UI_DEFAULT_HEIGHT       380") != std::string::npos;
    // The brand is the header's alone: no meter face carries it either (owner 2026-11-05).
    const std::string vintageMeter = readSiblingSource("MultiCompVintageMeter.hpp");
    const bool hasSingleHeaderIdentity = countText("\"DUSK AUDIO\"") == 1
        && source.find("\"DUSK\"") == std::string::npos
        && vintageMeter.find("\"DUSK\"") == std::string::npos;
    const bool hasSimplifiedOptoTitle =
        source.find("\"LEVELING AMPLIFIER\"") != std::string::npos
        && source.find("\"OPTICAL LEVELING AMPLIFIER\"") == std::string::npos;
    const bool hasOptoSidechainHp =
        source.find("optoKnob(dl, \"opto_sc_hp\", P_SC_HP") != std::string::npos;
    const bool hasModeButtonRow =
        source.find("##mc_mode_button_%d") != std::string::npos;
    const bool hasModeDropdown = source.find("ImGui::BeginCombo(\"##mc_mode\"")
        != std::string::npos;

    std::printf("header conformity: global=%s sidechain=%s identity=%s actions=%s size1120x380=%s "
                "single-brand=%s opto-title=%s\n",
                drawsGlobalBand ? "drawn" : "removed",
                drawsSidechainBand ? "drawn" : "removed",
                hasConformingIdentity ? "yes" : "no",
                hasPresetActions ? "yes" : "no",
                hasCompactDefaultHeight ? "yes" : "no",
                hasSingleHeaderIdentity ? "yes" : "no",
                hasSimplifiedOptoTitle ? "yes" : "no");
    reviewCheck(!drawsGlobalBand && !drawsSidechainBand,
                "shipping UI omits the visible Global and Sidechain utility bands");
    reviewCheck(hasConformingIdentity && hasPresetActions && hasCompactDefaultHeight,
                "shipping UI follows the MC-2 identity, preset-action, and compact-height contract");
    reviewCheck(hasSingleHeaderIdentity && hasSimplifiedOptoTitle,
                "Dusk Audio appears only in the header and Opto uses the simplified faceplate title");
    reviewCheck(hasOptoSidechainHp,
                "Opto faceplate exposes the existing Sidechain HP parameter");
    reviewCheck(hasModeButtonRow && !hasModeDropdown,
                "all eight compressor modes are exposed as top-row buttons");
}

void testFetFaceplateContract()
{
    const std::string source = readSiblingSource("MultiCompUI.cpp");
    const bool hasBlackFaceIdentity = source.find("\"FET 76\"") != std::string::npos
        && source.find("\"LIMITING AMPLIFIER\"") != std::string::npos;
    const size_t fetStart = source.find("void drawFet(");
    const size_t fetEnd = source.find("void fetKnob(", fetStart);
    const bool reusesOptoMeter = fetStart != std::string::npos
        && fetEnd != std::string::npos
        && source.find("drawOptoMeter(dl,", fetStart) < fetEnd
        && source.find("void drawFetMeter(") == std::string::npos;
    // Multiband meters each band in its own meter. A master meter, drawn at the
    // left edge, would sit under the INPUT ladder.
    const size_t multibandStart = source.find("void drawMultiband(");
    const size_t multibandEnd = source.find("void resetModernFaces(", multibandStart);
    const std::string multiband = multibandStart != std::string::npos && multibandEnd != std::string::npos
        ? source.substr(multibandStart, multibandEnd - multibandStart) : std::string();
    reviewCheck(source.find("\"MASTER GR\"") == source.rfind("\"MASTER GR\"")
                    && multiband.find("drawBandMeter(") != std::string::npos
                    && multiband.find("kMeterMaster") == std::string::npos,
                "Multiband meters each band and draws no master meter");
    const bool hasFiveRatioButtons = source.find("drawFetRatioButtons(dl") != std::string::npos
        && source.find("visualOrder") != std::string::npos
        && source.find("row < 5") != std::string::npos;
    const bool exposesOnlyMixExtension =
        source.find("trimScrewKnob(dl, \"fet_mix\"") != std::string::npos
        && source.find("trimScrewKnob(dl, \"fet_threshold\"") == std::string::npos
        && source.find("trimScrewKnob(dl, \"fet_trans\"") == std::string::npos
        && source.find("drawFetCurveSwitch") == std::string::npos;
    const bool hasConcentricKnobSkirts =
        source.find("AddCircleFilled(center, r * 0.96f") != std::string::npos
        && source.find("center.x - r * 0.13f") == std::string::npos;
    // FET BLUE (mode 4) runs on FET BLACK's face with its own ratio buttons (one or two lit), side-chain filter and
    // Headroom, and no separate meter.
    namespace ud = multicompp::ui_detail;
    const bool blueSharesFace = source.find("case 4: drawFet(dl, true)") != std::string::npos
        && source.find("drawFetBlueRatioButtons(dl") != std::string::npos
        && source.find("\"fet_blue_hr\"") != std::string::npos
        && ud::fetBlueRatioAfterPress(0, 0) == 1 && ud::fetBlueRatioAfterPress(1, 1) == 5
        && ud::fetBlueRatioAfterPress(5, 2) == 3 && ud::fetBlueRatioAfterPress(5, 1) == 1
        && ud::fetBlueRatioAfterPress(4, 3) == 0 && ud::fetBlueRatioAfterPress(3, 0) == 8
        && ud::fetBlueRatioAfterPress(9, 3) == 2 && ud::fetBlueRatioAfterPress(2, 4) == 2;
    const auto attack = static_cast<uint32_t>(multicompp::ParamId::FetAttack);
    const auto release = static_cast<uint32_t>(multicompp::ParamId::FetRelease);
    const auto input = static_cast<uint32_t>(multicompp::ParamId::FetInput);
    const bool timingReadoutUsesDialPosition =
        multicompp::fetTimingDialValue(multicompp::hostMin(
            multicompp::kParams[attack]), attack) == 1.0f
        && multicompp::fetTimingDialValue(multicompp::hostMax(
            multicompp::kParams[attack]), attack) == 7.0f
        && multicompp::fetTimingDialValue(multicompp::hostMin(
            multicompp::kParams[release]), release) == 1.0f
        && multicompp::fetTimingDialValue(multicompp::hostMax(
            multicompp::kParams[release]), release) == 7.0f
        && multicompp::fetTimingHostValue(4.0f, attack) == 0.5f
        && multicompp::fetTimingHostValue(4.0f, release) == 575.0f
        && !multicompp::fetTimingUsesDialReadout(input);
    std::printf("FET faceplate: identity=%s opto-meter=%s ratios=%s mix-only=%s "
                "concentric-knobs=%s blue-face=%s timing-readout=%s\n",
                hasBlackFaceIdentity ? "yes" : "no",
                reusesOptoMeter ? "yes" : "no",
                hasFiveRatioButtons ? "yes" : "no",
                exposesOnlyMixExtension ? "yes" : "no",
                hasConcentricKnobSkirts ? "yes" : "no",
                blueSharesFace ? "yes" : "no",
                timingReadoutUsesDialPosition ? "1-7" : "legacy-ms");
    require(hasBlackFaceIdentity && reusesOptoMeter && hasFiveRatioButtons
                && exposesOnlyMixExtension && hasConcentricKnobSkirts
                && blueSharesFace && timingReadoutUsesDialPosition,
            "vintage FET uses 1-7 timing readouts while preserving its hardware faceplate");
}

void testAuCustomViewUsesComponentBundle()
{
#if defined(__APPLE__)
    const std::string cmake = readSiblingSource("CMakeLists.txt");
    const std::string resolver = readSiblingSource("MultiCompAUComponentBundlePath.mm");
    // Both names merely appearing somewhere in the file is not an association:
    // the source counts as attached only when a single live target_sources()
    // call names the target as its first argument and lists the source as one
    // of its own whitespace-delimited tokens. Comments are ignored twice over:
    // an invocation whose line is commented out is skipped entirely, and a
    // comment inside the argument list is stripped so a commented-out entry
    // does not pass. Exact token comparison keeps a longer filename containing
    // the source name from matching.
    const auto targetSourcesAttaches =
        [](const std::string& text, const std::string& target,
           const std::string& source)
    {
        const std::string command = "target_sources(";
        for (size_t at = text.find(command); at != std::string::npos;
             at = text.find(command, at + 1))
        {
            const size_t lineStart = text.rfind('\n', at) + 1;
            if (text.find('#', lineStart) < at)
                continue;
            std::string arguments;
            size_t end = at + command.size();
            int depth = 1;
            while (end < text.size() && depth > 0)
            {
                const char c = text[end++];
                if (c == '#')
                {
                    while (end < text.size() && text[end] != '\n')
                        ++end;
                    continue;
                }
                if (c == '(')
                    ++depth;
                else if (c == ')' && --depth == 0)
                    break;
                arguments += c;
            }
            if (depth > 0)
                break;
            std::istringstream tokens(arguments);
            std::string token;
            if (!(tokens >> token) || token != target)
                continue;
            while (tokens >> token)
                if (token == source)
                    return true;
        }
        return false;
    };
    const bool resolverIsLinkedIntoAu = targetSourcesAttaches(
        cmake, "multi-comp-2-au", "MultiCompAUComponentBundlePath.mm");
    const bool resolverStaysOffSharedTarget = !targetSourcesAttaches(
        cmake, "multi-comp-2", "MultiCompAUComponentBundlePath.mm");
    const bool commentedCallDoesNotCount = !targetSourcesAttaches(
        "# target_sources(multi-comp-2-au PRIVATE MultiCompAUComponentBundlePath.mm)\n",
        "multi-comp-2-au", "MultiCompAUComponentBundlePath.mm");
    const bool resolverUsesItsOwnImage =
        resolver.find("&setMultiCompAUComponentBundlePath") != std::string::npos
        && resolver.find("DAF_NAMESPACE::d_nextBundlePath = componentBundlePath")
            != std::string::npos;
    require(resolverIsLinkedIntoAu && resolverStaysOffSharedTarget
                && commentedCallDoesNotCount && resolverUsesItsOwnImage,
            "AU custom view bundle is resolved from code inside the component image");
    std::printf("AU Cocoa editor path: component-local resolver linked=%s "
                "au-only=%s ignores-commented=%s source=%s\n",
                resolverIsLinkedIntoAu ? "yes" : "no",
                resolverStaysOffSharedTarget ? "yes" : "no",
                commentedCallDoesNotCount ? "yes" : "no",
                resolverUsesItsOwnImage ? "yes" : "no");
#endif
}

void testHostProgramChangeUpdatesUiMirror()
{
    for (size_t presetIndex = 0; presetIndex < multicompp::kFactoryPresets.size(); ++presetIndex)
    {
        multicompp::StateValues uiValues{};
        for (size_t i = 0; i < uiValues.size(); ++i)
            uiValues[i] = -123.0f + static_cast<float>(i) * 0.01f;
        auto expected = uiValues;
        multicompp::applyPresetToHostParameters(multicompp::kFactoryPresets[presetIndex],
            [&](int parameterIndex, float hostValue)
            {
                expected[static_cast<size_t>(parameterIndex)] = hostValue;
            });

        const int selected = multicompp::ui_detail::loadProgramIntoMirror(
            static_cast<uint32_t>(presetIndex), uiValues);
        require(selected == static_cast<int>(presetIndex),
                "host program change selects the recalled preset in the UI");
        require(uiValues == expected,
                "host program change updates the UI mirror to the applied preset values");
    }
    std::puts("host program change: UI mirror matches every applied factory preset");
}

void testPresetIdentityFollowsPresetOwnership()
{
    const int factoryPreset = 5;
    const auto mode = static_cast<uint32_t>(multicompp::ParamId::Mode);
    const auto bypass = static_cast<uint32_t>(multicompp::ParamId::Bypass);
    const auto oversampling = static_cast<uint32_t>(multicompp::ParamId::Oversampling);
    const auto externalSidechain =
        static_cast<uint32_t>(multicompp::ParamId::ExternalSidechain);

    const bool factoryContract =
        multicompp::ui_detail::selectionOwnsParam(factoryPreset, false, false, mode)
        && !multicompp::ui_detail::selectionOwnsParam(
            factoryPreset, false, false, bypass)
        && !multicompp::ui_detail::selectionOwnsParam(
            factoryPreset, false, false, oversampling)
        && !multicompp::ui_detail::selectionOwnsParam(
            factoryPreset, false, false, externalSidechain);
    const bool userContract =
        multicompp::ui_detail::selectionOwnsParam(-1, true, false, oversampling)
        && !multicompp::ui_detail::selectionOwnsParam(-1, true, false, bypass);
    const bool defaultContract =
        multicompp::ui_detail::selectionOwnsParam(-1, false, true, oversampling)
        && !multicompp::ui_detail::selectionOwnsParam(-1, false, true, bypass);
    const bool customContract =
        !multicompp::ui_detail::selectionOwnsParam(-1, false, false, mode);

    require(factoryContract && userContract && defaultContract && customContract,
            "preset identity clears only when an edit changes state that selection owns");
    std::puts("preset identity: factory machine controls and every bypass preserve selection");
}

void testOptoFaceplateContract()
{
    using Layout = multicompp::ui_detail::OptoFaceplateLayout;
    // OPTO is laid out on the 1120 x 380 canvas (2026-11-05): its faceplate spans the width below the mode row and
    // keeps every control inside it, the dials clear of the meter and the trims.
    require(Layout::left == 0.0f && Layout::right == multicompp::ui_detail::kDesignWidth
                && Layout::top >= multicompp::ui_detail::kFaceAreaTop
                && multicompp::ui_detail::kFaceAreaTop >= multicompp::ui_detail::ModeRowLayout::y1
                && Layout::bottom <= multicompp::ui_detail::kDesignHeight
                && Layout::meterX + Layout::meterW < Layout::peakX - Layout::dialRadius
                && Layout::gainX + Layout::dialRadius < Layout::meterX
                && Layout::peakX + Layout::dialRadius < Layout::trimX - Layout::trimRadius
                && Layout::left + Layout::ear < Layout::switchX && Layout::trimX < Layout::right - Layout::ear,
            "Opto faceplate fills the canvas below the mode row and keeps its controls apart");
    // One canvas for every mode (1120 x 380, owner 2026-11-05). The Digital and Multiband faces stack their title row,
    // meters, knob rows and foot line inside the rack below the mode row (2026-11-06), each knob's name (16) and value
    // (17) clear of the rows next to it: a row's values at least 12 px above the next row's names, where 4 px read as
    // one value-and-name pair.
    {
        using Modern = multicompp::ui_detail::ModernFaceLayout;
        require(multicompp::ui_detail::kDesignWidth == 1120.0f && multicompp::ui_detail::kDesignHeight == 380.0f,
                "every mode shares the 1120 x 380 canvas");
        constexpr float dR = Modern::digitalKnobRadius, mR = Modern::multibandKnobRadius;
        require(Modern::top >= multicompp::ui_detail::kFaceAreaTop && Modern::bottom <= multicompp::ui_detail::kDesignHeight
                    && Modern::top < Modern::titleY && Modern::titleY + 16.0f < Modern::ruleY
                    && Modern::ruleY < Modern::meterTitleY && Modern::meterTitleY + 16.0f < Modern::meterTop
                    && Modern::meterTop < Modern::meterBottom && Modern::meterBottom < Modern::meterReadoutY
                    && Modern::meterReadoutY + 17.0f < Modern::descriptionY
                    && Modern::descriptionY + 13.0f < Modern::bottom
                    && Modern::ruleY < Modern::nameTop(Modern::digitalRow1Y, dR)
                    && Modern::valueTop(Modern::digitalRow1Y, dR) + 17.0f + 12.0f
                           < Modern::nameTop(Modern::digitalRow2Y, dR)
                    && Modern::valueTop(Modern::digitalRow2Y, dR) + 17.0f < Modern::descriptionY
                    && Modern::bandTagRuleY < Modern::nameTop(Modern::multibandRow1Y, mR)
                    && Modern::valueTop(Modern::multibandRow1Y, mR) + 17.0f + 12.0f
                           < Modern::nameTop(Modern::multibandRow2Y, mR)
                    && Modern::valueTop(Modern::multibandRow2Y, mR) + 17.0f < Modern::descriptionY
                    && Modern::enableY1 < Modern::tabY0 && Modern::tabY1 < Modern::bandMeterTop
                    && Modern::bandMeterBottom < Modern::faderBottom && Modern::faderBottom < Modern::bandLegendY
                    && Modern::bandLegendY + 16.0f < Modern::descriptionY
                    && Modern::inputMeterX + Modern::meterW < Modern::vuX0 && Modern::vuX1 < Modern::scHpX
                    && Modern::scHpX < Modern::digitalDividerX
                    && Modern::inputMeterX + Modern::meterW < Modern::bandsX0
                    && Modern::bandsX1 < Modern::multibandDividerX
                    && Modern::digitalColumnX(4) + dR < Modern::outputMeterX
                    && Modern::multibandKnobX(1.5f) + mR < Modern::outputMeterX,
                "the Digital and Multiband faces fit the canvas below the mode row, their rows clear of each other");
    }
    {
        // VCA is laid out on the canvas too (2026-11-06): its faceplate spans the width below the mode row, the
        // three knobs stay apart, the meter keys sit under COMPRESSION and OUTPUT GAIN, and the meter and MIX
        // between the last knob and the right cheek.
        using Vca = multicompp::ui_detail::VcaFaceplateLayout;
        using Meter = multicompp::ui_detail::VcaMeterRect;
        constexpr float keysRight = Vca::keysX + 3.0f * Vca::keyW + 2.0f * Vca::keyGap;
        require(Vca::left == 0.0f && Vca::right == multicompp::ui_detail::kDesignWidth
                    && Vca::top >= multicompp::ui_detail::kFaceAreaTop
                    && Vca::bottom <= multicompp::ui_detail::kDesignHeight
                    && Vca::left + Vca::cheek < Vca::thresholdX - Vca::knobRadius
                    && Vca::thresholdX + Vca::knobRadius < Vca::compressionX - Vca::compressionRadius
                    && Vca::compressionX + Vca::compressionRadius < Vca::outputX - Vca::knobRadius
                    && Vca::keysX < Vca::compressionX && Vca::outputX < keysRight
                    && Vca::outputX + Vca::knobRadius < Meter::x0 && Meter::x1 < Vca::mixX - Vca::mixRadius
                    && Vca::mixX + Vca::mixRadius < Vca::right - Vca::cheek
                    && Vca::top + Vca::rail < Vca::titleY && Vca::keyBracketY < Vca::bottom - Vca::rail
                    && Vca::top + Vca::rail < Meter::y0 && Meter::y1 < Vca::bottom - Vca::rail,
                "VCA faceplate fills the canvas below the mode row and keeps its controls apart");
    }
    {
        // BUS is laid out on the canvas too (2026-11-06): its plate spans the width below the mode row, the frame
        // holds the meter column and both rows, the columns stay apart, and the first row's read-out line (a value
        // beyond THRESHOLD's or MAKE-UP's travel) clears the second row's numerals.
        using Bus = multicompp::ui_detail::BusFaceplateLayout;
        require(Bus::left == 0.0f && Bus::right == multicompp::ui_detail::kDesignWidth
                    && Bus::top >= multicompp::ui_detail::kFaceAreaTop
                    && Bus::bottom <= multicompp::ui_detail::kDesignHeight
                    && Bus::left + Bus::ear < Bus::frameX0 && Bus::frameX1 < Bus::right - Bus::ear
                    && Bus::top < Bus::frameY0 && Bus::frameY1 < Bus::bottom
                    && Bus::frameX0 < Bus::meterX0 && Bus::meterX1 < Bus::col0 - Bus::labelRadius
                    && Bus::frameY0 < Bus::row1Y - Bus::labelRadius - 8.0f
                    && Bus::row1Y + Bus::readoutDrop + 17.0f < Bus::row2Y - Bus::labelRadius - 8.0f
                    && Bus::row2Y + Bus::legendDrop + 16.0f < Bus::frameY1
                    && Bus::col0 < Bus::col1 && Bus::col1 < Bus::col2 && Bus::col2 < Bus::col3
                    && Bus::col3 < Bus::col4 && Bus::col4 + Bus::labelRadius < Bus::frameX1,
                "BUS faceplate fills the canvas below the mode row and keeps its controls apart");
    }
    {
        // STUDIO VCA is laid out on the canvas too (2026-11-06): its plate spans the width below the mode row, the
        // round meters sit inside it between the THRESHOLD and MAKE UP GAIN columns, apart from each other and the
        // dials' numerals, and the switch and the bottom legends clear the meters.
        using Svca = multicompp::ui_detail::StudioVcaFaceplateLayout;
        constexpr float reach = Svca::dialRadius + Svca::numeralOffset;   // a dial's numeral anchors
        require(Svca::left == 0.0f && Svca::right == multicompp::ui_detail::kDesignWidth
                    && Svca::top >= multicompp::ui_detail::kFaceAreaTop
                    && Svca::bottom <= multicompp::ui_detail::kDesignHeight
                    && Svca::left < Svca::inputX - reach && Svca::inputX < Svca::ratioX
                    && Svca::ratioX < Svca::lampX && Svca::lampX < Svca::thresholdX
                    && Svca::thresholdX + reach < Svca::ioX - Svca::meterRadius
                    && Svca::ioX + Svca::meterRadius < Svca::grX - Svca::meterRadius
                    && Svca::grX + Svca::meterRadius < Svca::makeupX - reach && Svca::makeupX + reach < Svca::right
                    && Svca::top < Svca::ioY - Svca::meterRadius && Svca::ioY + Svca::meterRadius < Svca::switchY
                    && Svca::top < Svca::grY - Svca::meterRadius
                    && Svca::grY + Svca::meterRadius < Svca::row2Y + Svca::legendDrop
                    && Svca::row2Y + Svca::legendDrop + 16.0f < Svca::bottom,
                "Studio VCA faceplate fills the canvas below the mode row and keeps its controls apart");
    }

    require(!multicompp::ui_detail::vcaSignalAboveThreshold(-30.0f, -10.0f)
                && multicompp::ui_detail::vcaSignalAboveThreshold(-10.0f, -10.0f)
                && multicompp::ui_detail::vcaSignalAboveThreshold(-5.0f, -10.0f)
                && !multicompp::ui_detail::vcaSignalAboveThreshold(
                       std::numeric_limits<float>::quiet_NaN(), -10.0f),
            "VCA threshold lamps split below/at-or-above the threshold and stay dark on non-finite input");
    // The other faces' words (owner 2026-11-06): GR on the key, GAIN REDUCTION on the meter only while GR is
    // selected; the caption names the source the needle shows.
    require(std::strcmp(multicompp::ui_detail::vcaMeterSourceLabel(0), "INPUT") == 0
                && std::strcmp(multicompp::ui_detail::vcaMeterSourceLabel(1), "OUTPUT") == 0
                && std::strcmp(multicompp::ui_detail::vcaMeterSourceLabel(2), "GAIN REDUCTION") == 0
                && std::strcmp(multicompp::ui_detail::vcaMeterKeyLegend(0), "INPUT") == 0
                && std::strcmp(multicompp::ui_detail::vcaMeterKeyLegend(1), "OUTPUT") == 0
                && std::strcmp(multicompp::ui_detail::vcaMeterKeyLegend(2), "GR") == 0
                && multicompp::ui_detail::kVcaMeterSourceCount == 3,
            "VCA meter keys read INPUT / OUTPUT / GR and the meter's caption names the selected source");
    {
        bool captionsMatchModes = true;
        for (size_t mode = 0; mode < multicompp::ui_detail::kModeTabLabels.size(); ++mode)
        {
            std::string upper = multicompp::kModes[mode];
            for (char& c : upper)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            if (upper != multicompp::ui_detail::kModeTabLabels[mode])
                captionsMatchModes = false;
        }
        require(captionsMatchModes,
                "each mode toolbar caption is its host mode name in capitals");
    }
    const auto vuUnitOffset = duskdaf::vuScreenOffset(100.0f, 0.0f, 1.0f);
    const auto vuLargeOffset = duskdaf::vuScreenOffset(100.0f, 0.0f, 1.5f);
    require(std::abs(std::hypot(vuUnitOffset.x, vuUnitOffset.y) - 100.0f) < 1.0e-5f
                && std::abs(std::hypot(vuLargeOffset.x, vuLargeOffset.y) - 150.0f) < 1.0e-5f,
            "VCA VU arc and needle radius scale exactly once at non-unity UI sizes");

    float rememberedSidechainHp = 1.0f;
    const float switchOut = multicompp::ui_detail::vcaSidechainSwitchTarget(
        true, 0.33f, rememberedSidechainHp, 0.0f, 1.0f);
    const float switchIn = multicompp::ui_detail::vcaSidechainSwitchTarget(
        false, 0.0f, rememberedSidechainHp, 0.0f, 1.0f);
    require(switchOut == 0.0f && rememberedSidechainHp == 0.33f
                && switchIn == 0.33f,
            "VCA PULL/SC restores the shared sidechain cutoff it switched out");

    const float zero = multicompp::ui_detail::optoMeterNeedleAngle(0.0f);
    const float ten = multicompp::ui_detail::optoMeterNeedleAngle(-10.0f);
    const float twenty = multicompp::ui_detail::optoMeterNeedleAngle(-20.0f);
    require(std::isfinite(zero) && std::isfinite(ten) && std::isfinite(twenty)
                && zero > ten && ten > twenty,
            "Opto GR needle moves monotonically from zero to 20 dB reduction");
    require(std::strcmp(multicompp::ui_detail::optoModeLabel(0.0f), "COMPRESS") == 0
                && std::strcmp(multicompp::ui_detail::optoModeLabel(1.0f), "LIMIT") == 0,
            "Opto mode control exposes the Comp and Limit panel labels");
    const float attackDisplay = multicompp::ui_detail::optoMeterDisplayValue(-20.0f);
    const float releaseDisplay = multicompp::ui_detail::optoMeterDisplayValue(0.0f);
    const std::string source = readSiblingSource("MultiCompUI.cpp");
    const size_t meterStart = source.find("void drawOptoMeter(");
    const size_t meterEnd = source.find("void drawFet(", meterStart);
    require(meterStart != std::string::npos && meterEnd != std::string::npos,
            "shared Opto/FET meter renderer is present");
    const std::string meterSource = source.substr(meterStart, meterEnd - meterStart);
    require(meterSource.find("drawVintageMeter") != std::string::npos,
            "Opto and FET delegate their VU face to the shared vintage renderer");
    const float zeroVu = multicompp::ui_detail::vintageVuDeflection(0.0f);
    const float minusTenVu = multicompp::ui_detail::vintageVuDeflection(-10.0f);
    const float minusTwentyVu = multicompp::ui_detail::vintageVuDeflection(-20.0f);
    std::printf("vintage VU deflection at 0/-10/-20/+3 dB: %.7f/%.7f/%.7f/%.7f\n",
                zeroVu, minusTenVu, minusTwentyVu,
                multicompp::ui_detail::vintageVuDeflection(3.0f));
    require(std::abs(zeroVu - 0.7079458f) < 0.00001f
                && std::abs(minusTenVu - 0.2238721f) < 0.00001f
                && std::abs(minusTwentyVu - 0.07079458f) < 0.00001f
                && multicompp::ui_detail::vintageVuDeflection(3.0f) == 1.0f,
            "vintage VU voltage scale reserves the red zone beyond unity gain reduction");
    // The Opto and FET needles are the VU movement the plugin runs on the audio
    // clock, the VCA gain change its quicker needle (MultiCompGainReductionNeedle.hpp);
    // none keeps a display envelope of its own in the UI.
    const auto count = [&source](const char* text) { return occurrences(source, text); };
    const std::string plugin = readSiblingSource("MultiCompPlugin.cpp");
    const bool facesDrawNeedle = count("optoMeterDisplayValue(needleGainReduction())") == 2
        && count("optoMeterDisplayValue(meter(kMeterMaster))") == 0;
    const bool keepsDisplayEnvelope = source.find("optoMeterBallisticStep")
            != std::string::npos
        || source.find("optoMeterGainReductionDb") != std::string::npos;
    const bool pluginRunsNeedle = plugin.find("const float gainReduction = dsp.getGainReduction();") != std::string::npos
        && plugin.find("grNeedle.process(gainReduction, static_cast<int>(frames));") != std::string::npos
        && plugin.find("vcaGrNeedle.process(gainReduction, static_cast<int>(frames));") != std::string::npos
        && plugin.find("outputVu.reset(); grNeedle.reset(); vcaGrNeedle.reset();") != std::string::npos
        && plugin.find("grNeedle.prepare(sampleRate);") != std::string::npos
        && plugin.find("vcaGrNeedle.prepare(sampleRate);") != std::string::npos
        && plugin.find("grNeedle{multicompp::kVuNeedle}") != std::string::npos
        && plugin.find("vcaGrNeedle{multicompp::kVcaNeedle}") != std::string::npos
        && plugin.find("grNeedle.snap(gainReduction);") != std::string::npos
        && plugin.find("vcaGrNeedle.snap(gainReduction);") != std::string::npos
        // each accessor returns its own needle
        && plugin.find("float gainReductionNeedle() const noexcept { return grNeedle.levelDb(); }") != std::string::npos
        && plugin.find("float vcaGainReductionNeedle() const noexcept { return vcaGrNeedle.levelDb(); }") != std::string::npos
        && plugin.find("multiCompGetGainReductionNeedle(void* p) noexcept { return p ? asMultiComp(p)->gainReductionNeedle()")
               != std::string::npos
        && plugin.find("multiCompGetVcaGainReductionNeedle(void* p) noexcept { return p ? asMultiComp(p)->vcaGainReductionNeedle()")
               != std::string::npos;
    // The VCA face's gain change reads its own needle with the widget's cosmetic pole off. meterShare is 1 while the
    // host runs the plugin, which passes both readings through unchanged.
    const bool vcaDrawsNeedle = count(": vcaNeedleGainReduction();") == 1
        && count("style.smoothNeedle = vcaMeterSource != 2 || !hasNeedles();") == 1
        && count("? multicompp::ui_detail::sharedReduction(meterShare, multiCompGetGainReductionNeedle(instance))\n"
                 "            : meter(kMeterMaster);") == 1
        && count("? multicompp::ui_detail::sharedReduction(meterShare, multiCompGetVcaGainReductionNeedle(instance))\n") == 1
        && count(": static_cast<float>(multicompp::dialReading(multicompp::kVcaNeedle, meter(kMeterMaster)));") == 1;
    reviewCheck(attackDisplay == -20.0f && releaseDisplay == 0.0f
                    && facesDrawNeedle && !keepsDisplayEnvelope
                    && pluginRunsNeedle && vcaDrawsNeedle,
                "Opto/FET needles are the audio-clock VU movement, the VCA gain change its own measured needle, no UI display envelope");
    reviewCheck(std::strcmp(multicompp::ui_detail::optoKnobValueSuffix(), "") == 0,
                "Opto knob value bubbles show unitless 0-100 values");
    const float idleReadout = multicompp::ui_detail::optoMeterReadoutAmount(0.0f);
    require(idleReadout == 0.0f && !std::signbit(idleReadout)
                && multicompp::ui_detail::optoMeterReadoutAmount(-12.5f) == 12.5f
                && multicompp::ui_detail::optoMeterReadoutAmount(1.0f) == 0.0f
                && multicompp::ui_detail::optoMeterReadoutAmount(-150.0f) == 99.9f,
            "Opto GR readout is positive, bounded, and never displays negative zero");
    std::printf("opto faceplate: %.0f x %.0f on the canvas; meter scale=voltage VU "
                "with red overload marks; meter angles "
                "0/10/20 dB %.6f/%.6f/%.6f rad; modes %s/%s\n",
                static_cast<double>(Layout::right - Layout::left), static_cast<double>(Layout::bottom - Layout::top),
                zero, ten, twenty,
                multicompp::ui_detail::optoModeLabel(0.0f),
                multicompp::ui_detail::optoModeLabel(1.0f));
}

static_assert(multicompp::kParamCount == 63,
              "DAF host table must exclude the two JUCE-inert controls");
} // namespace

// A host ramping an integer parameter delivers fractional intermediates. Those
// used to be stored verbatim, so getState() emitted a fractional integer and
// decodeState() then rejected the ENTIRE state -- a project saved mid-ramp lost
// every plugin setting on reload. setParameterValue() now snaps integer
// descriptors, so anything that can be stored can also be loaded.
void testFractionalIntegerAutomationStaysLoadable()
{
    const auto defaults = []() {
        multicompp::StateValues v{};
        for (int i = 0; i < multicompp::kTotalParamCount; i = multicompp::nextControlParameter(i))
            v[static_cast<size_t>(i)] = multicompp::resolveParameter(i,
                [](const multicompp::Param& d) { return multicompp::hostDefault(d); },
                [](const multicompp::BandParam& d, int) { return multicompp::hostDefault(d); });
        return v;
    };

    int integerIndex = -1;
    for (int i = 0; i < multicompp::kMeterMaster && integerIndex < 0; ++i)
        if (multicompp::resolveParameter(i,
                [](const multicompp::Param& d) { return d.integer; },
                [](const multicompp::BandParam& d, int) { return d.integer; }))
            integerIndex = i;
    require(integerIndex >= 0, "an integer-valued host parameter exists");

    // What a host actually sends part way through an automation ramp.
    const float fractional = multicompp::resolveParameter(integerIndex,
        [](const multicompp::Param& d) { return multicompp::hostMin(d) + 0.6f; },
        [](const multicompp::BandParam& d, int) { return multicompp::hostMin(d) + 0.6f; });
    const float snapped = multicompp::resolveParameter(integerIndex,
        [fractional](const multicompp::Param& d) { return multicompp::snapHostValue(d, fractional); },
        [fractional](const multicompp::BandParam& d, int) { return multicompp::snapHostValue(d, fractional); });
    require(std::trunc(snapped) == snapped, "snapped automation value is integral");

    multicompp::StateValues stored = defaults();
    stored[static_cast<size_t>(integerIndex)] = snapped;
    multicompp::StateValues restored = defaults();
    require(multicompp::decodeState(multicompp::encodeState(stored), restored),
            "state stored after fractional automation reloads");
    require(restored[static_cast<size_t>(integerIndex)] == snapped, "reloaded integer value survives");

    // Control: the unsnapped value is what used to be stored, and it makes the
    // whole state unloadable while leaving the destination untouched.
    multicompp::StateValues bad = defaults();
    bad[static_cast<size_t>(integerIndex)] = fractional;
    multicompp::StateValues destination = defaults();
    const multicompp::StateValues before = destination;
    require(!multicompp::decodeState(multicompp::encodeState(bad), destination),
            "an unsnapped fractional integer would reject the whole state");
    for (size_t i = 0; i < destination.size(); ++i)
        require(destination[i] == before[i], "rejected state leaves the destination untouched");
    std::puts("fractional integer automation: snapped on store, state stays loadable");
}

void testOptoReferenceDisplayAndNoiseDefault()
{
    constexpr std::array<float, 11> host{{
        0.0f, 10.0f, 20.0f, 30.0f, 35.0f, 40.0f,
        50.0f, 60.0f, 70.0f, 80.0f, 100.0f}};
    constexpr std::array<float, 11> expected{{
        0.0f, 5.0f, 16.0f, 28.0f, 33.0f, 39.0f,
        50.0f, 61.0f, 72.0f, 84.0f, 100.0f}};
    for (size_t i = 0; i < host.size(); ++i)
        require(std::nearbyint(multicompp::optoReferenceDisplayValue(host[i]))
                    == expected[i],
                "Opto display follows the measured UAD control curve");
    require(multicompp::optoReferenceHostValue(0.0f) == 0.0f
                && multicompp::optoReferenceHostValue(100.0f) == 100.0f
                && std::abs(multicompp::optoReferenceHostValue(33.0f)
                            - 35.0f) < 0.0001f
                && std::abs(multicompp::optoReferenceHostValue(72.0f)
                            - 70.0f) < 0.0001f,
            "Opto display text maps back without changing the stored domain");
    // Every whole readout a user can type shows itself again: the displayed
    // text is the rounded readout of the host value the typed text selects.
    for (int readout = 0; readout <= 100; ++readout)
        require(std::nearbyint(multicompp::optoReferenceDisplayValue(
                    multicompp::optoReferenceHostValue(static_cast<float>(readout))))
                    == static_cast<float>(readout),
                "Opto display text round-trips every whole readout, endpoints 1 and 99 included");
    float typed = -1.0f;
    require(multicompp::parseOptoDisplayText("33", typed) && typed == 33.0f
                && multicompp::parseOptoDisplayText("72.5", typed) && typed == 72.5f
                && multicompp::parseOptoDisplayText("0", typed) && typed == 0.0f
                && multicompp::parseOptoDisplayText("100", typed) && typed == 100.0f,
            "Opto display text parses whole and decimal values");
    for (const char* bad : {"", " 33", "33 ", "33,5", "abc", "101", "-1", "nan", "inf", "1e2x"})
        require(!multicompp::parseOptoDisplayText(bad, typed),
                "Opto display text rejects padding, locale commas, junk and out-of-range values");
    require(!multicompp::parseOptoDisplayText(nullptr, typed), "Opto display text rejects a null string");
    const auto noise = multicompp::kParams[
        static_cast<size_t>(multicompp::ParamId::NoiseEnable)];
    duskaudio::MultiCompParameterState defaults;
    require(noise.def == 0.0f
                && !defaults.noiseEnable.load(std::memory_order_relaxed),
            "Analog Noise defaults off in both the AU descriptor and DSP state");
    std::puts("Opto display: host 35/70 -> UAD 33/72; Analog Noise default: off");
}

// Sessions saved by the 1.0.0-alpha1 early-access build must keep loading in
// every later build. The literal is that build's "parameters" state with every
// control moved off its default (the generator of
// testStrictStateValidationAndRoundTrip). It pins each stored symbol, the host
// parameter index it answers to (AU, VST3 and CLAP automation bind by index), and
// the v=6 value encoding. Leave it as written when the state version moves on:
// the newer decoder must still accept it with every value intact.
void testAlphaSessionStateStaysLoadable()
{
    static constexpr const char* kAlpha1MovedState =
    "v=6;"
    "mode=40e00000;"
    "bypass=3f800000;"
    "stereo_link=428a6667;"
    "mix=41900000;"
    "sidechain_hp=3ef3b646;"
    "true_peak_enable=3f800000;"
    "true_peak_quality=3f800000;"
    "sidechain_enable=3f800000;"
    "auto_makeup=3f800000;"
    "distortion_type=40400000;"
    "distortion_amount=427e6667;"
    "oversampling=0;"
    "global_lookahead=40866666;"
    "opto_peak_reduction=428f3333;"
    "opto_gain=41a33333;"
    "opto_limit=3f800000;"
    "fet_input=41de147b;"
    "fet_output=c10a3d70;"
    "fet_attack=3f147ae1;"
    "fet_release=44727333;"
    "fet_ratio=40800000;"
    "fet_curve_mode=3f800000;"
    "fet_transient=416ccccd;"
    "fet_threshold=c20570a4;"
    "vca_threshold=c164cccc;"
    "vca_compression=41b66667;"
    "vca_attack=41d1fb17;"
    "vca_release=45802e67;"
    "vca_output=c0f5c290;"
    "vca_overeasy=3f800000;"
    "vca_detector_mode=3f800000;"
    "bus_threshold=c148a3d6;"
    "bus_ratio=40000000;"
    "bus_attack=0;"
    "bus_release=0;"
    "bus_makeup=41747ae2;"
    "bus_mix=41c9999a;"
    "studio_vca_threshold=c0e3d70d;"
    "studio_vca_ratio=41098938;"
    "studio_vca_attack=41c8cd9f;"
    "studio_vca_release=451f5334;"
    "studio_vca_output=c175c28f;"
    "digital_threshold=c20d1eb8;"
    "digital_ratio=3f353f7d;"
    "digital_knee=407ae148;"
    "digital_attack=3efbe76d;"
    "digital_release=3f49ba5f;"
    "digital_lookahead=4030a3d7;"
    "digital_mix=4264ccce;"
    "digital_output=418d4fe0;"
    "digital_adaptive=3f800000;"
    "mb_crossover_1=3f26e979;"
    "mb_crossover_2=3e0f5c29;"
    "mb_crossover_3=3edf3b65;"
    "global_sidechain_listen=3f800000;"
    "mb_mix=41b00000;"
    "mb_output=3f449bc0;"
    "noise_enable=3f800000;"
    "sc_low_freq=3e99999a;"
    "sc_low_gain=401374be;"
    "sc_high_freq=3f645a1e;"
    "sc_high_gain=c03851ec;"
    "stereo_link_mode=40000000;"
    "mb_threshold_0=c246b852;"
    "mb_ratio_0=3eced916;"
    "mb_attack_0=3f22d0e6;"
    "mb_release_0=3f5e3540;"
    "mb_makeup_0=c09fbe77;"
    "mb_bypass_0=3f800000;"
    "mb_solo_0=3f800000;"
    "mb_enabled_0=0;"
    "mb_threshold_1=c20d1eb8;"
    "mb_ratio_1=3f24dd30;"
    "mb_attack_1=3f604189;"
    "mb_release_1=3e99999a;"
    "mb_makeup_1=3f449ba8;"
    "mb_bypass_1=3f800000;"
    "mb_solo_1=3f800000;"
    "mb_enabled_1=0;"
    "mb_threshold_2=c1a70a3d;"
    "mb_ratio_2=3f624dd4;"
    "mb_attack_2=3e9db22d;"
    "mb_release_2=3f0a3d71;"
    "mb_makeup_2=40d0e564;"
    "mb_bypass_2=3f800000;"
    "mb_solo_2=3f800000;"
    "mb_enabled_2=0;"
    "mb_threshold_3=c0cf5c1f;"
    "mb_ratio_3=3ea1cac1;"
    "mb_attack_3=3f0c49ba;"
    "mb_release_3=3f47ae15;"
    "mb_makeup_3=c0e353f8;"
    "mb_bypass_3=3f800000;"
    "mb_solo_3=3f800000;"
    "mb_enabled_3=0;"
    "bus_headroom=0;"
    "bus_fade_rate=3dcccccd;"
    "bus_fade=3f800000;"
    "opto_meter=40000000;"
    "fet_meter=40000000";

    multicompp::StateValues restored{};
    require(multicompp::decodeState(kAlpha1MovedState, restored),
            "a 1.0.0-alpha1 session state loads");

    // The alpha1 layout: 63 base parameters at host indices 0..62, the 32 band
    // parameters at 63..94, five meters at 95..99 (never stored) and the five
    // extension parameters at 100..104.
    std::string_view rest(kAlpha1MovedState);
    rest.remove_prefix(rest.find(';') + 1);
    int position = 0;
    while (!rest.empty())
    {
        const size_t end = rest.find(';');
        const std::string_view token = rest.substr(0, end);
        const size_t equal = token.find('=');
        require(equal != std::string_view::npos, "alpha1 state token has a value");
        const int expectedIndex = position < 95 ? position : position + 5;
        require(multicompp::stateIndexForId(token.substr(0, equal)) == expectedIndex,
                "an alpha1 symbol answers to the host index it had in alpha1");
        // The stored value is the float's bit pattern in hex. Read it here
        // without the decoder under test, so a change there cannot move both
        // sides of the comparison together.
        const std::string hex(token.substr(equal + 1));
        char* parsedEnd = nullptr;
        const unsigned long bits = std::strtoul(hex.c_str(), &parsedEnd, 16);
        require(!hex.empty() && parsedEnd == hex.c_str() + hex.size() && bits <= 0xffffffffUL,
                "an alpha1 value is a 32-bit hex pattern");
        const std::uint32_t pattern = static_cast<std::uint32_t>(bits);
        float stored = 0.0f;
        std::memcpy(&stored, &pattern, sizeof(stored));
        require(std::memcmp(&stored, &restored[static_cast<size_t>(expectedIndex)], sizeof(stored)) == 0,
                "an alpha1 value loads bit for bit");
        ++position;
        if (end == std::string_view::npos) break;
        rest.remove_prefix(end + 1);
    }
    require(position == 100, "the alpha1 state stores 100 controls");
    // Three values written out, as a host reads them: mode 7, FET ratio 4 and distortion type 3.
    require(restored[static_cast<size_t>(multicompp::stateIndexForId("mode"))] == 7.0f,
            "the alpha1 mode loads as 7");
    require(restored[static_cast<size_t>(multicompp::stateIndexForId("fet_ratio"))] == 4.0f,
            "the alpha1 FET ratio loads as 4");
    require(restored[static_cast<size_t>(multicompp::stateIndexForId("distortion_type"))] == 3.0f,
            "the alpha1 distortion type loads as 3");
    // The controls appended since load as a session of its day ran: Studio VCA Input 0 dB, Auto Release off (its
    // Release control set the release), meter 0.
    require(restored[static_cast<size_t>(multicompp::stateIndexForId("studio_vca_input"))] == 0.0f
                && restored[static_cast<size_t>(multicompp::stateIndexForId("studio_vca_auto_release"))] == 0.0f
                && restored[static_cast<size_t>(multicompp::stateIndexForId("studio_vca_meter"))] == 0.0f,
            "the alpha1 session loads Studio VCA Input 0 dB, Auto Release off and meter 0");
    std::puts("alpha1 session state: 100 symbols at their alpha1 host indices, values bit for bit");
}

// Every switch and stepped control shows its labels in a host (switchLabels(), which initParameter() reads): a
// complete mask over the table's integer controls, so an appended switch cannot ship as a bare 0..1 slider.
void testEverySwitchHasHostLabels()
{
    int switches = 0;
    for (int i = 0; i < multicompp::kTotalParamCount; i = multicompp::nextControlParameter(i))
        switches += multicompp::resolveParameter(i,
            [i](const multicompp::Param& d) {
                const auto id = static_cast<multicompp::ParamId>(i);
                if (!d.integer || id == multicompp::ParamId::Bypass) return 0;
                const multicompp::SwitchLabels labels = multicompp::switchLabels(id);
                const int steps = static_cast<int>(std::lround(d.max - d.min)) + 1;
                if (labels.labels == nullptr || labels.count != steps)
                    std::fprintf(stderr, "%s: %d host labels for %d steps\n", d.id, labels.count, steps);
                require(labels.labels != nullptr && labels.count == steps,
                        "every switch and stepped control has one host label per step");
                require(!labels.boolean || (steps == 2 && std::strcmp(labels.labels[1], "On") == 0),
                        "a boolean switch reads Off / On");
                return 1;
            },
            [](const multicompp::BandParam&, int) { return 0; });
    std::printf("host labels: %d switch and stepped controls\n", switches);
    require(switches > 0, "the label check reached the switches");
}

// Host-facing names and text. A host lists every control by name and shows its
// value as text; "Threshold" appeared five times, and tapered controls read as
// their 0..1 knob position ("Attack 0.160578" for 0.20 ms).
void testHostNamesAndTaperedText()
{
    std::vector<std::string> names;
    for (const auto& d : multicompp::kParams) names.emplace_back(d.name);
    for (const auto& d : multicompp::kExtensionParams) names.emplace_back(d.name);
    for (int band = 0; band < 4; ++band)
        for (int field = 0; field < 8; ++field)
            names.push_back(multicompp::bandHostName(multicompp::bandParam(field, band), band));
    std::vector<std::string> sorted(names);
    std::sort(sorted.begin(), sorted.end());
    require(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end(),
            "every host parameter name is unique");
    require(multicompp::bandHostName(multicompp::bandParam(0, 1), 1) == "MB Low-Mid Threshold",
            "band names lead with MB and the band");

    int inert = 0;
    for (int i = 0; i < multicompp::kTotalParamCount; i = multicompp::nextControlParameter(i))
        inert += multicompp::isInertParameter(static_cast<uint32_t>(i)) ? 1 : 0;
    require(inert == 4, "exactly the four fixed VCA controls are hidden as inert");

    // FET Attack is tapered too, but reads as its 1-7 dial (testFetTimingHostText).
    int tapered = 0;
    for (int i = 0; i < multicompp::kTotalParamCount; i = multicompp::nextControlParameter(i))
    {
        multicompp::resolveParameter(i,
            [&](const auto& d) {
                if (!multicompp::hasSkew(d) || multicompp::fetTimingUsesDialReadout(static_cast<uint32_t>(i))) return;
                ++tapered;
                for (const float position : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f})
                {
                    char text[64];
                    require(multicompp::formatTaperedText(d, position, text, sizeof(text)),
                            "a tapered control formats its text");
                    float parsed = -1.0f;
                    require(multicompp::parseTaperedText(d, text, parsed), "a tapered control parses its own text");
                    const float plain = multicompp::hostToPlain(d, position);
                    const float back = multicompp::hostToPlain(d, parsed);
                    require(std::abs(back - plain) <= std::max(0.011f * std::abs(plain), 0.006f),
                            "tapered text round-trips to the same value");
                }
            },
            [&](const multicompp::BandParam& d, int) {
                if (!multicompp::hasSkew(d)) return;
                ++tapered;
                char text[64];
                require(multicompp::formatTaperedText(d, multicompp::hostDefault(d), text, sizeof(text))
                            && std::string_view(text).find(d.unit) != std::string_view::npos,
                        "a tapered band control shows its unit");
            });
    }
    require(tapered == 22, "the 22 tapered controls other than FET Attack get plain-value text");

    const auto textOf = [](const auto& d, float plain) {
        char text[64] = {};
        multicompp::formatTaperedText(d, multicompp::plainToHost(d, plain), text, sizeof(text));
        return std::string(text);
    };
    const auto fetAttackDialText = [](float plain) {
        const auto attack = static_cast<uint32_t>(multicompp::ParamId::FetAttack);
        char text[32] = {};
        multicompp::formatFetTimingText(attack, multicompp::plainToHost(multicompp::kParams[attack], plain), text,
                                        sizeof(text));
        return std::string(text);
    };
    const auto& digitalAttack = multicompp::kParams[static_cast<size_t>(multicompp::ParamId::DigitalAttack)];
    const auto& crossover3 = multicompp::kParams[static_cast<size_t>(multicompp::ParamId::Crossover3)];
    const auto& sidechainHp = multicompp::kParams[static_cast<size_t>(multicompp::ParamId::SidechainHP)];
    require(fetAttackDialText(0.2f) == "2.0", "FET Attack reads as its dial: 2.0 at its default");
    require(textOf(crossover3, 8000.0f) == "8 kHz", "a crossover reads in kHz from 1000 Hz up");
    require(textOf(sidechainHp, 0.0f) == "Off", "SC HP at 0 Hz reads Off");
    float host = -1.0f;
    require(multicompp::parseTaperedText(crossover3, "8k", host)
                && std::abs(multicompp::hostToPlain(crossover3, host) - 8000.0f) < 1.0f,
            "a typed 8k sets 8000 Hz");
    require(multicompp::parseTaperedText(sidechainHp, "off", host) && host == 0.0f, "a typed Off turns SC HP off");
    require(!multicompp::parseTaperedText(digitalAttack, "50 Hz", host), "a typed value in the wrong unit is rejected");
    char vcaText[32] = {};
    require(multicompp::formatVcaCompressionText(duskaudio::vcaLaw::compressPosition(4.0f), vcaText, sizeof(vcaText))
                && std::string(vcaText) == "4.0:1",
            "VCA Compression reads as the ratio on the face");
    float position = -1.0f;
    require(multicompp::parseVcaCompressionText("4:1", position)
                && std::abs(duskaudio::vcaLaw::compressRatio(position) - 4.0f) < 0.01f,
            "a typed 4:1 sets the 4:1 knob position");
    require(multicompp::parseVcaCompressionText("INF", position)
                && position == duskaudio::vcaLaw::kCompressLaw.back().position
                && multicompp::formatVcaCompressionText(position, vcaText, sizeof(vcaText))
                && std::string(vcaText) == "INF",
            "INF reaches the end stop and reads INF");
    require(!multicompp::parseVcaCompressionText("abc", position), "non-numeric VCA Compression text is rejected");
    // Past 88:1 the law still gives finite ratios before its slope reaches zero;
    // they read as numbers so they round-trip, and only the stop reads INF.
    require(multicompp::formatVcaCompressionText(duskaudio::vcaLaw::compressPosition(150.0f), vcaText, sizeof(vcaText))
                && std::string(vcaText) == "150:1"
                && multicompp::parseVcaCompressionText(vcaText, position)
                && std::abs(duskaudio::vcaLaw::compressRatio(position) - 150.0f) < 1.0f,
            "a finite ratio of 100:1 or more reads as a number and round-trips");
    std::printf("host text: FET Attack %s, Crossover 3 %s, SC HP %s\n",
                fetAttackDialText(0.2f).c_str(), textOf(crossover3, 8000.0f).c_str(), textOf(sidechainHp, 0.0f).c_str());
}

// FET Attack and FET Release read in a host as the FET faces' 1-7 dials (owner, 2026-11-06), not as the legacy
// milliseconds: Release's "50 ms" was the dial's slowest setting (about 1.1 s) and "1100 ms" its fastest, and Attack's
// milliseconds a position in disguise. Host ranges, sessions and automation are unchanged. The text is the faces' law
// (fetTimingDialValue) to one decimal, with no unit; typed text reads back through the same law, Attack's also SLO.
void testFetTimingHostText()
{
    const auto attack = static_cast<uint32_t>(multicompp::ParamId::FetAttack);
    const auto release = static_cast<uint32_t>(multicompp::ParamId::FetRelease);
    const auto& attackDescriptor = multicompp::kParams[attack];
    const auto& releaseDescriptor = multicompp::kParams[release];
    const auto textOf = [](uint32_t parameter, float host) {
        char text[32] = {};
        return multicompp::formatFetTimingText(parameter, host, text, sizeof(text)) ? std::string(text)
                                                                                     : std::string("(none)");
    };
    require(std::string_view(attackDescriptor.unit).empty() && std::string_view(releaseDescriptor.unit).empty(),
            "FET Attack and FET Release carry no unit: their values place the dials, they are not times");
    for (const auto id : {multicompp::ParamId::FetInput, multicompp::ParamId::FetOutput})
        require(std::string_view(multicompp::kParams[static_cast<size_t>(id)].unit).empty(),
                "FET Input and FET Output carry no unit: their values place the knobs, they are not gains");
    require(releaseDescriptor.min == duskaudio::kFetReleaseMinMs && releaseDescriptor.max == duskaudio::kFetReleaseMaxMs
                && releaseDescriptor.min == 50.0f && releaseDescriptor.max == 1100.0f
                && !multicompp::hasSkew(releaseDescriptor),
            "FET Release keeps its legacy 50..1100 range, the one duskaudio::fetReleasePositionFromMilliseconds reads");

    // The stops, quarters and middle of each host range, and the defaults (Attack 0.20 ms, Release 400).
    struct Reading { uint32_t parameter; float host; const char* text; };
    const Reading readings[] = {
        {attack, 0.0f, "1.0"}, {attack, 0.25f, "2.5"}, {attack, 0.5f, "4.0"}, {attack, 0.75f, "5.5"},
        {attack, 1.0f, "7.0"}, {attack, multicompp::hostDefault(attackDescriptor), "2.0"},
        {release, 50.0f, "1.0"}, {release, 312.5f, "2.5"}, {release, 575.0f, "4.0"}, {release, 837.5f, "5.5"},
        {release, 1100.0f, "7.0"}, {release, multicompp::hostDefault(releaseDescriptor), "3.0"}};
    for (const Reading& r : readings)
    {
        const std::string text = textOf(r.parameter, r.host);
        if (text != r.text)
            std::fprintf(stderr, "%s at %.7g reads \"%s\", expected \"%s\"\n", multicompp::kParams[r.parameter].name,
                         static_cast<double>(r.host), text.c_str(), r.text);
        require(text == r.text, "FET Attack and FET Release read as their 1-7 dials, one decimal, no unit");
    }
    char tooSmall[3] = {};
    require(!multicompp::formatFetTimingText(release, 575.0f, tooSmall, sizeof(tooSmall))
                && !multicompp::formatFetTimingText(release, std::numeric_limits<float>::quiet_NaN(), tooSmall,
                                                    sizeof(tooSmall))
                && textOf(static_cast<uint32_t>(multicompp::ParamId::FetInput), 0.0f) == "(none)",
            "dial text needs room and a finite value, and only the FET timing dials have it");

    // Typed text: a dial reading, or SLO on Attack, sets the exact host value; a reading off the dial is held to its
    // 1-7 travel, as the face holds a gesture.
    struct Typed { uint32_t parameter; const char* text; float host; };
    const Typed typed[] = {
        {attack, "1", 0.0f}, {attack, "1.0", 0.0f}, {attack, "2.5", 0.25f}, {attack, "4", 0.5f},
        {attack, "4.0", 0.5f}, {attack, " 5.5 ", 0.75f}, {attack, "7", 1.0f}, {attack, "7.0", 1.0f},
        {attack, "SLO", 0.0f}, {attack, "slo", 0.0f}, {attack, "Slo", 0.0f}, {attack, " SLO ", 0.0f},
        {attack, "0", 0.0f}, {attack, "9", 1.0f},
        {release, "1", 50.0f}, {release, "2.5", 312.5f}, {release, "3", 400.0f}, {release, "3.0", 400.0f},
        {release, "3.5", 487.5f}, {release, "4", 575.0f}, {release, "5.5", 837.5f}, {release, "7", 1100.0f},
        {release, "0", 50.0f}, {release, "9", 1100.0f}};
    for (const Typed& t : typed)
    {
        float host = -1.0f;
        const bool parsed = multicompp::parseFetTimingText(t.parameter, t.text, host);
        if (!parsed || host != t.host)
            std::fprintf(stderr, "%s typed \"%s\": %s %.9g, expected %.9g\n", multicompp::kParams[t.parameter].name,
                         t.text, parsed ? "host" : "refused", static_cast<double>(host), static_cast<double>(t.host));
        require(parsed && host == t.host, "a typed dial reading, or SLO on Attack, sets the exact host value");
    }
    float host = -1.0f;
    require(multicompp::parseFetTimingText(attack, "3.5", host) && host == multicompp::fetTimingHostValue(3.5f, attack)
                && std::abs(host - 2.5f / 6.0f) < 1.0e-7f,
            "a typed 3.5 on Attack sets the law's position, 2.5 / 6 of the travel");
    require(multicompp::parseFetTimingText(attack, multicompp::kFetSloText, host)
                && duskaudio::fetAttackPositionFromMilliseconds(multicompp::hostToPlain(attackDescriptor, host)) == 0.0f,
            "SLO typed in a host engages the DSP's SLO detent (Attack position 0)");
    for (const char* bad : {"", " ", "abc", "4 ms", "4ms", "3,5", "4 4", "SLOW", "SL0", "nan", "inf", "1e400"})
    {
        float refused = -1.0f;
        const bool attackTook = multicompp::parseFetTimingText(attack, bad, refused);
        const bool releaseTook = multicompp::parseFetTimingText(release, bad, refused);
        if (attackTook || releaseTook) std::fprintf(stderr, "typed \"%s\" was accepted\n", bad);
        require(!attackTook && !releaseTook, "typed text other than a dial reading is refused, a unit included");
    }
    require(!multicompp::parseFetTimingText(release, "SLO", host), "Release has no SLO stop");
    require(!multicompp::parseFetTimingText(attack, nullptr, host)
                && !multicompp::parseFetTimingText(static_cast<uint32_t>(multicompp::ParamId::FetInput), "4", host),
            "dial text needs a string and a FET timing dial");

    // Every reading a host shows reads back to itself.
    int readBack = 0;
    for (int tenth = 10; tenth <= 70; ++tenth)
        for (const uint32_t parameter : {attack, release})
        {
            char shown[8] = {};
            std::snprintf(shown, sizeof(shown), "%d.%d", tenth / 10, tenth % 10);
            float typedHost = -1.0f;
            const bool parsed = multicompp::parseFetTimingText(parameter, shown, typedHost);
            const std::string again = textOf(parameter, typedHost);
            if (!parsed || again != shown)
                std::fprintf(stderr, "%s: \"%s\" reads back as \"%s\"\n", multicompp::kParams[parameter].name, shown,
                             again.c_str());
            require(parsed && again == shown, "every dial reading a host shows reads back to itself");
            ++readBack;
        }

    // The text names the position the DSP plays, read through the core's own laws from the plain value the DSP
    // receives, at every host position (offset half a step, so none sits on a rounding tie).
    double worst[2] = {0.0, 0.0};
    for (const uint32_t parameter : {attack, release})
    {
        const auto& d = multicompp::kParams[parameter];
        const float slow = multicompp::hostMin(d), span = multicompp::hostMax(d) - slow;
        for (int i = 0; i < 1000; ++i)
        {
            const float hostValue = slow + span * (static_cast<float>(i) + 0.5f) / 1000.0f;
            const float plain = multicompp::hostToPlain(d, hostValue);
            const float dsp = 1.0f + 6.0f * (parameter == attack ? duskaudio::fetAttackPositionFromMilliseconds(plain)
                                                                 : duskaudio::fetReleasePositionFromMilliseconds(plain));
            double& gap = worst[parameter == attack ? 0 : 1];
            gap = std::max(gap, std::abs(static_cast<double>(multicompp::fetTimingDialValue(hostValue, parameter) - dsp)));
            char dspText[32] = {};
            multicompp::formatFixed(dspText, sizeof(dspText), static_cast<double>(dsp), 1);
            const std::string text = textOf(parameter, hostValue);
            if (text != dspText)
                std::fprintf(stderr, "%s at %.7g reads %s, the DSP plays %s\n", d.name, static_cast<double>(hostValue),
                             text.c_str(), dspText);
            require(text == dspText, "FET Attack's and FET Release's text names the dial position the DSP plays");
        }
    }
    std::printf("FET timing host text: %zu readings, %zu typed, %d read back; dial vs the DSP's law within %.2g "
                "(Attack), %.2g (Release)\n", std::size(readings), std::size(typed), readBack, worst[0], worst[1]);
}

// Host text in a comma-decimal locale. A host process that sets LC_NUMERIC (Qt and GTK hosts on Linux follow the
// user's locale) made printf write "0,20 ms", and the kHz trim turned 8000 Hz into "8, kHz"; the parsers read the
// classic locale, so the host's own text did not read back. Host text is '.'-decimal in every locale.
void testHostTextIgnoresTheNumericLocale()
{
    const char* const previous = std::setlocale(LC_NUMERIC, nullptr);
    const std::string restore = previous != nullptr ? previous : "C";
    const char* commaLocale = nullptr;
    for (const char* name : {"de_DE.UTF-8", "de_DE.utf8", "de_DE", "fr_FR.UTF-8", "fr_FR.utf8", "nl_NL.UTF-8", "de-DE"})
        if (std::setlocale(LC_NUMERIC, name) != nullptr && std::strcmp(std::localeconv()->decimal_point, ",") == 0)
        {
            commaLocale = name;
            break;
        }
    if (commaLocale == nullptr)
    {
        std::setlocale(LC_NUMERIC, restore.c_str());
#if defined(__APPLE__)
        require(false, "macOS ships a comma-decimal locale for the host-text locale check");
#else
        std::puts("SKIP host text in a comma-decimal locale: none installed");
#endif
        return;
    }
    const auto textOf = [](const auto& d, float plain) {
        char text[64] = {};
        multicompp::formatTaperedText(d, multicompp::plainToHost(d, plain), text, sizeof(text));
        return std::string(text);
    };
    const auto dialTextOf = [](uint32_t parameter, float host) {
        char text[32] = {};
        return multicompp::formatFetTimingText(parameter, host, text, sizeof(text)) ? std::string(text)
                                                                                     : std::string("(none)");
    };
    const auto attack = static_cast<uint32_t>(multicompp::ParamId::FetAttack);
    const auto release = static_cast<uint32_t>(multicompp::ParamId::FetRelease);
    const auto& crossover3 = multicompp::kParams[static_cast<size_t>(multicompp::ParamId::Crossover3)];
    // The FET timing dials at the slow stop, the middle and the fast stop (Attack 0 / 0.5 / 1, Release 50 / 575 /
    // 1100), and a reading typed back.
    const std::string attackSlow = dialTextOf(attack, 0.0f), attackMiddle = dialTextOf(attack, 0.5f),
                      attackFast = dialTextOf(attack, 1.0f), releaseSlow = dialTextOf(release, 50.0f),
                      releaseMiddle = dialTextOf(release, 575.0f), releaseFast = dialTextOf(release, 1100.0f),
                      releaseTyped = dialTextOf(release, 487.5f);
    const std::string crossover = textOf(crossover3, 8000.0f), crossoverHalf = textOf(crossover3, 8500.0f);
    char vcaText[32] = {};
    const bool vcaFormatted = multicompp::formatVcaCompressionText(
        duskaudio::vcaLaw::compressPosition(4.0f), vcaText, sizeof(vcaText));
    float host = -1.0f, attackHost = -1.0f, releaseHost = -1.0f;
    const bool crossoverParsed = multicompp::parseTaperedText(crossover3, crossoverHalf.c_str(), host)
        && std::abs(multicompp::hostToPlain(crossover3, host) - 8500.0f) < 1.0f;
    const bool dialsParsed = multicompp::parseFetTimingText(attack, attackMiddle.c_str(), attackHost)
        && multicompp::parseFetTimingText(release, releaseTyped.c_str(), releaseHost);
    std::setlocale(LC_NUMERIC, restore.c_str());
    std::printf("host text in %s: FET Attack %s / %s / %s, FET Release %s / %s / %s (487.5: %s), Crossover 3 %s / %s, "
                "VCA Compression %s\n", commaLocale, attackSlow.c_str(), attackMiddle.c_str(), attackFast.c_str(),
                releaseSlow.c_str(), releaseMiddle.c_str(), releaseFast.c_str(), releaseTyped.c_str(),
                crossover.c_str(), crossoverHalf.c_str(), vcaText);
    require(attackSlow == "1.0" && attackMiddle == "4.0" && attackFast == "7.0",
            "FET Attack reads 1.0 / 4.0 / 7.0 at its stops and middle in a comma-decimal locale");
    require(releaseSlow == "1.0" && releaseMiddle == "4.0" && releaseFast == "7.0" && releaseTyped == "3.5",
            "FET Release reads 1.0 / 4.0 / 7.0 at its stops and middle, 3.5 at 487.5, in a comma-decimal locale");
    require(crossover == "8 kHz" && crossoverHalf == "8.5 kHz", "a crossover reads 8 kHz / 8.5 kHz in a comma-decimal locale");
    require(vcaFormatted && std::string(vcaText) == "4.0:1", "VCA Compression reads 4.0:1 in a comma-decimal locale");
    require(crossoverParsed, "the host's own text reads back in a comma-decimal locale");
    require(dialsParsed && attackHost == 0.5f && releaseHost == 487.5f,
            "the FET dials' own text reads back to the exact host values in a comma-decimal locale");
}

// The Digital and Multiband faces keep the original editor's display timing (EnhancedCompressorEditor::updateMeters,
// AnalogVUMeter::timerCallback, MultibandCompressorPanel::setBandGainReduction, CrossoverFader), stepped on fixed
// ticks so a 144 Hz display moves them as a 60 Hz one does.
void testModernFaceTiming()
{
    namespace ui = multicompp::ui_detail;
    const auto run = [](auto& state, auto advance, float value, float seconds, float fps) {
        const int frames = static_cast<int>(std::lround(seconds * fps));
        for (int i = 0; i < frames; ++i) advance(state, value, 1.0f / fps);
    };

    // Level readout: a peak shows at the next 0.2 s update, then the number falls 1.2 dB an update, never below -60.
    ui::LevelReadout readout;
    ui::advanceLevelReadout(readout, -6.0f, 0.1f);
    const bool waitsForUpdate = readout.shownDb == -60.0f;
    ui::advanceLevelReadout(readout, -40.0f, 0.1f);
    const bool showsPeak = readout.shownDb == -6.0f;
    bool steady = true;   // a level that stays keeps its number
    for (int i = 0; i < 20; ++i)
    {
        ui::advanceLevelReadout(readout, -6.0f, 0.1f);
        steady = steady && readout.shownDb == -6.0f;
    }
    run(readout, ui::advanceLevelReadout, -40.0f, 1.0f, 10.0f);
    const bool falls = std::abs(readout.shownDb - (-6.0f - 5.0f * 1.2f)) < 1.0e-4f;
    run(readout, ui::advanceLevelReadout, -100.0f, 30.0f, 10.0f);
    const bool floors = readout.shownDb == -60.0f;
    require(waitsForUpdate && showsPeak && steady && falls && floors,
            "Digital/Multiband readouts jump to the peak each 0.2 s and fall 1.2 dB an update to -60 dB");

    // VU needle: rests at 0 dB, moves in the same 60 Hz steps at any frame rate (mid-swing at 144 Hz it sits exactly
    // where the 60 Hz needle sat after the same number of steps), settles on the reading, and its peak mark holds
    // the deepest reading for 2 s.
    const ui::VuNeedle rest{};
    ui::VuNeedle at144;
    run(at144, ui::advanceVuNeedle, -10.0f, 0.1f, 144.0f);
    ui::VuNeedle at60;
    bool sameSteps = false;
    for (int i = 0; i < 12 && !sameSteps; ++i)
    {
        ui::advanceVuNeedle(at60, -10.0f, 1.0f / 60.0f);
        sameSteps = at60.position == at144.position && at60.velocity == at144.velocity;
    }
    const bool midSwing = std::abs(at144.position - 10.0f / 23.0f) > 0.02f;
    run(at60, ui::advanceVuNeedle, -10.0f, 1.0f, 60.0f);
    const bool settles = std::abs(rest.position - 20.0f / 23.0f) < 1.0e-6f && sameSteps && midSwing
        && std::abs(at60.position - 10.0f / 23.0f) < 0.005f;
    ui::VuNeedle peak;
    run(peak, ui::advanceVuNeedle, -15.0f, 0.5f, 60.0f);
    run(peak, ui::advanceVuNeedle, 0.0f, 1.0f, 60.0f);
    const bool holds = peak.peakDb == -15.0f;
    run(peak, ui::advanceVuNeedle, 0.0f, 1.0f, 60.0f);
    const bool releases = peak.peakDb == 0.0f && std::abs(peak.position - 20.0f / 23.0f) < 0.005f;
    // A reading that outlasts the hold takes its mark along when it leaves.
    ui::VuNeedle lasting;
    run(lasting, ui::advanceVuNeedle, -15.0f, 3.0f, 60.0f);
    run(lasting, ui::advanceVuNeedle, 0.0f, 0.1f, 60.0f);
    require(settles && holds && releases && lasting.peakDb == 0.0f,
            "Digital VU needle settles at the original's rate at any frame rate and holds its peak mark for 2 s");

    // Band meter, per 30 Hz step: half way down to a deeper reading, 15 % back up, a peak held 30 steps then 5 %
    // a step.
    constexpr float step = 1.0f / 30.0f;
    ui::BandGrMeter band;
    ui::advanceBandGrMeter(band, -10.0f, step);
    const bool attack = std::abs(band.shownDb + 5.0f) < 1.0e-5f && band.peakDb == band.shownDb;
    ui::advanceBandGrMeter(band, 0.0f, step);
    const bool release = std::abs(band.shownDb + 4.25f) < 1.0e-5f;
    for (int i = 0; i < 29; ++i) ui::advanceBandGrMeter(band, 0.0f, step);
    const bool peakHeld = band.peakDb == -5.0f;
    ui::advanceBandGrMeter(band, 0.0f, step);
    const bool peakFalls = std::abs(band.peakDb + 4.75f) < 1.0e-5f;
    require(attack && release && peakHeld && peakFalls,
            "Multiband band meters keep the original's 30 Hz attack, release and peak hold");

    // Crossover handles travel a logarithmic axis between the control's limits.
    const bool logAxis = std::abs(ui::crossoverFaderPosition(20.0f, 20.0f, 500.0f)) < 1.0e-6f
        && std::abs(ui::crossoverFaderPosition(500.0f, 20.0f, 500.0f) - 1.0f) < 1.0e-6f
        && std::abs(ui::crossoverFaderPosition(100.0f, 20.0f, 500.0f) - 0.5f) < 1.0e-5f
        && std::abs(ui::crossoverFaderFrequency(0.5f, 2000.0f, 16000.0f) - std::sqrt(2000.0f * 16000.0f)) < 0.01f
        && std::abs(ui::crossoverFaderPosition(ui::crossoverFaderFrequency(0.3f, 200.0f, 5000.0f), 200.0f, 5000.0f)
                    - 0.3f) < 1.0e-5f;
    require(logAxis, "Multiband crossover handles map their travel to frequency logarithmically");

    // The face shows at least two bands, repaired as the DSP repairs its snapshot (lowest disabled bands first).
    const bool none[4] = {false, false, false, false}, highOnly[4] = {false, false, false, true};
    const bool all[4] = {true, true, true, true}, outer[4] = {true, false, false, true};
    require(ui::multibandShownBands(none) == 0x3u && ui::multibandShownBands(highOnly) == 0x9u
                && ui::multibandShownBands(all) == 0xFu && ui::multibandShownBands(outer) == 0x9u,
            "Multiband shows the enabled bands, never fewer than the two the DSP plays");
    std::puts("Digital/Multiband faces: original readout, VU, band-meter and crossover timing");
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::strcmp(argv[1], "--fet-ui") == 0)
    {
        testFetFaceplateContract();
        std::puts("Multi-Comp FET faceplate test: PASS");
        return 0;
    }
    testRunGuardsSidechainPortsPerLayout();
    testModeRowFollowsHostFaces();
    testCrossoverOrderingDoesNotRatchet();
    testQuantisedFineStepFallsBackToRestingPrecision();
    testOptoSidechainHpUsesPhysicalDragDomain();
    testShippingUiHasNoDeadCrossoverDescriptor();
    testShippingUiUsesConformingHeaderWithoutUtilityBands();
    testFetFaceplateContract();
    testAuCustomViewUsesComponentBundle();
    testOptoFaceplateContract();
    testCrossoverMirrorRefreshesEveryPluginChangedValue();
    require(reviewFailureCount == 0, "review regressions are fixed");
    testHostParameterTapers();
    testParameterIntervals();
    testStrictStateValidationAndRoundTrip();
    testFactoryPresetOwnership();
    testFactoryPresetsSuitTheirProgramme();
    testHostProgramChangeAppliesBandParameters();
    testHostProgramChangeUpdatesUiMirror();
    testPresetIdentityFollowsPresetOwnership();
    testFractionalEnumUiAndDspAgreement();
    testEditorMirrorSeedsFromCurrentPluginState();
    testFractionalIntegerAutomationStaysLoadable();
    testAlphaSessionStateStaysLoadable();
    testOptoReferenceDisplayAndNoiseDefault();
    testHostNamesAndTaperedText();
    testFetTimingHostText();
    testHostTextIgnoresTheNumericLocale();
    testEverySwitchHasHostLabels();
    testModernFaceTiming();
    std::puts("Multi-Comp plugin-layer tests: PASS");
    return 0;
}
