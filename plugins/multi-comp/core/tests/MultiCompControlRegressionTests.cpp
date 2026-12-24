// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// What a control leaves in the output when it moves (a mode switch, a button, a knob or a setting made before the first
// block), and what a sidechain key and its controls do to the detectors. Every render runs as the plugin runs the core,
// with host latency padding on.
#include "MultiCompDSP.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

namespace
{
using duskaudio::MultiCompDSP;
using duskaudio::MultiCompMode;
using P = MultiCompDSP::Parameter;
using B = MultiCompDSP::MultibandParameter;
using Setup = std::function<void(MultiCompDSP&)>;
using Stereo = std::array<std::vector<float>, 2>;
constexpr int kRate = 48000;
constexpr int kBlock = 256;
constexpr double kTau = 6.283185307179586476925;
constexpr const char* kModeNames[] = {"Opto", "FET BLACK", "VCA", "Bus", "FET BLUE", "Studio VCA", "Digital", "Multiband"};
int failures = 0;

void check(const char* name, bool passed)
{
    std::printf("%s: %s\n", passed ? "PASS" : "FAIL", name);
    if (!passed) ++failures;
}

std::unique_ptr<MultiCompDSP> playing(MultiCompMode mode, const Setup& setup = {}, double rate = kRate)
{
    auto dsp = std::make_unique<MultiCompDSP>();
    dsp->setHostLatencyPadding(true);
    dsp->setMode(static_cast<int>(mode));
    dsp->setParameter(P::NoiseEnable, 0.0f);
    if (setup) setup(*dsp);
    dsp->prepare(rate, kBlock);
    return dsp;
}

// `in` (whole blocks of it) through `dsp`, with `before` told each block's first sample ahead of it, and `key` at the
// sidechain input.
Stereo play(MultiCompDSP& dsp, const Stereo& in, const std::function<void(size_t)>& before = {}, const Stereo* key = nullptr)
{
    Stereo out{std::vector<float>(in[0].size()), std::vector<float>(in[0].size())};
    for (size_t at = 0; at + kBlock <= in[0].size(); at += kBlock)
    {
        if (before) before(at);
        const float* from[] = {in[0].data() + at, in[1].data() + at};
        float* to[] = {out[0].data() + at, out[1].data() + at};
        if (key == nullptr)
            dsp.processBlock(from, to, 2, kBlock);
        else
        {
            const float* keyed[] = {(*key)[0].data() + at, (*key)[1].data() + at};
            dsp.processBlockExternal(from, keyed, to, 2, kBlock);
        }
    }
    return out;
}

Stereo tone(double frequency, double amplitude, size_t samples, double rate = kRate)
{
    Stereo s{std::vector<float>(samples), std::vector<float>(samples)};
    for (size_t i = 0; i < samples; ++i)
        s[0][i] = s[1][i] = static_cast<float>(amplitude * std::sin(kTau * frequency * static_cast<double>(i) / rate));
    return s;
}

double levelDb(const std::vector<float>& x, size_t from, size_t to)
{
    double power = 0.0;
    for (size_t i = from; i < to; ++i) power += static_cast<double>(x[i]) * x[i];
    return 10.0 * std::log10(power / static_cast<double>(to - from) + 1.0e-30);
}

double peakDb(const std::vector<float>& x, size_t from, size_t to)
{
    double peak = 0.0;
    for (size_t i = from; i < to; ++i) peak = std::max(peak, std::abs(static_cast<double>(x[i])));
    return 20.0 * std::log10(peak + 1.0e-15);
}

double largestStep(const std::vector<float>& x, size_t from, size_t to)
{
    double step = 0.0;
    for (size_t i = from; i < to; ++i) step = std::max(step, std::abs(static_cast<double>(x[i]) - x[i - 1]));
    return step;
}

double largestDifference(const Stereo& a, const Stereo& b, size_t from = 0)
{
    double difference = 0.0;
    for (size_t ch = 0; ch < 2; ++ch)
        for (size_t i = from; i < a[ch].size(); ++i)
            difference = std::max(difference, std::abs(static_cast<double>(a[ch][i]) - b[ch][i]));
    return difference;
}

// The settings the sidechain tests run the detectors at: each mode a few dB into its reduction, with a fast attack.
struct Detector { const char* name; MultiCompMode mode; float fetRatio = 0.0f, fetCurve = 0.0f; };
constexpr Detector kDetectors[] = {{"OPTO", MultiCompMode::Opto}, {"FET BLACK 4", MultiCompMode::FET},
    {"FET BLACK 20", MultiCompMode::FET, 3.0f}, {"FET BLACK ALL", MultiCompMode::FET, 4.0f},
    {"FET BLACK ALL MEASURED", MultiCompMode::FET, 4.0f, 1.0f}, {"VCA", MultiCompMode::VCA}, {"BUS", MultiCompMode::Bus},
    {"FET BLUE", MultiCompMode::FetBlue}, {"STUDIO VCA", MultiCompMode::StudioVCA}, {"DIGITAL", MultiCompMode::Digital}};
std::unique_ptr<MultiCompDSP> detecting(const Detector& c, const Setup& setup, double rate = kRate)
{
    return playing(c.mode, [&](MultiCompDSP& d) {
        d.setParameter(P::OptoPeakReduction, 60.0f);
        d.setParameter(P::FetInput, 12.0f);
        d.setParameter(P::FetRatio, c.fetRatio);
        d.setParameter(P::FetCurve, c.fetCurve);
        d.setParameter(P::VcaThreshold, -25.0f);
        d.setParameter(P::VcaRatio, duskaudio::vcaLaw::compressPosition(4.0f));
        d.setParameter(P::BusThreshold, -12.0f);
        d.setParameter(P::BusRatio, 1.0f);
        d.setParameter(P::StudioVcaThreshold, -25.0f);
        d.setParameter(P::StudioVcaRatio, 4.0f);
        d.setParameter(P::StudioVcaAttack, 1.0f);
        d.setParameter(P::DigitalThreshold, -25.0f);
        d.setParameter(P::DigitalAttack, 1.0f);
        d.setParameter(P::DigitalRatio, 4.0f);
        setup(d);
    }, rate);
}

// Every mode compressing hard enough to give Auto Makeup several dB to do, but the three the switches enter idle.
void compressingModes(MultiCompDSP& dsp)
{
    dsp.setParameter(P::OptoPeakReduction, 80.0f);
    dsp.setParameter(P::FetInput, 20.0f);
    dsp.setParameter(P::DigitalThreshold, 0.0f);
    dsp.setParameter(P::BusThreshold, 15.0f);
    dsp.setParameter(P::StudioVcaThreshold, 20.0f);
    for (int band = 0; band < 4; ++band)
    {
        dsp.setMultibandParameter(band, B::Threshold, -40.0f);
        dsp.setMultibandParameter(band, B::Ratio, 10.0f);
    }
}

// A mode entered with Auto Makeup on plays at its own level from its first sample: the old mode's makeup neither runs
// on under it nor lets go before the old mode's last samples are out (the padding plays them after the switch).
void testSwitchLeavesTheOldMakeup()
{
    constexpr size_t kSwitch = kBlock * 750;
    const Stereo in = tone(200.0, 0.25, kSwitch + 24000);
    double worst = 0.0, worstStep = 0.0;
    for (const auto from : {MultiCompMode::Opto, MultiCompMode::Multiband})
        for (const auto to : {MultiCompMode::Digital, MultiCompMode::Bus, MultiCompMode::StudioVCA})
        {
            Stereo out[2];
            size_t latency = 0;
            for (int makeup = 0; makeup < 2; ++makeup)
            {
                const auto dsp = playing(from, [makeup](MultiCompDSP& d) {
                    compressingModes(d);
                    d.setParameter(P::AutoMakeup, static_cast<float>(makeup));
                });
                out[makeup] = play(*dsp, in, [&](size_t at) { if (at == kSwitch) dsp->setMode(static_cast<int>(to)); });
                latency = static_cast<size_t>(dsp->getHostLatencySamples());
            }
            const double makeupDb = levelDb(out[1][0], kSwitch - 4800, kSwitch) - levelDb(out[0][0], kSwitch - 4800, kSwitch);
            double apart = 0.0;
            for (size_t ms = 5; ms < 50; ++ms)
            {
                const size_t at = kSwitch + latency + ms * kRate / 1000;
                apart = std::max(apart, std::abs(levelDb(out[1][0], at, at + 48) - levelDb(out[0][0], at, at + 48)));
            }
            // The fade-out (1 ms), then the mute's 128 samples: the entered mode has not come out yet.
            const double step = largestStep(out[1][0], kSwitch, kSwitch + kRate / 1000 + 128)
                / largestStep(out[1][0], kSwitch - 4800, kSwitch);
            std::printf("%s to %s with %.1f dB of Auto Makeup: %.3f dB apart from none 5 to 50 ms after the switch, "
                        "the old mode ends in steps of x%.2f its own\n", kModeNames[static_cast<int>(from)], kModeNames[static_cast<int>(to)],
                        makeupDb, apart, step);
            check("the old mode has makeup to leave behind", makeupDb > 5.0);
            worst = std::max(worst, apart);
            worstStep = std::max(worstStep, step);
        }
    check("a mode switch leaves the old mode's Auto Makeup behind", worst < 0.1);
    check("the old mode's last samples keep its Auto Makeup", worstStep < 3.0);
}

// Bus and Digital do not read the shared Mix: a switch into them is on their own from its first sample, and the dry
// that Mix let through until then fades out with the old mode.
void testSwitchLandsOnTheEnteredMix()
{
    constexpr size_t kSwitch = kBlock * 750;
    const Stereo in = tone(200.0, 0.25, kSwitch + 24000);
    const auto bend = [](const std::vector<float>& x, size_t from, size_t to) {
        double most = 0.0;
        for (size_t i = from; i < to; ++i)
            most = std::max(most, std::abs(static_cast<double>(x[i + 1]) - 2.0 * x[i] + x[i - 1]));
        return most;
    };
    double worst = 0.0, worstBend = 0.0;
    for (const auto to : {MultiCompMode::Bus, MultiCompMode::Digital})
        for (const bool makeup : {false, true})
        {
            Stereo out[2];
            size_t latency = 0;
            for (int full = 0; full < 2; ++full)   // the second plays the same switch from a Mix already at 100 %
            {
                const auto dsp = playing(MultiCompMode::Opto, [&](MultiCompDSP& d) {
                    d.setParameter(P::OptoPeakReduction, 60.0f);
                    d.setParameter(P::BusThreshold, -8.0f);
                    d.setParameter(P::BusRatio, 1.0f);
                    d.setParameter(P::Mix, full != 0 ? 100.0f : 50.0f);
                    d.setParameter(P::AutoMakeup, makeup ? 1.0f : 0.0f);
                });
                out[full] = play(*dsp, in, [&](size_t at) { if (at == kSwitch) dsp->setMode(static_cast<int>(to)); });
                latency = static_cast<size_t>(dsp->getHostLatencySamples());
            }
            double apart = 0.0;
            for (size_t ms = 5; ms < 45; ms += 5)
            {
                const size_t at = kSwitch + latency + ms * kRate / 1000;
                apart = std::max(apart, std::abs(levelDb(out[0][0], at, at + 240) - levelDb(out[1][0], at, at + 240)));
            }
            const double steady = std::max(bend(out[0][0], kSwitch - 9600, kSwitch - 100),
                                           bend(out[0][0], kSwitch + 14400, kSwitch + 23500));
            const double click = bend(out[0][0], kSwitch, kSwitch + 2880) / steady;
            std::printf("Opto at Mix 50 to %s, Auto Makeup %s: %.3f dB from its own Mix 5 to 50 ms after the switch, "
                        "bend x%.1f\n", kModeNames[static_cast<int>(to)], makeup ? "on" : "off", apart, click);
            worst = std::max(worst, apart);
            worstBend = std::max(worstBend, click);
        }
    check("a switch into a mode with its own Mix lands on that Mix", worst < 0.1);
    check("the dry a mode switch removes fades out", worstBend < 10.0);
}

// Settings at which no mode compresses the tones the switch tests play, so what is left is the switch itself.
void nearUnity(MultiCompDSP& dsp)
{
    dsp.setParameter(P::OptoPeakReduction, 0.0f);
    dsp.setParameter(P::FetInput, -20.0f);
    dsp.setParameter(P::VcaThreshold, 0.0f);
    dsp.setParameter(P::BusThreshold, 15.0f);
    dsp.setParameter(P::StudioVcaThreshold, 0.0f);
    dsp.setParameter(P::DigitalThreshold, 0.0f);
    for (int band = 0; band < 4; ++band)
    {
        dsp.setMultibandParameter(band, B::Threshold, 0.0f);
        dsp.setMultibandParameter(band, B::Ratio, 1.0f);
    }
}

struct State { const char* name; Setup set; };
struct SwitchReport
{
    double click = 0.0, settled = 0.0;
    int switches = 0, missed = 0, needless = 0;
};

// One instance through `states`, one every 100 ms and mid-block, against each state's own render. A change that moves
// the audio has to be ducked: it goes quiet, steps no more than the 1 ms fade gives the tone, and completes into the
// entered state. One that `sameAudio` says moves nothing must not be. `click` is the largest step over that bound.
void switchThrough(MultiCompMode mode, double rate, int oversampling, const std::vector<State>& states, const Stereo& tones,
                   const std::function<bool(size_t, size_t)>& sameAudio, SwitchReport& report)
{
    const size_t segment = static_cast<size_t>(rate * 0.1) / kBlock * kBlock, total = segment * states.size();
    const auto start = [&](const State& state) {
        return playing(mode, [&](MultiCompDSP& d) { nearUnity(d); d.setOversampling(oversampling); state.set(d); }, rate);
    };
    const Stereo in{std::vector<float>(tones[0].begin(), tones[0].begin() + static_cast<std::ptrdiff_t>(total)),
                    std::vector<float>(tones[1].begin(), tones[1].begin() + static_cast<std::ptrdiff_t>(total))};
    std::vector<Stereo> own;
    for (const State& state : states) own.push_back(play(*start(state), in));
    const auto dsp = start(states[0]);
    const Stereo out = play(*dsp, in, [&](size_t at) { if (at % segment == 0) states[at / segment].set(*dsp); });
    const double fade = 1.5 / (rate * 0.001);
    for (size_t k = 1; k < states.size(); ++k)
        for (size_t ch = 0; ch < 2; ++ch)
        {
            const size_t at = k * segment;
            // From the state's first sample: entered from rest, a compressor plays above its settled level at first.
            const auto bound = [&](const std::vector<float>& x) {
                double peak = 0.0;
                for (const float sample : x) peak = std::max(peak, std::abs(static_cast<double>(sample)));
                return largestStep(x, 1, total) + fade * peak;
            };
            const double click = largestStep(out[ch], at, at + segment) / std::max(bound(own[k - 1][ch]), bound(own[k][ch]));
            double settled = 0.0, quietest = 1.0;
            for (size_t i = at + segment * 3 / 4; i < at + segment; ++i)
                settled = std::max(settled, std::abs(static_cast<double>(out[ch][i]) - own[k][ch][i]));
            for (size_t from = at; from + 32 <= at + segment / 2; from += 4)
            {
                double peak = 0.0;
                for (size_t i = from; i < from + 32; ++i) peak = std::max(peak, std::abs(static_cast<double>(out[ch][i])));
                quietest = std::min(quietest, peak);
            }
            const bool same = sameAudio(k - 1, k), quiet = quietest < 1.0e-4;
            if (same ? quiet : !quiet)
            {
                ++(same ? report.needless : report.missed);
                std::printf("%s at %.0f Hz, %s to %s: %s\n", kModeNames[static_cast<int>(mode)], rate, states[k - 1].name,
                            states[k].name, same ? "ducked, and moves nothing" : "not ducked");
            }
            report.click = std::max(report.click, click);
            report.settled = std::max(report.settled, settled);
            ++report.switches;
        }
}

void report(const char* what, const SwitchReport& r)
{
    std::printf("%s: %d switches, largest step %.2fx the fade's own, settled within %.1e, %d not ducked, %d ducked for nothing\n",
                what, r.switches, r.click, r.settled, r.missed, r.needless);
}

// Mid-Side comes in and goes through the switch duck in every mode. Instant, the audio inside the oversampler and the
// latency padding was decoded as the other layout: a centred source jumped to the left at both ends, by 6 dB.
void testMidSideSwitchIsDucked()
{
    const auto layout = [](int mode) { return [mode](MultiCompDSP& d) { d.setParameter(P::StereoLinkMode, static_cast<float>(mode)); }; };
    const std::vector<State> states{{"Stereo", layout(0)}, {"Mid-Side", layout(1)}, {"Stereo", layout(0)}, {"Dual Mono", layout(2)},
                                    {"Mid-Side", layout(1)}, {"Dual Mono", layout(2)}, {"Stereo", layout(0)}};
    const auto midSide = [&](size_t k) { return std::strcmp(states[k].name, "Mid-Side") == 0; };
    SwitchReport all;
    struct Host { double rate; int oversampling; };
    for (const Host& host : {Host{48000.0, 0}, Host{48000.0, 1}, Host{48000.0, 2}, Host{192000.0, 1}})
    {
        Stereo in = tone(1000.0, 0.5, static_cast<size_t>(host.rate), host.rate);
        for (float& x : in[1]) x *= 0.5f;
        for (int mode = 0; mode < duskaudio::kMultiCompModes; ++mode)
            switchThrough(static_cast<MultiCompMode>(mode), host.rate, host.oversampling, states, in,
                          [&](size_t a, size_t b) { return midSide(a) == midSide(b); }, all);
    }
    report("Link Mode", all);
    check("Mid-Side is ducked in and out, Stereo and Dual Mono are not between them", all.missed == 0 && all.needless == 0);
    check("a Link Mode switch does not click", all.click < 1.05);
    check("a Link Mode switch completes into the entered layout", all.settled < 0.02);

    // Compressing, so that a state left from the other layout would move the image: a centred source stays centred,
    // and one on the left stays off the right.
    double worstCentred = 0.0, worstLeft = 0.0;
    for (const Host& host : {Host{48000.0, 0}, Host{48000.0, 1}, Host{48000.0, 2}, Host{192000.0, 1}})
        for (int mode = 0; mode < duskaudio::kMultiCompModes; ++mode)
            for (const bool centred : {true, false})
            {
                Stereo in = tone(1000.0, 0.25, static_cast<size_t>(host.rate * 0.6), host.rate);
                if (!centred) std::fill(in[1].begin(), in[1].end(), 0.0f);
                const auto dsp = playing(static_cast<MultiCompMode>(mode), [&](MultiCompDSP& d) {
                    d.setOversampling(host.oversampling);
                    d.setParameter(P::OptoPeakReduction, 60.0f); d.setParameter(P::FetInput, 14.0f);
                    d.setParameter(P::VcaThreshold, -25.0f); d.setParameter(P::BusThreshold, -10.0f);
                    d.setParameter(P::StudioVcaThreshold, -25.0f); d.setParameter(P::DigitalThreshold, -25.0f);
                    d.setParameter(P::DigitalLookahead, 3.0f);
                }, host.rate);
                const size_t third = static_cast<size_t>(host.rate * 0.2) / kBlock * kBlock;
                const Stereo out = play(*dsp, in, [&](size_t at) {
                    if (at % third == 0) dsp->setParameter(P::StereoLinkMode, at == third ? 1.0f : 0.0f); });
                double apart = 0.0;
                for (size_t i = 0; i < out[0].size(); ++i)
                    apart = std::max(apart, std::abs(static_cast<double>(out[1][i]) - (centred ? out[0][i] : 0.0f)));
                double& worst = centred ? worstCentred : worstLeft;
                worst = std::max(worst, apart);
            }
    std::printf("Link Mode, compressing: a centred source at most %.2e off centre, a left one %.2e on the right\n",
                worstCentred, worstLeft);
    check("a centred source stays centred through every Link Mode switch", worstCentred < 1.0e-5);
    check("a source on the left stays off the right through every Link Mode switch", worstLeft < 1.0e-5);
}

// Multiband's band buttons cut a band in or out through the switch duck, and leave alone what they do not change: a
// band that is off, and the other modes.
void testBandButtonsAreDucked()
{
    const auto button = [](int band, B which, bool down) {
        return [=](MultiCompDSP& d) {
            for (int b = 0; b < 4; ++b)
            {
                d.setMultibandParameter(b, B::Makeup, b == 0 ? 6.0f : 0.0f);
                d.setMultibandParameter(b, B::Enabled, b == 3 ? 0.0f : 1.0f);
                d.setMultibandParameter(b, B::Solo, 0.0f);
                d.setMultibandParameter(b, B::Bypass, 0.0f);
            }
            d.setMultibandParameter(band, which, down ? 1.0f : 0.0f);
        };
    };
    const State up{"none", button(0, B::Bypass, false)};
    const std::vector<State> states{up, {"LOW B", button(0, B::Bypass, true)}, up, {"LO-MID S", button(1, B::Solo, true)}, up,
                                    {"LOW off", button(0, B::Enabled, false)}, up, {"LO-MID off", button(1, B::Enabled, false)}, up,
                                    {"S of a band that is off", button(3, B::Solo, true)}, {"B of a band that is off", button(3, B::Bypass, true)}, up};
    const auto idle = [&](size_t k) { return k == 9 || k == 10 || std::strcmp(states[k].name, "none") == 0; };
    SwitchReport all;
    for (const double rate : {48000.0, 96000.0})
        switchThrough(MultiCompMode::Multiband, rate, 1, states, tone(100.0, 0.5, static_cast<size_t>(rate * 1.3), rate),
                      [&](size_t a, size_t b) { return idle(a) && idle(b); }, all);
    report("band buttons", all);
    check("a band button that moves the audio is ducked, one that does not is not", all.missed == 0 && all.needless == 0);
    check("a band button does not click", all.click < 1.05);
    check("a band button completes into its own state", all.settled < 0.02);

    SwitchReport other;
    switchThrough(MultiCompMode::Digital, 48000.0, 1, states, tone(100.0, 0.5, 62400), [](size_t, size_t) { return true; }, other);
    check("the band buttons leave the other modes alone", other.needless == 0 && other.settled == 0.0);
}

// DRIVE's curve comes in, changes and goes through the switch duck in every mode; at an amount of 0 none runs, and
// choosing one changes nothing.
void testDriveSwitchIsDucked()
{
    const auto drive = [](int curve, float amount) {
        return [=](MultiCompDSP& d) { d.setParameter(P::Distortion, static_cast<float>(curve)); d.setParameter(P::DistortionAmount, amount); };
    };
    const std::vector<State> states{{"Off", drive(0, 80.0f)}, {"Soft", drive(1, 80.0f)}, {"Hard", drive(2, 80.0f)}, {"Clip", drive(3, 80.0f)},
                                    {"Off", drive(0, 80.0f)}, {"Off at 0", drive(0, 0.0f)}, {"Soft at 0", drive(1, 0.0f)}, {"Soft at 5", drive(1, 5.0f)},
                                    {"Soft at 0", drive(1, 0.0f)}, {"Clip at 0", drive(3, 0.0f)}};
    const auto off = [&](size_t k) { return k == 0 || (k >= 4 && k != 7); };
    SwitchReport all;
    for (int mode = 0; mode < duskaudio::kMultiCompModes; ++mode)
        switchThrough(static_cast<MultiCompMode>(mode), 48000.0, 1, states, tone(200.0, mode == 1 || mode == 4 ? 4.0 : 0.9, 50000),
                      [&](size_t a, size_t b) { return off(a) && off(b); }, all);
    report("DRIVE", all);
    check("DRIVE's curves are ducked in and out, and one at an amount of 0 is not", all.missed == 0 && all.needless == 0);
    check("a DRIVE switch does not click", all.click < 1.05);
    check("a DRIVE switch completes into the entered curve", all.settled < 0.02);
}

// The gain knobs and DRIVE's AMOUNT glide: a jump of one (a typed value, a preset, stepped automation) puts no edge on a
// low tone, which would show far above its own spectrum, and ends on what the knob's new position plays by itself.
void testKnobsMoveWithoutAnEdge()
{
    static constexpr size_t kMove = kBlock * 188, kEnd = kBlock * 563;
    constexpr double kAmplitude = 0.0631;
    struct Case { const char* name; MultiCompMode mode; P control; float from, to; Setup set; double amplitude = kAmplitude; };
    const Setup none = {};
    const Setup measured = [](MultiCompDSP& d) { d.setParameter(P::FetRatio, 4.0f); d.setParameter(P::FetCurve, 1.0f); };
    const Setup measuredDual = [measured](MultiCompDSP& d) { measured(d); d.setParameter(P::StereoLinkMode, 2.0f); };
    const Setup soft = [](MultiCompDSP& d) { d.setParameter(P::Distortion, 1.0f); };
    const Case cases[] = {
        {"Opto GAIN", MultiCompMode::Opto, P::OptoGain, duskaudio::kOptoGainUnityKnob, duskaudio::kOptoGainUnityKnob + 10.0f, none},
        {"FET BLACK OUTPUT", MultiCompMode::FET, P::FetOutput, 0.0f, 4.0f, none},
        {"FET BLUE OUTPUT", MultiCompMode::FetBlue, P::FetOutput, 0.0f, 4.0f, none},
        {"VCA OUTPUT", MultiCompMode::VCA, P::VcaOutput, 0.0f, 6.0f, none},
        {"Bus MAKE-UP", MultiCompMode::Bus, P::BusMakeup, 0.0f, 6.0f, none},
        {"Bus MAKE-UP, Dual Mono", MultiCompMode::Bus, P::BusMakeup, 0.0f, 6.0f,
         [](MultiCompDSP& d) { d.setParameter(P::StereoLinkMode, 2.0f); }},
        {"Studio VCA MAKE UP", MultiCompMode::StudioVCA, P::StudioVcaOutput, 0.0f, 6.0f, none},
        {"Digital OUTPUT", MultiCompMode::Digital, P::DigitalOutput, 0.0f, 6.0f, none},
        {"Multiband OUTPUT", MultiCompMode::Multiband, P::MbOutput, 0.0f, 6.0f, none},
        {"FET BLACK INPUT", MultiCompMode::FET, P::FetInput, -20.0f, -14.0f, none},
        {"FET BLACK INPUT, All on Measured", MultiCompMode::FET, P::FetInput, -20.0f, -14.0f, measured},
        {"FET BLACK INPUT, the same in Dual Mono", MultiCompMode::FET, P::FetInput, -20.0f, -14.0f, measuredDual},
        {"FET BLUE INPUT", MultiCompMode::FetBlue, P::FetInput, -20.0f, -14.0f, none},
        {"Studio VCA INPUT", MultiCompMode::StudioVCA, P::StudioVcaInput, 0.0f, 6.0f, none},
        {"DRIVE AMOUNT, Digital", MultiCompMode::Digital, P::DistortionAmount, 20.0f, 80.0f, soft, 0.5},
        {"DRIVE AMOUNT, Opto", MultiCompMode::Opto, P::DistortionAmount, 20.0f, 80.0f, soft, 0.5},
        {"DRIVE AMOUNT, Multiband", MultiCompMode::Multiband, P::DistortionAmount, 20.0f, 80.0f, soft, 0.5}};
    // The peak above 3 kHz (8th-order Butterworth) around the move, in dB from the tone's own peak.
    const auto edgeDb = [](const std::vector<float>& x, double peak) {
        double state[4][2] = {}, edge = 0.0;
        const double w = kTau * 3000.0 / kRate, cosine = std::cos(w);
        for (size_t i = 0; i < kMove + 4800; ++i)
        {
            double y = x[i];
            for (int s = 0; s < 4; ++s)
            {
                constexpr double kQ[] = {0.50979558, 0.60134489, 0.89997622, 2.56291545};
                const double alpha = std::sin(w) / (2.0 * kQ[s]), n = 1.0 + alpha;
                const double b0 = (1.0 + cosine) / 2.0 / n, b1 = -(1.0 + cosine) / n, in = y;
                y = b0 * in + state[s][0];
                state[s][0] = b1 * in + 2.0 * cosine / n * y + state[s][1];
                state[s][1] = b0 * in - (1.0 - alpha) / n * y;
            }
            if (i >= kMove - 200) edge = std::max(edge, std::abs(y));
        }
        return 20.0 * std::log10(edge / peak + 1.0e-15);
    };
    double worst = -300.0, worstEnd = 0.0;
    const auto report = [&](const char* name, double amplitude, const std::function<std::unique_ptr<MultiCompDSP>(bool)>& start,
                            const Setup& move) {
        const Stereo in = tone(200.0, amplitude, kEnd);
        const auto dsp = start(false);
        const Stereo out = play(*dsp, in, [&](size_t at) { if (at == kMove) move(*dsp); });
        const Stereo there = play(*start(true), in);
        double peak = 0.0;
        for (size_t i = kEnd - 4800; i < kEnd; ++i) peak = std::max(peak, std::abs(static_cast<double>(out[0][i])));
        const double edge = edgeDb(out[0], peak), end = largestDifference(out, there, kEnd - 4800) / peak;
        std::printf("%-38s one jump: %.1f dB above 3 kHz, ends %.2g from the new position's own\n", name, edge, end);
        worst = std::max(worst, edge);
        worstEnd = std::max(worstEnd, end);
    };
    for (const Case& c : cases)
        report(c.name, c.amplitude, [&](bool moved) {
            return playing(c.mode, [&](MultiCompDSP& d) {
                nearUnity(d);
                if (c.set) c.set(d);
                d.setParameter(c.control, moved ? c.to : c.from);
            });
        }, [&](MultiCompDSP& d) { d.setParameter(c.control, c.to); });
    for (const bool solo : {false, true})   // S runs the band loop that also serves B, a key and a band that is off
        report(solo ? "Multiband LOW MAKE-UP, on S" : "Multiband LOW MAKE-UP", kAmplitude, [&](bool moved) {
            return playing(MultiCompMode::Multiband, [&](MultiCompDSP& d) {
                nearUnity(d);
                d.setMultibandParameter(0, B::Solo, solo ? 1.0f : 0.0f);
                d.setMultibandParameter(0, B::Makeup, moved ? 6.0f : 0.0f);
            });
        }, [](MultiCompDSP& d) { d.setMultibandParameter(0, B::Makeup, 6.0f); });
    check("a gain knob or DRIVE's AMOUNT moves without an edge", worst < -50.0);
    check("a moved knob ends where it was set", worstEnd < 1.0e-4);

    // A mode is entered at its own knobs, not on the way to them from the last mode's.
    double entered = 0.0;
    for (const auto to : {MultiCompMode::Digital, MultiCompMode::StudioVCA, MultiCompMode::Multiband})
    {
        const Stereo in = tone(1000.0, kAmplitude, kEnd);
        const auto dsp = playing(MultiCompMode::VCA, [](MultiCompDSP& d) {
            nearUnity(d);
            d.setParameter(P::VcaOutput, 12.0f);
            d.setParameter(P::DigitalOutput, -12.0f);
            d.setParameter(P::StudioVcaOutput, -12.0f);
            d.setParameter(P::StudioVcaInput, -6.0f);
            d.setParameter(P::MbOutput, -12.0f);
        });
        const Stereo out = play(*dsp, in, [&](size_t at) { if (at == kMove) dsp->setMode(static_cast<int>(to)); });
        const size_t from = kMove + static_cast<size_t>(dsp->getHostLatencySamples()) + 5 * kRate / 1000;
        for (size_t at = from; at < from + 960; at += 48)
            entered = std::max(entered, std::abs(levelDb(out[0], at, at + 48) - levelDb(out[0], kEnd - 9600, kEnd - 4800)));
    }
    std::printf("VCA at OUTPUT +12 dB to a mode at -12 dB: within %.3f dB of it 5 to 25 ms after the switch\n", entered);
    check("a mode is entered at its own gain knobs", entered < 0.1);
}

// Auto Makeup weighs the first window it measures like any other. At a hard start that window holds the attack, before
// the compressor has reduced anything; taken as the whole average it held the makeup 2 to 11 dB down for seconds.
void testAutoMakeupStartsOnTheProgramme()
{
    duskaudio::MultiCompAutoGainMatcher matcher;
    matcher.prepare(kRate);
    float gain = matcher.update(0.5f, 0.5f, 64);   // a hit the compressor has not caught yet
    for (int window = 0; window < 2 * kRate / 64; ++window) gain = matcher.update(0.1f, 0.05f, 64);
    const double matched = 20.0 * std::log10(static_cast<double>(gain));
    std::printf("Auto Makeup two seconds after an unmatched window: %.3f dB of the 6.021 dB asked\n", matched);
    check("one unmatched window does not hold Auto Makeup back", std::abs(matched - 6.021) < 0.5);

    std::uint32_t seed = 1;
    Stereo in{std::vector<float>(kRate * 14), std::vector<float>(kRate * 14)};
    for (size_t i = 0; i < in[0].size(); ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        in[0][i] = in[1][i] = 0.2f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
    }
    struct Case { MultiCompMode mode; P control; float value; };
    double worst = 0.0;
    for (const auto& c : {Case{MultiCompMode::Opto, P::OptoPeakReduction, 60.0f}, Case{MultiCompMode::FET, P::FetInput, 20.0f},
                          Case{MultiCompMode::VCA, P::VcaThreshold, -30.0f}, Case{MultiCompMode::Digital, P::DigitalThreshold, -35.0f}})
    {
        const auto dsp = playing(c.mode, [&](MultiCompDSP& d) {
            d.setParameter(c.control, c.value);
            d.setParameter(P::AutoMakeup, 1.0f);
        });
        const Stereo out = play(*dsp, in);
        const double early = levelDb(out[0], kRate, 2 * kRate) - levelDb(out[0], 12 * kRate, 14 * kRate - kBlock);
        std::printf("%s with Auto Makeup: second 1 to 2 plays %+.2f dB from second 12 to 14\n",
                    kModeNames[static_cast<int>(c.mode)], early);
        worst = std::max(worst, std::abs(early));
    }
    check("Auto Makeup is near its settled gain after a second", worst < 3.0);
}

// A setting made after prepare() or reset() and before the first block (a host that activates before it hands over the
// session's values) is there from the first sample, as one made before them is: nothing has played yet to glide from.
void testSettingsBeforeTheFirstBlockHoldFromIt()
{
    struct Case { const char* name; MultiCompMode mode; Setup set; };
    const Case cases[] = {
        {"Bypass", MultiCompMode::Opto, [](MultiCompDSP& d) { d.setBypass(true); }},
        {"Bypass off", MultiCompMode::Bus, [](MultiCompDSP& d) { d.setBypass(false); }},
        {"Mix", MultiCompMode::FET, [](MultiCompDSP& d) { d.setParameter(P::Mix, 0.0f); }},
        {"BUS Mix", MultiCompMode::Bus, [](MultiCompDSP& d) { d.setParameter(P::BusMix, 0.0f); }},
        {"Digital Mix", MultiCompMode::Digital, [](MultiCompDSP& d) { d.setParameter(P::DigitalMix, 20.0f); }},
        {"Multiband Mix", MultiCompMode::Multiband, [](MultiCompDSP& d) { d.setParameter(P::MbMix, 0.0f); }},
        {"crossovers", MultiCompMode::Multiband, [](MultiCompDSP& d) {
             d.setParameter(P::Crossover1, 90.0f); d.setParameter(P::Crossover2, 700.0f); d.setParameter(P::Crossover3, 9000.0f); }},
        {"Mode and its Mix", MultiCompMode::Opto, [](MultiCompDSP& d) {
             d.setMode(static_cast<int>(MultiCompMode::Bus)); d.setParameter(P::BusMix, 30.0f); }}};
    const Stereo in = tone(330.0, 0.5, 48000);
    double worst = 0.0;
    for (const Case& c : cases)
    {
        const auto levels = [&](MultiCompDSP& d) {
            d.setParameter(P::OptoPeakReduction, 70.0f); d.setParameter(P::FetInput, 20.0f); d.setParameter(P::BusThreshold, -15.0f);
            d.setParameter(P::DigitalThreshold, -30.0f);
            for (int band = 0; band < 4; ++band)
                d.setMultibandParameter(band, B::Threshold, -30.0f);
            if (std::strcmp(c.name, "Bypass off") == 0) d.setBypass(true);
        };
        const auto wanted = play(*playing(c.mode, [&](MultiCompDSP& d) { levels(d); c.set(d); }), in);
        const auto after = playing(c.mode, levels);
        c.set(*after);
        const double prepared = largestDifference(play(*after, in), wanted);
        const auto restarted = playing(c.mode, levels);
        play(*restarted, in);
        restarted->reset();
        c.set(*restarted);
        const double reset = largestDifference(play(*restarted, in), wanted);
        std::printf("%s set after prepare() %.6f, after reset() %.6f from the same set before\n", c.name, prepared, reset);
        worst = std::max({worst, prepared, reset});
    }
    check("a setting made before the first block holds from its first sample", worst == 0.0);
}

// The sidechain high-pass starts from rest wherever it starts running: a mode without it, or its own control at 0,
// left the key from before inside it, a burst of bass for the detector that is no longer there.
void testSidechainHighPassStartsFromRest()
{
    constexpr size_t kAway = kBlock * 188, kBack = kAway + kBlock * 282, kEnd = kBack + 24000;
    double worst = 0.0;
    for (const auto mode : {MultiCompMode::Opto, MultiCompMode::Digital, MultiCompMode::Bus})
    {
        Stereo out[2];
        for (int bass = 0; bass < 2; ++bass)
        {
            Stereo in = tone(1000.0, 0.02, kEnd);
            for (size_t i = 0; i < kBack; ++i)
                in[0][i] = in[1][i] = i < kAway && bass != 0
                    ? static_cast<float>(0.7 * std::sin(kTau * 41.0 * static_cast<double>(i) / kRate)) : 0.0f;
            const auto dsp = playing(mode, [](MultiCompDSP& d) {
                d.setParameter(P::SidechainHP, 60.0f);
                d.setParameter(P::OptoPeakReduction, 70.0f);
                d.setParameter(P::DigitalThreshold, -40.0f);
                d.setParameter(P::BusThreshold, -15.0f);
            });
            out[bass] = play(*dsp, in, [&](size_t at) {
                if (at == kAway) dsp->setMode(static_cast<int>(MultiCompMode::FET));
                if (at == kBack) dsp->setMode(static_cast<int>(mode));
            });
        }
        double apart = 0.0;
        for (size_t at = kBack + 480; at + 480 <= kEnd - kBlock; at += 480)
            apart = std::max(apart, std::abs(levelDb(out[1][0], at, at + 480) - levelDb(out[0][0], at, at + 480)));
        std::printf("%s entered again with SC HP on: %.4f dB between bass and silence before it left\n",
                    kModeNames[static_cast<int>(mode)], apart);
        worst = std::max(worst, apart);
    }
    check("a mode is entered with its sidechain high-pass at rest", worst < 0.1);

    double loudest = 0.0;
    for (const auto mode : {MultiCompMode::Opto, MultiCompMode::Digital, MultiCompMode::Bus})
    {
        const auto dsp = playing(mode, [](MultiCompDSP& d) {
            d.setParameter(P::SidechainHP, 60.0f);
            d.setParameter(P::GlobalSidechainListen, 1.0f);
        });
        Stereo in = tone(41.0, 0.7, kBack);
        for (size_t i = kAway - 4 * kBlock; i < kBack; ++i) in[0][i] = in[1][i] = 0.0f;
        const Stereo out = play(*dsp, in, [&](size_t at) {
            if (at == kAway - 5 * kBlock) dsp->setParameter(P::SidechainHP, 0.0f);
            if (at == kAway + 40 * kBlock) dsp->setParameter(P::SidechainHP, 60.0f);
        });
        const double peak = largestStep(out[0], kAway + 40 * kBlock, kBack);
        std::printf("%s's high-pass switched on in silence: SC Listen steps by up to %.3g\n",
                    kModeNames[static_cast<int>(mode)], peak);
        loudest = std::max(loudest, peak);
    }
    check("the sidechain high-pass switched on in silence stays silent", loudest < 1.0e-6);
}

// Buffers may alias, on the same channel or crossed (output 0 on input 1).
void testAliasedBuffersPlayAsSeparateOnes()
{
    constexpr int kBlocks = 40;
    std::uint32_t seed = 9;
    const auto noise = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.0f - 0.5f;
    };
    Stereo in{std::vector<float>(kBlock * kBlocks), std::vector<float>(kBlock * kBlocks)};
    for (size_t i = 0; i < in[0].size(); ++i) { in[0][i] = noise(); in[1][i] = 0.4f * noise(); }
    double worst = 0.0;
    for (int mode = 0; mode < duskaudio::kMultiCompModes; ++mode)
        for (int link = 0; link < 3; ++link)
        {
            Stereo wanted;
            for (int crossed = -1; crossed < 2; ++crossed)   // separate buffers, then the same channel's, then the other's
            {
                const auto dsp = playing(static_cast<MultiCompMode>(mode), [&](MultiCompDSP& d) {
                    d.setParameter(P::StereoLinkMode, static_cast<float>(link));
                    d.setParameter(P::OptoPeakReduction, 50.0f);
                    d.setParameter(P::FetInput, 10.0f);
                    d.setParameter(P::FetRatio, 4.0f);
                    d.setParameter(P::VcaThreshold, -25.0f);
                    d.setParameter(P::BusThreshold, -10.0f);
                    d.setParameter(P::StudioVcaThreshold, -25.0f);
                    d.setParameter(P::DigitalThreshold, -25.0f);
                });
                if (crossed < 0) { wanted = play(*dsp, in); continue; }
                double apart = 0.0;
                for (size_t at = 0; at < in[0].size(); at += kBlock)
                {
                    std::array<std::array<float, kBlock>, 2> buffer;
                    for (size_t ch = 0; ch < 2; ++ch) std::copy_n(in[ch].data() + at, kBlock, buffer[ch].data());
                    const float* from[] = {buffer[0].data(), buffer[1].data()};
                    float* to[] = {buffer[crossed == 0 ? 0 : 1].data(), buffer[crossed == 0 ? 1 : 0].data()};
                    dsp->processBlock(from, to, 2, kBlock);
                    for (size_t ch = 0; ch < 2; ++ch)
                        for (size_t i = 0; i < kBlock; ++i)
                            apart = std::max(apart, std::abs(static_cast<double>(to[ch][i]) - wanted[ch][at + i]));
                }
                if (apart > 0.0)
                    std::printf("%s, link mode %d: %s buffers play %.3g apart from separate ones\n", kModeNames[mode], link,
                                crossed == 0 ? "in-place" : "crossed", apart);
                worst = std::max(worst, apart);
            }
        }
    check("aliased buffers play as separate ones", worst == 0.0);
}

