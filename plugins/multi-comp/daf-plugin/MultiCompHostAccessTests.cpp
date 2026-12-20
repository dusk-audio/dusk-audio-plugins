// Copyright (C) 2026 Dusk Audio , GNU GPL v3.0 or later (see repository LICENSE).
// Multi-Comp 2 as a host builds it into its own binary: DAF's static target with MULTICOMP2_EMBEDDED_UI on every
// source, and the instance reached through MultiCompAccess.hpp. The plug-in is the production class
// (MultiCompPlugin.cpp and DAF's DafPluginMain.cpp are sources of this target, see CMakeLists.txt).
#include "DafPluginInternal.hpp"
#include "MultiCompAccess.hpp"
#include "MultiCompParams.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <string>
#include <vector>

static_assert(DAF_UI_DEFAULT_WIDTH == 1120 && DAF_UI_DEFAULT_HEIGHT == 336,
              "a host that embeds the editor opens it at the canvas without the header");

// Heap allocations made while armed: multiCompResetHost() runs on a host's audio thread.
static std::atomic<bool> gCountAllocations{false};
static std::atomic<int> gAllocations{0};

void* operator new(std::size_t size)
{
    if (gCountAllocations.load(std::memory_order_relaxed))
        gAllocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(size != 0 ? size : 1))
        return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace
{
using multicompp::ParamId;
constexpr uint32_t pid(ParamId p) { return static_cast<uint32_t>(p); }
constexpr uint32_t kBlock = 256;
constexpr double kSampleRate = 48000.0;

int failures = 0;
void check(bool ok, const char* name)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    failures += ok ? 0 : 1;
}

std::unique_ptr<DAF_NAMESPACE::PluginExporter> makePlugin()
{
    DAF_NAMESPACE::d_nextBufferSize = kBlock;
    DAF_NAMESPACE::d_nextSampleRate = kSampleRate;
    return std::make_unique<DAF_NAMESPACE::PluginExporter>(nullptr, nullptr, nullptr, nullptr);
}

// The editor's face mask: every mode until the host narrows it, an empty mask is every mode again, and it restricts
// nothing but the editor: the Mode parameter and the state take a mode outside it.
void faceMask()
{
    const auto plugin = makePlugin();
    void* const instance = plugin->getInstancePointer();
    const uint32_t initial = multiCompGetHostFaces(instance);
    multiCompSetHostFaces(instance, 0x07u);
    const uint32_t strip = multiCompGetHostFaces(instance);
    multiCompSetHostFaces(instance, 1u << 3);
    const uint32_t bus = multiCompGetHostFaces(instance);
    multiCompSetHostFaces(instance, 1u << 7);
    const uint32_t mastering = multiCompGetHostFaces(instance);
    multiCompSetHostFaces(instance, 0u);
    const uint32_t empty = multiCompGetHostFaces(instance);
    multiCompSetHostFaces(instance, 0x107u);
    const uint32_t extraBit = multiCompGetHostFaces(instance);
    multiCompSetHostFaces(instance, 0xFFFFFF00u);
    const uint32_t noMode = multiCompGetHostFaces(instance);
    std::printf("host faces: default %#x, strip %#x, bus %#x, mastering %#x, empty %#x, 0x107 %#x, 0xFFFFFF00 %#x\n",
                initial, strip, bus, mastering, empty, extraBit, noMode);
    check(initial == 0xFFu, "a new instance offers all eight modes");
    check(strip == 0x07u && bus == 0x08u && mastering == 0x80u, "a face mask reads back as it was set");
    check(empty == 0xFFu && noMode == 0xFFu && extraBit == 0x07u,
          "a mask with none of the eight modes is every mode, and bits past them are dropped");

    multiCompSetHostFaces(nullptr, 0x07u);
    multiCompSetHostChannels(nullptr, 1);
    check(multiCompGetHostFaces(nullptr) == 0xFFu, "no instance: every mode, and the setters do nothing");

    const std::string unmasked = plugin->getStateValue("parameters").buffer();
    multiCompSetHostFaces(instance, 1u << 3);
    const bool sameState = unmasked == plugin->getStateValue("parameters").buffer();
    bool everyMode = true;
    for (int mode = 0; mode < 8; ++mode)
    {
        plugin->setParameterValue(pid(ParamId::Mode), static_cast<float>(mode));
        everyMode = everyMode && plugin->getParameterValue(pid(ParamId::Mode)) == static_cast<float>(mode);
    }
    check(sameState && everyMode, "the mask leaves the state and the Mode parameter alone");
}