// An external key that carries the track itself compresses as the internal key does, at every oversampling setting. Read
// from the host samples, it ran 31 to 33 of them ahead of the audio at 2X and 4X in OPTO and the FETs: a lookahead that
// OFF did not have.
void testExternalKeyDetectsWithTheAudio()
{
    constexpr size_t kHit = kBlock * 94;
    Stereo in{std::vector<float>(kHit * 5), std::vector<float>(kHit * 5)};
    std::uint32_t seed = 3;
    for (size_t i = 0; i < in[0].size(); ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        const double noise = static_cast<double>(seed >> 8) / 8388608.0 - 1.0, t = static_cast<double>(i % kHit) / kRate;
        in[0][i] = in[1][i] = static_cast<float>(0.6 * std::exp(-t / 0.04) * (0.7 * std::sin(kTau * 190.0 * t) + 0.45 * noise)
                                                 + 0.001 * std::sin(kTau * 500.0 * static_cast<double>(i) / kRate));
    }
    double worst = 0.0;
    for (const auto& c : kDetectors)
        for (int oversampling = 0; oversampling < 3; ++oversampling)
        {
            double front[2] = {0.0, 0.0};
            for (int external = 0; external < 2; ++external)
            {
                const auto dsp = detecting(c, [&](MultiCompDSP& d) {
                    d.setOversampling(oversampling);
                    d.setParameter(P::ExternalSidechain, static_cast<float>(external));
                });
                const auto out = play(*dsp, in, {}, external != 0 ? &in : nullptr);
                for (size_t hit = 2; hit < 5; ++hit)
                {
                    const size_t at = hit * kHit + static_cast<size_t>(dsp->getHostLatencySamples());
                    front[external] += peakDb(out[0], at - 2, at + 144) / 3.0;
                }
            }
            std::printf("%-22s setting %d: the front of a hit, external key less internal %+.2f dB\n", c.name, oversampling,
                        front[1] - front[0]);
            worst = std::max(worst, std::abs(front[1] - front[0]));
        }
    check("an external key equal to the track compresses as the track does", worst < 0.25);
}

// The sidechain EQ acts on every detector, on the track's own signal as on an external key. FET BLACK, FET BLUE and
// STUDIO VCA detected on the audio itself, whatever the shelves were set to.
void testSidechainShelvesReachEveryDetector()
{
    Stereo in{std::vector<float>(kBlock * 375), std::vector<float>(kBlock * 375)};
    for (size_t i = 0; i < in[0].size(); ++i)
    {
        const double t = static_cast<double>(i) / kRate;
        in[0][i] = in[1][i] = static_cast<float>((std::fmod(t, 0.5) < 0.25 ? 1.0 : 0.2)
                                                 * (0.42 * std::sin(kTau * 60.0 * t) + 0.09 * std::sin(kTau * 7300.0 * t)));
    }
    double least = 1.0e9, apart = 0.0, step = 0.0;
    for (const auto& c : kDetectors)
        for (int external = 0; external < 2; ++external)
        {
            const auto level = [&](float gain) {
                const auto dsp = detecting(c, [&](MultiCompDSP& d) {
                    d.setParameter(P::ExternalSidechain, static_cast<float>(external));
                    d.setParameter(P::ScLowFreq, 500.0f);
                    d.setParameter(P::ScLowGain, gain);
                });
                return levelDb(play(*dsp, in, {}, external != 0 ? &in : nullptr)[0], kRate / 2, in[0].size());
            };
            static double own = 0.0;
            const double flat = level(0.0f), cut = level(-12.0f) - flat, barely = level(0.01f) - flat;
            std::printf("%-22s %s key: LOW GAIN -12 dB moves the output %+.2f dB, 0.01 dB moves it %+.3f dB\n", c.name,
                        external != 0 ? "external" : "internal", cut, barely);
            if (external == 0) own = cut;
            else apart = std::max(apart, std::abs(cut - own));
            least = std::min(least, cut);
            step = std::max(step, std::abs(barely));
        }
    check("cutting the bass out of the key eases every detector off a bass-heavy track", least > 1.0);
    check("the shelves do as much on the track's own signal as on an external key", apart < 0.5);
    check("a shelf leaves 0 dB without a step", step < 0.05);
}