// The host's mode-row button: none on a new instance, kept as set with its context and both functions, taken away by
// a null button or one without a state function, and nothing without an instance. The state the plug-in saves and
// the parameters ignore it.
bool probeState(void*, char* caption, std::size_t size)
{
    std::snprintf(caption, size, "SIDECHAIN");
    return false;
}
void probePressed(void*, float, float, float, float) {}

void hostButton()
{
    const auto plugin = makePlugin();
    void* const instance = plugin->getInstancePointer();
    const MultiCompHostButton initial = multiCompGetHostButton(instance);
    const std::string before = plugin->getStateValue("parameters").buffer();
    int context = 0;
    MultiCompHostButton set;
    set.context = &context;
    set.state = probeState;
    set.pressed = probePressed;
    multiCompSetHostButton(instance, &set);
    const MultiCompHostButton kept = multiCompGetHostButton(instance);
    const bool sameState = before == plugin->getStateValue("parameters").buffer();
    multiCompSetHostButton(instance, nullptr);
    const MultiCompHostButton cleared = multiCompGetHostButton(instance);
    multiCompSetHostButton(instance, &set);
    MultiCompHostButton stateless = set;
    stateless.state = nullptr;
    multiCompSetHostButton(instance, &stateless);
    const MultiCompHostButton dropped = multiCompGetHostButton(instance);
    multiCompSetHostButton(nullptr, &set);
    const MultiCompHostButton none = multiCompGetHostButton(nullptr);
    const auto empty = [](const MultiCompHostButton& b)
    { return b.context == nullptr && b.state == nullptr && b.pressed == nullptr; };
    std::printf("host button: new empty=%d, kept=%d, null clears=%d, stateless clears=%d, no instance empty=%d\n",
                empty(initial), kept.context == &context && kept.state == probeState && kept.pressed == probePressed,
                empty(cleared), empty(dropped), empty(none));
    check(empty(initial), "a new instance has no host button");
    check(kept.context == &context && kept.state == probeState && kept.pressed == probePressed,
          "the host button reads back as it was set");
    check(empty(cleared) && empty(dropped), "a null button, or one without a state function, takes it away");
    check(empty(none), "no instance: no host button, and setting one does nothing");
    check(sameState, "the host button leaves the state alone");
}

struct Run { float peak[2]; bool finite; };

// Blocks of a 1 kHz tone through `channels` main channels and nothing else: every other port is a null pointer, so
// a read or a write past the layout faults.
Run runTone(DAF_NAMESPACE::PluginExporter& plugin, int channels, int blocks)
{
    std::vector<float> in[2], out[2];
    for (int ch = 0; ch < channels; ++ch) { in[ch].resize(kBlock); out[ch].assign(kBlock, 0.0f); }
    const float* inputs[4] = {in[0].data(), channels == 2 ? in[1].data() : nullptr, nullptr, nullptr};
    float* outputs[2] = {out[0].data(), channels == 2 ? out[1].data() : nullptr};
    Run result{{0.0f, 0.0f}, true};
    uint32_t n = 0;
    for (int block = 0; block < blocks; ++block)
    {
        for (uint32_t i = 0; i < kBlock; ++i, ++n)
        {
            const double phase = 2.0 * 3.14159265358979323846 * 1000.0 * n / kSampleRate;
            const float tone = 0.5f * static_cast<float>(std::sin(phase));
            for (int ch = 0; ch < channels; ++ch) in[ch][i] = tone;
        }
        plugin.run(inputs, outputs, kBlock);
        for (int ch = 0; ch < channels; ++ch)
            for (const float sample : out[ch])
            {
                result.finite = result.finite && std::isfinite(sample);
                if (block == blocks - 1) result.peak[ch] = std::max(result.peak[ch], std::fabs(sample));
            }
    }
    return result;
}