// A shelf that goes back to 0 dB runs out in the key as it does for an external one, for the detectors that read the
// audio itself while both are flat. They went over to it at once: up to 1.7 dB off for the 5 ms behind the change, with an
// edge.
// (Not FET BLACK's Measured arm, whose external key is 0.2 dB off at any setting of the shelves.)
void testAShelfBackAtZeroRunsOut()
{
    constexpr size_t kChange = kBlock * 188;   // behind a peak of the tone, where the low shelf holds the most
    const Stereo in = tone(60.0, 0.3, kChange + 4 * kBlock);
    double worst = 0.0;
    for (const auto& c : kDetectors)
    {
        if (c.mode != MultiCompMode::FET && c.mode != MultiCompMode::FetBlue && c.mode != MultiCompMode::StudioVCA) continue;
        if (c.fetCurve != 0.0f) continue;
        for (const P shelf : {P::ScLowGain, P::ScHighGain})
            for (const float gain : {-12.0f, 12.0f})
            {
                Stereo out[2];
                for (int external = 0; external < 2; ++external)
                {
                    const auto dsp = detecting(c, [&](MultiCompDSP& d) {
                        d.setParameter(P::ExternalSidechain, static_cast<float>(external));
                        d.setParameter(P::FetAttack, 0.02f);
                        d.setParameter(P::StudioVcaAttack, 0.3f);
                        d.setParameter(shelf, gain);
                    });
                    out[external] = play(*dsp, in, [&](size_t at) { if (at == kChange) dsp->setParameter(shelf, 0.0f); },
                                         external != 0 ? &in : nullptr);
                }
                const double before = peakDb(out[1][0], kChange - kRate / 10, kChange);
                const double off = 20.0 * std::log10(largestDifference(out[0], out[1], kChange) + 1.0e-15) - before;
                std::printf("%-22s %s GAIN %+.0f dB to 0: %.1f dB under the tone off an external key\n", c.name,
                            shelf == P::ScLowGain ? "LOW" : "HIGH", gain, -off);
                worst = std::max(worst, std::pow(10.0, off / 20.0));
            }
    }
    check("a shelf that goes back to 0 dB runs out in the key", worst < 1.0e-3);

    // A new start in the middle of that has nothing left to run out.
    bool afresh = true;
    for (const auto& c : kDetectors)
    {
        const auto used = detecting(c, [](MultiCompDSP& d) { d.setParameter(P::ScLowGain, 12.0f); });
        play(*used, in);
        used->setParameter(P::ScLowGain, 0.0f);
        play(*used, tone(60.0, 0.3, kBlock));
        used->prepare(kRate, kBlock);
        afresh = afresh && play(*used, in) == play(*detecting(c, [](MultiCompDSP&) {}), in);
    }
    check("a shelf's tail does not outlast a new start", afresh);
}