// multiCompSetHostChannels: a mono instance reads inputs[0] and writes outputs[0] alone in every mode, with the
// external key requested (a layout without one has none to read), and anything but 1 is stereo.
void hostChannels()
{
    const auto plugin = makePlugin();
    void* const instance = plugin->getInstancePointer();
    plugin->setParameterValue(pid(ParamId::ExternalSidechain), 1.0f);
    plugin->setParameterValue(pid(ParamId::OptoPeakReduction), 80.0f);

    multiCompSetHostChannels(instance, 1);
    for (int mode = 0; mode < 8; ++mode)
    {
        plugin->setParameterValue(pid(ParamId::Mode), static_cast<float>(mode));
        plugin->activate();
        const Run mono = runTone(*plugin, 1, 200);
        const float reduction = multiCompGetGainReduction(instance);
        const bool keyed = multiCompGetExternalSidechainActive(instance) > 0.5f;
        plugin->deactivate();
        std::printf("mono host layout mode=%d: output peak %.4f, gain reduction %.2f dB, external key %d\n", mode,
                    static_cast<double>(mono.peak[0]), static_cast<double>(reduction), keyed);
        check(mono.finite && mono.peak[0] > 0.01f && !keyed, "a mono host layout processes its one channel");
        if (mode == 0)
            check(std::fabs(reduction) > 1.0f && mono.peak[0] < 0.5f, "Opto compresses the mono channel");
    }

    for (const int channels : {2, 0, 7, -1})
    {
        multiCompSetHostChannels(instance, 1);
        multiCompSetHostChannels(instance, channels);
        plugin->setParameterValue(pid(ParamId::Mode), 3.0f);
        plugin->activate();
        const Run stereo = runTone(*plugin, 2, 100);
        const bool keyed = multiCompGetExternalSidechainActive(instance) > 0.5f;
        plugin->deactivate();
        std::printf("host layout %d: output peaks %.4f %.4f, external key %d\n", channels,
                    static_cast<double>(stereo.peak[0]), static_cast<double>(stereo.peak[1]), keyed);
        check(stereo.finite && stereo.peak[0] > 0.01f && stereo.peak[1] > 0.01f && !keyed,
              "any layout but 1 is stereo without a sidechain");
    }
}

struct Keyed { float reduction; float peak; bool keyed; bool finite; };

// Blocks of a quiet 1 kHz tone through `channels` main channels while a loud 100 Hz key plays on the key ports a
// host feeds (keyPorts of them, 0 to 2, from inputs[2]); keyPorts 0 passes null key pointers. keyRight scales the
// right key port, so a stereo key can sit on its left side alone.
Keyed runKeyed(DAF_NAMESPACE::PluginExporter& plugin, int channels, int keyPorts, float keyRight, int blocks)
{
    std::vector<float> in(kBlock), keyLeft(kBlock), keyRightSide(kBlock), out[2];
    for (auto& channel : out) channel.assign(kBlock, 0.0f);
    const float* inputs[4] = {in.data(), channels == 2 ? in.data() : nullptr,
                              keyPorts >= 1 ? keyLeft.data() : nullptr, keyPorts == 2 ? keyRightSide.data() : nullptr};
    float* outputs[2] = {out[0].data(), channels == 2 ? out[1].data() : nullptr};
    Keyed result{0.0f, 0.0f, false, true};
    uint32_t n = 0;
    for (int block = 0; block < blocks; ++block)
    {
        for (uint32_t i = 0; i < kBlock; ++i, ++n)
        {
            in[i] = 0.02f * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * 1000.0 * n / kSampleRate));
            keyLeft[i] = 0.9f * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * 100.0 * n / kSampleRate));
            keyRightSide[i] = keyRight * keyLeft[i];
        }
        plugin.run(inputs, outputs, kBlock);
        for (int ch = 0; ch < channels; ++ch)
            for (const float sample : out[ch])
            {
                result.finite = result.finite && std::isfinite(sample);
                if (block == blocks - 1) result.peak = std::max(result.peak, std::fabs(sample));
            }
    }
    void* const instance = plugin.getInstancePointer();
    result.reduction = multiCompGetGainReduction(instance);
    result.keyed = multiCompGetExternalSidechainActive(instance) > 0.5f;
    return result;
}

struct Rendered { std::vector<float> left, right; };

// Stereo blocks through the instance, every output sample kept: a 1 kHz tone at `level` from phase zero, or silence.
Rendered render(DAF_NAMESPACE::PluginExporter& plugin, float level, int blocks)
{
    std::vector<float> in(kBlock), outLeft(kBlock), outRight(kBlock);
    const float* inputs[4] = {in.data(), in.data(), nullptr, nullptr};
    float* outputs[2] = {outLeft.data(), outRight.data()};
    Rendered result;
    uint32_t n = 0;
    for (int block = 0; block < blocks; ++block)
    {
        for (uint32_t i = 0; i < kBlock; ++i, ++n)
        {
            const double phase = 2.0 * 3.14159265358979323846 * 1000.0 * n / kSampleRate;
            in[i] = level * static_cast<float>(std::sin(phase));
        }
        plugin.run(inputs, outputs, kBlock);
        result.left.insert(result.left.end(), outLeft.begin(), outLeft.end());
        result.right.insert(result.right.end(), outRight.begin(), outRight.end());
    }
    return result;
}

void testMeterSwitch()
{
    auto plugin = makePlugin();
    void* const instance = plugin->getInstancePointer();
    multiCompSetHostChannels(instance, 2);
    plugin->setParameterValue(pid(ParamId::Mode), 0.0f);
    plugin->activate();
    for (const int mode : {6, 7})
    {
        render(*plugin, 0.5f, 100);
        const float active = multiCompGetOutputVuLevel(instance);
        plugin->setParameterValue(pid(ParamId::Mode), static_cast<float>(mode));
        render(*plugin, 0.5f, 100);
        const float idle = multiCompGetOutputVuLevel(instance);
        const float peak = multiCompGetOutputChannelLevel(instance, 1);
        render(*plugin, 0.0f, 100);
        plugin->setParameterValue(pid(ParamId::Mode), 0.0f);
        render(*plugin, 0.0f, 1);
        const float resumed = multiCompGetOutputVuLevel(instance);
        std::printf("Mode %d output VU before %.3f, idle %.3f, channel peak %.3f, resumed %.3f dB\n",
                    mode, active, idle, peak, resumed);
        check(active > -60.0f && idle == -120.0f && peak > -60.0f && resumed == -120.0f,
              "Channel meters retire the output VU and let it restart from silence");
    }
}

float peakOf(const Rendered& r)
{
    float peak = 0.0f;
    for (const auto* channel : {&r.left, &r.right})
        for (const float sample : *channel) peak = std::max(peak, std::fabs(sample));
    return peak;
}

bool sameSamples(const Rendered& a, const Rendered& b) { return a.left == b.left && a.right == b.right; }