// The corner of a shelf at 0 dB changes nothing, at any rate. A flat high shelf can round and then always holds a little
// (5e-6 at a 2.5 kHz corner and 192 kHz); taken for the tail of a shelf that was off 0 dB, that switched FET BLACK's
// Measured arm between the key and the audio from block to block, 67 dB under this audio.
void testAFlatShelfsCornerChangesNothing()
{
    double worst = -300.0;
    for (const double rate : {48000.0, 96000.0, 192000.0})
    {
        // Two tones that go loud and soft, the right channel 3 dB down: the detectors keep moving.
        Stereo in = tone(300.0, 0.3, static_cast<size_t>(rate) / kBlock * kBlock, rate);
        const Stereo second = tone(1370.0, 0.2, in[0].size(), rate);
        for (size_t i = 0; i < in[0].size(); ++i)
        {
            const float level = std::fmod(static_cast<double>(i) / rate, 0.25) < 0.1 ? 1.0f : 0.2f;
            in[0][i] = level * (in[0][i] + second[0][i]);
            in[1][i] = 0.7f * in[0][i];
        }
        for (const auto& c : kDetectors)
        {
            Stereo out[2];
            for (int low = 0; low < 2; ++low)
                out[low] = play(*detecting(c, [&](MultiCompDSP& d) { d.setParameter(P::ScHighFreq, low != 0 ? 2500.0f : 8000.0f); },
                                           rate), in);
            const double off = 20.0 * std::log10(largestDifference(out[0], out[1]) + 1.0e-15) - peakDb(out[0][0], 0, in[0].size());
            if (off > -100.0) std::printf("%-22s %3.0f kHz: %.1f dB under the audio\n", c.name, rate / 1000.0, -off);
            worst = std::max(worst, off);
        }
    }
    std::printf("A flat shelf's corner: %.1f dB under the audio at most\n", -worst);
    check("the corner of a shelf at 0 dB changes nothing", worst < -100.0);
}

// The sidechain EQ and TRUE PEAK move both channels of a fully linked pair alike. FET BLACK's All buttons played them to
// the quieter channel only.
void testKeyControlsKeepTheImage()
{
    Stereo in{std::vector<float>(kBlock * 375), std::vector<float>(kBlock * 375)};
    for (size_t i = 0; i < in[0].size(); ++i)
    {
        const double t = static_cast<double>(i) / kRate;
        in[0][i] = static_cast<float>(0.3 * std::sin(kTau * 80.0 * t) + 0.12 * std::sin(kTau * 9000.0 * t));
        in[1][i] = 0.7079f * in[0][i];
    }
    struct Move { const char* name; P control; float value; };
    double worst = 0.0;
    for (const auto& c : kDetectors)
    {
        double flat = 0.0;
        for (const auto& m : {Move{"nothing", P::ScLowGain, 0.0f}, Move{"LOW GAIN -12 dB", P::ScLowGain, -12.0f},
                              Move{"LOW GAIN +12 dB", P::ScLowGain, 12.0f}, Move{"HIGH GAIN +12 dB", P::ScHighGain, 12.0f},
                              Move{"TRUE PEAK", P::TruePeakEnable, 1.0f}})
        {
            const auto dsp = detecting(c, [&](MultiCompDSP& d) {
                d.setParameter(P::StereoLink, 100.0f);
                d.setParameter(P::ScLowFreq, 500.0f);
                d.setParameter(m.control, m.value);
            });
            const auto out = play(*dsp, in);
            const double balance = levelDb(out[0], kRate, in[0].size()) - levelDb(out[1], kRate, in[0].size());
            if (m.value == 0.0f) { flat = balance; continue; }
            if (std::abs(balance - flat) > 0.02)
                std::printf("%-22s %s moves the balance %+.2f dB\n", c.name, m.name, balance - flat);
            worst = std::max(worst, std::abs(balance - flat));
        }
    }
    std::printf("Key controls at LINK 100: the balance moves by %.3f dB at most\n", worst);
    check("the key's controls keep the stereo image of a linked pair", worst < 0.05);
}
} // namespace