// multiCompSetHostLayout: a host that holds the instance declares an external key beside the main layout and feeds
// it block by block. A loud key ducks a quiet programme the instance would leave alone on its own key; null key
// pointers, or External Sidechain off, key it from its input again. A mono key keys a stereo instance, a stereo key
// a mono one by its mid, and a layout with no key runs as multiCompSetHostChannels does.
void hostLayout()
{
    const auto plugin = makePlugin();
    void* const instance = plugin->getInstancePointer();
    plugin->setParameterValue(pid(ParamId::Mode), 2.0f);
    plugin->setParameterValue(pid(ParamId::ExternalSidechain), 1.0f);

    struct Case { int channels; int keyChannels; int fedPorts; float keyRight; const char* name; };
    static constexpr Case cases[] = {
        {2, 2, 2, 1.0f, "stereo instance, stereo key"},
        {2, 1, 1, 0.0f, "stereo instance, mono key"},
        {1, 2, 2, 1.0f, "mono instance, stereo key"},
        {1, 2, 2, 0.0f, "mono instance, stereo key on its left side"},
        {1, 1, 1, 0.0f, "mono instance, mono key"},
    };
    for (const auto& c : cases)
    {
        multiCompSetHostLayout(instance, c.channels, c.keyChannels);
        plugin->activate();
        const Keyed fed = runKeyed(*plugin, c.channels, c.fedPorts, c.keyRight, 120);
        plugin->deactivate();
        plugin->activate();
        const Keyed unfed = runKeyed(*plugin, c.channels, 0, c.keyRight, 120);
        plugin->deactivate();
        std::printf("host layout %s: fed key %.2f dB (peak %.4f, external %d), no key fed %.2f dB (peak %.4f, "
                    "external %d)\n", c.name, static_cast<double>(fed.reduction), static_cast<double>(fed.peak),
                    fed.keyed, static_cast<double>(unfed.reduction), static_cast<double>(unfed.peak), unfed.keyed);
        check(fed.finite && unfed.finite && fed.keyed && fed.reduction < -6.0f && fed.peak < 0.5f * unfed.peak,
              "a key the host feeds ducks the programme");
        check(!unfed.keyed && unfed.reduction > -0.5f, "null key pointers key the instance from its own input");
    }

    multiCompSetHostLayout(instance, 2, 2);
    plugin->setParameterValue(pid(ParamId::ExternalSidechain), 0.0f);
    plugin->activate();
    const Keyed off = runKeyed(*plugin, 2, 2, 1.0f, 120);
    plugin->deactivate();
    check(!off.keyed && off.reduction > -0.5f, "with External Sidechain off a fed key reaches no detector");

    // No key declared: exactly the samples multiCompSetHostChannels gives, key requested or not.
    plugin->setParameterValue(pid(ParamId::ExternalSidechain), 1.0f);
    plugin->setParameterValue(pid(ParamId::Mode), 0.0f);
    plugin->setParameterValue(pid(ParamId::OptoPeakReduction), 80.0f);
    const auto renderLayout = [&plugin, instance](bool declared) {
        if (declared) multiCompSetHostLayout(instance, 2, 0);
        else multiCompSetHostChannels(instance, 2);
        plugin->activate();
        const Rendered tone = render(*plugin, 0.5f, 40);
        plugin->deactivate();
        return tone;
    };
    check(sameSamples(renderLayout(true), renderLayout(false)), "a layout without a key is multiCompSetHostChannels");

    for (const int keyChannels : {-1, 5})
    {
        multiCompSetHostLayout(instance, 2, keyChannels);
        plugin->activate();
        const Keyed held = runKeyed(*plugin, 2, keyChannels < 0 ? 0 : 2, 1.0f, 40);
        plugin->deactivate();
        check(held.finite && (keyChannels < 0 ? !held.keyed : held.keyed),
              "a key width past 0..2 is held to that range");
    }
    multiCompSetHostLayout(nullptr, 2, 2);
}