int main(int argc, char** argv)
{
    int ran = 0;
    const auto selected = [&](const char* name) {
        const bool runs = argc == 1 || (argc == 2 && std::strcmp(argv[1], name) == 0);
        ran += runs;
        return runs;
    };
    if (selected("--switch-makeup")) testSwitchLeavesTheOldMakeup();
    if (selected("--switch-mix")) testSwitchLandsOnTheEnteredMix();
    if (selected("--mid-side")) testMidSideSwitchIsDucked();
    if (selected("--bands")) testBandButtonsAreDucked();
    if (selected("--drive")) testDriveSwitchIsDucked();
    if (selected("--knobs")) testKnobsMoveWithoutAnEdge();
    if (selected("--auto-makeup")) testAutoMakeupStartsOnTheProgramme();
    if (selected("--first-block")) testSettingsBeforeTheFirstBlockHoldFromIt();
    if (selected("--high-pass")) testSidechainHighPassStartsFromRest();
    if (selected("--aliased")) testAliasedBuffersPlayAsSeparateOnes();
    if (selected("--key-timing")) testExternalKeyDetectsWithTheAudio();
    if (selected("--key-shelves")) testSidechainShelvesReachEveryDetector();
    if (selected("--key-shelf-tail")) testAShelfBackAtZeroRunsOut();
    if (selected("--key-shelf-corner")) testAFlatShelfsCornerChangesNothing();
    if (selected("--key-image")) testKeyControlsKeepTheImage();
    if (ran == 0)
    {
        std::printf("Control regression: no such test, or more than one named\n");
        return 2;
    }
    std::printf("Control regression failures: %d\n", failures);
    return failures == 0 ? 0 : 1;
}