// multiCompResetHost between two run() calls, as a host that stops running a compressor switched off: the instance
// is where activate() puts it, with nothing allocated on the way and the reported latency where it was. Silence and
// a tone after it come out sample for sample as from a freshly activated instance: reset() and prepare() leave the
// same state, so neither comparison has a tolerance. That silence is exact zero from the first sample in FET Black,
// VCA and Bus. Opto at rest gives its own output for silence, 2e-15 at most (-293 dBFS), fresh or reset alike, so
// there the bound is 1e-12. Without the reset the delays still hold the tone.
void hostReset()
{
    gAllocations.store(0);
    gCountAllocations.store(true);
    void* (*volatile request)(std::size_t) = ::operator new;
    ::operator delete(request(8));
    gCountAllocations.store(false);
    check(gAllocations.load() == 1, "the allocation counter sees an allocation");
    for (int mode = 0; mode < 8; ++mode)
    {
        const auto engaged = [mode] {
            auto plugin = makePlugin();
            multiCompSetHostChannels(plugin->getInstancePointer(), 2);
            plugin->setParameterValue(pid(ParamId::Mode), static_cast<float>(mode));
            plugin->setParameterValue(pid(ParamId::OptoPeakReduction), 80.0f);
            plugin->setParameterValue(pid(ParamId::GlobalLookahead), 10.0f);
            plugin->setParameterValue(pid(ParamId::DigitalLookahead), 10.0f);
            plugin->setParameterValue(pid(ParamId::StudioVcaThreshold), -30.0f);
            plugin->activate();
            return plugin;
        };
        const auto hot = [](DAF_NAMESPACE::PluginExporter& plugin) { return render(plugin, 0.9f, 150); };

        const auto reset = engaged();
        void* const instance = reset->getInstancePointer();
        hot(*reset);
        const float reduction = multiCompGetGainReduction(instance);
        check(multiCompGetInputLevel(instance) > -60.0f && multiCompGetOutputLevel(instance) > -60.0f,
              "the tone registers on both level meters before reset");
        const uint32_t latency = reset->getLatency();
        gAllocations.store(0);
        gCountAllocations.store(true);
        multiCompResetHost(instance);
        gCountAllocations.store(false);
        const int allocations = gAllocations.load();
        check(multiCompGetInputLevel(instance) == -60.0f, "host reset immediately clears the input level");
        check(multiCompGetOutputLevel(instance) == -60.0f, "host reset immediately clears the output level");
        const bool atRest = multiCompGetGainReduction(instance) == 0.0f
            && multiCompGetOutputVuLevel(instance) == -120.0f && multiCompGetGainReductionNeedle(instance) == 0.0f
            && reset->getLatency() == latency;
        const Rendered quiet = render(*reset, 0.0f, 20);
        const float afterReset = peakOf(quiet);
        const bool latencyHeld = reset->getLatency() == latency;
        const bool quietAsFresh = sameSamples(quiet, render(*engaged(), 0.0f, 20));

        const auto running = engaged();
        hot(*running);
        const float withoutReset = peakOf(render(*running, 0.0f, 20));

        const auto again = engaged();
        hot(*again);
        multiCompResetHost(again->getInstancePointer());
        const Rendered resumed = render(*again, 0.5f, 60);
        const Rendered fresh = render(*engaged(), 0.5f, 60);
        const bool toneAsFresh = sameSamples(resumed, fresh);

        std::printf("host reset %s: gain reduction %.2f dB, %d allocations, latency %u; silence after it peaks at %g "
                    "(%g without), as a fresh instance's %d; a tone after it as a fresh instance's %d (peak %.4f)\n",
                    multicompp::kModes[mode], static_cast<double>(reduction), allocations, latency,
                    static_cast<double>(afterReset), static_cast<double>(withoutReset), quietAsFresh, toneAsFresh,
                    static_cast<double>(peakOf(fresh)));
        check(std::fabs(reduction) > 1.0f, "the instance is compressing when it is reset");
        check(allocations == 0, "multiCompResetHost allocates nothing");
        check(atRest && latencyHeld, "the reset puts the meters at rest and leaves the reported latency");
        check(quietAsFresh && (mode == 0 ? afterReset < 1.0e-12f : afterReset == 0.0f),
              "silence after the reset is a fresh instance's silence from the first sample");
        check(withoutReset > 1.0e-4f, "without the reset the instance still holds the tone");
        check(toneAsFresh && peakOf(fresh) > 0.01f, "a tone after the reset runs as through a fresh instance");
    }
    // A mode change can arrive between the last block and the host reset.
    // The first block must move the new face's needles from rest, as on activation.
    const auto pending = makePlugin(), fresh = makePlugin();
    for (auto* plugin : {pending.get(), fresh.get()})
        multiCompSetHostChannels(plugin->getInstancePointer(), 2);
    pending->activate();
    render(*pending, 0.9f, 4);
    for (auto* plugin : {pending.get(), fresh.get()})
        plugin->setParameterValue(pid(ParamId::Mode), 2.0f);
    fresh->activate();
    void* const resetInstance = pending->getInstancePointer();
    void* const activated = fresh->getInstancePointer();
    multiCompResetHost(resetInstance);
    for (int block = 0; block < 2; ++block)
    {
        render(*pending, 0.9f, 1);
        render(*fresh, 0.9f, 1);
        const float needle = multiCompGetVcaGainReductionNeedle(resetInstance);
        const float reference = multiCompGetVcaGainReductionNeedle(activated);
        std::printf("VCA needle block %d: reset %.8g, fresh %.8g dB\n", block, needle, reference);
        check(reference < 0.0f && needle == reference
              && multiCompGetGainReductionNeedle(resetInstance) == multiCompGetGainReductionNeedle(activated),
              "reset after a pending mode change starts both driven needles from rest");
    }
    multiCompResetHost(nullptr);
}
}

int main()
{
    faceMask();
    hostButton();
    hostChannels();
    hostLayout();
    testMeterSwitch();
    hostReset();
    std::printf("host access failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
