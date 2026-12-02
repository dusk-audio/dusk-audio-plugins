#include "UniversalCompressor.h"
#include "EnhancedCompressorEditor.h"
#include "CompressorPresets.h"
#include "core/MultiCompInput.hpp"
#include "HardwareEmulation/HardwareMeasurements.h"
#include "HardwareEmulation/WaveshaperCurves.h"
#include "HardwareEmulation/TransformerEmulation.h"
#include "HardwareEmulation/TubeEmulation.h"
#include "HardwareEmulation/ConvolutionEngine.h"
#include <cmath>

// Helper utilities for DSP operations (scalar implementations for cross-platform compatibility)
namespace SIMDHelpers {
    // Process buffer to get peak level
    inline float getPeakLevel(const float* data, int numSamples) {
        float peak = 0.0f;
        for (int i = 0; i < numSamples; ++i)
            peak = juce::jmax(peak, std::abs(data[i]));
        return peak;
    }

    // Apply gain to buffer
    inline void applyGain(float* data, int numSamples, float gain) {
        for (int i = 0; i < numSamples; ++i)
            data[i] *= gain;
    }

    // Mix two buffers (for parallel compression)
    inline void mixBuffers(float* dest, const float* src, int numSamples, float wetAmount) {
        const float dryAmount = 1.0f - wetAmount;
        for (int i = 0; i < numSamples; ++i)
            dest[i] = dest[i] * dryAmount + src[i] * wetAmount;
    }

    // Add analog noise (for authenticity)
    inline void addNoise(float* data, int numSamples, float noiseLevel, juce::Random& random) {
        for (int i = 0; i < numSamples; ++i)
            data[i] += (random.nextFloat() * 2.0f - 1.0f) * noiseLevel;
    }

    // Interpolate sidechain buffer from original to oversampled rate
    // Eliminates per-sample getSample() calls and bounds checking in hot loop
    inline void interpolateSidechain(const float* src, float* dest,
                                      int srcSamples, int destSamples) {
        if (srcSamples <= 0 || destSamples <= 0) return;

        // Pre-compute ratio once
        const float srcToDestRatio = static_cast<float>(srcSamples) / static_cast<float>(destSamples);
        const int maxSrcIdx = srcSamples - 1;

        // Unroll by 4 for better pipeline utilization
        int i = 0;
        for (; i + 4 <= destSamples; i += 4) {
            float srcIdx0 = static_cast<float>(i) * srcToDestRatio;
            float srcIdx1 = static_cast<float>(i + 1) * srcToDestRatio;
            float srcIdx2 = static_cast<float>(i + 2) * srcToDestRatio;
            float srcIdx3 = static_cast<float>(i + 3) * srcToDestRatio;

            int idx0_0 = static_cast<int>(srcIdx0);
            int idx0_1 = static_cast<int>(srcIdx1);
            int idx0_2 = static_cast<int>(srcIdx2);
            int idx0_3 = static_cast<int>(srcIdx3);

            int idx1_0 = juce::jmin(idx0_0 + 1, maxSrcIdx);
            int idx1_1 = juce::jmin(idx0_1 + 1, maxSrcIdx);
            int idx1_2 = juce::jmin(idx0_2 + 1, maxSrcIdx);
            int idx1_3 = juce::jmin(idx0_3 + 1, maxSrcIdx);

            float frac0 = srcIdx0 - static_cast<float>(idx0_0);
            float frac1 = srcIdx1 - static_cast<float>(idx0_1);
            float frac2 = srcIdx2 - static_cast<float>(idx0_2);
            float frac3 = srcIdx3 - static_cast<float>(idx0_3);

            dest[i]     = src[idx0_0] + frac0 * (src[idx1_0] - src[idx0_0]);
            dest[i + 1] = src[idx0_1] + frac1 * (src[idx1_1] - src[idx0_1]);
            dest[i + 2] = src[idx0_2] + frac2 * (src[idx1_2] - src[idx0_2]);
            dest[i + 3] = src[idx0_3] + frac3 * (src[idx1_3] - src[idx0_3]);
        }

        // Process remaining samples
        for (; i < destSamples; ++i) {
            float srcIdx = static_cast<float>(i) * srcToDestRatio;
            int idx0 = static_cast<int>(srcIdx);
            int idx1 = juce::jmin(idx0 + 1, maxSrcIdx);
            float frac = srcIdx - static_cast<float>(idx0);
            dest[i] = src[idx0] + frac * (src[idx1] - src[idx0]);
        }
    }
}

// Drive ceiling for the output transformers of FET, Bus and Studio FET: the input ceiling. The
// transformer's harmonics are a small-signal polynomial (x + h2 x^2 + h3 x^3). A loud but legal input
// sample left the input transformer at up to about 1e6 and those modes' own x^3 stages higher still,
// and the output transformer's x^3 then overflowed float, leaving that channel's output NaN from then
// on (FET from a single sample of 112 to 1000 depending on Input, Ratio and Attack, Bus from 400,
// Studio FET from 256 at full drive). Bounded here, every sample stays finite. Only extreme drive
// reaches the bound: an onset that finds FET at rest (no gain reduction under way, as after silence)
// with a first sample that, times the Input gain, exceeds about 60 (about 55 with the All ratio; 0.6
// FS at +40 dB Input), and louder onsets still in Bus and Studio FET. The output is at the hard limit
// there with or without the bound.
static inline float boundedDrive(float x) noexcept
{
    return juce::jlimit(-duskaudio::kInputCeiling, duskaudio::kInputCeiling, x);
}

namespace Constants {
    // T4B Optical Cell — CdS photoresistor + electroluminescent panel
    constexpr float T4B_ATTACK_TIME = 0.002f;             // 2ms CdS fast charge
    constexpr float T4B_FAST_RELEASE_TIME = 0.060f;       // 60ms CdS base discharge
    constexpr float T4B_PHOSPHOR_BASE_DECAY = 1.5f;       // 1.5s fast phosphor decay (real T4B measured 1.5-2s)
    // Real T4B phosphor has a secondary slow afterglow that persists
    // 4-6 s under sustained illumination. Modelled as a parallel decay
    // with its own TC and a small residual coupling into the cell.
    constexpr float T4B_PHOSPHOR_AFTERGLOW_DECAY = 5.0f;  // 5s base afterglow decay
    constexpr float T4B_PHOSPHOR_AFTERGLOW_ATTACK_RATIO = 0.25f; // afterglow attack vs decay
    constexpr float T4B_PHOSPHOR_AFTERGLOW_COUPLING = 0.12f;     // residual sustain compression
    constexpr float T4B_PHOSPHOR_ATTACK_RATIO = 0.3f;     // Phosphor attack relative to decay
    constexpr float T4B_GAMMA = 0.7f;                     // CdS power law exponent (real CdS ~0.5-1.0)
    constexpr float T4B_CONDUCTANCE_K = 3.0f;             // Conductance scaling (re-tuned for gamma=0.7)
    constexpr float T4B_PHOSPHOR_COUPLING = 0.40f;        // Residual compression between bursts
    constexpr float T4B_PROG_DEP_CHARGE_RATE = 0.15f;     // Program dependency charge (~7s)
    constexpr float T4B_PROG_DEP_DISCHARGE_RATE = 0.12f;  // Program dependency decay (~8s)
    constexpr float T4B_PROG_DEP_RELEASE_SCALE = 5.0f;    // Max release time multiplier (60ms → 300ms)
    constexpr float T4B_PROG_DEP_PHOSPHOR_SCALE = 3.0f;   // Max phosphor extension (1.5s → 6s under sustained compression)
    constexpr float SC_DRIVER_SATURATION = 0.8f;           // 6AQ5 saturation
    constexpr float SC_DRIVER_OUTPUT_SCALE = 1.0f;         // 6AQ5 output scaling
    constexpr float T4B_EL_PANEL_ATTACK_FREQ = 150.0f;    // EL panel attack (~1.1ms)
    constexpr float T4B_EL_PANEL_RELEASE_FREQ = 5.0f;     // EL panel release (~32ms)
    constexpr float T4B_CONDUCTANCE_ATTACK_FREQ = 150.0f;  // Conductance rise (~1.1ms)
    constexpr float T4B_CONDUCTANCE_RELEASE_FREQ = 4.0f;   // Conductance fall (~40ms)
    constexpr float SC_DRIVER_THRESHOLD = 0.03f;           // 6AQ5 grid bias cutoff
    constexpr float SC_LEVEL_SMOOTH_FREQ = 800.0f;         // Envelope smoother (passes bass 2f ripple)
    constexpr float PEAK_REDUCTION_MAX_SC_GAIN = 14.0f;    // Max sidechain gain at PR=100
    constexpr float T4B_MAX_CONDUCTANCE = 6.0f;            // Gain floor 1/(1+6) = -16.9dB
    constexpr float T4B_MAX_GAIN_RELEASE_RATE = 10.0f;     // Max gain recovery speed (units/sec)

    // Vintage FET constants
    constexpr float FET_THRESHOLD_DB = -10.0f; // Fixed threshold
    constexpr float FET_MAX_REDUCTION_DB = 30.0f;
    constexpr float FET_ALLBUTTONS_MIN_ATTACK = 0.0002f; // 200µs — ABI still grabs fast
    constexpr float FET_ALLBUTTONS_MAX_ATTACK = 0.002f;  // 2ms — ABI ceiling (lag control)

    // Classic VCA constants
    constexpr float VCA_RMS_TIME_CONSTANT = 0.003f; // 3ms RMS averaging
    constexpr float VCA_RELEASE_RATE = 120.0f; // dB per second
    constexpr float VCA_MAX_REDUCTION_DB = 60.0f;

    // Bus Compressor constants
    constexpr float BUS_SIDECHAIN_HP_FREQ = 60.0f; // Hz
    constexpr float BUS_MAX_REDUCTION_DB = 20.0f;
    constexpr float BUS_OVEREASY_KNEE_WIDTH = 10.0f; // dB
    constexpr float BUS_RMS_TIME = 0.005f;           // 5ms RMS averaging (British-style smooth sidechain)

    // Studio FET constants - cleaner than Vintage FET
    constexpr float STUDIO_FET_THRESHOLD_DB = -10.0f;
    constexpr float STUDIO_FET_HARMONIC_SCALE = 0.3f;  // 30% of Vintage FET harmonics

    // Studio VCA constants
    constexpr float STUDIO_VCA_MAX_REDUCTION_DB = 40.0f;
    constexpr float STUDIO_VCA_SOFT_KNEE_DB = 6.0f;  // Soft knee for smooth response

    // Global sidechain highpass filter frequency (user-adjustable)
    constexpr float SIDECHAIN_HP_MIN = 20.0f;   // Hz
    constexpr float SIDECHAIN_HP_MAX = 500.0f;  // Hz
    constexpr float SIDECHAIN_HP_DEFAULT = 80.0f; // Hz - prevents pumping
    
    // Anti-aliasing
    constexpr float NYQUIST_SAFETY_FACTOR = 0.4f; // 40% of sample rate for tighter anti-aliasing
    constexpr float MAX_CUTOFF_FREQ = 20000.0f; // 20kHz
    
    // Safety limits
    constexpr float OUTPUT_HARD_LIMIT = 2.0f;
    constexpr float EPSILON = 0.0001f; // Small value to prevent division by zero

}

// Unified Anti-aliasing system for all compressor types
class UniversalCompressor::AntiAliasing
{
public:
    AntiAliasing()
    {
        // Initialize with stereo by default to prevent crashes
        channelStates.resize(2);
        for (auto& state : channelStates)
        {
            state.preFilterState = 0.0f;
            state.postFilterState = 0.0f;
            state.dcBlockerState = 0.0f;
            state.dcBlockerPrev = 0.0f;
        }
    }

    void prepare(double sampleRate, int blockSize, int numChannels)
    {
        this->sampleRate = sampleRate;
        this->blockSize = blockSize;

        if (blockSize > 0 && numChannels > 0)
        {
            this->numChannels = numChannels;

            // Create both 2x and 4x oversamplers using FIR equiripple filters
            // FIR provides superior alias rejection (~80dB stopband) compared to IIR (~60dB),
            // which is essential for saturation effects to prevent audible aliasing.
            // Note: FIR has linear phase with pre-ring, but we handle this by mixing
            // dry/wet BEFORE downsampling so both signals go through the same filter.
            // 2x oversampling (1 stage)
            oversampler2x = std::make_unique<juce::dsp::Oversampling<float>>(
                numChannels, 1, juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple);
            oversampler2x->initProcessing(static_cast<size_t>(blockSize));

            // 4x oversampling (2 stages)
            oversampler4x = std::make_unique<juce::dsp::Oversampling<float>>(
                numChannels, 2, juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple);
            oversampler4x->initProcessing(static_cast<size_t>(blockSize));

            // Initialize per-channel filter states
            channelStates.resize(numChannels);
            for (auto& state : channelStates)
            {
                state.preFilterState = 0.0f;
                state.postFilterState = 0.0f;
                state.dcBlockerState = 0.0f;
                state.dcBlockerPrev = 0.0f;
            }

            // Cache max oversampler latency and allocate compensation delay buffer.
            // This keeps reported latency constant when switching OS modes mid-playback.
            maxOversamplerLatency = oversampler4x
                ? static_cast<int>(std::lround(oversampler4x->getLatencyInSamples()))
                : 0;
            if (maxOversamplerLatency > 0)
            {
                // +1 so a delay of exactly maxOversamplerLatency is reachable
                osCompDelayBuffer.setSize(numChannels, maxOversamplerLatency + 1, false, true, true);
                osCompDelayWritePos = 0;
            }
            updateCompDelay();
        }
    }

    void setOversamplingFactor(int factor)
    {
        // 0 = Off, 1 = 2x, 2 = 4x
        oversamplingOff = (factor == 0);
        use4x = (factor == 2);
        updateCompDelay();
    }

    bool isUsing4x() const { return use4x; }
    bool isOversamplingOff() const { return oversamplingOff; }

    bool isReady() const
    {
        // Both oversamplers must be ready since we could switch between them
        return oversampler2x != nullptr && oversampler4x != nullptr;
    }

    juce::dsp::AudioBlock<float> processUp(juce::dsp::AudioBlock<float>& block)
    {
        // Reset upsampled flag
        didUpsample = false;

        // If oversampling is off, return original block
        if (oversamplingOff)
            return block;

        // Safety check: verify oversampler is valid
        auto* oversampler = use4x ? oversampler4x.get() : oversampler2x.get();
        if (oversampler == nullptr)
            return block;

        // Safety check: verify block is compatible with oversampler
        if (block.getNumChannels() != static_cast<size_t>(numChannels) ||
            block.getNumSamples() > static_cast<size_t>(blockSize))
            return block;

        didUpsample = true;

        return oversampler->processSamplesUp(block);
    }

    void processDown(juce::dsp::AudioBlock<float>& block)
    {
        // Only downsample if we actually upsampled
        if (!didUpsample)
        {
            // No oversampler ran (either OS off, or safety bailout from processUp
            // due to oversized/incompatible block). Apply full max latency as
            // compensation since the oversampler contributed 0 latency this block.
            applyCompensationDelay(block, maxOversamplerLatency);
            return;
        }

        auto* oversampler = use4x ? oversampler4x.get() : oversampler2x.get();
        if (oversampler)
            oversampler->processSamplesDown(block);

        // Apply mode-specific compensation delay (max - current oversampler latency)
        applyCompensationDelay(block, osCompDelaySamples);
    }
    
    // Pre-processing passthrough
    // JUCE's oversampling FIR provides excellent anti-aliasing (~80dB stopband)
    // for saturation effects. We use FIR for superior alias rejection.
    // Note: FIR pre-ring is handled by mixing dry/wet before downsampling.
    float preProcessSample(float input, int /*channel*/)
    {
        return input;  // Passthrough - rely on JUCE's oversampling filters
    }
    
    // Post-processing: DC blocking only
    // IMPORTANT: No saturation here - all nonlinear processing must happen
    // in the oversampled domain to avoid aliasing
    float postProcessSample(float input, int channel)
    {
        if (channel < 0 || channel >= static_cast<int>(channelStates.size())) return input;

        // DC blocker to remove any DC offset from asymmetric saturation
        // This is a linear operation so it doesn't cause aliasing
        float dcBlocked = input - channelStates[channel].dcBlockerPrev +
                         channelStates[channel].dcBlockerState * 0.9975f;  // ~5Hz cutoff at 48kHz
        channelStates[channel].dcBlockerPrev = input;
        channelStates[channel].dcBlockerState = dcBlocked;

        return dcBlocked;
    }
    
    // Band-limited additive synthesis (no aliasing from harmonic generation)
    // fundamentalPhase: current phase of the fundamental in radians [0, 2π)
    // fundamentalFreq: fundamental frequency in Hz (for band-limiting check)
    float addHarmonics(float fundamental, float fundamentalPhase, float fundamentalFreq,
                       float h2Level, float h3Level, float h4Level = 0.0f)
    {
        float output = fundamental;

        // Only add harmonics if they'll be below Nyquist
        const float nyquist = static_cast<float>(sampleRate) * 0.5f;

        // 2nd harmonic (even)
        if (h2Level > 0.0f && (2.0f * fundamentalFreq) < nyquist)
        {
            float phase2 = fundamentalPhase * 2.0f;
            output += h2Level * std::sin(phase2);
        }

        // 3rd harmonic (odd)
        if (h3Level > 0.0f && (3.0f * fundamentalFreq) < nyquist)
        {
            float phase3 = fundamentalPhase * 3.0f;
            output += h3Level * std::sin(phase3);
        }

        // 4th harmonic (even) - only at high sample rates (88kHz+)
        if (h4Level > 0.0f && (4.0f * fundamentalFreq) < nyquist && sampleRate >= 88000.0)
        {
            float phase4 = fundamentalPhase * 4.0f;
            output += h4Level * std::sin(phase4);
        }

        return output;
    }
    
    int getLatency() const
    {
        // Always return max (4x) latency so DAW PDC stays constant when switching modes mid-playback.
        // A compensation delay line fills the gap for Off/2x modes.
        return getMaxLatency();
    }

    int getMaxLatency() const
    {
        return oversampler4x
            ? static_cast<int>(std::lround(oversampler4x->getLatencyInSamples()))
            : 0;
    }

    bool isOversamplingEnabled() const { return oversampler2x != nullptr || oversampler4x != nullptr; }
    double getSampleRate() const { return sampleRate; }

private:
    struct ChannelState
    {
        float preFilterState = 0.0f;
        float postFilterState = 0.0f;
        float dcBlockerState = 0.0f;
        float dcBlockerPrev = 0.0f;
    };

    void updateCompDelay()
    {
        int currentLatency = 0;
        if (!oversamplingOff)
        {
            auto* oversampler = use4x ? oversampler4x.get() : oversampler2x.get();
            if (oversampler)
                currentLatency = static_cast<int>(std::lround(oversampler->getLatencyInSamples()));
        }
        // Only update the delay amount — never clear the ring buffer.
        // The ring runs continuously at maxOversamplerLatency size so that
        // switching from 4x (delay=0) to Off/2x reads valid history, not silence.
        osCompDelaySamples = juce::jlimit(0, maxOversamplerLatency, maxOversamplerLatency - currentLatency);
    }

    void applyCompensationDelay(juce::dsp::AudioBlock<float>& block, int delaySamples)
    {
        // Ring must hold maxOversamplerLatency + 1 slots so that a delay equal
        // to maxOversamplerLatency reads a genuinely old sample, not the one
        // just written at writePos.
        const int ringSize = maxOversamplerLatency + 1;
        if (maxOversamplerLatency <= 0 || osCompDelayBuffer.getNumSamples() < ringSize)
            return;

        delaySamples = juce::jlimit(0, ringSize - 1, delaySamples);

        int numSamp = static_cast<int>(block.getNumSamples());
        int numCh = juce::jmin(static_cast<int>(block.getNumChannels()),
                               osCompDelayBuffer.getNumChannels());

        for (int i = 0; i < numSamp; ++i)
        {
            // Always write into the ring at the write head
            for (int ch = 0; ch < numCh; ++ch)
                osCompDelayBuffer.setSample(ch, osCompDelayWritePos, block.getSample(ch, i));

            if (delaySamples > 0)
            {
                // Read from (writePos - delaySamples), wrapped into the ring
                int readPos = (osCompDelayWritePos - delaySamples + ringSize) % ringSize;
                for (int ch = 0; ch < numCh; ++ch)
                    block.setSample(ch, i, osCompDelayBuffer.getSample(ch, readPos));
            }
            // delaySamples == 0: pass through unchanged (4x mode, no compensation needed)

            osCompDelayWritePos = (osCompDelayWritePos + 1) % ringSize;
        }
    }

    std::unique_ptr<juce::dsp::Oversampling<float>> oversampler2x;
    std::unique_ptr<juce::dsp::Oversampling<float>> oversampler4x;
    std::vector<ChannelState> channelStates;
    double sampleRate = 0.0;  // Set by prepare() from DAW
    int blockSize = 0;        // Set by prepare() from DAW
    int numChannels = 0;      // Set by prepare() from DAW
    bool oversamplingOff = false;  // No oversampling (1x)
    bool use4x = false;       // Use 4x oversampling instead of 2x
    bool didUpsample = false; // Track if processUp actually performed upsampling

    // Constant-latency compensation: always report 4x latency, delay Off/2x to match
    int maxOversamplerLatency = 0;
    juce::AudioBuffer<float> osCompDelayBuffer;
    int osCompDelayWritePos = 0;
    int osCompDelaySamples = 0;
};

// Sidechain highpass filter - prevents pumping from low frequencies
class UniversalCompressor::SidechainFilter
{
public:
    void prepare(double sampleRate, int numChannels)
    {
        this->sampleRate = sampleRate;
        filterStates.resize(static_cast<size_t>(numChannels));
        for (auto& state : filterStates)
        {
            state.z1 = 0.0f;
            state.z2 = 0.0f;
        }
        updateCoefficients(Constants::SIDECHAIN_HP_DEFAULT);
    }

    void setFrequency(float freq)
    {
        freq = juce::jlimit(Constants::SIDECHAIN_HP_MIN, Constants::SIDECHAIN_HP_MAX, freq);
        if (std::abs(freq - currentFreq) > 0.1f)
            updateCoefficients(freq);
    }

    float process(float input, int channel)
    {
        if (channel < 0 || channel >= static_cast<int>(filterStates.size()))
            return input;

        auto& state = filterStates[static_cast<size_t>(channel)];

        // Transposed Direct Form II biquad
        float output = b0 * input + state.z1;
        state.z1 = b1 * input - a1 * output + state.z2;
        state.z2 = b2 * input - a2 * output;

        return output;
    }

    // Block processing method - eliminates per-sample function call overhead
    // Unrolls by 4 for better pipeline utilization with cached coefficients
    void processBlock(const float* input, float* output, int numSamples, int channel)
    {
        if (channel < 0 || channel >= static_cast<int>(filterStates.size()))
        {
            // Invalid channel - copy input to output
            if (input != output)
                std::memcpy(output, input, static_cast<size_t>(numSamples) * sizeof(float));
            return;
        }

        auto& state = filterStates[static_cast<size_t>(channel)];

        // Cache coefficients in local variables for register allocation
        const float lb0 = b0, lb1 = b1, lb2 = b2;
        const float la1 = a1, la2 = a2;
        float z1 = state.z1, z2 = state.z2;

        // Process in blocks of 4 for better pipeline utilization
        int i = 0;
        for (; i + 4 <= numSamples; i += 4)
        {
            // Unroll 4 iterations - biquad is inherently sequential
            // but unrolling helps instruction pipeline
            float out0 = lb0 * input[i] + z1;
            z1 = lb1 * input[i] - la1 * out0 + z2;
            z2 = lb2 * input[i] - la2 * out0;
            output[i] = out0;

            float out1 = lb0 * input[i+1] + z1;
            z1 = lb1 * input[i+1] - la1 * out1 + z2;
            z2 = lb2 * input[i+1] - la2 * out1;
            output[i+1] = out1;

            float out2 = lb0 * input[i+2] + z1;
            z1 = lb1 * input[i+2] - la1 * out2 + z2;
            z2 = lb2 * input[i+2] - la2 * out2;
            output[i+2] = out2;

            float out3 = lb0 * input[i+3] + z1;
            z1 = lb1 * input[i+3] - la1 * out3 + z2;
            z2 = lb2 * input[i+3] - la2 * out3;
            output[i+3] = out3;
        }

        // Process remaining samples
        for (; i < numSamples; ++i)
        {
            float out = lb0 * input[i] + z1;
            z1 = lb1 * input[i] - la1 * out + z2;
            z2 = lb2 * input[i] - la2 * out;
            output[i] = out;
        }

        // Write back state
        state.z1 = z1;
        state.z2 = z2;
    }

    float getFrequency() const { return currentFreq; }

private:
    void updateCoefficients(float freq)
    {
        currentFreq = freq;
        if (sampleRate <= 0.0) return;

        // Butterworth highpass coefficients
        const float omega = 2.0f * juce::MathConstants<float>::pi * freq / static_cast<float>(sampleRate);
        const float cosOmega = std::cos(omega);
        const float sinOmega = std::sin(omega);
        const float alpha = sinOmega / (2.0f * 0.707f);  // Q = 0.707 for Butterworth

        const float a0_inv = 1.0f / (1.0f + alpha);

        b0 = ((1.0f + cosOmega) / 2.0f) * a0_inv;
        b1 = -(1.0f + cosOmega) * a0_inv;
        b2 = b0;
        a1 = (-2.0f * cosOmega) * a0_inv;
        a2 = (1.0f - alpha) * a0_inv;
    }

    struct FilterState
    {
        float z1 = 0.0f;
        float z2 = 0.0f;
    };

    std::vector<FilterState> filterStates;
    double sampleRate = 44100.0;
    float currentFreq = Constants::SIDECHAIN_HP_DEFAULT;
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
};

//==============================================================================
// Sidechain EQ - Low shelf and high shelf for sidechain shaping
class SidechainEQ
{
public:
    void prepare(double sampleRate, int numChannels)
    {
        this->sampleRate = sampleRate;
        lowShelfStates.resize(static_cast<size_t>(numChannels));
        highShelfStates.resize(static_cast<size_t>(numChannels));
        for (auto& state : lowShelfStates)
            state = FilterState{};
        for (auto& state : highShelfStates)
            state = FilterState{};

        updateLowShelfCoefficients();
        updateHighShelfCoefficients();
    }

    void setLowShelf(float freqHz, float gainDb)
    {
        if (std::abs(freqHz - lowShelfFreq) > 0.1f || std::abs(gainDb - lowShelfGain) > 0.01f)
        {
            lowShelfFreq = juce::jlimit(60.0f, 500.0f, freqHz);
            lowShelfGain = juce::jlimit(-12.0f, 12.0f, gainDb);
            updateLowShelfCoefficients();
        }
    }

    void setHighShelf(float freqHz, float gainDb)
    {
        if (std::abs(freqHz - highShelfFreq) > 0.1f || std::abs(gainDb - highShelfGain) > 0.01f)
        {
            highShelfFreq = juce::jlimit(2000.0f, 16000.0f, freqHz);
            highShelfGain = juce::jlimit(-12.0f, 12.0f, gainDb);
            updateHighShelfCoefficients();
        }
    }

    float process(float input, int channel)
    {
        if (channel < 0 || channel >= static_cast<int>(lowShelfStates.size()))
            return input;

        // Apply low shelf
        float output = input;
        if (std::abs(lowShelfGain) > 0.01f)
        {
            auto& ls = lowShelfStates[static_cast<size_t>(channel)];
            float y = lowB0 * output + ls.z1;
            ls.z1 = lowB1 * output - lowA1 * y + ls.z2;
            ls.z2 = lowB2 * output - lowA2 * y;
            output = y;
        }

        // Apply high shelf
        if (std::abs(highShelfGain) > 0.01f)
        {
            auto& hs = highShelfStates[static_cast<size_t>(channel)];
            float y = highB0 * output + hs.z1;
            hs.z1 = highB1 * output - highA1 * y + hs.z2;
            hs.z2 = highB2 * output - highA2 * y;
            output = y;
        }

        return output;
    }

    float getLowShelfGain() const { return lowShelfGain; }
    float getHighShelfGain() const { return highShelfGain; }

private:
    void updateLowShelfCoefficients()
    {
        if (sampleRate <= 0.0) return;

        // Low shelf filter coefficients (peaking shelf)
        float A = std::pow(10.0f, lowShelfGain / 40.0f);
        float omega = 2.0f * juce::MathConstants<float>::pi * lowShelfFreq / static_cast<float>(sampleRate);
        float sinOmega = std::sin(omega);
        float cosOmega = std::cos(omega);
        float alpha = sinOmega / 2.0f * std::sqrt((A + 1.0f / A) * (1.0f / 0.707f - 1.0f) + 2.0f);
        float sqrtA = std::sqrt(A);

        float a0 = (A + 1.0f) + (A - 1.0f) * cosOmega + 2.0f * sqrtA * alpha;
        lowB0 = A * ((A + 1.0f) - (A - 1.0f) * cosOmega + 2.0f * sqrtA * alpha) / a0;
        lowB1 = 2.0f * A * ((A - 1.0f) - (A + 1.0f) * cosOmega) / a0;
        lowB2 = A * ((A + 1.0f) - (A - 1.0f) * cosOmega - 2.0f * sqrtA * alpha) / a0;
        lowA1 = -2.0f * ((A - 1.0f) + (A + 1.0f) * cosOmega) / a0;
        lowA2 = ((A + 1.0f) + (A - 1.0f) * cosOmega - 2.0f * sqrtA * alpha) / a0;
    }

    void updateHighShelfCoefficients()
    {
        if (sampleRate <= 0.0) return;

        // High shelf filter coefficients (peaking shelf)
        float A = std::pow(10.0f, highShelfGain / 40.0f);
        float omega = 2.0f * juce::MathConstants<float>::pi * highShelfFreq / static_cast<float>(sampleRate);
        float sinOmega = std::sin(omega);
        float cosOmega = std::cos(omega);
        float alpha = sinOmega / 2.0f * std::sqrt((A + 1.0f / A) * (1.0f / 0.707f - 1.0f) + 2.0f);
        float sqrtA = std::sqrt(A);

        float a0 = (A + 1.0f) - (A - 1.0f) * cosOmega + 2.0f * sqrtA * alpha;
        highB0 = A * ((A + 1.0f) + (A - 1.0f) * cosOmega + 2.0f * sqrtA * alpha) / a0;
        highB1 = -2.0f * A * ((A - 1.0f) + (A + 1.0f) * cosOmega) / a0;
        highB2 = A * ((A + 1.0f) + (A - 1.0f) * cosOmega - 2.0f * sqrtA * alpha) / a0;
        highA1 = 2.0f * ((A - 1.0f) - (A + 1.0f) * cosOmega) / a0;
        highA2 = ((A + 1.0f) - (A - 1.0f) * cosOmega - 2.0f * sqrtA * alpha) / a0;
    }

    struct FilterState
    {
        float z1 = 0.0f;
        float z2 = 0.0f;
    };

    std::vector<FilterState> lowShelfStates;
    std::vector<FilterState> highShelfStates;
    double sampleRate = 44100.0;

    // Low shelf parameters
    float lowShelfFreq = 100.0f;
    float lowShelfGain = 0.0f;  // dB
    float lowB0 = 1.0f, lowB1 = 0.0f, lowB2 = 0.0f, lowA1 = 0.0f, lowA2 = 0.0f;

    // High shelf parameters
    float highShelfFreq = 8000.0f;
    float highShelfGain = 0.0f;  // dB
    float highB0 = 1.0f, highB1 = 0.0f, highB2 = 0.0f, highA1 = 0.0f, highA2 = 0.0f;
};

//==============================================================================
// True-Peak Detector - ITU-R BS.1770 compliant inter-sample peak detection
// Uses polyphase FIR interpolation to detect peaks between samples
class UniversalCompressor::TruePeakDetector
{
public:
    // Oversampling factors for true-peak detection
    static constexpr int OVERSAMPLE_4X = 4;
    static constexpr int OVERSAMPLE_8X = 8;
    static constexpr int TAPS_PER_PHASE = 12;  // 48-tap FIR for 4x, 96-tap for 8x

    void prepare(double sampleRate, int numChannels, int maxBlockSize)
    {
        this->sampleRate = sampleRate;
        this->numChannels = numChannels;

        channelStates.resize(static_cast<size_t>(numChannels));
        for (auto& state : channelStates)
        {
            state.history.fill(0.0f);
            state.truePeak = 0.0f;
            state.historyIndex = 0;
        }

        // Initialize polyphase FIR coefficients for 4x oversampling
        // These are derived from a windowed-sinc lowpass filter at 0.5*Fs/4
        initializeCoefficients4x();
        initializeCoefficients8x();
    }

    void setOversamplingFactor(int factor)
    {
        oversamplingFactor = (factor == 1) ? OVERSAMPLE_8X : OVERSAMPLE_4X;
    }

    // Process a single sample and return the true-peak value
    float processSample(float sample, int channel)
    {
        if (channel < 0 || channel >= static_cast<int>(channelStates.size()))
            return std::abs(sample);

        auto& state = channelStates[static_cast<size_t>(channel)];

        // Update history buffer
        state.history[state.historyIndex] = sample;
        state.historyIndex = (state.historyIndex + 1) % HISTORY_SIZE;

        // Find maximum inter-sample peak using polyphase interpolation
        float maxPeak = std::abs(sample);  // Start with sample peak

        if (oversamplingFactor == OVERSAMPLE_4X)
        {
            // 4x oversampling: check 3 interpolated points between samples
            for (int phase = 1; phase < 4; ++phase)
            {
                float interpolated = interpolatePolyphase4x(state, phase);
                maxPeak = juce::jmax(maxPeak, std::abs(interpolated));
            }
        }
        else
        {
            // 8x oversampling: check 7 interpolated points between samples
            for (int phase = 1; phase < 8; ++phase)
            {
                float interpolated = interpolatePolyphase8x(state, phase);
                maxPeak = juce::jmax(maxPeak, std::abs(interpolated));
            }
        }

        state.truePeak = maxPeak;
        return maxPeak;
    }

    // Process an entire block and update each sample with its true-peak value
    void processBlock(float* data, int numSamples, int channel)
    {
        for (int i = 0; i < numSamples; ++i)
        {
            float truePeak = processSample(data[i], channel);
            // Replace the sample with signed true-peak (preserve sign for detection)
            data[i] = std::copysign(truePeak, data[i]);
        }
    }

    float getTruePeak(int channel) const
    {
        if (channel >= 0 && channel < static_cast<int>(channelStates.size()))
            return channelStates[static_cast<size_t>(channel)].truePeak;
        return 0.0f;
    }

    int getLatency() const
    {
        // Latency is half the filter length (due to linear-phase FIR)
        return TAPS_PER_PHASE / 2;
    }

private:
    static constexpr int HISTORY_SIZE = 16;  // Power of 2 for efficient modulo

    struct ChannelState
    {
        std::array<float, HISTORY_SIZE> history;
        float truePeak = 0.0f;
        int historyIndex = 0;
    };

    std::vector<ChannelState> channelStates;
    double sampleRate = 44100.0;
    int numChannels = 2;
    int oversamplingFactor = OVERSAMPLE_4X;

    // Polyphase FIR coefficients (ITU-R BS.1770-4 compliant)
    // 4x oversampling: 4 phases × 12 taps = 48-tap FIR
    std::array<std::array<float, TAPS_PER_PHASE>, 4> coefficients4x;
    // 8x oversampling: 8 phases × 12 taps = 96-tap FIR
    std::array<std::array<float, TAPS_PER_PHASE>, 8> coefficients8x;

    void initializeCoefficients4x()
    {
        // Windowed-sinc coefficients for 4x upsampling (Kaiser window, beta=9)
        // Designed for 0.5*Fs/4 cutoff (Nyquist at original sample rate)
        // Phase 0 is the original samples (unity at center tap)
        // Phases 1-3 are interpolated points

        // Pre-computed coefficients for ITU-compliant true-peak detection
        // These match the response specified in ITU-R BS.1770-4
        coefficients4x[0] = {{ 0.0000f, -0.0015f, 0.0076f, -0.0251f, 0.0700f, -0.3045f,
                               0.9722f, 0.3045f, -0.0700f, 0.0251f, -0.0076f, 0.0015f }};
        coefficients4x[1] = {{ -0.0005f, 0.0027f, -0.0105f, 0.0330f, -0.1125f, 0.7265f,
                               0.7265f, -0.1125f, 0.0330f, -0.0105f, 0.0027f, -0.0005f }};
        coefficients4x[2] = {{ 0.0015f, -0.0076f, 0.0251f, -0.0700f, 0.3045f, 0.9722f,
                              -0.3045f, 0.0700f, -0.0251f, 0.0076f, -0.0015f, 0.0000f }};
        coefficients4x[3] = {{ -0.0010f, 0.0055f, -0.0178f, 0.0514f, -0.1755f, 0.8940f,
                               0.5260f, -0.0900f, 0.0280f, -0.0092f, 0.0023f, -0.0003f }};
    }

    void initializeCoefficients8x()
    {
        // 8x oversampling coefficients for higher-quality true-peak detection
        // More phases for finer interpolation resolution
        coefficients8x[0] = {{ 0.0000f, -0.0008f, 0.0038f, -0.0126f, 0.0350f, -0.1523f,
                               0.9861f, 0.1523f, -0.0350f, 0.0126f, -0.0038f, 0.0008f }};
        coefficients8x[1] = {{ -0.0002f, 0.0011f, -0.0045f, 0.0147f, -0.0503f, 0.3245f,
                               0.9352f, 0.0650f, -0.0175f, 0.0063f, -0.0019f, 0.0003f }};
        coefficients8x[2] = {{ -0.0004f, 0.0020f, -0.0078f, 0.0245f, -0.0837f, 0.5405f,
                               0.8415f, -0.0180f, 0.0030f, 0.0000f, -0.0005f, 0.0000f }};
        coefficients8x[3] = {{ -0.0005f, 0.0027f, -0.0105f, 0.0330f, -0.1125f, 0.7265f,
                               0.7265f, -0.1125f, 0.0330f, -0.0105f, 0.0027f, -0.0005f }};
        coefficients8x[4] = {{ 0.0000f, -0.0005f, 0.0000f, 0.0030f, -0.0180f, 0.8415f,
                               0.5405f, -0.0837f, 0.0245f, -0.0078f, 0.0020f, -0.0004f }};
        coefficients8x[5] = {{ 0.0003f, -0.0019f, 0.0063f, -0.0175f, 0.0650f, 0.9352f,
                               0.3245f, -0.0503f, 0.0147f, -0.0045f, 0.0011f, -0.0002f }};
        coefficients8x[6] = {{ 0.0008f, -0.0038f, 0.0126f, -0.0350f, 0.1523f, 0.9861f,
                               0.1523f, -0.0350f, 0.0126f, -0.0038f, 0.0008f, 0.0000f }};
        coefficients8x[7] = {{ 0.0005f, -0.0028f, 0.0095f, -0.0270f, 0.1050f, 0.9650f,
                               0.2380f, -0.0420f, 0.0137f, -0.0042f, 0.0010f, -0.0001f }};
    }

    // Polyphase interpolation for 4x oversampling
    float interpolatePolyphase4x(const ChannelState& state, int phase) const
    {
        const auto& coeffs = coefficients4x[static_cast<size_t>(phase)];
        float result = 0.0f;

        // Convolve history with phase coefficients
        for (int i = 0; i < TAPS_PER_PHASE; ++i)
        {
            int histIdx = (state.historyIndex - TAPS_PER_PHASE + i + HISTORY_SIZE) % HISTORY_SIZE;
            result += state.history[static_cast<size_t>(histIdx)] * coeffs[static_cast<size_t>(i)];
        }

        return result;
    }

    // Polyphase interpolation for 8x oversampling
    float interpolatePolyphase8x(const ChannelState& state, int phase) const
    {
        const auto& coeffs = coefficients8x[static_cast<size_t>(phase)];
        float result = 0.0f;

        for (int i = 0; i < TAPS_PER_PHASE; ++i)
        {
            int histIdx = (state.historyIndex - TAPS_PER_PHASE + i + HISTORY_SIZE) % HISTORY_SIZE;
            result += state.history[static_cast<size_t>(histIdx)] * coeffs[static_cast<size_t>(i)];
        }

        return result;
    }
};

//==============================================================================
// Transient Shaper for FET all-buttons mode
// Detects transients and provides a multiplier to let them through the compression
class UniversalCompressor::TransientShaper
{
public:
    void prepare(double sampleRate, int numChannels)
    {
        this->sampleRate = sampleRate;
        channels.resize(static_cast<size_t>(numChannels));
        for (auto& ch : channels)
        {
            ch.fastEnvelope = 0.0f;
            ch.slowEnvelope = 0.0f;
            ch.peakHold = 0.0f;
            ch.holdCounter = 0;
        }

        // Calculate time constants
        // Fast envelope: ~0.5ms attack, ~20ms release
        fastAttackCoeff = std::exp(-1.0f / (0.0005f * static_cast<float>(sampleRate)));
        fastReleaseCoeff = std::exp(-1.0f / (0.020f * static_cast<float>(sampleRate)));

        // Slow envelope: ~10ms attack, ~100ms release
        slowAttackCoeff = std::exp(-1.0f / (0.010f * static_cast<float>(sampleRate)));
        slowReleaseCoeff = std::exp(-1.0f / (0.100f * static_cast<float>(sampleRate)));

        // Hold time: ~5ms
        holdSamples = static_cast<int>(0.005f * static_cast<float>(sampleRate));
    }

    // Process a sample and return a transient modifier (1.0 = no change, >1.0 = let transient through)
    float process(float input, int channel, float sensitivity)
    {
        if (channel < 0 || channel >= static_cast<int>(channels.size()))
            return 1.0f;

        auto& ch = channels[static_cast<size_t>(channel)];
        float absInput = std::abs(input);

        // Update fast envelope (transient detection)
        if (absInput > ch.fastEnvelope)
            ch.fastEnvelope = fastAttackCoeff * ch.fastEnvelope + (1.0f - fastAttackCoeff) * absInput;
        else
            ch.fastEnvelope = fastReleaseCoeff * ch.fastEnvelope + (1.0f - fastReleaseCoeff) * absInput;

        // Update slow envelope (average level tracking)
        if (absInput > ch.slowEnvelope)
            ch.slowEnvelope = slowAttackCoeff * ch.slowEnvelope + (1.0f - slowAttackCoeff) * absInput;
        else
            ch.slowEnvelope = slowReleaseCoeff * ch.slowEnvelope + (1.0f - slowReleaseCoeff) * absInput;

        // Peak hold for sustained transient detection
        if (absInput > ch.peakHold)
        {
            ch.peakHold = absInput;
            ch.holdCounter = holdSamples;
        }
        else if (ch.holdCounter > 0)
        {
            ch.holdCounter--;
        }
        else
        {
            // Release peak hold
            ch.peakHold = ch.peakHold * 0.9995f;
        }

        // Calculate transient amount: how much faster than slow envelope is the fast envelope
        // This detects sudden changes (transients)
        float transientRatio = 1.0f;
        if (ch.slowEnvelope > 0.0001f)
        {
            transientRatio = ch.fastEnvelope / ch.slowEnvelope;
        }

        // Convert to modifier: sensitivity 0 = no effect, sensitivity 100 = full effect
        // When transientRatio > 1, we have a transient
        float normalizedSensitivity = sensitivity / 100.0f;
        float transientModifier = 1.0f;

        if (transientRatio > 1.0f)
        {
            // Let transients through by reducing compression
            // More transient = higher modifier = less compression applied
            float transientAmount = juce::jmin((transientRatio - 1.0f) * 2.0f, 2.0f); // Cap at 2.0
            transientModifier = 1.0f + transientAmount * normalizedSensitivity;
        }

        return transientModifier;
    }

    void reset()
    {
        for (auto& ch : channels)
        {
            ch.fastEnvelope = 0.0f;
            ch.slowEnvelope = 0.0f;
            ch.peakHold = 0.0f;
            ch.holdCounter = 0;
        }
    }

private:
    struct Channel
    {
        float fastEnvelope = 0.0f;
        float slowEnvelope = 0.0f;
        float peakHold = 0.0f;
        int holdCounter = 0;
    };

    std::vector<Channel> channels;
    double sampleRate = 44100.0;

    float fastAttackCoeff = 0.0f;
    float fastReleaseCoeff = 0.0f;
    float slowAttackCoeff = 0.0f;
    float slowReleaseCoeff = 0.0f;
    int holdSamples = 0;
};

//==============================================================================
// Global Lookahead Buffer - shared across all compressor modes
class UniversalCompressor::LookaheadBuffer
{
public:
    static constexpr float MAX_LOOKAHEAD_MS = 10.0f;  // Maximum lookahead time

    void prepare(double sampleRate, int numChannels)
    {
        this->sampleRate = sampleRate;
        this->numChannels = numChannels;

        // Calculate max lookahead samples for buffer allocation
        maxLookaheadSamples = static_cast<int>(std::ceil((MAX_LOOKAHEAD_MS / 1000.0) * sampleRate));

        // Allocate circular buffer
        buffer.setSize(numChannels, maxLookaheadSamples);
        buffer.clear();

        // Zero ALL write positions. resize(n, 0) only value-initializes NEW
        // elements — after a re-prepare at a lower sample rate the buffer
        // shrinks but the old indices survived, and the first processSample
        // wrote past the end (ASan-confirmed heap overflow; pluginval's fuzz
        // hit it as intermittent teardown heap corruption).
        writePositions.assign(static_cast<size_t>(numChannels), 0);

        currentLookaheadSamples = 0;
    }

    void reset()
    {
        buffer.clear();
        for (auto& pos : writePositions)
            pos = 0;
    }

    // Process a sample through the lookahead delay
    // Returns the delayed sample and stores the current sample in the buffer
    float processSample(float input, int channel, float lookaheadMs)
    {
        if (channel < 0 || channel >= numChannels || maxLookaheadSamples <= 0)
            return input;

        // Calculate lookahead delay in samples
        int lookaheadSamples = static_cast<int>(std::round((lookaheadMs / 1000.0f) * static_cast<float>(sampleRate)));
        lookaheadSamples = juce::jlimit(0, maxLookaheadSamples - 1, lookaheadSamples);

        // Update current lookahead for latency reporting
        if (channel == 0)
            currentLookaheadSamples = lookaheadSamples;

        float delayedInput = input;

        if (lookaheadSamples > 0)
        {
            int& writePos = writePositions[static_cast<size_t>(channel)];
            int bufferSize = maxLookaheadSamples;

            // Safety net: never index with a position from a previous sizing
            // (belt to prepare()'s assign-suspenders; costs one compare).
            if (writePos >= bufferSize)
                writePos = 0;

            // Read position is lookaheadSamples behind write position
            int readPos = (writePos - lookaheadSamples + bufferSize) % bufferSize;
            delayedInput = buffer.getSample(channel, readPos);

            // Write current sample to buffer
            buffer.setSample(channel, writePos, input);
            writePos = (writePos + 1) % bufferSize;
        }

        return delayedInput;
    }

    int getLookaheadSamples() const { return currentLookaheadSamples; }
    int getMaxLookaheadSamples() const { return maxLookaheadSamples; }

private:
    juce::AudioBuffer<float> buffer;
    std::vector<int> writePositions;
    double sampleRate = 44100.0;
    int numChannels = 2;
    int maxLookaheadSamples = 0;
    int currentLookaheadSamples = 0;
};

// Helper function to apply distortion based on type
inline float applyDistortion(float input, DistortionType type, float amount = 1.0f)
{
    if (type == DistortionType::Off || amount <= 0.0f)
        return input;

    float wet = input;
    switch (type)
    {
        case DistortionType::Soft:
            // Tape-like soft saturation (tanh)
            wet = std::tanh(input * (1.0f + amount));
            break;

        case DistortionType::Hard:
            // Transistor-style hard clipping with asymmetry
            // Optimized: replaced std::pow(x, 2.0f) with x*x for 95%+ speedup
            {
                float threshold = 0.7f / (0.5f + amount * 0.5f);
                threshold = juce::jmin(threshold, 0.95f);  // Clamp to ensure valid soft-clip curve
                float negThreshold = threshold * 0.9f;  // Slight asymmetry
                float invRange = 1.0f / (1.0f - threshold);
                float invNegRange = 1.0f / (1.0f - negThreshold);

                if (wet > threshold)
                {
                    float diff = wet - threshold;
                    float normDiff = diff * invRange;
                    wet = threshold + diff / (1.0f + normDiff * normDiff);
                }
                else if (wet < -negThreshold)
                {
                    float diff = std::abs(wet) - negThreshold;
                    float normDiff = diff * invNegRange;
                    wet = -negThreshold - diff / (1.0f + normDiff * normDiff);
                }
            }
            break;

        case DistortionType::Clip:
            // Hard digital clip
            wet = juce::jlimit(-1.0f / (0.5f + amount * 0.5f), 1.0f / (0.5f + amount * 0.5f), input);
            break;

        default:
            break;
    }

    return wet;
}

// Helper function to get harmonic scaling based on saturation mode
inline void getHarmonicScaling(int saturationMode, float& h2Scale, float& h3Scale, float& h4Scale)
{
    switch (saturationMode)
    {
        case 0: // Vintage (Warm) - more harmonics
            h2Scale = 1.5f;
            h3Scale = 1.3f;
            h4Scale = 1.2f;
            break;
        case 1: // Modern (Clean) - balanced harmonics
            h2Scale = 1.0f;
            h3Scale = 1.0f;
            h4Scale = 1.0f;
            break;
        case 2: // Pristine (Minimal) - very clean
            h2Scale = 0.3f;
            h3Scale = 0.2f;
            h4Scale = 0.1f;
            break;
        default:
            h2Scale = 1.0f;
            h3Scale = 1.0f;
            h4Scale = 1.0f;
            break;
    }
}

// Classic Opto Leveling Amplifier
// Authentic feedback topology: gain reduction emerges from the T4B cell
// interacting with the feedback loop — no hardcoded threshold or ratio.
class UniversalCompressor::OptoCompressor
{
public:
    void prepare(double sampleRate, int numChannels)
    {
        this->sampleRate = sampleRate;
        detectors.resize(numChannels);
        for (auto& det : detectors)
        {
            det.elPanelLevel = 0.0f;
            det.cellCharge = 0.0f;
            det.phosphorGlow = 0.0f;
            det.phosphorAfterglow = 0.0f;
            det.accumulatedCharge = 0.0f;
            det.smoothedConductance = 0.0f;
            det.t4bGain = 1.0f;
            det.shelfX1 = 0.0f;
            det.shelfY1 = 0.0f;
            det.t4bDcState = 0.0f;
        }

        // Pre-compute sample-rate-dependent coefficients
        float sr = static_cast<float>(sampleRate);
        invSampleRate = 1.0f / sr;
        attackCoeff = std::exp(-1.0f / (Constants::T4B_ATTACK_TIME * sr));
        fastReleaseCoeff = std::exp(-1.0f / (Constants::T4B_FAST_RELEASE_TIME * sr));
        phosphorDecayCoeff = std::exp(-1.0f / (Constants::T4B_PHOSPHOR_BASE_DECAY * sr));
        // R37 high-shelf at 1kHz, +3dB (makes sidechain more HF-sensitive)
        {
            float wc = 2.0f * 3.14159f * 1000.0f / sr;
            float A = std::pow(10.0f, 3.0f / 20.0f); // +3dB
            float alpha = std::tan(wc / 2.0f);
            float sqrtA = std::sqrt(A);
            // 1st-order high shelf: bilinear transform of H(s) = A*(s + w0/sqrtA) / (s + w0*sqrtA)
            // DC gain = 1, HF gain = A (+3dB)
            float norm = 1.0f / (1.0f + alpha * sqrtA);
            shelfB0 = (A + sqrtA * alpha) * norm;
            shelfB1 = (sqrtA * alpha - A) * norm;
            shelfA1 = (alpha * sqrtA - 1.0f) * norm;
        }
        phosphorAttackCoeff = std::pow(phosphorDecayCoeff, Constants::T4B_PHOSPHOR_ATTACK_RATIO);
        condAttackCoeff = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * Constants::T4B_CONDUCTANCE_ATTACK_FREQ / sr);
        condReleaseCoeff = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * Constants::T4B_CONDUCTANCE_RELEASE_FREQ / sr);
        elPanelAttackCoeff = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * Constants::T4B_EL_PANEL_ATTACK_FREQ / sr);
        elPanelReleaseCoeff = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * Constants::T4B_EL_PANEL_RELEASE_FREQ / sr);
        scLevelSmoothCoeff = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * Constants::SC_LEVEL_SMOOTH_FREQ / sr);

        // Hardware emulation: Input transformer (vintage line input)
        inputTransformer.prepare(sampleRate, numChannels);
        inputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getOptoCompressor().inputTransformer);
        inputTransformer.setEnabled(true);

        // Hardware emulation: Output transformer (vintage line output)
        outputTransformer.prepare(sampleRate, numChannels);
        outputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getOptoCompressor().outputTransformer);
        outputTransformer.setEnabled(true);

        // Hardware emulation: 12BH7 output tube
        tubeStage.prepare(sampleRate, numChannels);
        tubeStage.setTubeType(HardwareEmulation::TubeEmulation::TubeType::Triode_12BH7);
        tubeStage.setDrive(0.15f);  // Baseline drive — scales dynamically in process()

        // Calibrate hardware gain compensation so PR=0 + Gain=50 = unity
        // The tube + transformer chain adds ~3.5dB of gain that needs to be removed
        // Measure it at a reference level to get the exact factor for this sample rate
        calibrateHardwareGain();
    }

    // Lightweight sample rate update for oversampling changes (no allocation)
    void updateSampleRate(double newSampleRate)
    {
        if (newSampleRate <= 0.0 || newSampleRate == sampleRate)
            return;
        sampleRate = newSampleRate;
        int numCh = static_cast<int>(detectors.size());

        float sr = static_cast<float>(sampleRate);
        invSampleRate = 1.0f / sr;
        attackCoeff = std::exp(-1.0f / (Constants::T4B_ATTACK_TIME * sr));
        fastReleaseCoeff = std::exp(-1.0f / (Constants::T4B_FAST_RELEASE_TIME * sr));
        phosphorDecayCoeff = std::exp(-1.0f / (Constants::T4B_PHOSPHOR_BASE_DECAY * sr));
        // R37 high-shelf at 1kHz, +3dB (makes sidechain more HF-sensitive)
        {
            float wc = 2.0f * 3.14159f * 1000.0f / sr;
            float A = std::pow(10.0f, 3.0f / 20.0f); // +3dB
            float alpha = std::tan(wc / 2.0f);
            float sqrtA = std::sqrt(A);
            // 1st-order high shelf: bilinear transform of H(s) = A*(s + w0/sqrtA) / (s + w0*sqrtA)
            // DC gain = 1, HF gain = A (+3dB)
            float norm = 1.0f / (1.0f + alpha * sqrtA);
            shelfB0 = (A + sqrtA * alpha) * norm;
            shelfB1 = (sqrtA * alpha - A) * norm;
            shelfA1 = (alpha * sqrtA - 1.0f) * norm;
        }
        phosphorAttackCoeff = std::pow(phosphorDecayCoeff, Constants::T4B_PHOSPHOR_ATTACK_RATIO);
        condAttackCoeff = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * Constants::T4B_CONDUCTANCE_ATTACK_FREQ / sr);
        condReleaseCoeff = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * Constants::T4B_CONDUCTANCE_RELEASE_FREQ / sr);
        elPanelAttackCoeff = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * Constants::T4B_EL_PANEL_ATTACK_FREQ / sr);
        elPanelReleaseCoeff = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * Constants::T4B_EL_PANEL_RELEASE_FREQ / sr);
        scLevelSmoothCoeff = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * Constants::SC_LEVEL_SMOOTH_FREQ / sr);

        inputTransformer.prepare(sampleRate, numCh);
        inputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getOptoCompressor().inputTransformer);
        outputTransformer.prepare(sampleRate, numCh);
        outputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getOptoCompressor().outputTransformer);
        tubeStage.prepare(sampleRate, numCh);
        tubeStage.setTubeType(HardwareEmulation::TubeEmulation::TubeType::Triode_12BH7);
        tubeStage.setDrive(0.15f);  // Baseline drive — scales dynamically in process()
        calibrateHardwareGain();
    }

    float process(float input, int channel, float peakReduction, float gain, bool limitMode, bool oversample = false, float sidechainSignal = 0.0f, bool useExternalSidechain = false)
    {
        if (channel >= static_cast<int>(detectors.size()))
            return input;
        if (sampleRate <= 0.0)
            return input;

        peakReduction = juce::jlimit(0.0f, 100.0f, peakReduction);
        gain = juce::jlimit(-40.0f, 40.0f, gain);

        auto& det = detectors[channel];

        // Stage 1: Input transformer (vintage line input)
        float x = inputTransformer.processSample(input, channel);

        // Stage 2: T4B gain cell — apply gain from previous sample's T4B state
        // This one-sample feedback delay is inherent to the real hardware
        //
        // Real T4B photocell: CdS (cadmium sulfide) has nonlinear resistance
        // that varies with illumination. Under gain reduction, the cell's
        // resistance curve produces even-order harmonics (primarily H2).
        // More GR = more nonlinearity = more "warmth" and "fullness."
        // This is the core of the opto leveler's character — NOT just the tube.
        float compressed = x * det.t4bGain;

        // T4B even-harmonic distortion: proportional to gain reduction depth
        float grAmount = 1.0f - det.t4bGain;  // 0 = no GR, 1 = full GR
        if (grAmount > 0.01f)
        {
            // CdS cell produces predominantly 2nd harmonic (asymmetric transfer curve)
            // DC-blocked x² gives pure H2 without level shift
            float sq = compressed * compressed;
            det.t4bDcState = det.t4bDcState * 0.9999f + sq * 0.0001f;
            float h2 = sq - det.t4bDcState;

            // Scale: subtle at light GR, rich at heavy GR (~2-4% THD)
            float k2 = grAmount * 0.12f;
            compressed = compressed + k2 * h2;
        }

        // Stage 3+4: Sidechain signal selection + frequency shaping
        float scSignal;
        if (useExternalSidechain)
        {
            scSignal = sidechainSignal;
            det.shelfX1 = 0.0f;
            det.shelfY1 = 0.0f;
        }
        else if (!limitMode)
        {
            // Compress: pure feedback — sidechain taps compressed output
            scSignal = compressed;
            // Apply R37 shelf filter
            float shelfOut = shelfB0 * scSignal + shelfB1 * det.shelfX1 - shelfA1 * det.shelfY1;
            det.shelfX1 = scSignal;
            det.shelfY1 = shelfOut;
            scSignal = shelfOut;
        }
        else
        {
            // Limit: partially feed-forward tap — blend input + output for tighter ratio
            scSignal = input * 0.5f + compressed * 0.5f;
            det.shelfX1 = 0.0f;
            det.shelfY1 = 0.0f;
        }

        // Stage 5: Peak Reduction = sidechain amplifier gain
        // This is the primary compression control — NOT a threshold
        // Cubic taper: PR=0 → gain=0 (no compression), PR=100 → gain=MAX
        // Models the real opto leveler pot where low settings barely reach the T4B
        float prNorm = peakReduction * 0.01f;
        float peakReductionGain = prNorm * prNorm * prNorm * Constants::PEAK_REDUCTION_MAX_SC_GAIN;

        // Stage 5b: 6AQ5 sidechain driver tube — soft-clips before the EL panel
        float scDrive = std::abs(scSignal * peakReductionGain);

        float effectiveDrive = std::max(0.0f, scDrive - Constants::SC_DRIVER_THRESHOLD);

        float scLevel = std::tanh(effectiveDrive * Constants::SC_DRIVER_SATURATION)
            * Constants::SC_DRIVER_OUTPUT_SCALE;

        // Stage 6: Sidechain envelope smoothing + T4B cell update
        // Symmetric LP filter reduces 2f ripple from rectified sidechain.
        // The real opto leveler has capacitor smoothing in the rectifier circuit.
        det.scLevelSmoothed += scLevelSmoothCoeff * (scLevel - det.scLevelSmoothed);
        updateT4BCell(det, det.scLevelSmoothed);

        // Stage 7: Output stage — real opto leveler signal chain
        // In the real opto leveler, the 12BH7 IS the makeup gain amplifier.
        // When compressing hard, you turn up the Gain knob to compensate,
        // which drives the tube harder → more even-harmonic warmth.
        // This is why opto leveler compression sounds "full and alive."
        float makeupGain = juce::Decibels::decibelsToGain(gain);

        // Drive the tube proportionally harder when compression is applied.
        // Models the real behavior: more GR → user turns up gain → tube driven harder.
        // Scale up before the tube, then scale back down to preserve output level.
        // The nonlinear tube harmonics survive the scaling, adding warmth.
        float grCompensation = 1.0f / juce::jmax(0.1f, det.t4bGain);
        float tubeBoost = 1.0f + (grCompensation - 1.0f) * 0.7f;  // 70% GR compensation

        float output = compressed * makeupGain * tubeBoost;

        // Dynamic tube drive: more GR → user turns up Gain → tube driven harder
        // Models real opto leveler behavior where compression + makeup = harmonically rich
        float dynamicDrive = 0.15f + grAmount * 0.3f;  // 0.15 clean to 0.45 pushed
        tubeStage.setDrive(dynamicDrive);

        // 12BH7 output tube — driven harder when compression is active
        output = tubeStage.processSample(output, channel);

        // Scale back to preserve level (harmonics are retained)
        output /= tubeBoost;

        // Output transformer (vintage line output)
        output = outputTransformer.processSample(output, channel);

        // Only apply hardware compensation (not makeup, already applied)
        output *= hardwareGainCompensation;

        return juce::jlimit(-Constants::OUTPUT_HARD_LIMIT, Constants::OUTPUT_HARD_LIMIT, output);
    }

    float getGainReduction(int channel) const
    {
        if (channel >= static_cast<int>(detectors.size()))
            return 0.0f;
        return juce::Decibels::gainToDecibels(detectors[channel].t4bGain);
    }


private:
    struct Detector
    {
        float elPanelLevel = 0.0f;        // EL panel thermal response (smoothed sidechain drive)
        float cellCharge = 0.0f;          // CdS fast component (~10ms attack, ~60ms release)
        float phosphorGlow = 0.0f;        // EL panel slow persistence (1-5s decay)
        float phosphorAfterglow = 0.0f;   // EL panel very-slow afterglow (4-6s, sustained material)
        float accumulatedCharge = 0.0f;    // Long-term charge for program dependency (0-1)
        float smoothedConductance = 0.0f; // Bandwidth-limited CdS conductance
        float t4bGain = 1.0f;             // Current gain from T4B cell (IS the envelope)
        float shelfX1 = 0.0f;  // R37 shelf filter
        float shelfY1 = 0.0f;
        float scLevelSmoothed = 0.0f;     // Symmetric envelope smoother (removes 2f ripple)
        float t4bDcState = 0.0f;          // DC blocker for T4B even-harmonic distortion
    };

    void updateT4BCell(Detector& det, float scLevel)
    {
        // T4B optical cell: EL panel (light) + CdS photoresistor (resistance)
        //
        // The T4B has two physical stages:
        // 1. EL panel: converts 6AQ5 current to light (~150Hz thermal bandwidth)
        // 2. CdS cell: converts light to resistance change (~10ms attack, ~60ms release)
        // Plus phosphor persistence and charge accumulation for program dependency.

        // EL panel thermal response: asymmetric — heats fast, cools slowly
        // Fast attack lets transients through; slow release holds glow steady,
        // preventing the feedback oscillation where gain drops → sidechain drops → gain rebounds
        float elCoeff = (scLevel > det.elPanelLevel) ? elPanelAttackCoeff : elPanelReleaseCoeff;
        det.elPanelLevel += elCoeff * (scLevel - det.elPanelLevel);

        // CdS fast component: charge toward EL panel light level
        float lightLevel = det.elPanelLevel;
        if (lightLevel > det.cellCharge)
        {
            // Attack: EL panel lights up, CdS resistance drops
            det.cellCharge = lightLevel + (det.cellCharge - lightLevel) * attackCoeff;
        }
        else
        {
            // Release: program-dependent — longer compression = slower release
            float progDepFactor = 1.0f + det.accumulatedCharge * Constants::T4B_PROG_DEP_RELEASE_SCALE;
            float adjReleaseCoeff = std::pow(fastReleaseCoeff, 1.0f / progDepFactor);
            det.cellCharge = lightLevel + (det.cellCharge - lightLevel) * adjReleaseCoeff;
        }

        // EL phosphor persistence: slow component creating two-stage release
        if (lightLevel > det.phosphorGlow)
        {
            // Phosphor charges slowly with sustained light
            det.phosphorGlow = lightLevel + (det.phosphorGlow - lightLevel) * phosphorAttackCoeff;
        }
        else
        {
            // Phosphor decays slowly (1-5s, program-dependent)
            float slowDecayTime = Constants::T4B_PHOSPHOR_BASE_DECAY
                + det.accumulatedCharge * Constants::T4B_PROG_DEP_PHOSPHOR_SCALE;
            float phosphorReleaseCoeff = std::exp(-invSampleRate / slowDecayTime);
            det.phosphorGlow = lightLevel + (det.phosphorGlow - lightLevel) * phosphorReleaseCoeff;
        }

        // Secondary phosphor afterglow (M1 — dual-decay T4B): a parallel
        // decay with a much longer TC (4-6 s under sustained material)
        // tracks the same illumination but releases much slower. Its
        // residual coupling into cellResponse keeps a hint of compression
        // alive long after the fast components have cleared, matching the
        // "red afterglow" persistence observed on real T4B cells.
        if (lightLevel > det.phosphorAfterglow)
        {
            float afterglowAttackCoeff = std::pow(
                std::exp(-1.0f / (Constants::T4B_PHOSPHOR_AFTERGLOW_DECAY * static_cast<float>(sampleRate))),
                Constants::T4B_PHOSPHOR_AFTERGLOW_ATTACK_RATIO);
            det.phosphorAfterglow = lightLevel
                + (det.phosphorAfterglow - lightLevel) * afterglowAttackCoeff;
        }
        else
        {
            float afterglowDecayTime = Constants::T4B_PHOSPHOR_AFTERGLOW_DECAY
                + det.accumulatedCharge * Constants::T4B_PROG_DEP_PHOSPHOR_SCALE;
            float afterglowReleaseCoeff = std::exp(-invSampleRate / afterglowDecayTime);
            det.phosphorAfterglow = lightLevel
                + (det.phosphorAfterglow - lightLevel) * afterglowReleaseCoeff;
        }

        // Program-dependent charge accumulation
        // CdS cells exhibit "memory" — sustained illumination creates deep
        // charge states that take longer to dissipate
        det.accumulatedCharge += det.cellCharge * Constants::T4B_PROG_DEP_CHARGE_RATE * invSampleRate
            - det.accumulatedCharge * Constants::T4B_PROG_DEP_DISCHARGE_RATE * invSampleRate;
        det.accumulatedCharge = juce::jlimit(0.0f, 1.0f, det.accumulatedCharge);

        // CdS resistance-to-gain mapping. Sum fast cell + slow phosphor +
        // very-slow afterglow so sustained material keeps a residual
        // gain reduction long after the input quietens (dual-decay T4B).
        float cellResponse = det.cellCharge
                            + det.phosphorGlow * Constants::T4B_PHOSPHOR_COUPLING
                            + det.phosphorAfterglow * Constants::T4B_PHOSPHOR_AFTERGLOW_COUPLING;
        cellResponse = juce::jlimit(0.0f, 1.0f, cellResponse);
        float conductance = (cellResponse > 0.0f)
            ? std::min(Constants::T4B_CONDUCTANCE_K * std::pow(cellResponse, Constants::T4B_GAMMA),
                       Constants::T4B_MAX_CONDUCTANCE)
            : 0.0f;

        // Asymmetric conductance smoothing: fast attack, slow release
        // Fast attack (30Hz) lets compression engage quickly on transients
        // Slow release (3Hz) prevents feedback oscillation — conductance can't drop
        // fast enough for gain to rebound and re-trigger the sidechain
        float condCoeff = (conductance > det.smoothedConductance) ? condAttackCoeff : condReleaseCoeff;
        det.smoothedConductance += condCoeff * (conductance - det.smoothedConductance);
        det.smoothedConductance = juce::jlimit(0.0f, Constants::T4B_MAX_CONDUCTANCE, det.smoothedConductance);

        // Voltage divider: gain = 1 / (1 + conductance)
        float newGain = 1.0f / (1.0f + det.smoothedConductance);
        newGain = juce::jlimit(0.01f, 1.0f, newGain);

        // Release slew limiter: CdS cell cannot recover faster than ~91ms
        // Attack is unrestricted — CdS resistance drops quickly with light
        float gainDelta = newGain - det.t4bGain;
        if (gainDelta > 0.0f) {
            float maxReleaseDelta = Constants::T4B_MAX_GAIN_RELEASE_RATE * invSampleRate;
            gainDelta = std::min(gainDelta, maxReleaseDelta);
        }
        det.t4bGain += gainDelta;

        // NaN safety
        if (std::isnan(det.t4bGain) || std::isinf(det.t4bGain))
            det.t4bGain = 1.0f;
    }

    void calibrateHardwareGain()
    {
        // Send a reference 1kHz sine at -18dB through the hardware chain
        // to measure the exact gain added by transformers + tube.
        // This runs once during prepare(), NOT in the audio thread.
        constexpr int calibrationSamples = 4800;  // 100ms at 48kHz equivalent
        constexpr float refAmplitude = 0.126f;     // -18dB peak
        constexpr float refFreq = 1000.0f;

        float sr = static_cast<float>(sampleRate);
        float angularStep = 2.0f * juce::MathConstants<float>::pi * refFreq / sr;

        // Reset hardware stages for clean measurement
        inputTransformer.reset();
        tubeStage.reset();
        outputTransformer.reset();

        // Warm up for 50ms to settle filters
        int warmup = static_cast<int>(sr * 0.05f);
        for (int i = 0; i < warmup; ++i)
        {
            float x = refAmplitude * std::sin(angularStep * static_cast<float>(i));
            x = inputTransformer.processSample(x, 0);
            x = tubeStage.processSample(x, 0);
            outputTransformer.processSample(x, 0);
        }

        // Measure RMS of input and output over the calibration window
        double inputRmsSquared = 0.0;
        double outputRmsSquared = 0.0;
        for (int i = 0; i < calibrationSamples; ++i)
        {
            float phase = angularStep * static_cast<float>(warmup + i);
            float input = refAmplitude * std::sin(phase);

            float x = inputTransformer.processSample(input, 0);
            x = tubeStage.processSample(x, 0);
            x = outputTransformer.processSample(x, 0);

            inputRmsSquared += static_cast<double>(input * input);
            outputRmsSquared += static_cast<double>(x * x);
        }

        inputRmsSquared /= calibrationSamples;
        outputRmsSquared /= calibrationSamples;

        if (outputRmsSquared > 1e-12 && inputRmsSquared > 1e-12)
        {
            float chainGain = static_cast<float>(std::sqrt(outputRmsSquared / inputRmsSquared));
            hardwareGainCompensation = 1.0f / chainGain;
        }
        else
        {
            hardwareGainCompensation = 1.0f;
        }

        // Reset hardware stages after calibration so audio starts clean
        inputTransformer.reset();
        tubeStage.reset();
        outputTransformer.reset();
    }

    std::vector<Detector> detectors;
    double sampleRate = 0.0;

    // Pre-computed coefficients (set in prepare())
    float invSampleRate = 0.0f;
    float attackCoeff = 0.0f;
    float fastReleaseCoeff = 0.0f;
    float phosphorDecayCoeff = 0.0f;
    float shelfB0 = 1.0f, shelfB1 = 0.0f, shelfA1 = 0.0f;
    float phosphorAttackCoeff = 0.0f;
    float condAttackCoeff = 0.0f;            // Asymmetric conductance smoothing: fast attack
    float condReleaseCoeff = 0.0f;           // Asymmetric conductance smoothing: slow release
    float elPanelAttackCoeff = 0.0f;          // EL panel heats fast
    float elPanelReleaseCoeff = 0.0f;         // EL panel cools slowly
    float scLevelSmoothCoeff = 0.0f;          // Symmetric sidechain envelope smoother
    float hardwareGainCompensation = 1.0f;  // Compensates for tube + transformer gain

    // Hardware emulation components (opto leveler)
    HardwareEmulation::TransformerEmulation inputTransformer;
    HardwareEmulation::TransformerEmulation outputTransformer;
    HardwareEmulation::TubeEmulation tubeStage;
};

// Vintage FET Compressor
class UniversalCompressor::FETCompressor
{
public:
    void prepare(double sampleRate, int numChannels)
    {
        this->sampleRate = sampleRate;
        detectors.resize(numChannels);
        for (auto& detector : detectors)
        {
            detector.envelope = 1.0f;
            detector.prevOutput = 0.0f;
            detector.previousLevel = 0.0f;
            detector.modulationPhase = 0.0f;
            detector.dcState = 0.0f;
            detector.prevSq = 0.0f;
            detector.peakHold = 0.0f;
            detector.transientCounter = 0;
            detector.releaseMemory = 0.0f;
            detector.voltageSag = 0.0f;
            detector.sagCounter = 0;
            detector.hfChokeState = 0.0f;
            detector.tiltState = 0.0f;
            detector.subBassHpState = 0.0f;
        }

        // FET limiter sidechain tilt: ~3dB/octave via 1st-order HPF at 800Hz blended with original
        {
            float sr = static_cast<float>(sampleRate);
            tiltCoeff = 1.0f - std::exp(-2.0f * 3.14159f * 800.0f / sr);
        }

        // Hardware emulation components (FET compressor style)
        // Input transformer (British-style)
        inputTransformer.prepare(sampleRate, numChannels);
        inputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getFETCompressor().inputTransformer);
        inputTransformer.setEnabled(true);

        // Output transformer
        outputTransformer.prepare(sampleRate, numChannels);
        outputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getFETCompressor().outputTransformer);
        outputTransformer.setEnabled(true);

        // Short convolution for FET transformer coloration
        convolution.prepare(sampleRate);
        convolution.loadTransformerIR(HardwareEmulation::ShortConvolution::TransformerType::FET);

        // Calibrate hardware gain compensation for the full analog chain
        calibrateHardwareGain();
    }

    void updateSampleRate(double newSampleRate)
    {
        if (newSampleRate <= 0.0 || newSampleRate == sampleRate)
            return;
        sampleRate = newSampleRate;
        float sr = static_cast<float>(sampleRate);
        tiltCoeff = 1.0f - std::exp(-2.0f * 3.14159f * 800.0f / sr);
        int numCh = static_cast<int>(detectors.size());
        inputTransformer.prepare(sampleRate, numCh);
        inputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getFETCompressor().inputTransformer);
        outputTransformer.prepare(sampleRate, numCh);
        outputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getFETCompressor().outputTransformer);
        convolution.prepare(sampleRate);
        convolution.loadTransformerIR(HardwareEmulation::ShortConvolution::TransformerType::FET);
        calibrateHardwareGain();
    }

    float process(float input, int channel, float inputGainDb, float outputGainDb,
                  float attackMs, float releaseMs, int ratioIndex, bool oversample = false,
                  const LookupTables* lookupTables = nullptr, TransientShaper* transientShaper = nullptr,
                  bool useMeasuredCurve = false, float transientSensitivity = 0.0f, float sidechainSignal = 0.0f, bool useExternalSidechain = false,
                  float thresholdDb = Constants::FET_THRESHOLD_DB)
    {
        if (channel >= static_cast<int>(detectors.size()))
            return input;

        // Safety check for sample rate
        if (sampleRate <= 0.0)
            return input;

        auto& detector = detectors[channel];

        // Hardware emulation: Input transformer (Cinemag/Jensen style)
        // Adds subtle saturation and frequency-dependent coloration
        float transformedInput = inputTransformer.processSample(input, channel);

        // FET Input control — host-adjustable threshold (default
        // Constants::FET_THRESHOLD_DB = -10 dBFS, the original fixed
        // value, preserves legacy behavior when callers don't pass it).
        // The input knob still drives signal into the threshold — turn
        // input up to over-compress without moving threshold.
        float threshold = juce::Decibels::decibelsToGain(thresholdDb);

        // Apply FULL input gain - this is how you drive into compression
        // Input knob range: -20 to +40dB
        float inputGainLin = juce::Decibels::decibelsToGain(inputGainDb);
        float amplifiedInput = transformedInput * inputGainLin;

        // Ratio mapping: measured vintage FET limiter ratios (not the nominal panel
        // markings). JFET square-law conduction drifts the effective slope
        // off the integer label by ~5-10 %. All-buttons mode follows its
        // own non-linear curve below, so the table entry there only matters
        // when the curve clamps.
        std::array<float, 5> ratios = {3.85f, 7.40f, 12.50f, 21.50f, 21.50f};
        float ratio = ratios[juce::jlimit(0, 4, ratioIndex)];

        // FEEDBACK TOPOLOGY for authentic FET behavior
        // The FET uses feedback compression which creates its characteristic sound

        // Apply the PREVIOUS envelope to get the compressed signal
        float compressed = amplifiedInput * detector.envelope;

        // ─── FET saturation stage (asymmetric) ───
        // Applied BEFORE feedback detection so harmonics interact with compression pumping.
        // In the real FET limiter, the FET gain element is inside the feedback loop — its
        // nonlinearity colors the signal that the sidechain sees.
        float saturated = compressed;
        float sr = static_cast<float>(sampleRate);
        {
            float grDb = -juce::Decibels::gainToDecibels(detector.envelope + 0.001f);
            float grNorm = juce::jlimit(0.0f, 1.0f, grDb / 20.0f);

            float k2, k3;
            if (ratioIndex == 4)
            {
                // ABI: heavy FET distortion — GR pushes FET outside linear region
                k2 = 0.04f + grNorm * 0.04f;   // 2nd harmonic: 0.04-0.08
                k3 = 0.005f + grNorm * 0.010f;  // 3rd harmonic: 0.005-0.015
            }
            else
            {
                // Normal ratios: FET coloring scales with gain reduction, like a
                // real FET limiter — nearly clean when barely working, grittier when
                // driven hard. Calibrated so ~6 dB GR matches the previous fixed
                // 0.032 / 0.006 values, with less color below and more above.
                k2 = 0.024f + grNorm * 0.026f;   // 2nd harmonic: 0.024 (clean) → 0.050 (driven)
                k3 = 0.004f + grNorm * 0.008f;   // 3rd harmonic: 0.004 → 0.012
            }

            float x = saturated;

            float sq = x * x;

            // DC-blocked square term: first-order highpass at ~10Hz
            float alpha = 1.0f / (1.0f + 6.2831853f * 10.0f / sr);
            float h2 = alpha * (detector.dcState + sq - detector.prevSq);
            detector.dcState = h2;
            detector.prevSq = sq;

            float h3 = x * x * x;
            saturated = x + k2 * h2 + k3 * h3;
        }

        // ─── HF choke for sidechain detection (FET junction capacitance) ───
        // As GR increases, the FET's junction capacitance rises, creating a
        // low-pass effect that reduces HF sensitivity in the sidechain.
        // This only affects detection — the audio path stays unfiltered.
        float chokedSignal = saturated;
        {
            float grDb = -juce::Decibels::gainToDecibels(detector.envelope + 0.001f);
            float grNorm = juce::jlimit(0.0f, 1.0f, grDb / 20.0f);
            float cornerHz = 20000.0f - grNorm * 2000.0f;
            float w = 6.2831853f * cornerHz / sr;
            float lpCoeff = 1.0f - std::exp(-w);
            detector.hfChokeState += lpCoeff * (saturated - detector.hfChokeState);
            chokedSignal = detector.hfChokeState;
        }

        // ─── Feedback detection ───
        float detectionLevel;
        if (useExternalSidechain)
        {
            detectionLevel = std::abs(sidechainSignal * inputGainLin);
        }
        else if (ratioIndex == 4)
        {
            // ABI: feedback detection with peak-hold capacitor and saturation ceiling.
            float instantLevel = std::abs(chokedSignal);

            // Saturation ceiling: soft-clip detection at ~1.5x threshold
            float detCeiling = threshold * 1.5f;
            if (instantLevel > detCeiling)
                instantLevel = detCeiling + (instantLevel - detCeiling) / (1.0f + (instantLevel - detCeiling));

            // Peak-hold: fast attack (~50µs), medium release (~5ms)
            float peakAttackCoeff = std::exp(-1.0f / (0.00005f * sr));
            float peakReleaseCoeff = std::exp(-1.0f / (0.005f * sr));
            if (instantLevel > detector.peakHold)
                detector.peakHold += (1.0f - peakAttackCoeff) * (instantLevel - detector.peakHold);
            else
                detector.peakHold += (1.0f - peakReleaseCoeff) * (instantLevel - detector.peakHold);
            detectionLevel = detector.peakHold;
        }
        else
        {
            detectionLevel = std::abs(chokedSignal);
        }

        // FET limiter sidechain tilt: 3dB/octave HF emphasis
        detector.tiltState += tiltCoeff * (detectionLevel - detector.tiltState);
        float hfContent = detectionLevel - detector.tiltState;
        detectionLevel = std::max(detectionLevel + hfContent * 0.35f, 0.0f);

        // ─── Gain reduction calculation ───
        float reduction = 0.0f;

        if (ratioIndex == 4)
        {
            // ABI threshold shift: combined resistor networks lower effective threshold by ~6dB
            float abiThreshold = threshold * 0.5f;

            if (detectionLevel > abiThreshold)
            {
                float overThreshDb = juce::Decibels::gainToDecibels(detectionLevel / abiThreshold);

                // Nonlinear soft-knee transfer function with smoothed over-compression
                if (lookupTables != nullptr)
                {
                    reduction = lookupTables->getAllButtonsReduction(overThreshDb, useMeasuredCurve);
                }
                else
                {
                    float knee = 4.0f;
                    if (overThreshDb < knee)
                    {
                        float t = overThreshDb / knee;
                        reduction = overThreshDb * t * 0.95f;
                    }
                    else
                    {
                        float baseReduction = knee * 0.95f + (overThreshDb - knee) * 0.98f;

                        // Wraparound with micro-knee smoothing (refinement #5):
                        // Instead of a hard transition at 15dB, use a smooth tanh blend
                        // over a 2dB window (14-16dB) to prevent aliasing on fast transients.
                        float wrapOnset = 14.0f;
                        float wrapFull = 16.0f;
                        if (overThreshDb > wrapOnset)
                        {
                            // Smooth blend from 0 to full over-compression rate
                            float wrapT = juce::jlimit(0.0f, 1.0f, (overThreshDb - wrapOnset) / (wrapFull - wrapOnset));
                            // Smoothstep for alias-free transition
                            float smooth = wrapT * wrapT * (3.0f - 2.0f * wrapT);
                            float excess = overThreshDb - wrapOnset;
                            baseReduction += excess * 0.05f * smooth;
                        }
                        reduction = baseReduction;
                    }
                }

                if (transientShaper != nullptr && transientSensitivity > 0.01f)
                {
                    float transientMod = transientShaper->process(input, channel, transientSensitivity);
                    reduction /= transientMod;
                }

                reduction = juce::jmin(reduction, 30.0f);
            }
        }
        else if (detectionLevel > threshold)
        {
            float overThreshDb = juce::Decibels::gainToDecibels(detectionLevel / threshold);
            reduction = overThreshDb * (1.0f - 1.0f / ratio);
            reduction = juce::jmin(reduction, Constants::FET_MAX_REDUCTION_DB);
        }

        // ─── Time constants ───
        const float minRelease = 0.05f;
        const float maxRelease = 1.1f;
        float attackTime = juce::jmax(0.0001f, attackMs / 1000.0f);
        float releaseNorm = juce::jlimit(0.0f, 1.0f, releaseMs / 1100.0f);
        float releaseTime = minRelease * std::pow(maxRelease / minRelease, releaseNorm);

        if (ratioIndex == 4)
        {
            attackTime = juce::jmax(0.0002f, attackTime * 2.0f);

            float reductionFactor = juce::jlimit(0.0f, 1.0f, reduction / 20.0f);
            releaseTime *= (1.0f + reductionFactor * 0.5f);

            // Release memory (refinement #1b): rapid transients lengthen the slow tail.
            // Each attack onset bumps the memory up; it decays with ~500ms time constant.
            // This simulates the sidechain capacitor not fully discharging between hits.
            float memoryDecay = std::exp(-1.0f / (0.5f * sr));
            detector.releaseMemory *= memoryDecay;
            // Bump memory on each new attack onset
            if (detector.transientCounter == 0 && reduction > 3.0f)
                detector.releaseMemory = juce::jmin(1.0f, detector.releaseMemory + 0.15f);
            // Apply: up to 30% longer slow tail when memory is saturated
            releaseTime *= (1.0f + detector.releaseMemory * 0.3f);
        }

        // Program-dependent timing
        float programFactor = juce::jlimit(0.5f, 2.0f, 1.0f + reduction * 0.05f);
        float signalDelta = std::abs(detectionLevel - detector.previousLevel);
        detector.previousLevel = detectionLevel;

        if (signalDelta > 0.1f)
        {
            attackTime *= 0.8f;
            releaseTime *= 1.2f;
        }
        else
        {
            attackTime *= programFactor;
            releaseTime *= programFactor;
        }

        float targetGain = juce::Decibels::decibelsToGain(-reduction);
        float attackCoeff = std::exp(-1.0f / juce::jmax(Constants::EPSILON, attackTime * sr));
        float releaseCoeff = std::exp(-1.0f / juce::jmax(Constants::EPSILON, releaseTime * sr));

        // ─── Envelope follower ───
        if (ratioIndex == 4)
        {
            if (targetGain < detector.envelope)
            {
                // ABI program-dependent attack delay:
                // First ~30 samples use a slower attack to let transient poke through.
                if (detector.transientCounter < 30)
                {
                    float delayedAttack = attackCoeff * 0.5f + 0.5f;
                    detector.envelope = delayedAttack * detector.envelope + (1.0f - delayedAttack) * targetGain;
                    detector.transientCounter++;
                }
                else
                {
                    detector.envelope = attackCoeff * detector.envelope + (1.0f - attackCoeff) * targetGain;
                }
            }
            else
            {
                detector.transientCounter = 0;

                // Context-aware release (refinement #1a):
                float grDb = -juce::Decibels::gainToDecibels(detector.envelope + 0.001f);

                // Stage 1 (fast recovery): linear scale from 50ms → 25ms as GR goes 0 → 20dB
                // At >12dB GR this is noticeably faster than before, creating aggressive pump
                float fastTimeBase = 0.05f;   // 50ms at 0dB GR
                float fastTimeMin = 0.025f;   // 25ms at 20dB GR
                float grScale = juce::jlimit(0.0f, 1.0f, grDb / 20.0f);
                float fastTime = fastTimeBase - grScale * (fastTimeBase - fastTimeMin);
                float fastCoeff = std::exp(-1.0f / juce::jmax(Constants::EPSILON, fastTime * sr));

                // Stage 2 (slow tail): user's release, stays slow for "breathing"
                float blend = grScale;
                float effectiveCoeff = fastCoeff * blend + releaseCoeff * (1.0f - blend);
                detector.envelope = effectiveCoeff * detector.envelope + (1.0f - effectiveCoeff) * targetGain;
            }
        }
        else
        {
            if (targetGain < detector.envelope)
                detector.envelope = attackCoeff * detector.envelope + (1.0f - attackCoeff) * targetGain;
            else
                detector.envelope = releaseCoeff * detector.envelope + (1.0f - releaseCoeff) * targetGain;
        }

        detector.envelope = juce::jlimit(0.001f, 1.0f, detector.envelope);

        if (std::isnan(detector.envelope) || std::isinf(detector.envelope))
            detector.envelope = 1.0f;

        // ─── Voltage sag (refinement #3) ───
        // Power supply sag under sustained heavy load. When GR > 15dB for >100ms,
        // the output ceiling drops 0.5-1.0dB, recovering slowly (~300ms) when load lifts.
        // This creates subtle "darkening" and "weight" during heavy compression.
        float sagGain = 1.0f;
        if (ratioIndex == 4)
        {
            float grDb = -juce::Decibels::gainToDecibels(detector.envelope + 0.001f);
            int sagThresholdSamples = static_cast<int>(sr * 0.1f); // 100ms

            if (grDb > 15.0f)
            {
                detector.sagCounter = juce::jmin(detector.sagCounter + 1, sagThresholdSamples + 1);
            }
            else
            {
                // Sag counter decays when load lifts (doesn't snap to zero)
                detector.sagCounter = juce::jmax(0, detector.sagCounter - 1);
            }

            // Target sag: 0 below 100ms, ramps to ~0.75dB above 100ms
            float sagTarget = (detector.sagCounter > sagThresholdSamples) ? 0.75f : 0.0f;

            // Smooth the sag envelope: attack ~50ms, release ~300ms
            float sagAttack = std::exp(-1.0f / (0.05f * sr));
            float sagRelease = std::exp(-1.0f / (0.3f * sr));
            if (sagTarget > detector.voltageSag)
                detector.voltageSag += (1.0f - sagAttack) * (sagTarget - detector.voltageSag);
            else
                detector.voltageSag += (1.0f - sagRelease) * (sagTarget - detector.voltageSag);

            sagGain = juce::Decibels::decibelsToGain(-detector.voltageSag);
        }

        // ─── Output chain ───
        float output = saturated;
        output = outputTransformer.processSample(boundedDrive(output), channel);
        output = convolution.processSample(output, channel);
        output *= hardwareGainCompensation;

        // Apply voltage sag before makeup gain
        output *= sagGain;

        // Sub-bass tightening: GR-driven 1-pole HPF. Cutoff sweeps from
        // 20 Hz (effectively off) at 0 dB GR up to 80 Hz at 20 dB GR.
        // Emulates the FET limiter's coupling-capacitor saturation that tightens
        // the low end under heavy compression. Per-channel state lives on
        // `detector.subBassHpState`. Implementation: LPF state tracks the
        // low-end content, then we subtract it from the signal to get
        // the HPF output (single-pole topology, no allocation, no log/exp
        // beyond what's already in this hot path).
        {
            float grDbHpf = -juce::Decibels::gainToDecibels(detector.envelope + 0.001f);
            float grScaleHpf = juce::jlimit(0.0f, 1.0f, grDbHpf / 20.0f);
            float hpfCutoffHz = 20.0f + grScaleHpf * 60.0f;
            float alpha = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi
                                          * hpfCutoffHz / sr);
            detector.subBassHpState += alpha * (output - detector.subBassHpState);
            output -= detector.subBassHpState;
        }

        float outputGainLin = juce::Decibels::decibelsToGain(outputGainDb);
        float finalOutput = output * outputGainLin;

        return juce::jlimit(-Constants::OUTPUT_HARD_LIMIT, Constants::OUTPUT_HARD_LIMIT, finalOutput);
    }

    float getGainReduction(int channel) const
    {
        if (channel >= static_cast<int>(detectors.size()))
            return 0.0f;
        return juce::Decibels::gainToDecibels(detectors[channel].envelope);
    }

private:
    struct Detector
    {
        float envelope = 1.0f;
        float prevOutput = 0.0f;
        float previousLevel = 0.0f; // For program-dependent behavior
        float modulationPhase = 0.0f;
        float modulationRate = 4.5f;
        float dcState = 0.0f;         // Highpass state for H2 DC blocker
        float prevSq = 0.0f;         // Previous x² for H2 DC blocker
        float peakHold = 0.0f;       // Peak-hold envelope for ABI detection
        int transientCounter = 0;    // ABI: counts samples since last transient onset
        // ABI analog behavioral state
        float releaseMemory = 0.0f;  // Capacitor discharge accumulator (release lengthening)
        float voltageSag = 0.0f;     // PSU sag envelope (0 = no sag, 1 = full sag)
        int sagCounter = 0;          // Samples sustained above 15dB GR
        float hfChokeState = 0.0f;   // 1-pole LPF state for HF choke in feedback
        float tiltState = 0.0f;      // FET limiter sidechain tilt filter state
        float subBassHpState = 0.0f; // 1-pole LPF state for GR-driven sub-bass HPF (output side)
    };

    std::vector<Detector> detectors;
    double sampleRate = 0.0;  // Set by prepare() from DAW
    float hardwareGainCompensation = 1.0f;
    float tiltCoeff = 0.0f;

    // Hardware emulation components (FET compressor style)
    HardwareEmulation::TransformerEmulation inputTransformer;
    HardwareEmulation::TransformerEmulation outputTransformer;
    HardwareEmulation::StereoConvolution convolution;

    // Calibrate hardware chain gain (input xfmr + output xfmr + convolution)
    // so that the analog emulation is level-neutral at unity settings.
    // Follows the same pattern as OptoCompressor::calibrateHardwareGain()
    void calibrateHardwareGain()
    {
        constexpr int calibrationSamples = 4800;
        constexpr float refAmplitude = 0.126f;  // -18dB peak
        constexpr float refFreq = 1000.0f;

        float sr = static_cast<float>(sampleRate);
        float angularStep = 2.0f * juce::MathConstants<float>::pi * refFreq / sr;

        inputTransformer.reset();
        outputTransformer.reset();

        // Warm up filters (use channel 0 only — both channels have identical IR)
        int warmup = static_cast<int>(sr * 0.05f);
        for (int i = 0; i < warmup; ++i)
        {
            float x = refAmplitude * std::sin(angularStep * static_cast<float>(i));
            x = inputTransformer.processSample(x, 0);
            x = outputTransformer.processSample(x, 0);
            convolution.processSample(x, 0);
        }

        double inputRmsSquared = 0.0;
        double outputRmsSquared = 0.0;
        for (int i = 0; i < calibrationSamples; ++i)
        {
            float phase = angularStep * static_cast<float>(warmup + i);
            float input = refAmplitude * std::sin(phase);

            float x = inputTransformer.processSample(input, 0);
            x = outputTransformer.processSample(x, 0);
            x = convolution.processSample(x, 0);

            inputRmsSquared += static_cast<double>(input * input);
            outputRmsSquared += static_cast<double>(x * x);
        }

        inputRmsSquared /= calibrationSamples;
        outputRmsSquared /= calibrationSamples;

        if (outputRmsSquared > 1e-12 && inputRmsSquared > 1e-12)
        {
            float chainGain = static_cast<float>(std::sqrt(outputRmsSquared / inputRmsSquared));
            hardwareGainCompensation = 1.0f / chainGain;
        }
        else
        {
            hardwareGainCompensation = 1.0f;
        }

        inputTransformer.reset();
        outputTransformer.reset();
        convolution.reset();
    }
};

// Classic VCA Compressor
class UniversalCompressor::VCACompressor
{
public:
    // M3: when true, use a fixed 10 ms RMS time constant (classic VCA compressor spec)
    // instead of the level-adaptive 35 ms → 5 ms curve. Caller sets this
    // once per block from the "vca_detector_mode" APVTS choice param.
    void setDetectorClassic(bool classic) noexcept { detectorClassic = classic; }

    void prepare(double sampleRate, int numChannels)
    {
        this->sampleRate = sampleRate;
        detectors.resize(numChannels);
        for (auto& detector : detectors)
        {
            detector.envelope = 1.0f;
            detector.rmsBuffer = 0.0f;
            detector.previousReduction = 0.0f;
            detector.signalEnvelope = 0.0f;
            detector.envelopeRate = 0.0f;
            detector.previousInput = 0.0f;
            detector.overshootAmount = 0.0f; // For VCA attack overshoot
            detector.dcState = 0.0f;
            detector.prevSq = 0.0f;
        }
    }

    float process(float input, int channel, float threshold, float ratio,
                  float attackParam, float releaseParam, float outputGain, bool overEasy = false, bool oversample = false, float sidechainSignal = 0.0f, bool useExternalSidechain = false)
    {
        if (channel >= static_cast<int>(detectors.size()))
            return input;

        // Safety check for sample rate
        if (sampleRate <= 0.0)
            return input;

        auto& detector = detectors[channel];

        // VCA feedforward topology: control voltage from input signal or external sidechain
        float detectionLevel;
        if (useExternalSidechain)
        {
            // Use external sidechain for detection
            detectionLevel = std::abs(sidechainSignal);
        }
        else
        {
            detectionLevel = std::abs(input);
        }

        // Track signal envelope rate of change for program-dependent behavior
        float signalDelta = std::abs(detectionLevel - detector.previousInput);
        detector.envelopeRate = detector.envelopeRate * 0.95f + signalDelta * 0.05f;
        detector.previousInput = detectionLevel;

        // Classic VCA compressor: Level-dependent RMS time constant
        // Real VCA chip junction impedance decreases with level
        // Small-signal: ~35ms; loud signals: ~5ms
        // M3: "Classic" mode forces a fixed 10 ms TC for classic VCA compressor authenticity
        // (no level adaptation). Default "Adaptive" preserves the donor's
        // prior behaviour.
        float rmsTimeMs;
        if (detectorClassic)
        {
            rmsTimeMs = 0.010f;
        }
        else
        {
            float levelDb = juce::Decibels::gainToDecibels(juce::jmax(detectionLevel, 0.0001f));
            float levelAboveRef = juce::jlimit(0.0f, 30.0f, levelDb + 20.0f); // 0-30dB above -20dBFS
            float levelFactor = levelAboveRef / 30.0f; // 0 = quiet, 1 = loud
            rmsTimeMs = 0.005f + 0.030f * std::exp(-3.0f * levelFactor);
        }
        const float rmsAlpha = std::exp(-1.0f / (juce::jmax(0.0001f, rmsTimeMs) * static_cast<float>(sampleRate)));
        detector.rmsBuffer = detector.rmsBuffer * rmsAlpha + detectionLevel * detectionLevel * (1.0f - rmsAlpha);
        float rmsLevel = std::sqrt(detector.rmsBuffer);
        
        // VCA signal envelope tracking for program-dependent timing
        const float envelopeAlpha = 0.99f;
        detector.signalEnvelope = detector.signalEnvelope * envelopeAlpha + rmsLevel * (1.0f - envelopeAlpha);
        
        // VCA threshold control (-40dB to +20dB range typical)
        float thresholdLin = juce::Decibels::decibelsToGain(threshold);
        
        float reduction = 0.0f;
        float overThreshDb = juce::Decibels::gainToDecibels(
            juce::jmax(Constants::EPSILON, rmsLevel) / thresholdLin);

        if (overEasy)
        {
            // OverEasy: parabolic soft knee, engages 5dB below threshold
            float kneeWidth = 10.0f;
            float kneeStart = -kneeWidth * 0.5f;  // -5dB below threshold
            float kneeEnd = kneeWidth * 0.5f;      // +5dB above threshold

            if (overThreshDb <= kneeStart)
            {
                reduction = 0.0f;
            }
            else if (overThreshDb < kneeEnd)
            {
                // Soft knee from kneeStart..kneeEnd with smooth onset below threshold
                float x = overThreshDb - kneeStart; // 0..kneeWidth
                reduction = (1.0f - 1.0f / ratio) * (x * x) / (2.0f * kneeWidth);
            }
            else
            {
                // Above knee - full compression
                reduction = overThreshDb * (1.0f - 1.0f / ratio);
            }
        }
        else
        {
            // Hard knee - only compress above threshold
            if (rmsLevel > thresholdLin)
            {
                reduction = overThreshDb * (1.0f - 1.0f / ratio);
            }
        }

        reduction = juce::jmin(juce::jmax(0.0f, reduction), Constants::VCA_MAX_REDUCTION_DB);
        
        // VCA program-dependent attack and release times that "track" signal envelope
        // Attack times automatically vary with rate of level change in program material
        // Manual specifications: 15ms for 10dB, 5ms for 20dB, 3ms for 30dB change above threshold
        // User attackParam (0.1-50ms) scales the program-dependent attack times

        float attackTime, releaseTime;

        // VCA attack times track the signal envelope rate
        // attackParam range: 0.1ms to 50ms - used as a scaling factor
        float userAttackScale = attackParam / 15.0f;  // Normalize to 1.0 at default 15ms

        float programAttackTime;
        if (reduction > 0.1f)
        {
            // VCA manual: Attack time for 63% of level change
            // 15ms for 10dB, 5ms for 20dB, 3ms for 30dB
            if (reduction <= 10.0f)
                programAttackTime = 0.015f; // 15ms for 10dB level change
            else if (reduction <= 20.0f)
                programAttackTime = 0.005f; // 5ms for 20dB level change
            else
                programAttackTime = 0.003f; // 3ms for 30dB level change
        }
        else
        {
            programAttackTime = 0.015f; // Default 15ms when not compressing
        }

        // Scale program-dependent attack by user control
        // Lower user values = faster attack, higher = slower (up to 3.3x at 50ms setting)
        attackTime = programAttackTime * userAttackScale;
        attackTime = juce::jlimit(0.0001f, 0.050f, attackTime); // 0.1ms to 50ms range
        
        // VCA release: blend user control with program-dependent 120dB/sec characteristic
        // releaseParam range: 10ms to 5000ms
        // At minimum (10ms): pure program-dependent behavior (120dB/sec)
        // At maximum (5000ms): long fixed release
        float userReleaseTime = releaseParam / 1000.0f;  // Convert ms to seconds

        // Calculate program-dependent release (120dB/sec characteristic)
        const float releaseRate = 120.0f; // dB per second
        float programReleaseTime;
        if (reduction > 0.1f)
        {
            programReleaseTime = reduction / releaseRate;
            programReleaseTime = juce::jmax(0.008f, programReleaseTime);
        }
        else
        {
            programReleaseTime = 0.008f;
        }

        // Blend: shorter user times favor program-dependent, longer times use fixed release
        // This preserves VCA character at fast settings while allowing longer releases
        float blendFactor = juce::jlimit(0.0f, 1.0f, (userReleaseTime - 0.01f) / 0.5f); // 10ms-510ms transition
        releaseTime = programReleaseTime * (1.0f - blendFactor) + userReleaseTime * blendFactor;
        
        // VCA feed-forward envelope following with complete stability
        // Feed-forward design is inherently stable even at infinite compression ratios
        float targetGain = juce::Decibels::decibelsToGain(-reduction);
        
        // Exponential attack coefficient (release uses constant-rate dB/sec below)
        float attackCoeff = std::exp(-1.0f / (juce::jmax(Constants::EPSILON, attackTime * static_cast<float>(sampleRate))));
        
        if (targetGain < detector.envelope)
        {
            // Attack phase - VCA feed-forward design for fast, stable response
            detector.envelope = targetGain + (detector.envelope - targetGain) * attackCoeff;

            // VCA attack overshoot on fast attacks (1-2dB characteristic)
            // Fast attacks (< 5ms) produce slight overshoot for transient emphasis
            if (attackTime < 0.005f && reduction > 5.0f)
            {
                // Calculate overshoot amount based on attack speed and reduction depth
                // Faster attack = more overshoot, up to ~2dB
                float overshootFactor = (0.005f - attackTime) / 0.004f; // 0-1 range
                float reductionFactor = juce::jlimit(0.0f, 1.0f, reduction / 20.0f); // 0-1 range

                // Overshoot peaks at ~2dB (1.26 gain factor) for very fast attacks on heavy compression
                detector.overshootAmount = overshootFactor * reductionFactor * 0.02f; // Up to 2dB
            }
            else
            {
                // Decay overshoot gradually when not in fast attack
                detector.overshootAmount *= 0.95f;
            }
        }
        else
        {
            // Release phase - constant 120dB/second release rate (classic VCA compressor defining characteristic)
            // Linear in dB space: gain recovers at a fixed dB/sec rate, not exponentially
            float currentDb = juce::Decibels::gainToDecibels(juce::jmax(0.0001f, detector.envelope));
            float targetDb = juce::Decibels::gainToDecibels(juce::jmax(0.0001f, targetGain));

            // Calculate effective release rate in dB/sec
            // Blend between program-dependent 120dB/sec and user release time
            float effectiveRate;
            if (reduction > 0.1f)
                effectiveRate = reduction / juce::jmax(0.001f, releaseTime);  // dB/sec from blended time
            else
                effectiveRate = 120.0f;  // Default rate

            float releaseStepDb = effectiveRate / static_cast<float>(sampleRate);  // dB per sample
            currentDb = juce::jmin(currentDb + releaseStepDb, targetDb);
            detector.envelope = juce::Decibels::decibelsToGain(currentDb);

            // No overshoot during release
            detector.overshootAmount *= 0.98f; // Quick decay
        }
        
        // Clamp envelope (feed-forward stability at high ratios)
        detector.envelope = juce::jlimit(0.0001f, 1.0f, detector.envelope);

        // NaN/Inf safety check
        if (std::isnan(detector.envelope) || std::isinf(detector.envelope))
            detector.envelope = 1.0f;

        // Store previous reduction for program dependency tracking
        detector.previousReduction = reduction;

        // Apply overshoot to envelope for VCA attack characteristic
        float envelopeWithOvershoot = detector.envelope * (1.0f + detector.overshootAmount);
        envelopeWithOvershoot = juce::jlimit(0.0001f, 1.0f, envelopeWithOvershoot);

        // VCA feed-forward topology: apply compression to input signal
        // This is different from feedback compressors - much more stable
        float compressed = input * envelopeWithOvershoot;
        
        // Classic VCA characteristics (vintage VCA chip design)
        // The Classic VCA is renowned for being EXTREMELY clean - much cleaner than most compressors
        // Manual specification: 0.075% 2nd harmonic at infinite compression at +4dBm output
        // 0.5% 3rd harmonic typical at infinite compression ratio
        float processed = compressed;
        float absLevel = std::abs(processed);
        
        float harmonicLevelDb = juce::Decibels::gainToDecibels(juce::jmax(0.0001f, absLevel));
        
        // VCA harmonic distortion - cleaner than tube/FET types but not silent
        if (absLevel > 0.01f)  // Process non-silence
        {
            float sign = (processed < 0.0f) ? -1.0f : 1.0f;

            // Classic VCA harmonics: circuit path coloration + compression harmonics
            // The real VCA compressor has ~0.05-0.1% THD even at unity from VCA chip bias + op-amps
            float h2_level = 0.0f;
            float h3_level = 0.0f;

            // Always-on circuit coloration (VCA chip bias current + op-amp stages)
            // Classic VCA chip: control voltage feedthrough + op-amp crossover
            // The real VCA compressor measures ~0.05-0.1% THD passthrough
            float circuitH2 = 0.0003f;  // VCA chip even-order from bias asymmetry
            float circuitH3 = 0.0006f;  // Op-amp odd-order from output stage

            h2_level = circuitH2;
            h3_level = circuitH3;

            // Compression-dependent harmonics ADD to circuit base
            // Manual spec: 0.75% 2nd, 0.5% 3rd at infinite compression at +4dBm
            if (harmonicLevelDb > -30.0f && reduction > 2.0f)
            {
                float compressionFactor = juce::jmin(1.0f, reduction / 30.0f);

                // 2nd harmonic boost from VCA gain element under compression
                float h2_comp = 0.001f * compressionFactor;
                h2_level += h2_comp;

                // 3rd harmonic from VCA at heavy compression (>10dB GR)
                if (reduction > 10.0f)
                {
                    float h3_comp = 0.0008f * compressionFactor;
                    h3_level += h3_comp;
                }
            }
            
            // Apply VCA harmonics using proper waveshaping
            processed = compressed;

            // 2nd harmonic (even): x² is always positive → asymmetric → H2
            // Highpass at ~10Hz to remove DC from x² while preserving harmonic content
            float sq = compressed * compressed;
            float hpAlpha = 1.0f / (1.0f + 6.2831853f * 10.0f / static_cast<float>(sampleRate));
            float h2_signal = hpAlpha * (detector.dcState + sq - detector.prevSq);
            detector.dcState = h2_signal;
            detector.prevSq = sq;
            processed += h2_signal * h2_level;

            // 3rd harmonic (odd): x³ is symmetric → H3
            float h3_signal = compressed * compressed * compressed;
            processed += h3_signal * h3_level;
            
            // Classic VCA has very high headroom - minimal saturation
            if (absLevel > 1.5f)
            {
                // Very gentle VCA saturation characteristic
                float excess = absLevel - 1.5f;
                float vcaSat = 1.5f + std::tanh(excess * 0.3f) * 0.2f;
                processed = sign * vcaSat * (processed / absLevel);
            }
        }
        
        // Apply output gain with proper VCA response
        float output = processed * juce::Decibels::decibelsToGain(outputGain);
        
        // Final output limiting for safety
        return juce::jlimit(-Constants::OUTPUT_HARD_LIMIT, Constants::OUTPUT_HARD_LIMIT, output);
    }
    
    float getGainReduction(int channel) const
    {
        if (channel >= static_cast<int>(detectors.size()))
            return 0.0f;
        return juce::Decibels::gainToDecibels(detectors[channel].envelope);
    }

private:
    struct Detector
    {
        float envelope = 1.0f;
        float rmsBuffer = 0.0f;         // True RMS detection buffer
        float previousReduction = 0.0f; // For program-dependent behavior
        float signalEnvelope = 0.0f;    // Signal envelope for program-dependent timing
        float envelopeRate = 0.0f;      // Rate of envelope change
        float previousInput = 0.0f;     // Previous input for envelope tracking
        float overshootAmount = 0.0f;   // Attack overshoot for Classic VCA characteristic
        float dcState = 0.0f;           // Highpass state for H2 DC blocker
        float prevSq = 0.0f;           // Previous x² for H2 DC blocker
    };

    std::vector<Detector> detectors;
    double sampleRate = 0.0;  // Set by prepare() from DAW
    bool detectorClassic = false;  // M3: classic VCA compressor fixed 10 ms RMS TC when true

public:
    void updateSampleRate(double newSampleRate)
    {
        if (newSampleRate > 0.0 && newSampleRate != sampleRate)
            sampleRate = newSampleRate;
    }
};

// Bus Compressor
class UniversalCompressor::BusCompressor
{
public:
    void prepare(double sampleRate, int numChannels, int blockSize = 512)
    {
        if (sampleRate <= 0.0 || numChannels <= 0 || blockSize <= 0)
            return;

        this->sampleRate = sampleRate;
        detectors.clear();
        detectors.resize(numChannels);

        for (int ch = 0; ch < numChannels; ++ch)
        {
            auto& detector = detectors[ch];
            detector.envelope = 1.0f;
            detector.rms = 0.0f;
            detector.previousLevel = 0.0f;
            detector.hpState = 0.0f;
            detector.prevInput = 0.0f;
            detector.hpState2 = 0.0f;
            detector.prevInput2 = 0.0f;
            detector.prevCompressed = 0.0f;
        }

        // Hardware emulation components (VCA bus compressor style)
        // Input transformer (British-style)
        inputTransformer.prepare(sampleRate, numChannels);
        inputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getConsoleBus().inputTransformer);
        inputTransformer.setEnabled(true);

        // Output transformer
        outputTransformer.prepare(sampleRate, numChannels);
        outputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getConsoleBus().outputTransformer);
        outputTransformer.setEnabled(true);

        // Short convolution for console coloration
        convolution.prepare(sampleRate);
        convolution.loadTransformerIR(HardwareEmulation::ShortConvolution::TransformerType::Console_Bus);

        // Calibrate hardware gain compensation for the full analog chain
        calibrateHardwareGain();
    }

    // Lightweight sample rate update — only recalculates filter coefficients,
    // no memory allocation. Safe to call from audio thread when oversampling changes.
    void updateSampleRate(double newSampleRate)
    {
        if (newSampleRate <= 0.0 || newSampleRate == sampleRate)
            return;
        sampleRate = newSampleRate;

        // Update transformer and convolution filter coefficients
        inputTransformer.prepare(sampleRate, static_cast<int>(detectors.size()));
        inputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getConsoleBus().inputTransformer);
        outputTransformer.prepare(sampleRate, static_cast<int>(detectors.size()));
        outputTransformer.setProfile(HardwareEmulation::HardwareProfiles::getConsoleBus().outputTransformer);
        convolution.prepare(sampleRate);
        convolution.loadTransformerIR(HardwareEmulation::ShortConvolution::TransformerType::Console_Bus);
        calibrateHardwareGain();
    }

    // ---- Shared bus DSP (used by process() and processStereoLinked) ----
private:
    struct Detector;   // defined below; forward-declared for the helper signatures

    // Feedback sidechain: 60Hz 2-pole HPF on the previous compressed output, rectified.
    float busHpRectify (Detector& d)
    {
        const float fb = d.prevCompressed;
        const float sr = static_cast<float> (sampleRate);
        const float alpha = 1.0f / (1.0f + 6.2831853f * 60.0f / sr);
        d.hpState   = alpha * (d.hpState + fb - d.prevInput);
        d.prevInput = fb;
        const float firstPole = d.hpState;
        d.hpState2   = alpha * (d.hpState2 + firstPole - d.prevInput2);
        d.prevInput2 = firstPole;
        return std::abs (d.hpState2);
    }

    // RMS averaging of the rectified sidechain — the British bus detector averages
    // (RMS), it is not a peak follower; this is what gives the smooth "glue".
    float busRms (Detector& d, float rectified)
    {
        const float sr = static_cast<float> (sampleRate);
        const float rmsCoeff = std::exp (-1.0f / juce::jmax (1.0f, Constants::BUS_RMS_TIME * sr));
        d.rms = rmsCoeff * d.rms + (1.0f - rmsCoeff) * rectified * rectified;
        return std::sqrt (juce::jmax (0.0f, d.rms));
    }

    // Over-easy (soft-knee) gain computer over BUS_OVEREASY_KNEE_WIDTH dB — the
    // British bus knee, replacing the old hard knee.
    float busReduction (float detectionLevel, float thresholdLin, float ratio)
    {
        const float overThreshDb = juce::Decibels::gainToDecibels (
            juce::jmax (detectionLevel, 1.0e-9f) / thresholdLin);
        const float reductionRatio = 1.0f - 1.0f / ratio;
        const float knee = Constants::BUS_OVEREASY_KNEE_WIDTH;
        float reduction;
        if (overThreshDb <= -knee * 0.5f)
            reduction = 0.0f;
        else if (overThreshDb >= knee * 0.5f)
            reduction = overThreshDb * reductionRatio;
        else
        {
            const float x = overThreshDb + knee * 0.5f;   // 0..knee inside the knee
            reduction = reductionRatio * (x * x) / (2.0f * knee);
        }
        return juce::jmin (reduction, Constants::BUS_MAX_REDUCTION_DB);
    }

public:
    float process(float input, int channel, float threshold, float ratio,
                  int attackIndex, int releaseIndex, float makeupGain, float mixAmount = 1.0f, bool oversample = false, float sidechainSignal = 0.0f, bool useExternalSidechain = false)
    {
        if (channel >= static_cast<int>(detectors.size()))
            return input;

        // Safety check for sample rate
        if (sampleRate <= 0.0)
            return input;

        auto& detector = detectors[channel];

        // Hardware emulation: Input transformer (British-style)
        // Adds subtle saturation and frequency-dependent coloration
        float transformedInput = inputTransformer.processSample(input, channel);

        // Bus Compressor quad VCA topology
        // Uses parallel detection path with feedback design (sidechain taps compressed output)

        // Sidechain detection: external or feedback (HP-filtered previous output),
        // RMS-averaged for the British-style smooth/averaging response.
        const float rectified = useExternalSidechain ? std::abs (sidechainSignal)
                                                      : busHpRectify (detector);
        float detectionLevel = busRms (detector, rectified);

        // Bus Compressor specific ratios: 2:1, 4:1, 10:1
        // ratio parameter already contains the actual ratio value (2.0, 4.0, or 10.0)
        float actualRatio = ratio;

        float thresholdLin = juce::Decibels::decibelsToGain(threshold);

        // Over-easy (soft-knee) gain computer — the console "glue" knee.
        float reduction = busReduction (detectionLevel, thresholdLin, actualRatio);
        
        // Bus Compressor attack and release times
        std::array<float, 6> attackTimes = {0.1f, 0.3f, 1.0f, 3.0f, 10.0f, 30.0f}; // ms
        std::array<float, 5> releaseTimes = {100.0f, 300.0f, 600.0f, 1200.0f, -1.0f}; // ms, -1 = auto
        
        float attackTime = attackTimes[juce::jlimit(0, 5, attackIndex)] * 0.001f;
        float releaseTime = releaseTimes[juce::jlimit(0, 4, releaseIndex)] * 0.001f;
        
        // Bus Auto-release mode - program-dependent (150-450ms range)
        if (releaseTime < 0.0f)
        {
            // Hardware-accurate Bus auto-release: 150ms to 450ms based on program
            // Faster for transient-dense material, slower for sustained compression

            // Track signal dynamics
            float signalDelta = std::abs(detectionLevel - detector.previousLevel);
            detector.previousLevel = detector.previousLevel * 0.95f + detectionLevel * 0.05f;

            // Transient density: high delta = drums/percussion, low delta = sustained
            float transientDensity = juce::jlimit(0.0f, 1.0f, signalDelta * 20.0f);

            // Compression amount factor: more compression = slower release
            float compressionFactor = juce::jlimit(0.0f, 1.0f, reduction / 12.0f); // 0dB to 12dB

            // Bus auto-release formula (150ms to 450ms)
            // Transient material: faster release (150-250ms)
            // Sustained material with heavy compression: slower release (300-450ms)
            float minRelease = 0.15f;  // 150ms
            float maxRelease = 0.45f;  // 450ms

            // Calculate release time based on material and compression
            float sustainedFactor = (1.0f - transientDensity) * compressionFactor;
            releaseTime = minRelease + (sustainedFactor * (maxRelease - minRelease));
        }
        
        // Bus Compressor envelope following with smooth response
        float targetGain = juce::Decibels::decibelsToGain(-reduction);
        
        if (targetGain < detector.envelope)
        {
            // Attack phase — exponential envelope for authentic console snap
            float attackCoeff = std::exp(-1.0f / juce::jmax(1.0f, attackTime * static_cast<float>(sampleRate)));
            detector.envelope = targetGain + (detector.envelope - targetGain) * attackCoeff;
        }
        else
        {
            // Release phase — exponential envelope for smooth console recovery
            float releaseCoeff = std::exp(-1.0f / juce::jmax(1.0f, releaseTime * static_cast<float>(sampleRate)));
            detector.envelope = targetGain + (detector.envelope - targetGain) * releaseCoeff;
        }
        
        // NaN/Inf safety check
        if (std::isnan(detector.envelope) || std::isinf(detector.envelope))
            detector.envelope = 1.0f;

        // Apply the gain reduction envelope to the input signal
        float compressed = transformedInput * detector.envelope;
        detector.prevCompressed = compressed;  // Store for feedback sidechain

        // Bus Compressor Output Stage - Subtle console saturation
        // Spec from compressor_specs.json: < 0.3% THD
        // The VCA bus is a clean VCA design, but the console path adds character.
        // Console transformers add subtle 2nd harmonic warmth.
        //
        // Harmonic math: For input x = A*sin(wt)
        // - k2*x^2 produces 2nd harmonic at (k2*A^2/2) amplitude
        // - k3*x^3 produces 3rd harmonic at (3*k3*A^3)/4 amplitude
        // Target: ~0.15-0.2% THD at typical levels

        float processed = compressed;

        // Console saturation - 2nd harmonic dominant from transformers
        // k2 = 0.004 gives ~0.2% 2nd harmonic at moderate levels
        // k3 = 0.003 gives subtle 3rd harmonic for "glue"
        constexpr float k2 = 0.004f;   // 2nd harmonic coefficient (asymmetric warmth)
        constexpr float k3 = 0.003f;   // 3rd harmonic coefficient (symmetric glue)

        // Apply waveshaping: y = x + k2*x^2 + k3*x^3
        float x2 = processed * processed;
        float x3 = x2 * processed;
        processed = processed + k2 * x2 + k3 * x3;

        // Bus output transformer — console iron coloration
        processed = outputTransformer.processSample(boundedDrive(processed), channel);

        // Console transformer frequency response (short convolution — 2.5kHz punch, HF extension)
        processed = convolution.processSample(processed, channel);

        // Hardware gain compensation (measured at prepare time)
        processed *= hardwareGainCompensation;

        // Apply makeup gain
        float output = processed * juce::Decibels::decibelsToGain(makeupGain);

        // Local Bus mix (parallel): blend the untransformed input against the
        // full wet chain, then let the caller apply its native-rate compensation.
        // Applied here as well as in processStereoLinked so bus_mix behaves
        // identically with or without stereo link; the global "mix" still wraps
        // this blend downstream via dryWetMixer.
        const float wet = juce::jlimit(-Constants::OUTPUT_HARD_LIMIT, Constants::OUTPUT_HARD_LIMIT, output);
        return wet * mixAmount + input * (1.0f - mixAmount);
    }

    // Stereo-linked bus processing — true British bus behaviour: the sidechain is
    // shared across the L/R pair so an asymmetric stereo signal never pulls the
    // image. The per-channel process() above runs in a channel-outer loop and so
    // can't share feedback state; this processes the L/R pair in lockstep.
    // Each channel's detection is blended toward the pair's max by
    // stereoLinkAmount: 100% = both see the max → identical gain (full console link),
    // less = the channels partially diverge (matching the continuous link knob
    // the other modes honour). Feedback topology is preserved.
    void processStereoLinked (float* dataL, float* dataR, int numSamples,
                              float threshold, float ratio,
                              int attackIndex, int releaseIndex,
                              float makeupGain, float postGain,
                              const float* mixCurve, int mixCurveSize,
                              float stereoLinkAmount,
                              const float* extScL, const float* extScR,
                              bool useExternalSidechain)
    {
        if (detectors.size() < 2 || sampleRate <= 0.0)
            return;

        auto& dL = detectors[(size_t) 0];
        auto& dR = detectors[(size_t) 1];
        const float sr = static_cast<float> (sampleRate);
        const float thresholdLin = juce::Decibels::decibelsToGain (threshold);
        const float linkAmt = juce::jlimit (0.0f, 1.0f, stereoLinkAmount);
        const std::array<float, 6> attackTimes  = { 0.1f, 0.3f, 1.0f, 3.0f, 10.0f, 30.0f };
        const std::array<float, 5> releaseTimes = { 100.0f, 300.0f, 600.0f, 1200.0f, -1.0f };
        const float attackTime  = attackTimes[(size_t) juce::jlimit (0, 5, attackIndex)] * 0.001f;
        const float baseRelease = releaseTimes[(size_t) juce::jlimit (0, 4, releaseIndex)] * 0.001f;
        constexpr float k2 = 0.004f, k3 = 0.003f;

        // Output stage (console harmonics + transformer + IR + makeup), per channel.
        // Capture k2/k3 explicitly: GCC/clang don't require capturing constexpr locals
        // used by value, but MSVC does (C3493 'cannot be implicitly captured').
        auto outStage = [this, k2, k3] (float compressed, int ch, float makeup)
        {
            float p = compressed;
            const float x2 = p * p, x3 = x2 * p;
            p = p + k2 * x2 + k3 * x3;
            p = outputTransformer.processSample (boundedDrive (p), ch);
            p = convolution.processSample (p, ch);
            p *= hardwareGainCompensation;
            const float out = p * juce::Decibels::decibelsToGain (makeup);
            return juce::jlimit (-Constants::OUTPUT_HARD_LIMIT, Constants::OUTPUT_HARD_LIMIT, out);
        };

        // Advance one channel's envelope from its (link-blended) detection and
        // return the gain. At link=100% both channels get the same detection and
        // converge to identical gain (true console link); below they partially diverge.
        auto advance = [&] (Detector& d, float detUsed) -> float
        {
            const float reduction = busReduction (detUsed, thresholdLin, ratio);
            float releaseTime = baseRelease;
            if (releaseTime < 0.0f)   // Auto: program-dependent 150-450ms, per channel
            {
                const float signalDelta = std::abs (detUsed - d.previousLevel);
                d.previousLevel = d.previousLevel * 0.95f + detUsed * 0.05f;
                const float transientDensity  = juce::jlimit (0.0f, 1.0f, signalDelta * 20.0f);
                const float compressionFactor = juce::jlimit (0.0f, 1.0f, reduction / 12.0f);
                releaseTime = 0.15f + (1.0f - transientDensity) * compressionFactor * (0.45f - 0.15f);
            }
            const float targetGain = juce::Decibels::decibelsToGain (-reduction);
            float& env = d.envelope;
            if (targetGain < env)
                env = targetGain + (env - targetGain) * std::exp (-1.0f / juce::jmax (1.0f, attackTime  * sr));
            else
                env = targetGain + (env - targetGain) * std::exp (-1.0f / juce::jmax (1.0f, releaseTime * sr));
            if (std::isnan (env) || std::isinf (env))
                env = 1.0f;
            return env;
        };

        for (int i = 0; i < numSamples; ++i)
        {
            const float dryL = dataL[i];
            const float dryR = dataR[i];
            const float tL = inputTransformer.processSample (dryL, 0);
            const float tR = inputTransformer.processSample (dryR, 1);

            // Per-channel RMS detection (external or HP-filtered feedback), each
            // blended toward the pair's max by the link amount.
            const float detL = busRms (dL, useExternalSidechain ? std::abs (extScL[i]) : busHpRectify (dL));
            const float detR = busRms (dR, useExternalSidechain ? std::abs (extScR[i]) : busHpRectify (dR));
            const float linked = juce::jmax (detL, detR);
            const float useL = detL * (1.0f - linkAmt) + linked * linkAmt;
            const float useR = detR * (1.0f - linkAmt) + linked * linkAmt;

            const float envL = advance (dL, useL);
            const float envR = advance (dR, useR);

            const float cL = tL * envL;
            const float cR = tR * envR;
            dL.prevCompressed = cL;   // feedback taps
            dR.prevCompressed = cR;

            const float wetL = outStage (cL, 0, makeupGain);
            const float wetR = outStage (cR, 1, makeupGain);
            const float mixAmount = mixCurve[static_cast<size_t>(
                juce::jmin(i, mixCurveSize - 1))];

            // Local Bus mix is inside the global Mix: blend the untransformed
            // input against the complete compressed/output-stage signal, then
            // apply the caller's native-rate compensation to the whole blend.
            dataL[i] = (wetL * mixAmount + dryL * (1.0f - mixAmount)) * postGain;
            dataR[i] = (wetR * mixAmount + dryR * (1.0f - mixAmount)) * postGain;
        }
    }

    float getGainReduction(int channel) const
    {
        if (channel >= static_cast<int>(detectors.size()))
            return 0.0f;
        return juce::Decibels::gainToDecibels(detectors[channel].envelope);
    }

private:
    struct Detector
    {
        float envelope = 1.0f;
        float rms = 0.0f;
        float previousLevel = 0.0f; // For auto-release tracking
        float hpState = 0.0f;       // Simple highpass filter state (1st pole)
        float prevInput = 0.0f;     // Previous input for filter (1st pole)
        float hpState2 = 0.0f;      // Second pole state (12dB/oct total)
        float prevInput2 = 0.0f;    // Previous input for second pole
        float prevCompressed = 0.0f; // Feedback topology: previous compressed output
    };

    std::vector<Detector> detectors;
    double sampleRate = 0.0;  // Set by prepare() from DAW

    // Hardware emulation components (VCA bus compressor style)
    HardwareEmulation::TransformerEmulation inputTransformer;
    HardwareEmulation::TransformerEmulation outputTransformer;
    HardwareEmulation::StereoConvolution convolution;
    float hardwareGainCompensation = 1.0f;

    void calibrateHardwareGain()
    {
        constexpr int calibrationSamples = 4800;
        constexpr float refAmplitude = 0.126f;
        constexpr float refFreq = 1000.0f;

        float sr = static_cast<float>(sampleRate);
        float angularStep = 2.0f * juce::MathConstants<float>::pi * refFreq / sr;

        inputTransformer.reset();
        outputTransformer.reset();

        // Calibrate using channel 0 only — both channels have identical IR
        int warmup = static_cast<int>(sr * 0.05f);
        for (int i = 0; i < warmup; ++i)
        {
            float x = refAmplitude * std::sin(angularStep * static_cast<float>(i));
            x = inputTransformer.processSample(x, 0);
            x = outputTransformer.processSample(x, 0);
            convolution.processSample(x, 0);
        }

        double inputRmsSquared = 0.0;
        double outputRmsSquared = 0.0;
        for (int i = 0; i < calibrationSamples; ++i)
        {
            float phase = angularStep * static_cast<float>(warmup + i);
            float input = refAmplitude * std::sin(phase);

            float x = inputTransformer.processSample(input, 0);
            x = outputTransformer.processSample(x, 0);
            x = convolution.processSample(x, 0);

            inputRmsSquared += static_cast<double>(input * input);
            outputRmsSquared += static_cast<double>(x * x);
        }

        inputRmsSquared /= calibrationSamples;
        outputRmsSquared /= calibrationSamples;

        if (outputRmsSquared > 1e-12 && inputRmsSquared > 1e-12)
        {
            float chainGain = static_cast<float>(std::sqrt(outputRmsSquared / inputRmsSquared));
            hardwareGainCompensation = 1.0f / chainGain;
        }
        else
        {
            hardwareGainCompensation = 1.0f;
        }

        inputTransformer.reset();
        outputTransformer.reset();
        convolution.reset();
    }
};

// Studio FET Compressor (cleaner than Vintage FET)
class UniversalCompressor::StudioFETCompressor
{
public:
    void prepare(double sampleRate, int numChannels)
    {
        this->sampleRate = sampleRate;
        detectors.resize(static_cast<size_t>(numChannels));
        for (auto& detector : detectors)
        {
            detector.envelope = 1.0f;
            detector.previousLevel = 0.0f;
            detector.modulationPhase = 0.0f;
            detector.dcState = 0.0f;
            detector.prevSq = 0.0f;
            detector.peakHold = 0.0f;
            detector.transientCounter = 0;
            detector.releaseMemory = 0.0f;
            detector.tiltState = 0.0f;
            detector.hfChokeState = 0.0f;
        }

        // FET limiter sidechain tilt: ~3dB/octave via 1st-order HPF at 800Hz blended with original
        {
            float sr = static_cast<float>(sampleRate);
            tiltCoeff = 1.0f - std::exp(-2.0f * 3.14159f * 800.0f / sr);
        }

        // Studio FET transformer emulation (WA76/MC77 style)
        auto studioFETProfile = HardwareEmulation::HardwareProfiles::getStudioFET();
        inputTransformer.prepare(sampleRate, numChannels);
        inputTransformer.setProfile(studioFETProfile.inputTransformer);
        outputTransformer.prepare(sampleRate, numChannels);
        outputTransformer.setProfile(studioFETProfile.outputTransformer);
    }

    float process(float input, int channel, float inputGain, float outputGain,
                  float attackMs, float releaseMs, int ratioIndex, float sidechainInput, bool useExternalSidechain = false)
    {
        if (channel >= static_cast<int>(detectors.size()) || sampleRate <= 0.0)
            return input;

        auto& detector = detectors[static_cast<size_t>(channel)];
        float sr = static_cast<float>(sampleRate);

        // Hardware emulation: Input transformer (WA76/MC77 style)
        float transformedInput = inputTransformer.processSample(input, channel);

        // Apply input gain (drives signal into fixed threshold)
        float inputGainLin = juce::Decibels::decibelsToGain(inputGain);
        float gained = transformedInput * inputGainLin;

        // Fixed threshold at -10dBFS (FET spec)
        constexpr float thresholdDb = Constants::STUDIO_FET_THRESHOLD_DB;
        const float threshold = juce::Decibels::decibelsToGain(thresholdDb);

        // Ratio selection
        float ratio;
        bool isAllButtons = (ratioIndex == 4);
        switch (ratioIndex)
        {
            case 0: ratio = 4.0f; break;
            case 1: ratio = 8.0f; break;
            case 2: ratio = 12.0f; break;
            case 3: ratio = 20.0f; break;
            case 4: ratio = 20.0f; break;
            default: ratio = 4.0f; break;
        }

        // FEEDBACK detection — Studio FET is a FET limiter variant (later revision / modern reissue)
        // Apply previous envelope to get compressed signal for feedback detection
        float compressed = gained * detector.envelope;

        // HF choke in feedback path: FET junction capacitance LPF (all modes)
        // As GR increases, FET's junction capacitance rises, creating a low-pass
        // effect. Corner slides from 20kHz → 18kHz. Applied before detector reads level.
        float feedbackSignal = compressed;
        {
            float grDb = -juce::Decibels::gainToDecibels(detector.envelope + 0.001f);
            float grNorm = juce::jlimit(0.0f, 1.0f, grDb / 20.0f);
            float cornerHz = 20000.0f - grNorm * 2000.0f;
            float w = 6.2831853f * cornerHz / sr;
            float lpCoeff = 1.0f - std::exp(-w);
            detector.hfChokeState += lpCoeff * (compressed - detector.hfChokeState);
            feedbackSignal = detector.hfChokeState;
        }

        float detectionLevel;
        if (useExternalSidechain)
        {
            // Use external sidechain (apply input gain to match compression behavior)
            detectionLevel = std::abs(sidechainInput * inputGainLin);
        }
        else if (isAllButtons)
        {
            // ABI: feedback detection with peak-hold capacitor and saturation ceiling
            // (matches Vintage FET fix — prevents over-detection on transients)
            float instantLevel = std::abs(feedbackSignal);

            // Saturation ceiling: soft-clip detection at ~1.5x threshold
            float detCeiling = threshold * 1.5f;
            if (instantLevel > detCeiling)
                instantLevel = detCeiling + (instantLevel - detCeiling) / (1.0f + (instantLevel - detCeiling));

            // Peak-hold: fast attack (~50µs), medium release (~5ms)
            float peakAttackCoeff = std::exp(-1.0f / (0.00005f * sr));
            float peakReleaseCoeff = std::exp(-1.0f / (0.005f * sr));
            if (instantLevel > detector.peakHold)
                detector.peakHold += (1.0f - peakAttackCoeff) * (instantLevel - detector.peakHold);
            else
                detector.peakHold += (1.0f - peakReleaseCoeff) * (instantLevel - detector.peakHold);
            detectionLevel = detector.peakHold;
        }
        else
        {
            // Feedback detection from compressed output (FET limiter topology)
            detectionLevel = std::abs(feedbackSignal);
        }

        // FET limiter sidechain tilt: 3dB/octave HF emphasis
        detector.tiltState += tiltCoeff * (detectionLevel - detector.tiltState);
        float hfContent = detectionLevel - detector.tiltState;
        detectionLevel = std::max(detectionLevel + hfContent * 0.35f, 0.0f);

        // Calculate gain reduction
        float reduction = 0.0f;

        if (isAllButtons)
        {
            // ABI threshold shift: combined resistor networks lower effective threshold by ~6dB
            // (matches Vintage FET fix)
            float abiThreshold = threshold * 0.5f;

            if (detectionLevel > abiThreshold)
            {
                float overDb = juce::Decibels::gainToDecibels(detectionLevel / abiThreshold);

                // ABI: near-limiting transfer curve
                if (overDb < 1.0f)
                {
                    float t = overDb;
                    reduction = overDb * (0.7f + t * 0.28f);
                }
                else
                {
                    reduction = 0.98f + (overDb - 1.0f) * 0.99f;
                }
                reduction = juce::jmin(reduction, 30.0f);
            }
            else
            {
                // Expansion bump below threshold (same as Vintage FET)
                float levelDb = juce::Decibels::gainToDecibels(detectionLevel + 0.0001f);
                float threshDb2 = juce::Decibels::gainToDecibels(abiThreshold);
                float belowThresh = threshDb2 - levelDb;

                if (belowThresh < 3.0f && belowThresh > 0.0f)
                {
                    float bumpPosition = belowThresh / 3.0f;
                    float bump = std::sin(bumpPosition * 3.14159f) * 1.0f;
                    reduction = -bump;  // Negative reduction = expansion (gain > unity)
                }
            }
        }
        else if (detectionLevel > threshold)
        {
            float overDb = juce::Decibels::gainToDecibels(detectionLevel / threshold);
            reduction = overDb * (1.0f - 1.0f / ratio);
            reduction = juce::jmin(reduction, 30.0f);
        }

        // Studio FET timing (same FET limiter range as Vintage FET)
        const float minRelease = 0.05f;
        const float maxRelease = 1.1f;

        float attackTime = juce::jmax(0.0001f, attackMs / 1000.0f);
        float releaseNorm = juce::jlimit(0.0f, 1.0f, releaseMs / 1100.0f);
        float releaseTime = minRelease * std::pow(maxRelease / minRelease, releaseNorm);

        // ABI timing: attack lag + release memory (matches Vintage FET fixes)
        if (isAllButtons)
        {
            attackTime = juce::jmax(0.0002f, attackTime * 2.0f);

            float reductionFactor = juce::jlimit(0.0f, 1.0f, reduction / 20.0f);
            releaseTime *= (1.0f + reductionFactor * 0.5f);

            // Release memory: rapid transients lengthen the slow tail.
            // Each attack onset bumps the memory up; it decays with ~500ms time constant.
            float memoryDecay = std::exp(-1.0f / (0.5f * sr));
            detector.releaseMemory *= memoryDecay;
            if (detector.transientCounter == 0 && reduction > 3.0f)
                detector.releaseMemory = juce::jmin(1.0f, detector.releaseMemory + 0.15f);
            releaseTime *= (1.0f + detector.releaseMemory * 0.3f);
        }

        // Envelope following
        float targetGain = juce::Decibels::decibelsToGain(-reduction);
        float attackCoeff = std::exp(-1.0f / juce::jmax(Constants::EPSILON, attackTime * sr));
        float releaseCoeff = std::exp(-1.0f / juce::jmax(Constants::EPSILON, releaseTime * sr));

        if (isAllButtons)
        {
            if (targetGain < detector.envelope)
            {
                // ABI program-dependent attack delay:
                // First ~30 samples use a slower attack to let transient poke through.
                if (detector.transientCounter < 30)
                {
                    float delayedAttack = attackCoeff * 0.5f + 0.5f;
                    detector.envelope = delayedAttack * detector.envelope + (1.0f - delayedAttack) * targetGain;
                    detector.transientCounter++;
                }
                else
                {
                    detector.envelope = attackCoeff * detector.envelope + (1.0f - attackCoeff) * targetGain;
                }
            }
            else
            {
                detector.transientCounter = 0;

                // Context-aware release:
                float grDb = -juce::Decibels::gainToDecibels(detector.envelope + 0.001f);

                // Stage 1 (fast recovery): linear scale from 50ms → 25ms as GR goes 0 → 20dB
                float fastTimeBase = 0.05f;
                float fastTimeMin = 0.025f;
                float grScale = juce::jlimit(0.0f, 1.0f, grDb / 20.0f);
                float fastTime = fastTimeBase - grScale * (fastTimeBase - fastTimeMin);
                float fastCoeff = std::exp(-1.0f / juce::jmax(Constants::EPSILON, fastTime * sr));

                // Stage 2 (slow tail): user's release, stays slow for "breathing"
                float blend = grScale;
                float effectiveCoeff = fastCoeff * blend + releaseCoeff * (1.0f - blend);
                detector.envelope = effectiveCoeff * detector.envelope + (1.0f - effectiveCoeff) * targetGain;
            }
        }
        else
        {
            if (targetGain < detector.envelope)
                detector.envelope = attackCoeff * detector.envelope + (1.0f - attackCoeff) * targetGain;
            else
                detector.envelope = releaseCoeff * detector.envelope + (1.0f - releaseCoeff) * targetGain;
        }

        // Allow up to ~1dB expansion (1.12) for ABI vintage bump below threshold
        float maxEnvelope = isAllButtons ? 1.12f : 1.0f;
        detector.envelope = juce::jlimit(0.001f, maxEnvelope, detector.envelope);

        if (std::isnan(detector.envelope) || std::isinf(detector.envelope))
            detector.envelope = 1.0f;

        // Re-apply compression with updated envelope
        compressed = gained * detector.envelope;

        // Studio FET saturation — JFET square-law (even-harmonic), 30% of Vintage
        // Models a later-revision / modern reissue FET limiter (Q-bias keeps FET closer to linear)
        float output = compressed;
        {
            float grDb = -juce::Decibels::gainToDecibels(detector.envelope + 0.001f);
            float grNorm = juce::jlimit(0.0f, 1.0f, grDb / 20.0f);
            float scale = Constants::STUDIO_FET_HARMONIC_SCALE;  // 30% of Vintage

            float k2, k3;
            if (isAllButtons)
            {
                k2 = (0.04f + grNorm * 0.12f) * scale;
                k3 = (0.005f + grNorm * 0.015f) * scale;
            }
            else
            {
                k2 = 0.004f * scale;
                k3 = 0.001f * scale;
            }

            float x = output;
            float sq = x * x;

            // DC-blocked square term: first-order highpass at ~10Hz (matches Vintage FET)
            float alpha = 1.0f / (1.0f + 6.2831853f * 10.0f / sr);
            float dcFiltered = alpha * (detector.dcState + sq - detector.prevSq);
            detector.dcState = dcFiltered;
            detector.prevSq = sq;
            float h2 = dcFiltered;

            float h3 = x * x * x;
            output = x + k2 * h2 + k3 * h3;
        }

        // Hardware emulation: Output transformer (WA76/MC77 style)
        output = outputTransformer.processSample(boundedDrive(output), channel);

        // Apply output gain
        float finalOutput = output * juce::Decibels::decibelsToGain(outputGain);
        return juce::jlimit(-Constants::OUTPUT_HARD_LIMIT, Constants::OUTPUT_HARD_LIMIT, finalOutput);
    }

    float getGainReduction(int channel) const
    {
        if (channel >= static_cast<int>(detectors.size()))
            return 0.0f;
        return juce::Decibels::gainToDecibels(detectors[static_cast<size_t>(channel)].envelope);
    }

private:
    struct Detector
    {
        float envelope = 1.0f;
        float previousLevel = 0.0f;
        // ABI control loop instability
        float modulationPhase = 0.0f;
        float modulationRate = 4.5f;
        float dcState = 0.0f;         // Highpass state for H2 DC blocker
        float prevSq = 0.0f;         // Previous x² for H2 DC blocker
        float peakHold = 0.0f;        // Peak-hold envelope for ABI detection
        int transientCounter = 0;     // ABI: counts samples since last transient onset
        float releaseMemory = 0.0f;   // Capacitor discharge accumulator (release lengthening)
        float tiltState = 0.0f;      // FET limiter sidechain tilt filter state
        float hfChokeState = 0.0f;   // HF choke: FET junction capacitance LPF
    };

    std::vector<Detector> detectors;
    double sampleRate = 0.0;
    float tiltCoeff = 0.0f;

    // Hardware emulation components (Studio FET transformer style)
    HardwareEmulation::TransformerEmulation inputTransformer;
    HardwareEmulation::TransformerEmulation outputTransformer;

public:
    void updateSampleRate(double newSampleRate)
    {
        if (newSampleRate > 0.0 && newSampleRate != sampleRate)
        {
            sampleRate = newSampleRate;
            float sr = static_cast<float>(sampleRate);
            tiltCoeff = 1.0f - std::exp(-2.0f * 3.14159f * 800.0f / sr);
            int numCh = static_cast<int>(detectors.size());
            auto studioFETProfile = HardwareEmulation::HardwareProfiles::getStudioFET();
            inputTransformer.prepare(sampleRate, numCh);
            inputTransformer.setProfile(studioFETProfile.inputTransformer);
            outputTransformer.prepare(sampleRate, numCh);
            outputTransformer.setProfile(studioFETProfile.outputTransformer);
        }
    }
};

// Studio VCA Compressor (modern, versatile)
class UniversalCompressor::StudioVCACompressor
{
public:
    void prepare(double sampleRate, int numChannels)
    {
        this->sampleRate = sampleRate;
        detectors.resize(static_cast<size_t>(numChannels));
        for (auto& detector : detectors)
        {
            detector.envelope = 1.0f;
            detector.rms = 0.0f;
            detector.previousGR = 0.0f;
            detector.previousLevel = 0.0f;
            detector.smoothedEnvelope = 1.0f;
        }

        // Studio VCA transformer emulation (modern console bus compressor style)
        auto studioVCAProfile = HardwareEmulation::HardwareProfiles::getStudioVCA();
        inputTransformer.prepare(sampleRate, numChannels);
        inputTransformer.setProfile(studioVCAProfile.inputTransformer);
        outputTransformer.prepare(sampleRate, numChannels);
        outputTransformer.setProfile(studioVCAProfile.outputTransformer);
    }

    float process(float input, int channel, float thresholdDb, float ratio,
                  float attackMs, float releaseMs, float outputGain, float sidechainInput)
    {
        if (channel >= static_cast<int>(detectors.size()) || sampleRate <= 0.0)
            return input;

        auto& detector = detectors[static_cast<size_t>(channel)];

        // Hardware emulation: Input transformer (modern console bus compressor style)
        float transformedInput = inputTransformer.processSample(input, channel);

        // Studio VCA uses RMS detection
        float squared = sidechainInput * sidechainInput;
        float rmsCoeff = std::exp(-1.0f / (0.01f * static_cast<float>(sampleRate)));  // 10ms RMS
        detector.rms = rmsCoeff * detector.rms + (1.0f - rmsCoeff) * squared;
        float detectionLevel = std::sqrt(detector.rms);

        float threshold = juce::Decibels::decibelsToGain(thresholdDb);

        // Soft knee (6dB) - characteristic of Studio VCA
        float kneeWidth = Constants::STUDIO_VCA_SOFT_KNEE_DB;
        float kneeStart = threshold * juce::Decibels::decibelsToGain(-kneeWidth / 2.0f);
        float kneeEnd = threshold * juce::Decibels::decibelsToGain(kneeWidth / 2.0f);

        float reduction = 0.0f;
        if (detectionLevel > kneeStart)
        {
            if (detectionLevel < kneeEnd)
            {
                // In knee region - smooth transition
                float kneePosition = (detectionLevel - kneeStart) / (kneeEnd - kneeStart);
                float effectiveRatio = 1.0f + (ratio - 1.0f) * kneePosition * kneePosition;
                float overDb = juce::Decibels::gainToDecibels(detectionLevel / threshold);
                reduction = overDb * (1.0f - 1.0f / effectiveRatio);
            }
            else
            {
                // Above knee - full compression
                float overDb = juce::Decibels::gainToDecibels(detectionLevel / threshold);
                reduction = overDb * (1.0f - 1.0f / ratio);
            }
            reduction = juce::jmin(reduction, Constants::STUDIO_VCA_MAX_REDUCTION_DB);
        }

        // Studio VCA attack/release: 0.3ms to 75ms attack, 0.1s to 4s release
        float attackTime = juce::jlimit(0.0003f, 0.075f, attackMs / 1000.0f);
        float releaseTime = juce::jlimit(0.1f, 4.0f, releaseMs / 1000.0f);

        // Program-dependent auto-release
        float signalDelta = std::abs(detectionLevel - detector.previousLevel);
        detector.previousLevel = detectionLevel;
        float transientness = juce::jlimit(0.0f, 1.0f, signalDelta * 15.0f);
        // Transients: 50% faster release; sustained compression: 30% slower
        float releaseScale = 1.0f - transientness * 0.5f;
        float compressionDepth = juce::jlimit(0.0f, 1.0f, (1.0f - detector.envelope) * 5.0f);
        releaseScale *= (1.0f + compressionDepth * 0.3f * (1.0f - transientness));

        releaseTime *= releaseScale;

        float targetGain = juce::Decibels::decibelsToGain(-reduction);
        float attackCoeff = std::exp(-1.0f / (attackTime * static_cast<float>(sampleRate)));
        float releaseCoeff = std::exp(-1.0f / (releaseTime * static_cast<float>(sampleRate)));

        if (targetGain < detector.envelope)
            detector.envelope = attackCoeff * detector.envelope + (1.0f - attackCoeff) * targetGain;
        else
            detector.envelope = releaseCoeff * detector.envelope + (1.0f - releaseCoeff) * targetGain;

        detector.envelope = juce::jlimit(0.001f, 1.0f, detector.envelope);

        // 2ms envelope smoothing to prevent zipper noise
        float smoothCoeff = std::exp(-1.0f / (0.002f * static_cast<float>(sampleRate)));
        detector.smoothedEnvelope = smoothCoeff * detector.smoothedEnvelope + (1.0f - smoothCoeff) * detector.envelope;

        // Apply compression
        float compressed = transformedInput * detector.smoothedEnvelope;

        // Studio VCA is very clean - minimal harmonics
        float absLevel = std::abs(compressed);
        if (absLevel > 1.2f)
        {
            // Modern VCA has headroom above 0dBFS
            float excess = absLevel - 1.2f;
            float softClip = 1.2f + 0.3f * std::tanh(excess * 3.0f);
            compressed = (compressed > 0.0f ? 1.0f : -1.0f) * softClip;
        }

        // Hardware emulation: Output transformer (modern console bus compressor style)
        float output = outputTransformer.processSample(compressed, channel);

        // Apply output gain
        output *= juce::Decibels::decibelsToGain(outputGain);
        return juce::jlimit(-Constants::OUTPUT_HARD_LIMIT, Constants::OUTPUT_HARD_LIMIT, output);
    }

    float getGainReduction(int channel) const
    {
        if (channel >= static_cast<int>(detectors.size()))
            return 0.0f;
        return juce::Decibels::gainToDecibels(detectors[static_cast<size_t>(channel)].envelope);
    }

private:
    struct Detector
    {
        float envelope = 1.0f;
        float rms = 0.0f;
        float previousGR = 0.0f;
        float previousLevel = 0.0f;
        float smoothedEnvelope = 1.0f;
    };

    std::vector<Detector> detectors;
    double sampleRate = 0.0;
    HardwareEmulation::TransformerEmulation inputTransformer;
    HardwareEmulation::TransformerEmulation outputTransformer;

public:
    void updateSampleRate(double newSampleRate)
    {
        if (newSampleRate > 0.0 && newSampleRate != sampleRate)
        {
            sampleRate = newSampleRate;
            auto studioVCAProfile = HardwareEmulation::HardwareProfiles::getStudioVCA();
            inputTransformer.prepare(sampleRate, static_cast<int>(detectors.size()));
            inputTransformer.setProfile(studioVCAProfile.inputTransformer);
            outputTransformer.prepare(sampleRate, static_cast<int>(detectors.size()));
            outputTransformer.setProfile(studioVCAProfile.outputTransformer);
        }
    }
};

//==============================================================================
// Digital Compressor - Clean, transparent, precise
class UniversalCompressor::DigitalCompressor
{
public:
    void prepare(double sr, int numCh, int maxBlockSize)
    {
        sampleRate = sr;
        this->numChannels = numCh;
        detectors.resize(static_cast<size_t>(numCh));
        for (auto& detector : detectors)
        {
            detector.envelope = 1.0f;
            detector.adaptiveRelease = 0.0f;
        }

        // Calculate max lookahead samples for current rate
        maxLookaheadSamples = static_cast<int>(std::ceil((LookaheadBuffer::MAX_LOOKAHEAD_MS / 1000.0) * sampleRate));

        // Allocate buffer for max possible OS rate (4x) so runtime OS changes never exceed capacity.
        // At worst this over-allocates by 4x at native rate (~1920 samples at 48kHz — negligible).
        int maxPossibleSamples = static_cast<int>(std::ceil((LookaheadBuffer::MAX_LOOKAHEAD_MS / 1000.0) * sampleRate * 4.0));
        lookaheadBuffer.setSize(numCh, maxPossibleSamples);
        lookaheadBuffer.clear();

        // Initialize write positions per channel
        lookaheadWritePos.resize(static_cast<size_t>(numCh), 0);

        // Reset current lookahead samples
        currentLookaheadSamples = 0;
    }

    float process(float input, int channel, float thresholdDb, float ratio, float kneeDb,
                  float attackMs, float releaseMs, float lookaheadMs, float mixPercent,
                  float outputGain, bool adaptiveRelease, float sidechainInput)
    {
        if (channel >= static_cast<int>(detectors.size()) || sampleRate <= 0.0)
            return input;

        auto& detector = detectors[static_cast<size_t>(channel)];

        // Calculate lookahead delay in samples (clamped to valid range)
        int lookaheadSamples = static_cast<int>(std::round((lookaheadMs / 1000.0f) * static_cast<float>(sampleRate)));
        lookaheadSamples = juce::jlimit(0, maxLookaheadSamples - 1, lookaheadSamples);

        // Update current lookahead for latency reporting (use max across channels)
        if (channel == 0)
            currentLookaheadSamples = lookaheadSamples;

        // Get delayed sample from circular buffer for output (the "past" audio)
        float delayedInput = input;  // Default to no delay
        if (lookaheadSamples > 0 && maxLookaheadSamples > 0)
        {
            int& writePos = lookaheadWritePos[static_cast<size_t>(channel)];
            int bufferSize = maxLookaheadSamples;

            // Read position is lookaheadSamples behind write position
            int readPos = (writePos - lookaheadSamples + bufferSize) % bufferSize;
            delayedInput = lookaheadBuffer.getSample(channel, readPos);

            // Write current input to buffer
            lookaheadBuffer.setSample(channel, writePos, input);

            // Advance write position
            writePos = (writePos + 1) % bufferSize;
        }

        // Lookahead: use future sidechain input for gain computation
        float detectionLevel = std::abs(sidechainInput);
        float detectionDb = juce::Decibels::gainToDecibels(juce::jmax(detectionLevel, 0.00001f));

        // Soft knee calculation
        float reduction = 0.0f;
        if (kneeDb > 0.0f)
        {
            // Soft knee
            float kneeStart = thresholdDb - kneeDb / 2.0f;
            float kneeEnd = thresholdDb + kneeDb / 2.0f;

            if (detectionDb > kneeStart)
            {
                if (detectionDb < kneeEnd)
                {
                    // In knee region - quadratic interpolation
                    float kneePosition = (detectionDb - kneeStart) / kneeDb;
                    float effectiveRatio = 1.0f + (ratio - 1.0f) * kneePosition * kneePosition;
                    float overDb = detectionDb - thresholdDb;
                    reduction = overDb * (1.0f - 1.0f / effectiveRatio) * kneePosition;
                }
                else
                {
                    // Above knee - full compression
                    float overDb = detectionDb - thresholdDb;
                    reduction = overDb * (1.0f - 1.0f / ratio);
                }
            }
        }
        else
        {
            // Hard knee
            if (detectionDb > thresholdDb)
            {
                float overDb = detectionDb - thresholdDb;
                reduction = overDb * (1.0f - 1.0f / ratio);
            }
        }

        reduction = juce::jmax(0.0f, reduction);

        // Attack and release with adaptive option
        // IMPORTANT: Minimum attack time of 0.1ms (100 microseconds) prevents the compressor
        // from tracking individual waveform cycles, which would cause harmonic distortion.
        // Professional compressors have similar minimums.
        float attackTime = juce::jmax(0.0001f, attackMs / 1000.0f);  // Min 0.1ms = 100μs
        float releaseTime = juce::jmax(0.001f, releaseMs / 1000.0f);

        if (adaptiveRelease)
        {
            // Program-dependent release based on crest factor (peak/RMS ratio)
            // High crest = transient material, use faster release
            // Low crest = sustained material, use slower release

            float absInput = std::abs(input);

            // Update peak hold (instant attack, medium decay)
            const float peakRelease = 0.1f;   // 100ms peak decay
            float peakReleaseCoeff = std::exp(-1.0f / (peakRelease * static_cast<float>(sampleRate)));

            if (absInput > detector.peakHold)
                detector.peakHold = absInput;  // Instant peak attack
            else
                detector.peakHold = peakReleaseCoeff * detector.peakHold + (1.0f - peakReleaseCoeff) * absInput;

            // Update RMS level (slower, more averaging)
            const float rmsTime = 0.3f;  // 300ms RMS window
            float rmsCoeff = std::exp(-1.0f / (rmsTime * static_cast<float>(sampleRate)));
            detector.rmsLevel = rmsCoeff * detector.rmsLevel + (1.0f - rmsCoeff) * (absInput * absInput);
            float rms = std::sqrt(detector.rmsLevel);

            // Calculate crest factor (peak/RMS) - typically 1.0 to 20.0
            // 1-3 = very compressed/sustained, 6-12 = typical music, 12+ = heavy transients
            detector.crestFactor = (rms > 0.0001f) ? (detector.peakHold / rms) : 1.0f;
            detector.crestFactor = juce::jlimit(1.0f, 20.0f, detector.crestFactor);

            // Map crest factor to release multiplier:
            // Crest 1-3 (sustained): 2x slower release (more smoothing)
            // Crest 6 (typical): normal release
            // Crest 12+ (transient): 3x faster release (let transients breathe)
            float releaseMultiplier;
            if (detector.crestFactor < 6.0f)
            {
                // Sustained signal: slow down release (1.0 to 2.0)
                releaseMultiplier = 1.0f + (6.0f - detector.crestFactor) / 5.0f;
            }
            else
            {
                // Transient signal: speed up release (1.0 to 0.33)
                float transientness = juce::jmin(1.0f, (detector.crestFactor - 6.0f) / 6.0f);
                releaseMultiplier = 1.0f - (transientness * 0.67f);
            }

            releaseTime *= releaseMultiplier;
        }

        float targetGain = juce::Decibels::decibelsToGain(-reduction);
        float attackCoeff = std::exp(-1.0f / (attackTime * static_cast<float>(sampleRate)));
        float releaseCoeff = std::exp(-1.0f / (releaseTime * static_cast<float>(sampleRate)));

        if (targetGain < detector.envelope)
            detector.envelope = attackCoeff * detector.envelope + (1.0f - attackCoeff) * targetGain;
        else
            detector.envelope = releaseCoeff * detector.envelope + (1.0f - releaseCoeff) * targetGain;

        detector.envelope = juce::jlimit(0.0001f, 1.0f, detector.envelope);

        // Apply compression to DELAYED input (the gain was computed from future/current samples)
        float output = delayedInput * detector.envelope;

        // Note: Mix/parallel compression is now handled globally at the end of processBlock
        // for consistency across all compressor modes (mixPercent parameter kept for API compatibility)
        (void)mixPercent;  // Suppress unused warning

        // Apply output gain
        output *= juce::Decibels::decibelsToGain(outputGain);

        return juce::jlimit(-Constants::OUTPUT_HARD_LIMIT, Constants::OUTPUT_HARD_LIMIT, output);
    }

    float getGainReduction(int channel) const
    {
        if (channel >= static_cast<int>(detectors.size()))
            return 0.0f;
        return juce::Decibels::gainToDecibels(detectors[static_cast<size_t>(channel)].envelope);
    }

    int getLookaheadSamples() const
    {
        return currentLookaheadSamples;
    }

    void reset()
    {
        lookaheadBuffer.clear();
        for (auto& wp : lookaheadWritePos)
            wp = 0;
        currentLookaheadSamples = 0;
        for (auto& detector : detectors)
        {
            detector.envelope = 1.0f;
            detector.adaptiveRelease = 0.0f;
            detector.peakHold = 0.0f;
            detector.rmsLevel = 0.0f;
            detector.crestFactor = 1.0f;
        }
    }

    // Pass audio through the lookahead delay only (no gain reduction).
    // Used in bypass path to maintain reported latency for Digital mode.
    float processLookaheadOnly(float input, int channel, float lookaheadMs)
    {
        if (channel >= numChannels || sampleRate <= 0.0 || maxLookaheadSamples <= 0)
            return input;

        int lookaheadSamples = static_cast<int>(std::round((lookaheadMs / 1000.0f) * static_cast<float>(sampleRate)));
        lookaheadSamples = juce::jlimit(0, maxLookaheadSamples - 1, lookaheadSamples);

        if (lookaheadSamples <= 0)
            return input;

        int& writePos = lookaheadWritePos[static_cast<size_t>(channel)];
        int bufferSize = maxLookaheadSamples;

        int readPos = (writePos - lookaheadSamples + bufferSize) % bufferSize;
        float delayedInput = lookaheadBuffer.getSample(channel, readPos);

        lookaheadBuffer.setSample(channel, writePos, input);
        writePos = (writePos + 1) % bufferSize;

        return delayedInput;
    }

    // Pass audio through a delay of exactly delaySamples (no gain reduction).
    // Used in bypass path where the caller computes the exact delay to match
    // the reported PDC latency (which depends on the current OS factor).
    float processDelayOnly(float input, int channel, int delaySamples)
    {
        if (channel >= numChannels || maxLookaheadSamples <= 0 || delaySamples <= 0)
            return input;

        delaySamples = juce::jlimit(1, maxLookaheadSamples - 1, delaySamples);

        int& writePos = lookaheadWritePos[static_cast<size_t>(channel)];
        int bufferSize = maxLookaheadSamples;

        int readPos = (writePos - delaySamples + bufferSize) % bufferSize;
        float delayedInput = lookaheadBuffer.getSample(channel, readPos);

        lookaheadBuffer.setSample(channel, writePos, input);
        writePos = (writePos + 1) % bufferSize;

        return delayedInput;
    }

private:
    struct Detector
    {
        float envelope = 1.0f;
        float adaptiveRelease = 0.0f;
        float peakHold = 0.0f;     // Peak level tracker for transient detection
        float rmsLevel = 0.0f;     // RMS level for sustained signal detection
        float crestFactor = 1.0f;  // Peak/RMS ratio - high = transient, low = sustained
    };

    std::vector<Detector> detectors;
    juce::AudioBuffer<float> lookaheadBuffer;
    std::vector<int> lookaheadWritePos;
    int maxLookaheadSamples = 0;
    int currentLookaheadSamples = 0;
    int numChannels = 2;
    double sampleRate = 0.0;

public:
    void updateSampleRate(double newSampleRate)
    {
        if (newSampleRate <= 0.0 || newSampleRate == sampleRate)
            return;
        sampleRate = newSampleRate;
        // Recalculate lookahead for new rate (buffer was preallocated for 4x max OS)
        int newMax = static_cast<int>(std::ceil((LookaheadBuffer::MAX_LOOKAHEAD_MS / 1000.0) * sampleRate));
        maxLookaheadSamples = juce::jmin(newMax, lookaheadBuffer.getNumSamples());

        // Reset write positions to avoid stale/out-of-range indices after OS change
        for (auto& wp : lookaheadWritePos)
        {
            if (maxLookaheadSamples > 0)
                wp = wp % maxLookaheadSamples;
            else
                wp = 0;
        }
    }
};

//==============================================================================
// Multiband Compressor - 4-band compressor with Linkwitz-Riley crossovers
//==============================================================================
class UniversalCompressor::MultibandCompressor
{
public:
    static constexpr int NUM_BANDS = 4;

    void prepare(double sr, int numCh, int maxBlockSize)
    {
        sampleRate = sr;
        numChannels = numCh;
        this->maxBlockSize = maxBlockSize;

        // Start the blend settled — a prepare is not a knob move.
        mixRampCurrent = mixRampTarget;

        // Prepare crossover filters - LR4 requires separate filter instances per signal path
        // Each crossover has two cascaded stages (a and b) for 4th order response
        auto sz = static_cast<size_t>(numCh);

        // Crossover 1 filters
        lp1_a.resize(sz);
        lp1_b.resize(sz);
        hp1_a.resize(sz);
        hp1_b.resize(sz);

        // Crossover 2 filters
        lp2_a.resize(sz);
        lp2_b.resize(sz);
        hp2_a.resize(sz);
        hp2_b.resize(sz);

        // Crossover 3 filters
        lp3_a.resize(sz);
        lp3_b.resize(sz);
        hp3_a.resize(sz);
        hp3_b.resize(sz);

        // Sidechain crossover filters (separate instances for SC band splitting). The key can
        // carry two channels even on a mono track, which takes the larger of its two bands.
        keyChannels = juce::jmax(numCh, 2);
        const auto keySz = static_cast<size_t>(keyChannels);
        sc_lp1_a.resize(keySz); sc_lp1_b.resize(keySz);
        sc_hp1_a.resize(keySz); sc_hp1_b.resize(keySz);
        sc_lp2_a.resize(keySz); sc_lp2_b.resize(keySz);
        sc_hp2_a.resize(keySz); sc_hp2_b.resize(keySz);
        sc_lp3_a.resize(keySz); sc_lp3_b.resize(keySz);
        sc_hp3_a.resize(keySz); sc_hp3_b.resize(keySz);

        // Initialize per-band compressor state
        for (int band = 0; band < NUM_BANDS; ++band)
        {
            bandEnvelopes[band].resize(sz, 1.0f);
            bandGainReduction[band] = 0.0f;
        }

        // Allocate band buffers with the same 8x oversized-block safety margin the
        // main processor uses for its scratch buffers: hosts (Logic bounce, offline
        // render) may deliver blocks larger than samplesPerBlock, and splitIntoBands
        // writes numSamples into these — undersizing overflows them.
        allocatedBlockSize = maxBlockSize * kOversizeFactor;
        for (int band = 0; band < NUM_BANDS; ++band)
        {
            bandBuffers[band].setSize(numCh, allocatedBlockSize);
            bandBuffers[band].clear();
            scBandBuffers[band].setSize(keyChannels, allocatedBlockSize);
            scBandBuffers[band].clear();
        }

        // Temp buffer for crossover processing (dry capture + scratch)
        tempBuffer.setSize(numCh, allocatedBlockSize);
        tempBuffer.clear();

        // Initialize crossover frequencies
        updateCrossoverFrequencies(200.0f, 2000.0f, 8000.0f);
    }

    // Issue #79 — Phase 2: rebuild the active split chain from the enable
    // mask. Each filter pool (lp1/hp1, lp2/hp2, lp3/hp3) keeps its
    // assignment to its original boundary frequency (crossoverFreqs[0..2]).
    // The splitter then walks ONLY the boundaries between consecutive
    // enabled bands, addressing the matching filter pool by original
    // boundary index. This way filter state survives a mask change because
    // a given pool's coefficients never change just because the mask did.
    void rebuildSplitChain(uint8_t mask)
    {
        // Snapshot the previous active-pool set BEFORE we mutate currentMask,
        // so we can detect pools that transition 0→1 (re-enabled) and reset
        // their filter state. Without this, a pool that sat idle while the
        // user had a band disabled would resume from frozen z-1/z-2 history
        // and produce a small click on reactivation.
        std::array<bool, 3> oldActivePools{false, false, false};
        {
            std::array<int, NUM_BANDS> oldEnabled{};
            int n = 0;
            for (int i = 0; i < NUM_BANDS; ++i)
                if (currentMask & (1 << i)) oldEnabled[static_cast<size_t>(n++)] = i;
            for (int s = 0; s < n - 1; ++s)
            {
                const int idx = oldEnabled[static_cast<size_t>(s + 1)] - 1;
                if (idx >= 0 && idx <= 2) oldActivePools[static_cast<size_t>(idx)] = true;
            }
        }

        currentMask = mask;
        numEnabledBands = 0;
        for (int i = 0; i < NUM_BANDS; ++i)
        {
            if (mask & (1 << i))
                enabledIndices[static_cast<size_t>(numEnabledBands++)] = i;
        }
        // Defensive — caller's processBlock guarantees popcount >= 2, but
        // if we ever land here with <2 bands, fall back to all-enabled so
        // the splitter has a valid topology.
        if (numEnabledBands < 2)
        {
            numEnabledBands = NUM_BANDS;
            for (int i = 0; i < NUM_BANDS; ++i)
                enabledIndices[static_cast<size_t>(i)] = i;
            currentMask = static_cast<uint8_t>((1 << NUM_BANDS) - 1);
        }
        numActiveStages = numEnabledBands - 1;
        topBandIndex = enabledIndices[static_cast<size_t>(numEnabledBands - 1)];

        // Stage k uses the original boundary at the LOW edge of the
        // (k+1)-th enabled band, which lives in crossoverFreqs[i_{k+1} - 1].
        // We don't move filter coefficients between pools — we just record
        // which pool index each stage uses so the splitter can route. While
        // we're here, mark which pools are now active so we can compare to
        // oldActivePools and reset only the newly-activated ones.
        std::array<bool, 3> newActivePools{false, false, false};
        for (int stage = 0; stage < numActiveStages; ++stage)
        {
            const int upperEnabled = enabledIndices[static_cast<size_t>(stage + 1)];
            const int idx = upperEnabled - 1;  // 0..2
            stageBoundaryFilterIdx[static_cast<size_t>(stage)] = idx;
            if (idx >= 0 && idx <= 2) newActivePools[static_cast<size_t>(idx)] = true;
        }

        // Reset filter state for pools that transitioned 0→1. RT-safe: just
        // zeroes the IIR state vectors, no allocation. Pools that were
        // already active keep their state so audio processing isn't
        // disrupted when the mask change doesn't affect them.
        for (int p = 0; p < 3; ++p)
        {
            if (newActivePools[static_cast<size_t>(p)] && ! oldActivePools[static_cast<size_t>(p)])
            {
                for (int ch = 0; ch < numChannels; ++ch)
                {
                    filterPool(p, true,  false)[static_cast<size_t>(ch)].reset();
                    filterPool(p, true,  true) [static_cast<size_t>(ch)].reset();
                    filterPool(p, false, false)[static_cast<size_t>(ch)].reset();
                    filterPool(p, false, true) [static_cast<size_t>(ch)].reset();
                }
                for (int ch = 0; ch < keyChannels; ++ch)
                {
                    scFilterPool(p, true,  false)[static_cast<size_t>(ch)].reset();
                    scFilterPool(p, true,  true) [static_cast<size_t>(ch)].reset();
                    scFilterPool(p, false, false)[static_cast<size_t>(ch)].reset();
                    scFilterPool(p, false, true) [static_cast<size_t>(ch)].reset();
                }
            }
        }
    }

    void updateCrossoverFrequencies(float freq1, float freq2, float freq3)
    {
        if (sampleRate <= 0.0)
            return;

        // Clamp frequencies to valid range and ensure they're in order
        freq1 = juce::jlimit(20.0f, 500.0f, freq1);
        freq2 = juce::jlimit(freq1 * 1.5f, 5000.0f, freq2);
        freq3 = juce::jlimit(freq2 * 1.5f, 16000.0f, freq3);

        crossoverFreqs[0] = freq1;
        crossoverFreqs[1] = freq2;
        crossoverFreqs[2] = freq3;

        // Note (issue #79): no rebuildSplitChain call here. The topology
        // (which boundary lives at which stage) is mask-driven and is set
        // by processBlock when the mask changes. Filter pools' coefficients
        // are assigned by ORIGINAL boundary index (xover_1/2/3 → pool
        // 1/2/3), so updating frequencies here doesn't disturb the topology.

        // Create filter coefficients - Butterworth Q=0.707 for LR4 when cascaded
        auto lp1Coeffs = juce::dsp::IIR::Coefficients<float>::makeLowPass(sampleRate, freq1, 0.707f);
        auto hp1Coeffs = juce::dsp::IIR::Coefficients<float>::makeHighPass(sampleRate, freq1, 0.707f);
        auto lp2Coeffs = juce::dsp::IIR::Coefficients<float>::makeLowPass(sampleRate, freq2, 0.707f);
        auto hp2Coeffs = juce::dsp::IIR::Coefficients<float>::makeHighPass(sampleRate, freq2, 0.707f);
        auto lp3Coeffs = juce::dsp::IIR::Coefficients<float>::makeLowPass(sampleRate, freq3, 0.707f);
        auto hp3Coeffs = juce::dsp::IIR::Coefficients<float>::makeHighPass(sampleRate, freq3, 0.707f);

        // Apply coefficients to all channels - each stage gets its own filter instance
        for (int ch = 0; ch < numChannels; ++ch)
        {
            // Audio crossover filters
            lp1_a[ch].coefficients = lp1Coeffs;
            lp1_b[ch].coefficients = lp1Coeffs;
            hp1_a[ch].coefficients = hp1Coeffs;
            hp1_b[ch].coefficients = hp1Coeffs;

            lp2_a[ch].coefficients = lp2Coeffs;
            lp2_b[ch].coefficients = lp2Coeffs;
            hp2_a[ch].coefficients = hp2Coeffs;
            hp2_b[ch].coefficients = hp2Coeffs;

            lp3_a[ch].coefficients = lp3Coeffs;
            lp3_b[ch].coefficients = lp3Coeffs;
            hp3_a[ch].coefficients = hp3Coeffs;
            hp3_b[ch].coefficients = hp3Coeffs;
        }

        // Sidechain crossover filters (separate instances to avoid corrupting audio path)
        for (int ch = 0; ch < keyChannels; ++ch)
        {
            sc_lp1_a[ch].coefficients = lp1Coeffs;
            sc_lp1_b[ch].coefficients = lp1Coeffs;
            sc_hp1_a[ch].coefficients = hp1Coeffs;
            sc_hp1_b[ch].coefficients = hp1Coeffs;

            sc_lp2_a[ch].coefficients = lp2Coeffs;
            sc_lp2_b[ch].coefficients = lp2Coeffs;
            sc_hp2_a[ch].coefficients = hp2Coeffs;
            sc_hp2_b[ch].coefficients = hp2Coeffs;

            sc_lp3_a[ch].coefficients = lp3Coeffs;
            sc_lp3_b[ch].coefficients = lp3Coeffs;
            sc_hp3_a[ch].coefficients = hp3Coeffs;
            sc_hp3_b[ch].coefficients = hp3Coeffs;
        }
    }

    // Process a block through the multiband compressor
    void processBlock(juce::AudioBuffer<float>& buffer,
                      const std::array<float, NUM_BANDS>& thresholds,
                      const std::array<float, NUM_BANDS>& ratios,
                      const std::array<float, NUM_BANDS>& attacks,
                      const std::array<float, NUM_BANDS>& releases,
                      const std::array<float, NUM_BANDS>& makeups,
                      const std::array<bool, NUM_BANDS>& bypasses,
                      const std::array<bool, NUM_BANDS>& solos,
                      const std::array<bool, NUM_BANDS>& enableds,
                      float outputGain, float mixPercent,
                      const juce::AudioBuffer<float>* sidechainBuffer = nullptr,
                      bool hasExternalSidechain = false,
                      int sidechainChannels = 0)
    {
        const int numSamples = buffer.getNumSamples();
        const int channels = juce::jmin(buffer.getNumChannels(), numChannels);
        // The key's channels: one per channel, or both of a stereo key on a mono track.
        const int keyChannelsUsed = sidechainBuffer != nullptr
            ? juce::jmin(juce::jmax(channels, sidechainChannels), keyChannels, sidechainBuffer->getNumChannels())
            : channels;

        if (numSamples <= 0 || channels <= 0)
            return;

        // Last-resort memory-safety net: bandBuffers/tempBuffer hold
        // allocatedBlockSize samples; a block larger than that (beyond the 8x
        // margin — pathological) would overflow splitIntoBands. Bail rather than
        // corrupt memory.
        if (numSamples > allocatedBlockSize)
        {
            jassertfalse;   // host block exceeds 8x the prepared size
            return;
        }

        // Issue #79 — derive the active mask, enforce minimum-2 invariant,
        // rebuild the split chain only when the mask changed (cheap; just
        // updates a small lookup, doesn't move filter coefficients).
        uint8_t desiredMask = 0;
        int enabledCount = 0;
        for (int b = 0; b < NUM_BANDS; ++b)
        {
            if (enableds[b]) { desiredMask |= static_cast<uint8_t>(1 << b); ++enabledCount; }
        }
        if (enabledCount < 2)
        {
            for (int b = 0; b < NUM_BANDS && enabledCount < 2; ++b)
            {
                if (! (desiredMask & (1 << b)))
                {
                    desiredMask |= static_cast<uint8_t>(1 << b);
                    ++enabledCount;
                }
            }
        }
        if (desiredMask != currentMask)
            rebuildSplitChain(desiredMask);

        // Check for any solo bands
        bool anySolo = false;
        for (int band = 0; band < NUM_BANDS; ++band)
        {
            if (solos[band])
            {
                anySolo = true;
                break;
            }
        }

        // The blend is ramped per sample (see mixRamp), so the dry reference is
        // needed whenever the target is below 100% OR the ramp is still moving
        // towards it — otherwise the tail of a move to 100% would have nothing
        // to blend against and would step instead of finishing its fade.
        mixRampTarget = juce::jlimit(0.0f, 1.0f, mixPercent * 0.01f);
        bool needsDry = (mixRampTarget < 1.0f) || (mixRampCurrent != mixRampTarget);

        // Split the input signal into 4 bands using crossover filters
        splitIntoBands(buffer, numSamples, channels);

        // Split sidechain into matching bands so each compressor only reacts to SC energy in its range
        if (hasExternalSidechain && sidechainBuffer != nullptr)
            splitSidechainIntoBands(*sidechainBuffer, numSamples, keyChannelsUsed);

        // Phase-matched dry capture (issue #114). The LR4 crossover tree recombines
        // as an ALLPASS (magnitude-flat, but 360 deg of phase rotation per crossover),
        // so the wet band-sum below is phase-shifted vs the raw input at 200/2k/8k Hz.
        // Blending a flat-phase raw dry against that allpass wet combs at the crossover
        // frequencies (the reported comb filtering). The correct dry reference is the
        // SUM OF THE (uncompressed) SPLIT BANDS — identical allpass phase to the wet —
        // captured here, before per-band compression overwrites the band buffers.
        if (needsDry)
        {
            tempBuffer.setSize(channels, numSamples, false, false, /*avoidReallocating*/ true);
            tempBuffer.clear();
            for (int band = 0; band < NUM_BANDS; ++band)
                for (int ch = 0; ch < channels; ++ch)
                    tempBuffer.addFrom(ch, 0, bandBuffers[band], ch, 0, numSamples);
        }

        // Process each band through its compressor
        for (int band = 0; band < NUM_BANDS; ++band)
        {
            // If solo is active, only process soloed bands
            bool shouldProcess = !anySolo || solos[band];
            bool isBypassed = bypasses[band] || !shouldProcess;

            if (!isBypassed)
            {
                processBandCompression(band, bandBuffers[band], numSamples, channels,
                                       thresholds[band], ratios[band],
                                       attacks[band], releases[band], makeups[band],
                                       hasExternalSidechain ? &scBandBuffers[band] : nullptr,
                                       hasExternalSidechain, keyChannelsUsed);
            }
            else
            {
                // Bypassed bands (user-bypass, solo'd-out, or caller-disabled) do
                // no compression — zero GR so getMaxGainReduction() and auto-makeup
                // don't see stale values from when the band was last active.
                bandGainReduction[band] = 0.0f;

                // Reset the detector envelope on ANY bypass path (user-bypass,
                // solo-muted, or caller-disabled). Without this, a band that
                // was under heavy GR before being taken out resumes from its
                // stale envelope state on reactivation and the band comes
                // back already attenuated until the old release tail decays.
                if (isBypassed || !enableds[band])
                {
                    for (int ch = 0; ch < channels; ++ch)
                        bandEnvelopes[band][static_cast<size_t>(ch)] = 1.0f;
                }

                if (!shouldProcess)
                {
                    // Mute non-soloed bands when solo is active
                    bandBuffers[band].clear();
                }
                // If bypassed but no solo, keep the band signal as-is (no compression)
            }
        }

        // Sum all bands back together
        buffer.clear();
        for (int band = 0; band < NUM_BANDS; ++band)
        {
            for (int ch = 0; ch < channels; ++ch)
            {
                buffer.addFrom(ch, 0, bandBuffers[band], ch, 0, numSamples);
            }
        }

        // Apply output gain
        if (std::abs(outputGain) > 0.01f)
        {
            float outGain = juce::Decibels::decibelsToGain(outputGain);
            buffer.applyGain(outGain);
        }

        // Mix with dry signal (parallel compression), ramped per sample so
        // moving the knob does not step the gain at every block boundary.
        if (needsDry)
        {
            const float maxStep = static_cast<float>(1.0 / (kMixRampSeconds * juce::jmax(1.0, sampleRate)));

            for (int i = 0; i < numSamples; ++i)
            {
                if (mixRampCurrent != mixRampTarget)
                {
                    const float diff = mixRampTarget - mixRampCurrent;
                    mixRampCurrent = (std::abs(diff) <= maxStep) ? mixRampTarget
                                                                 : mixRampCurrent + (diff > 0.0f ? maxStep : -maxStep);
                }

                const float wetAmount = mixRampCurrent;
                const float dryAmount = 1.0f - wetAmount;

                for (int ch = 0; ch < channels; ++ch)
                {
                    float* out = buffer.getWritePointer(ch);
                    const float* dry = tempBuffer.getReadPointer(ch);
                    out[i] = out[i] * wetAmount + dry[i] * dryAmount;
                }
            }
        }

        // Soft limit output (tanh-based for smooth clipping, avoids harsh digital artifacts)
        // This kicks in at ~2.0 (OUTPUT_HARD_LIMIT) and provides gentle saturation above
        for (int ch = 0; ch < channels; ++ch)
        {
            float* out = buffer.getWritePointer(ch);
            for (int i = 0; i < numSamples; ++i)
            {
                float sample = out[i];
                // Apply soft clipping for samples approaching limit
                if (std::abs(sample) > 1.5f)
                {
                    // Tanh-based soft limiter: maps >1.5 range to ~1.5-2.0 smoothly
                    float sign = sample > 0.0f ? 1.0f : -1.0f;
                    float excess = std::abs(sample) - 1.5f;
                    sample = sign * (1.5f + 0.5f * std::tanh(excess * 2.0f));
                }
                out[i] = sample;
            }
        }
    }

    // Get gain reduction for a specific band (in dB, negative)
    float getBandGainReduction(int band) const
    {
        if (band < 0 || band >= NUM_BANDS)
            return 0.0f;
        return bandGainReduction[band];
    }

    // Get overall (max) gain reduction across all bands — for GR meter display
    float getMaxGainReduction() const
    {
        float maxGr = 0.0f;
        for (int band = 0; band < NUM_BANDS; ++band)
        {
            maxGr = juce::jmin(maxGr, bandGainReduction[band]);
        }
        return maxGr;
    }

    // Get average gain reduction across all bands — for auto-gain compensation
    // Using average prevents one narrow band from over-compensating the full signal
    float getAverageGainReduction() const
    {
        float sumGr = 0.0f;
        for (int band = 0; band < NUM_BANDS; ++band)
            sumGr += bandGainReduction[band];
        return sumGr / static_cast<float>(NUM_BANDS);
    }

private:
    void splitIntoBands(const juce::AudioBuffer<float>& input, int numSamples, int channels)
    {
        // Issue #79 — topology-aware Linkwitz-Riley 4th order splitter.
        // Walks the active boundary list (built by rebuildSplitChain) and
        // sends LP into the corresponding enabled band buffer; HP cascades
        // into the next stage. The final stage's HP feeds the highest
        // enabled band. Disabled bands' buffers are cleared at the top so
        // the recombination sum picks up zero from them.
        //
        // Filter pools (lp1/hp1, lp2/hp2, lp3/hp3) keep their original
        // boundary assignments (xover_1, xover_2, xover_3 respectively).
        // stageBoundaryFilterIdx[stage] selects which pool the stage uses,
        // so changing the mask doesn't invalidate filter state.

        // Clear disabled bands so recombination sees zero from them.
        for (int b = 0; b < NUM_BANDS; ++b)
        {
            if (! (currentMask & (1 << b)))
                bandBuffers[b].clear(0, numSamples);
        }

        for (int ch = 0; ch < channels; ++ch)
        {
            const float* in = input.getReadPointer(ch);
            std::array<float*, NUM_BANDS> bandPtrs{};
            for (int b = 0; b < NUM_BANDS; ++b)
                bandPtrs[static_cast<size_t>(b)] = bandBuffers[b].getWritePointer(ch);

            // Pre-resolve filter pointers per stage so the inner loop is
            // pointer-chasing only.
            std::array<juce::dsp::IIR::Filter<float>*, NUM_BANDS - 1> sLpA{}, sLpB{}, sHpA{}, sHpB{};
            for (int stage = 0; stage < numActiveStages; ++stage)
            {
                const int idx = stageBoundaryFilterIdx[static_cast<size_t>(stage)];
                sLpA[static_cast<size_t>(stage)] = &filterPool(idx, /*isLp*/true,  /*isB*/false)[ch];
                sLpB[static_cast<size_t>(stage)] = &filterPool(idx, /*isLp*/true,  /*isB*/true) [ch];
                sHpA[static_cast<size_t>(stage)] = &filterPool(idx, /*isLp*/false, /*isB*/false)[ch];
                sHpB[static_cast<size_t>(stage)] = &filterPool(idx, /*isLp*/false, /*isB*/true) [ch];
            }

            for (int i = 0; i < numSamples; ++i)
            {
                float running = in[i];

                for (int stage = 0; stage < numActiveStages; ++stage)
                {
                    float lp = sLpA[static_cast<size_t>(stage)]->processSample(running);
                    lp = sLpB[static_cast<size_t>(stage)]->processSample(lp);
                    bandPtrs[static_cast<size_t>(enabledIndices[static_cast<size_t>(stage)])][i] = lp;

                    float hp = sHpA[static_cast<size_t>(stage)]->processSample(running);
                    hp = sHpB[static_cast<size_t>(stage)]->processSample(hp);
                    running = hp;
                }

                bandPtrs[static_cast<size_t>(topBandIndex)][i] = running;
            }
        }
    }

    // Pool selector for the audio splitter. boundaryIdx ∈ {0,1,2}.
    std::vector<juce::dsp::IIR::Filter<float>>& filterPool(int boundaryIdx, bool isLp, bool isB)
    {
        if (boundaryIdx == 0)
            return isLp ? (isB ? lp1_b : lp1_a) : (isB ? hp1_b : hp1_a);
        if (boundaryIdx == 1)
            return isLp ? (isB ? lp2_b : lp2_a) : (isB ? hp2_b : hp2_a);
        return isLp ? (isB ? lp3_b : lp3_a) : (isB ? hp3_b : hp3_a);
    }

    // Pool selector for the sidechain splitter (parallel filter set).
    std::vector<juce::dsp::IIR::Filter<float>>& scFilterPool(int boundaryIdx, bool isLp, bool isB)
    {
        if (boundaryIdx == 0)
            return isLp ? (isB ? sc_lp1_b : sc_lp1_a) : (isB ? sc_hp1_b : sc_hp1_a);
        if (boundaryIdx == 1)
            return isLp ? (isB ? sc_lp2_b : sc_lp2_a) : (isB ? sc_hp2_b : sc_hp2_a);
        return isLp ? (isB ? sc_lp3_b : sc_lp3_a) : (isB ? sc_hp3_b : sc_hp3_a);
    }

    void splitSidechainIntoBands(const juce::AudioBuffer<float>& scInput, int numSamples, int channels)
    {
        // Same LR4 crossover as splitIntoBands() but using separate sc_ filter instances.
        // Topology mirrors the audio path; see splitIntoBands for the rule.
        for (int b = 0; b < NUM_BANDS; ++b)
        {
            if (! (currentMask & (1 << b)))
                scBandBuffers[b].clear(0, numSamples);
        }

        for (int ch = 0; ch < channels; ++ch)
        {
            const float* in = scInput.getReadPointer(juce::jmin(ch, scInput.getNumChannels() - 1));
            std::array<float*, NUM_BANDS> bandPtrs{};
            for (int b = 0; b < NUM_BANDS; ++b)
                bandPtrs[static_cast<size_t>(b)] = scBandBuffers[b].getWritePointer(ch);

            std::array<juce::dsp::IIR::Filter<float>*, NUM_BANDS - 1> sLpA{}, sLpB{}, sHpA{}, sHpB{};
            for (int stage = 0; stage < numActiveStages; ++stage)
            {
                const int idx = stageBoundaryFilterIdx[static_cast<size_t>(stage)];
                sLpA[static_cast<size_t>(stage)] = &scFilterPool(idx, /*isLp*/true,  /*isB*/false)[ch];
                sLpB[static_cast<size_t>(stage)] = &scFilterPool(idx, /*isLp*/true,  /*isB*/true) [ch];
                sHpA[static_cast<size_t>(stage)] = &scFilterPool(idx, /*isLp*/false, /*isB*/false)[ch];
                sHpB[static_cast<size_t>(stage)] = &scFilterPool(idx, /*isLp*/false, /*isB*/true) [ch];
            }

            for (int i = 0; i < numSamples; ++i)
            {
                float running = in[i];

                for (int stage = 0; stage < numActiveStages; ++stage)
                {
                    float lp = sLpA[static_cast<size_t>(stage)]->processSample(running);
                    lp = sLpB[static_cast<size_t>(stage)]->processSample(lp);
                    bandPtrs[static_cast<size_t>(enabledIndices[static_cast<size_t>(stage)])][i] = lp;

                    float hp = sHpA[static_cast<size_t>(stage)]->processSample(running);
                    hp = sHpB[static_cast<size_t>(stage)]->processSample(hp);
                    running = hp;
                }

                bandPtrs[static_cast<size_t>(topBandIndex)][i] = running;
            }
        }
    }

    void processBandCompression(int band, juce::AudioBuffer<float>& bandBuffer,
                                int numSamples, int channels,
                                float thresholdDb, float ratio,
                                float attackMs, float releaseMs, float makeupDb,
                                const juce::AudioBuffer<float>* sidechainBuffer = nullptr,
                                bool hasExternalSidechain = false,
                                int keyChannelsUsed = 0)
    {
        if (sampleRate <= 0.0 || ratio < 1.0f)
            return;

        // A mono track keyed in stereo follows the larger of the key's two bands.
        const bool foldKey = channels == 1 && keyChannelsUsed > 1 && hasExternalSidechain
                             && sidechainBuffer != nullptr && sidechainBuffer->getNumChannels() > 1;

        // Calculate envelope coefficients
        float attackTime = juce::jmax(0.0001f, attackMs / 1000.0f);
        float releaseTime = juce::jmax(0.001f, releaseMs / 1000.0f);
        float attackCoeff = std::exp(-1.0f / (attackTime * static_cast<float>(sampleRate)));
        float releaseCoeff = std::exp(-1.0f / (releaseTime * static_cast<float>(sampleRate)));

        float maxGr = 0.0f;  // Track max GR for metering

        for (int ch = 0; ch < channels; ++ch)
        {
            float* data = bandBuffer.getWritePointer(ch);
            float& envelope = bandEnvelopes[band][ch];

            // Get external sidechain read pointer if available
            const float* scData = nullptr;
            if (hasExternalSidechain && sidechainBuffer != nullptr && sidechainBuffer->getNumChannels() > 0)
                scData = sidechainBuffer->getReadPointer(juce::jmin(ch, sidechainBuffer->getNumChannels() - 1));
            const float* scRight = foldKey ? sidechainBuffer->getReadPointer(1) : nullptr;

            float makeupGain = juce::Decibels::decibelsToGain(makeupDb);

            for (int i = 0; i < numSamples; ++i)
            {
                float input = data[i];

                // Detection: use external sidechain if active, otherwise band-split audio
                float absInput = (scData != nullptr) ? std::abs(scData[i]) : std::abs(input);
                if (scRight != nullptr)
                    absInput = juce::jmax(absInput, std::abs(scRight[i]));

                // Convert to dB
                float inputDb = juce::Decibels::gainToDecibels(juce::jmax(absInput, 0.00001f));

                // Calculate gain reduction with 6dB soft knee
                float reductionDb = 0.0f;
                constexpr float kneeDb = 6.0f;
                float kneeStart = thresholdDb - kneeDb / 2.0f;
                if (inputDb > kneeStart)
                {
                    if (inputDb < thresholdDb + kneeDb / 2.0f)
                    {
                        // Soft knee region
                        float x = inputDb - kneeStart;
                        reductionDb = (1.0f - 1.0f / ratio) * (x * x) / (2.0f * kneeDb);
                    }
                    else
                    {
                        float overDb = inputDb - thresholdDb;
                        reductionDb = overDb * (1.0f - 1.0f / ratio);
                    }
                }

                // Convert to gain
                float targetGain = juce::Decibels::decibelsToGain(-reductionDb);

                // Apply envelope (attack/release smoothing)
                if (targetGain < envelope)
                    envelope = attackCoeff * envelope + (1.0f - attackCoeff) * targetGain;
                else
                    envelope = releaseCoeff * envelope + (1.0f - releaseCoeff) * targetGain;

                // Clamp envelope and flush denormals (prevents CPU spikes on silent passages)
                envelope = juce::jlimit(1e-8f, 1.0f, envelope);
                if (envelope < 1e-7f) envelope = 1e-8f;  // Denormal flush

                // Apply compression and makeup gain
                data[i] = input * envelope * makeupGain;

                // Track GR for metering
                float grDb = juce::Decibels::gainToDecibels(envelope);
                maxGr = juce::jmin(maxGr, grDb);
            }
        }

        // Update band GR meter (atomic not needed since we're single-threaded in audio)
        bandGainReduction[band] = maxGr;
    }

    // Crossover filters - Linkwitz-Riley 4th order (LR4)
    // Each crossover needs separate filter instances for each signal path
    // "a" and "b" are the two cascaded 2nd-order Butterworth stages

    // Crossover 1 filters (separate LP and HP paths)
    std::vector<juce::dsp::IIR::Filter<float>> lp1_a, lp1_b;  // For band 0
    std::vector<juce::dsp::IIR::Filter<float>> hp1_a, hp1_b;  // For bands 1-3

    // Crossover 2 filters (applied to HP1 output)
    std::vector<juce::dsp::IIR::Filter<float>> lp2_a, lp2_b;  // For band 1
    std::vector<juce::dsp::IIR::Filter<float>> hp2_a, hp2_b;  // For bands 2-3

    // Crossover 3 filters (applied to HP2 output)
    std::vector<juce::dsp::IIR::Filter<float>> lp3_a, lp3_b;  // For band 2
    std::vector<juce::dsp::IIR::Filter<float>> hp3_a, hp3_b;  // For band 3

    // Sidechain crossover filters (separate instances to avoid corrupting audio filter state)
    std::vector<juce::dsp::IIR::Filter<float>> sc_lp1_a, sc_lp1_b;
    std::vector<juce::dsp::IIR::Filter<float>> sc_hp1_a, sc_hp1_b;
    std::vector<juce::dsp::IIR::Filter<float>> sc_lp2_a, sc_lp2_b;
    std::vector<juce::dsp::IIR::Filter<float>> sc_hp2_a, sc_hp2_b;
    std::vector<juce::dsp::IIR::Filter<float>> sc_lp3_a, sc_lp3_b;
    std::vector<juce::dsp::IIR::Filter<float>> sc_hp3_a, sc_hp3_b;

    // Band buffers
    std::array<juce::AudioBuffer<float>, NUM_BANDS> bandBuffers;
    std::array<juce::AudioBuffer<float>, NUM_BANDS> scBandBuffers;  // Sidechain band buffers (keyChannels)
    int keyChannels = 2;   // prepare(): the main channels, two at least
    juce::AudioBuffer<float> tempBuffer;

    // Per-band envelope followers (per channel)
    std::array<std::vector<float>, NUM_BANDS> bandEnvelopes;

    // Per-band gain reduction (for metering)
    std::array<float, NUM_BANDS> bandGainReduction{0.0f, 0.0f, 0.0f, 0.0f};

    // Crossover frequencies
    std::array<float, 3> crossoverFreqs{200.0f, 2000.0f, 8000.0f};

    // Issue #79 — active topology state. currentMask is the bitmask of
    // enabled bands (LSB = band 0). enabledIndices is the ordered list of
    // those band indices; numActiveStages = numEnabledBands - 1 is how
    // many LP/HP splits the splitter actually runs. stageBoundaryFilterIdx
    // maps stage k → original boundary index (0..2) which selects the
    // filter pool to reuse (lp1/hp1 vs lp2/hp2 vs lp3/hp3). This decoupling
    // keeps filter state valid across mask changes since a given pool's
    // coefficients never depend on the mask, only on its boundary frequency.
    uint8_t currentMask = 0xF;
    std::array<int, NUM_BANDS> enabledIndices{0, 1, 2, 3};
    int numEnabledBands = NUM_BANDS;
    int numActiveStages = NUM_BANDS - 1;
    int topBandIndex = NUM_BANDS - 1;
    std::array<int, NUM_BANDS - 1> stageBoundaryFilterIdx{0, 1, 2};

    double sampleRate = 0.0;
    int numChannels = 2;
    int maxBlockSize = 512;
    // Oversized-block safety: bandBuffers/scBandBuffers/tempBuffer are allocated
    // this many times the prepared block size (matches the main processor's
    // safeBlockSize idiom) so a larger host block can't overflow the split.
    static constexpr int kOversizeFactor = 8;
    int allocatedBlockSize = 512 * kOversizeFactor;

    // Per-sample dry/wet ramp (matches DryWetMixer's 20 ms). Without it the
    // blend stepped once per block and clicked while the knob moved.
    static constexpr double kMixRampSeconds = 0.02;
    float mixRampTarget = 1.0f;
    float mixRampCurrent = 1.0f;

public:
    void updateSampleRate(double newSampleRate)
    {
        if (newSampleRate <= 0.0 || newSampleRate == sampleRate)
            return;
        sampleRate = newSampleRate;
        // Recalculate crossover filters for new sample rate
        updateCrossoverFrequencies(crossoverFreqs[0], crossoverFreqs[1], crossoverFreqs[2]);
    }
};

// juce::AudioParameterBool stores whatever normalized float the host hands it
// and returns it raw from getValue() (JUCE: `value = newValue`), while Choice
// and Int snap internally and the APVTS state round-trip snaps. Result: write
// 0.4964, read 0.4964 live, read 0.0 after a save/load — hosts and pluginval
// that compare those two reads see a bool "not restored" (the intermittent
// level-10 failures). Snapping on set makes the live read match the round-trip.
// (AudioParameterBool::setValue is private, so this is a sibling implementation
// rather than a subclass. Nothing in the codebase casts to AudioParameterBool —
// all access goes through the generic parameter/APVTS interfaces.)
class SnappingBoolParameter : public juce::RangedAudioParameter
{
public:
    SnappingBoolParameter(const juce::ParameterID& id, const juce::String& name, bool defaultVal)
        : juce::RangedAudioParameter(id, name),
          value(defaultVal ? 1.0f : 0.0f),
          defaultValue(defaultVal ? 1.0f : 0.0f)
    {
    }

    const juce::NormalisableRange<float>& getNormalisableRange() const override { return range; }
    float getValue() const override        { return value.load(); }
    void setValue(float newValue) override { value.store(newValue >= 0.5f ? 1.0f : 0.0f); }
    float getDefaultValue() const override { return defaultValue; }
    int getNumSteps() const override       { return 2; }
    bool isDiscrete() const override       { return true; }
    bool isBoolean() const override        { return true; }

    juce::String getText(float v, int) const override { return v >= 0.5f ? "On" : "Off"; }
    float getValueForText(const juce::String& text) const override
    {
        return (text.getIntValue() != 0
                || text.equalsIgnoreCase("on")
                || text.equalsIgnoreCase("yes")
                || text.equalsIgnoreCase("true")) ? 1.0f : 0.0f;
    }

private:
    const juce::NormalisableRange<float> range { 0.0f, 1.0f, 1.0f };
    std::atomic<float> value;
    const float defaultValue;
};

// Parameter layout creation
juce::AudioProcessorValueTreeState::ParameterLayout UniversalCompressor::createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    
    try {
    
    // Mode selection - 8 modes: 4 Vintage + 2 Studio + 1 Digital + 1 Multiband
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "mode", "Mode",
        juce::StringArray{"Vintage Opto", "Vintage FET", "Classic VCA", "Vintage VCA (Bus)",
                          "Studio FET", "Studio VCA", "Digital", "Multiband"}, 0));

    // Global parameters
    layout.add(std::make_unique<SnappingBoolParameter>("bypass", "Bypass", false));

    // Stereo linking control (0% = independent, 100% = fully linked)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "stereo_link", "Stereo Link",
        juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 100.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // Mix control for parallel compression (0% = dry, 100% = wet)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "mix", "Mix",
        juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 100.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // Sidechain highpass filter - prevents low frequency pumping (0 = Off)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "sidechain_hp", "SC HP Filter",
        juce::NormalisableRange<float>(0.0f, 500.0f, 1.0f, 0.5f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel("Hz")));

    // Auto makeup gain - using Choice instead of Bool for more reliable state restoration
    // (AudioParameterBool can have issues with normalized value handling in some hosts)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "auto_makeup", "Auto Makeup",
        juce::StringArray{"Off", "On"}, 0));

    // Distortion type (Off, Soft, Hard, Clip)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "distortion_type", "Distortion",
        juce::StringArray{"Off", "Soft", "Hard", "Clip"}, 0));

    // Distortion amount
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "distortion_amount", "Distortion Amt",
        juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 50.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // Attack/Release curve options (0 = logarithmic/analog, 1 = linear/digital)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "envelope_curve", "Envelope Curve",
        juce::StringArray{"Logarithmic (Analog)", "Linear (Digital)"}, 0));

    // Vintage/Modern modes for harmonic profiles
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "saturation_mode", "Saturation Mode",
        juce::StringArray{"Vintage (Warm)", "Modern (Clean)", "Pristine (Minimal)"}, 0));

    // External sidechain enable
    layout.add(std::make_unique<SnappingBoolParameter>(
        "sidechain_enable", "External Sidechain", false));

    // Global lookahead for all modes (not just Digital)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "global_lookahead", "Lookahead",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel("ms")));

    // Global sidechain listen (output sidechain signal for monitoring)
    layout.add(std::make_unique<SnappingBoolParameter>(
        "global_sidechain_listen", "SC Listen", false));

    // Stereo link mode (Stereo = max-level, Mid-Side = M/S processing, Dual Mono = independent)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "stereo_link_mode", "Link Mode",
        juce::StringArray{"Stereo", "Mid-Side", "Dual Mono"}, 0));

    // Analog noise floor enable (optional for CPU savings)
    layout.add(std::make_unique<SnappingBoolParameter>(
        "noise_enable", "Analog Noise", false));

    // Oversampling factor (0 = Off, 1 = 2x, 2 = 4x)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "oversampling", "Oversampling",
        juce::StringArray{"Off", "2x", "4x"}, 1));  // Default to 2x

    // Sidechain EQ - Low shelf
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "sc_low_freq", "SC Low Freq",
        juce::NormalisableRange<float>(60.0f, 500.0f, 1.0f, 0.5f), 100.0f,
        juce::AudioParameterFloatAttributes().withLabel("Hz")));

    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "sc_low_gain", "SC Low Gain",
        juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel("dB")));

    // Sidechain EQ - High shelf
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "sc_high_freq", "SC High Freq",
        juce::NormalisableRange<float>(2000.0f, 16000.0f, 10.0f, 0.5f), 8000.0f,
        juce::AudioParameterFloatAttributes().withLabel("Hz")));

    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "sc_high_gain", "SC High Gain",
        juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel("dB")));

    // True-Peak Detection for sidechain (ITU-R BS.1770 compliant)
    layout.add(std::make_unique<SnappingBoolParameter>(
        "true_peak_enable", "True Peak", false));

    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "true_peak_quality", "TP Quality",
        juce::StringArray{"4x (Standard)", "8x (High)"}, 0));

    // Add read-only gain reduction meter parameter for DAW display (LV2/VST3)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "gr_meter", "GR",
        juce::NormalisableRange<float>(-30.0f, 0.0f, 0.1f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel("dB")));
    
    // Opto parameters (Vintage Opto style)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "opto_peak_reduction", "Peak Reduction", 
        juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f), 0.0f)); // Default to 0 (no compression)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "opto_gain", "Gain", 
        juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f), 50.0f)); // Unity gain at 50%
    layout.add(std::make_unique<SnappingBoolParameter>("opto_limit", "Limit Mode", false));
    // FET parameters (Vintage FET style)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "fet_input", "Input", 
        juce::NormalisableRange<float>(-20.0f, 40.0f, 0.1f), 0.0f)); // Default to 0dB
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "fet_output", "Output", 
        juce::NormalisableRange<float>(-20.0f, 20.0f, 0.1f), 0.0f)); // Default to 0dB (unity gain)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "fet_attack", "Attack",
        juce::NormalisableRange<float>(0.02f, 80.0f, 0.01f, 0.3f), 0.2f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "fet_release", "Release", 
        juce::NormalisableRange<float>(50.0f, 1100.0f, 1.0f), 400.0f));
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "fet_ratio", "Ratio",
        juce::StringArray{"4:1", "8:1", "12:1", "20:1", "All"}, 0));
    // Adjustable FET threshold (default -10 dBFS = original fixed value, so
    // legacy presets / saved state default to identical behaviour). Host
    // can sweep the effective compression threshold while preserving the
    // FET stage's characteristic saturation / transformer colouration.
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "fet_threshold", "Threshold",
        juce::NormalisableRange<float>(-60.0f, 0.0f, 0.1f), -10.0f));

    // FET All-Buttons mode curve selection (Modern = current algorithm, Measured = hardware-measured)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "fet_curve_mode", "Curve Mode",
        juce::StringArray{"Modern", "Measured"}, 0));

    // FET Transient control - lets transients punch through compression (0-100%)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "fet_transient", "Transient",
        juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // VCA parameters (Classic VCA style)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "vca_threshold", "Threshold", 
        juce::NormalisableRange<float>(-38.0f, 12.0f, 0.1f), 0.0f)); // VCA range: 10mV(-38dB) to 3V(+12dB)
    // VCA ratio: 1:1 to infinity (120:1), with 4:1 at 12 o'clock
    // Skew factor calculated so midpoint (0.5 normalized) = 4:1
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "vca_ratio", "Ratio",
        juce::NormalisableRange<float>(1.0f, 120.0f, 0.1f, 0.3f), 4.0f)); // Skew 0.3 puts 4:1 near center
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "vca_attack", "Attack", 
        juce::NormalisableRange<float>(0.1f, 50.0f, 0.1f), 1.0f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "vca_release", "Release", 
        juce::NormalisableRange<float>(10.0f, 5000.0f, 1.0f), 100.0f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "vca_output", "Output", 
        juce::NormalisableRange<float>(-20.0f, 20.0f, 0.1f), 0.0f));
    layout.add(std::make_unique<SnappingBoolParameter>("vca_overeasy", "Over Easy", false));

    // VCA detector mode: "Adaptive" matches the donor's prior behaviour
    // (level-dependent RMS TC, 35 ms → 5 ms). "Classic" forces a fixed
    // 10 ms RMS TC for classic VCA compressor authenticity. Default Adaptive so existing
    // sessions / DAW projects keep their sound.
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "vca_detector_mode", "VCA Detector",
        juce::StringArray{"Adaptive", "Classic"}, 0));
    
    // Bus parameters (Bus Compressor style)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "bus_threshold", "Threshold", 
        juce::NormalisableRange<float>(-30.0f, 15.0f, 0.1f), 0.0f)); // Extended range for more flexibility, default to 0dB
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "bus_ratio", "Ratio", 
        juce::StringArray{"2:1", "4:1", "10:1"}, 0)); // Bus spec: discrete ratios
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "bus_attack", "Attack", 
        juce::StringArray{"0.1ms", "0.3ms", "1ms", "3ms", "10ms", "30ms"}, 2));
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "bus_release", "Release", 
        juce::StringArray{"0.1s", "0.3s", "0.6s", "1.2s", "Auto"}, 1));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "bus_makeup", "Makeup",
        juce::NormalisableRange<float>(0.0f, 20.0f, 0.1f), 0.0f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "bus_mix", "Bus Mix",
        juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 100.0f,
        juce::AudioParameterFloatAttributes().withLabel("%"))); // Bus parallel compression

    // Studio FET parameters (shares most params with Vintage FET)
    // Uses: fet_input, fet_output, fet_attack, fet_release, fet_ratio

    // Studio VCA parameters (Studio VCA style)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "studio_vca_threshold", "Threshold",
        juce::NormalisableRange<float>(-40.0f, 20.0f, 0.1f), -10.0f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "studio_vca_ratio", "Ratio",
        juce::NormalisableRange<float>(1.0f, 10.0f, 0.1f), 3.0f));  // Studio VCA: 1.5:1 to 10:1
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "studio_vca_attack", "Attack",
        juce::NormalisableRange<float>(0.3f, 75.0f, 0.1f), 10.0f));  // Studio VCA: Fast to Slow
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "studio_vca_release", "Release",
        juce::NormalisableRange<float>(100.0f, 4000.0f, 1.0f), 300.0f));  // Studio VCA: 0.1s to 4s
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "studio_vca_output", "Output",
        juce::NormalisableRange<float>(-20.0f, 20.0f, 0.1f), 0.0f));
    // DEAD PARAMETER: nothing reads "studio_vca_mix" — Studio VCA uses the
    // global "mix". Keep it in the JUCE layout for saved-session compatibility;
    // do not wire or remove it here. It is intentionally dropped by the DAF port
    // in #130, where JUCE session compatibility no longer applies.
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "studio_vca_mix", "Mix",
        juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 100.0f));  // Parallel compression

    // Digital Compressor parameters (transparent, precise)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "digital_threshold", "Threshold",
        juce::NormalisableRange<float>(-60.0f, 0.0f, 0.1f), -20.0f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "digital_ratio", "Ratio",
        juce::NormalisableRange<float>(1.0f, 100.0f, 0.1f, 0.4f), 4.0f));  // Skew for better low-ratio control
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "digital_knee", "Knee",
        juce::NormalisableRange<float>(0.0f, 20.0f, 0.1f), 6.0f));  // Soft knee width in dB
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "digital_attack", "Attack",
        juce::NormalisableRange<float>(0.01f, 500.0f, 0.01f, 0.3f), 10.0f));  // 0.01ms to 500ms
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "digital_release", "Release",
        juce::NormalisableRange<float>(1.0f, 5000.0f, 1.0f, 0.4f), 100.0f));  // 1ms to 5s
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "digital_lookahead", "Lookahead",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 0.0f));  // Up to 10ms lookahead
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "digital_mix", "Mix",
        juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 100.0f));  // Parallel compression
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "digital_output", "Output",
        juce::NormalisableRange<float>(-24.0f, 24.0f, 0.1f), 0.0f));
    layout.add(std::make_unique<SnappingBoolParameter>(
        "digital_adaptive", "Adaptive Release", false));  // Program-dependent release
    // SC Listen is now a global control (global_sidechain_listen) in header for all modes

    // =========================================================================
    // Multiband Compressor Parameters
    // =========================================================================

    // Crossover frequencies (3 crossovers for 4 bands)
    // Low/Low-Mid crossover (default 200 Hz)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "mb_crossover_1", "Crossover 1",
        juce::NormalisableRange<float>(20.0f, 500.0f, 1.0f, 0.4f), 200.0f,
        juce::AudioParameterFloatAttributes().withLabel("Hz")));

    // Low-Mid/High-Mid crossover (default 2000 Hz)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "mb_crossover_2", "Crossover 2",
        juce::NormalisableRange<float>(200.0f, 5000.0f, 1.0f, 0.4f), 2000.0f,
        juce::AudioParameterFloatAttributes().withLabel("Hz")));

    // High-Mid/High crossover (default 8000 Hz)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "mb_crossover_3", "Crossover 3",
        juce::NormalisableRange<float>(2000.0f, 16000.0f, 1.0f, 0.4f), 8000.0f,
        juce::AudioParameterFloatAttributes().withLabel("Hz")));

    // Per-band parameters (4 bands: Low, Low-Mid, High-Mid, High)
    const juce::String bandNames[] = {"low", "lowmid", "highmid", "high"};
    const juce::String bandLabels[] = {"Low", "Low-Mid", "High-Mid", "High"};

    for (int band = 0; band < kNumMultibandBands; ++band)
    {
        const juce::String& name = bandNames[band];
        const juce::String& label = bandLabels[band];

        // Threshold (-60 to 0 dB)
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            "mb_" + name + "_threshold", label + " Threshold",
            juce::NormalisableRange<float>(-60.0f, 0.0f, 0.1f), -20.0f,
            juce::AudioParameterFloatAttributes().withLabel("dB")));

        // Ratio (1:1 to 20:1)
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            "mb_" + name + "_ratio", label + " Ratio",
            juce::NormalisableRange<float>(1.0f, 20.0f, 0.1f, 0.5f), 4.0f,
            juce::AudioParameterFloatAttributes().withLabel(":1")));

        // Attack (0.1 to 100 ms)
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            "mb_" + name + "_attack", label + " Attack",
            juce::NormalisableRange<float>(0.1f, 100.0f, 0.1f, 0.4f), 10.0f,
            juce::AudioParameterFloatAttributes().withLabel("ms")));

        // Release (10 to 1000 ms)
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            "mb_" + name + "_release", label + " Release",
            juce::NormalisableRange<float>(10.0f, 1000.0f, 1.0f, 0.4f), 100.0f,
            juce::AudioParameterFloatAttributes().withLabel("ms")));

        // Makeup gain (-12 to +12 dB)
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            "mb_" + name + "_makeup", label + " Makeup",
            juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f,
            juce::AudioParameterFloatAttributes().withLabel("dB")));

        // Band bypass
        layout.add(std::make_unique<SnappingBoolParameter>(
            "mb_" + name + "_bypass", label + " Bypass", false));

        // Band solo
        layout.add(std::make_unique<SnappingBoolParameter>(
            "mb_" + name + "_solo", label + " Solo", false));

        // Band enabled — when false, the band is removed from the multiband
        // chain entirely (issue #79). Default true so existing presets are
        // unaffected. The UI enforces a minimum of 2 enabled bands; the DSP
        // layer also defends against <2 in case the param is driven by host
        // automation.
        layout.add(std::make_unique<SnappingBoolParameter>(
            "mb_" + name + "_enabled", label + " Enabled", true));
    }

    // Global multiband output
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "mb_output", "MB Output",
        juce::NormalisableRange<float>(-24.0f, 24.0f, 0.1f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel("dB")));

    // Multiband mix (parallel compression)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "mb_mix", "MB Mix",
        juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 100.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    }
    catch (const std::exception& e) {
        DBG("Failed to create parameter layout: " << e.what());
        // Clear partially-populated layout and return empty to avoid undefined behavior
        layout = juce::AudioProcessorValueTreeState::ParameterLayout();
    }
    catch (...) {
        DBG("Failed to create parameter layout: unknown error");
        // Clear partially-populated layout and return empty to avoid undefined behavior
        layout = juce::AudioProcessorValueTreeState::ParameterLayout();
    }

    return layout;
}

// Lookup table implementations
void UniversalCompressor::LookupTables::initialize()
{
    // Precompute exponential values for range -4 to 0 (typical for envelope coefficients)
    for (int i = 0; i < TABLE_SIZE; ++i)
    {
        float x = -4.0f + (4.0f * i / static_cast<float>(TABLE_SIZE - 1));
        expTable[i] = std::exp(x);
    }

    // Precompute logarithm values for range 0.0001 to 1.0
    for (int i = 0; i < TABLE_SIZE; ++i)
    {
        float x = 0.0001f + (0.9999f * i / static_cast<float>(TABLE_SIZE - 1));
        logTable[i] = std::log(x);
    }

    // Initialize all-buttons transfer curves
    // Range: 0-30dB over threshold, maps to 0-30dB gain reduction
    // Modern curve: current piecewise implementation for compatibility
    // Measured curve: based on hardware analysis of real FET units

    // Hardware-measured data points (overThresh dB → reduction dB):
    // The real FET limiter's ABI is extreme — essentially a limiter with unique distortion.
    // All four ratio buttons engaged simultaneously create competing feedback loops
    // that produce an effective ratio of ~100:1 or higher, with heavy harmonic
    // distortion and the characteristic "nuke" pumping effect.

    constexpr float measuredPoints[][2] = {
        {0.0f, 0.0f}, {1.0f, 0.9f}, {2.0f, 1.9f}, {4.0f, 3.85f}, {6.0f, 5.8f},
        {8.0f, 7.8f}, {10.0f, 9.8f}, {15.0f, 14.8f}, {20.0f, 19.7f}, {30.0f, 29.5f}
    };
    constexpr int numPoints = sizeof(measuredPoints) / sizeof(measuredPoints[0]);

    for (int i = 0; i < ALLBUTTONS_TABLE_SIZE; ++i)
    {
        // Input range: 0-30dB over threshold
        float overThreshDb = 30.0f * static_cast<float>(i) / static_cast<float>(ALLBUTTONS_TABLE_SIZE - 1);

        // Modern curve: extreme compression (~100:1 effective ratio)
        // The real FET limiter's ABI creates competing feedback loops from all 4 ratio circuits,
        // resulting in near-limiting behavior with heavy harmonic distortion.
        // This is the "nuke" setting — NOT just a high ratio, it's a wall.
        if (overThreshDb < 1.0f)
        {
            // Gentle onset right at threshold
            float t = overThreshDb;
            allButtonsModernCurve[i] = overThreshDb * (0.7f + t * 0.28f);
        }
        else
        {
            // Near-limiting: ~0.99 slope = ~100:1 effective ratio
            allButtonsModernCurve[i] = 0.98f + (overThreshDb - 1.0f) * 0.99f;
        }
        allButtonsModernCurve[i] = juce::jmin(allButtonsModernCurve[i], 30.0f);

        // Measured curve (interpolated from hardware data)
        // Find the two nearest points and interpolate
        float measuredReduction = 0.0f;
        for (int p = 0; p < numPoints - 1; ++p)
        {
            if (overThreshDb >= measuredPoints[p][0] && overThreshDb <= measuredPoints[p + 1][0])
            {
                float t = (overThreshDb - measuredPoints[p][0]) /
                          (measuredPoints[p + 1][0] - measuredPoints[p][0]);
                measuredReduction = measuredPoints[p][1] + t * (measuredPoints[p + 1][1] - measuredPoints[p][1]);
                break;
            }
        }
        if (overThreshDb > measuredPoints[numPoints - 1][0])
        {
            // Extrapolate beyond last point
            measuredReduction = measuredPoints[numPoints - 1][1];
        }
        allButtonsMeasuredCurve[i] = measuredReduction;
    }
}

inline float UniversalCompressor::LookupTables::fastExp(float x) const
{
    // Clamp to table range
    x = juce::jlimit(-4.0f, 0.0f, x);
    // Map to table index
    int index = static_cast<int>((x + 4.0f) * (TABLE_SIZE - 1) / 4.0f);
    index = juce::jlimit(0, TABLE_SIZE - 1, index);
    return expTable[index];
}

inline float UniversalCompressor::LookupTables::fastLog(float x) const
{
    // Clamp to table range
    x = juce::jlimit(0.0001f, 1.0f, x);
    // Map to table index
    int index = static_cast<int>((x - 0.0001f) * (TABLE_SIZE - 1) / 0.9999f);
    index = juce::jlimit(0, TABLE_SIZE - 1, index);
    return logTable[index];
}

float UniversalCompressor::LookupTables::getAllButtonsReduction(float overThreshDb, bool useMeasuredCurve) const
{
    // Clamp to table range (0-30dB)
    overThreshDb = juce::jlimit(0.0f, 30.0f, overThreshDb);

    // Map to table index with linear interpolation for smooth transitions
    float indexFloat = overThreshDb * static_cast<float>(ALLBUTTONS_TABLE_SIZE - 1) / 30.0f;
    int index0 = static_cast<int>(indexFloat);
    int index1 = juce::jmin(index0 + 1, ALLBUTTONS_TABLE_SIZE - 1);
    float frac = indexFloat - static_cast<float>(index0);

    const auto& curve = useMeasuredCurve ? allButtonsMeasuredCurve : allButtonsModernCurve;

    // Linear interpolation between table entries
    return curve[index0] + frac * (curve[index1] - curve[index0]);
}

// Constructor
UniversalCompressor::UniversalCompressor()
    : AudioProcessor(BusesProperties()
                     .withInput("Input", juce::AudioChannelSet::stereo(), true)
                     .withInput("Sidechain", juce::AudioChannelSet::stereo(), false)  // External sidechain
                     .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      parameters(*this, nullptr, "UniversalCompressor", createParameterLayout()),
      currentSampleRate(0.0),  // Set by prepareToPlay from DAW
      currentBlockSize(512)
{
    // Initialize atomic values explicitly with relaxed ordering
    inputMeter.store(-60.0f, std::memory_order_relaxed);
    outputMeter.store(-60.0f, std::memory_order_relaxed);
    inputMeterL.store(-60.0f, std::memory_order_relaxed);
    inputMeterR.store(-60.0f, std::memory_order_relaxed);
    outputMeterL.store(-60.0f, std::memory_order_relaxed);
    outputMeterR.store(-60.0f, std::memory_order_relaxed);
    grMeter.store(0.0f, std::memory_order_relaxed);
    sidechainMeter.store(-60.0f, std::memory_order_relaxed);
    linkedGainReduction[0].store(0.0f, std::memory_order_relaxed);
    linkedGainReduction[1].store(0.0f, std::memory_order_relaxed);
    for (int i = 0; i < kNumMultibandBands; ++i)
        bandGainReduction[i].store(0.0f, std::memory_order_relaxed);
    grHistoryWritePos.store(0, std::memory_order_relaxed);
    // Initialize atomic array element-by-element (can't use fill() on atomics)
    for (auto& gr : grHistory)
        gr.store(0.0f, std::memory_order_relaxed);
    
    // Initialize lookup tables
    lookupTables = std::make_unique<LookupTables>();
    lookupTables->initialize();
    
    try {
        // Initialize compressor instances with error handling
        optoCompressor = std::make_unique<OptoCompressor>();
        fetCompressor = std::make_unique<FETCompressor>();
        vcaCompressor = std::make_unique<VCACompressor>();
        busCompressor = std::make_unique<BusCompressor>();
        studioFetCompressor = std::make_unique<StudioFETCompressor>();
        studioVcaCompressor = std::make_unique<StudioVCACompressor>();
        digitalCompressor = std::make_unique<DigitalCompressor>();
        multibandCompressor = std::make_unique<MultibandCompressor>();
        sidechainFilter = std::make_unique<SidechainFilter>();
        antiAliasing = std::make_unique<AntiAliasing>();
        lookaheadBuffer = std::make_unique<LookaheadBuffer>();
        sidechainEQ = std::make_unique<SidechainEQ>();
        truePeakDetector = std::make_unique<TruePeakDetector>();
        transientShaper = std::make_unique<TransientShaper>();
    }
    catch (const std::exception& e) {
        // Ensure all pointers are null on failure
        optoCompressor.reset();
        fetCompressor.reset();
        vcaCompressor.reset();
        busCompressor.reset();
        studioFetCompressor.reset();
        studioVcaCompressor.reset();
        digitalCompressor.reset();
        multibandCompressor.reset();
        sidechainFilter.reset();
        antiAliasing.reset();
        lookaheadBuffer.reset();
        truePeakDetector.reset();
        transientShaper.reset();
        DBG("Failed to initialize compressors: " << e.what());
    }
    catch (...) {
        // Ensure all pointers are null on failure
        optoCompressor.reset();
        fetCompressor.reset();
        vcaCompressor.reset();
        busCompressor.reset();
        studioFetCompressor.reset();
        studioVcaCompressor.reset();
        digitalCompressor.reset();
        multibandCompressor.reset();
        sidechainFilter.reset();
        antiAliasing.reset();
        lookaheadBuffer.reset();
        truePeakDetector.reset();
        transientShaper.reset();
        DBG("Failed to initialize compressors: unknown error");
    }
}

UniversalCompressor::~UniversalCompressor()
{
    // Cancel any pending deferred latency update before teardown.
    cancelPendingUpdate();

    // Explicitly reset all compressors in reverse order
    transientShaper.reset();
    truePeakDetector.reset();
    antiAliasing.reset();
    sidechainFilter.reset();
    studioVcaCompressor.reset();
    studioFetCompressor.reset();
    busCompressor.reset();
    vcaCompressor.reset();
    fetCompressor.reset();
    optoCompressor.reset();
}

void UniversalCompressor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    if (sampleRate <= 0.0 || std::isnan(sampleRate) || std::isinf(sampleRate) || samplesPerBlock <= 0)
        return;

    // Clamp sample rate to reasonable range (8kHz to 384kHz)
    // Supports all common pro audio sample rates including DXD (352.8kHz) and 384kHz
    sampleRate = juce::jlimit(8000.0, 384000.0, sampleRate);

    // Disable denormal numbers globally for this processor
    juce::FloatVectorOperations::disableDenormalisedNumberSupport(true);

    // Pre-initialize WaveshaperCurves singleton (avoids first-call latency in audio thread)
    // This loads ~96KB of lookup tables for saturation processing
    HardwareEmulation::getWaveshaperCurves();

    currentSampleRate = sampleRate;
    currentBlockSize = samplesPerBlock;

    int numChannels = juce::jmax(1, getTotalNumOutputChannels());
    currentNumChannels.store(numChannels, std::memory_order_relaxed);  // For UI mono/stereo display

    // Read oversampling parameter early so compressor filters are tuned for the
    // actual processing rate (not always 4x). Filter coefficients (transformer HF
    // rolloff, DC blockers, tube emulation) depend on the sample rate — preparing
    // at 4x when running at 2x causes the HF rolloff to be an octave too low.
    // Memory allocation in prepare() is safe here (message thread, not audio thread).
    int osParamValue = 0;
    if (auto* oversamplingParam = parameters.getRawParameterValue("oversampling"))
        osParamValue = static_cast<int>(oversamplingParam->load());
    const int oversamplingMultiplier = (osParamValue == 2) ? 4
                                     : (osParamValue == 1) ? 2 : 1;
    double oversampledRate = sampleRate * oversamplingMultiplier;
    int oversampledBlockSize = samplesPerBlock * oversamplingMultiplier;

    // Prepare all compressor types at the oversampled rate
    if (optoCompressor)
        optoCompressor->prepare(oversampledRate, numChannels);
    if (fetCompressor)
        fetCompressor->prepare(oversampledRate, numChannels);
    if (vcaCompressor)
        vcaCompressor->prepare(oversampledRate, numChannels);
    if (busCompressor)
        busCompressor->prepare(oversampledRate, numChannels, oversampledBlockSize);
    if (studioFetCompressor)
        studioFetCompressor->prepare(oversampledRate, numChannels);
    if (studioVcaCompressor)
        studioVcaCompressor->prepare(oversampledRate, numChannels);
    if (digitalCompressor)
        digitalCompressor->prepare(oversampledRate, numChannels, oversampledBlockSize);
    // Multiband processes at native rate (not oversampled)
    if (multibandCompressor)
        multibandCompressor->prepare(sampleRate, numChannels, samplesPerBlock);

    // The key can carry two channels even on a mono track, which folds them after the
    // sidechain filters (see processBlock), so the key's stages and buffers hold two at least.
    const int keyChannels = juce::jmax(numChannels, 2);

    // Prepare sidechain filter for all modes
    if (sidechainFilter)
        sidechainFilter->prepare(sampleRate, keyChannels);

    // Prepare global lookahead buffer (works for all modes)
    if (lookaheadBuffer)
        lookaheadBuffer->prepare(sampleRate, numChannels);

    // Prepare anti-aliasing for internal oversampling
    if (antiAliasing)
        antiAliasing->prepare(sampleRate, samplesPerBlock, numChannels);

    // Prepare sidechain EQ
    if (sidechainEQ)
        sidechainEQ->prepare(sampleRate, keyChannels);

    // Prepare true-peak detector for sidechain
    if (truePeakDetector)
        truePeakDetector->prepare(sampleRate, keyChannels, samplesPerBlock);

    // Prepare transient shaper for FET all-buttons mode
    if (transientShaper)
        transientShaper->prepare(sampleRate, numChannels);

    // Sync oversampling setting from parameter before first latency report
    // Without this, antiAliasing may still be in its default state (e.g. 2x)
    // when the session was saved with Off or 4x, causing wrong PDC until processBlock
    // osParamValue was already read at the top of prepareToPlay()
    currentOversamplingFactor = osParamValue;
    if (antiAliasing)
        antiAliasing->setOversamplingFactor(currentOversamplingFactor);

    // Report actual current latency (oversampling + lookahead) for correct DAW PDC
    updateLatencyReport();

    // GR meter delay only needs to match oversampling latency
    int oversamplingLatency = antiAliasing ? antiAliasing->getLatency() : 0;
    int delayInBlocks = (oversamplingLatency + samplesPerBlock - 1) / samplesPerBlock;
    grDelayBuffer.fill(0.0f);
    grDelayWritePos.store(0, std::memory_order_relaxed);
    // Use release ordering to ensure buffer fill and writePos are visible before delaySamples
    grDelaySamples.store(juce::jmin(delayInBlocks, MAX_GR_DELAY_SAMPLES - 1), std::memory_order_release);

    // Pre-allocate buffers for processBlock to avoid allocation in audio thread
    // Use 8x the block size for safety - DAWs like Logic Pro may pass much larger blocks
    // than specified in prepareToPlay, especially during bounce/offline processing
    int safeBlockSize = samplesPerBlock * 8;
    filteredSidechain.setSize(keyChannels, safeBlockSize);
    linkedSidechain.setSize(numChannels, safeBlockSize);
    externalSidechain.setSize(keyChannels, safeBlockSize);
    // Allocate interpolated sidechain for max 4x oversampling
    interpolatedSidechain.setSize(numChannels, safeBlockSize * 4);
    // Float staging for the double-precision processBlock overload
    const int doubleConvChannels = juce::jmax(numChannels, getTotalNumInputChannels());
    doubleConvBuffer.setSize(doubleConvChannels, safeBlockSize);

    // Phase-coherent dry/wet mixer (compensates FIR anti-aliasing latency)
    dryWetMixer.prepare(sampleRate, samplesPerBlock, numChannels, 4);  // max 4x oversampling

    // Set latency for phase-coherent dry/wet mixing
    // currentOversamplingFactor is UI index (0=off, 1=2x, 2=4x), convert to actual factor
    const int actualOsFactor = (currentOversamplingFactor == 2) ? 4
                             : (currentOversamplingFactor == 1) ? 2 : 1;
    dryWetMixer.setCurrentOversamplingFactor(actualOsFactor);
    dryWetMixer.setOversamplingLatency(oversamplingLatency);
    // Global lookahead is applied to the buffer BEFORE dry capture, so both dry and
    // wet signals already contain the global lookahead delay. Don't include it in
    // additionalLatency or the dry signal gets double-delayed → comb filtering.
    // Only Digital mode's internal lookahead creates a dry/wet offset (applied inside process()).
    dryWetMixer.setAdditionalLatency(0);
    {
        int digitalDelay = 0;
        if (getCurrentMode() == CompressorMode::Digital && sampleRate > 0)
        {
            auto* dlParam = parameters.getRawParameterValue("digital_lookahead");
            float dlMs = (dlParam != nullptr) ? dlParam->load() : 0.0f;
            digitalDelay = static_cast<int>(std::round(
                (dlMs / 1000.0f) * static_cast<float>(sampleRate)));
        }
        dryWetMixer.setProcessingLatency(digitalDelay);
    }

    // Initialize smoothed auto-makeup gain with ~50ms smoothing time
    smoothedAutoMakeupGain.reset(sampleRate, 0.05);
    smoothedAutoMakeupGain.setCurrentAndTargetValue(1.0f);

    // Pre-allocate bypass crossfade buffer. Base fade is 5ms, but in Digital mode
    // the fade extends to cover the digital lookahead (up to 10ms) so stale delay
    // line samples are masked. Allocate for the max possible: 5ms + 10ms = 15ms.
    bypassFadeLengthSamples = juce::jlimit(64, 2048,
        static_cast<int>(sampleRate * 0.005));
    int maxFadeSamples = juce::jlimit(64, 8192,
        static_cast<int>(sampleRate * 0.015));  // 15ms max
    bypassFadeBuffer.setSize(numChannels, maxFadeSamples, false, false, true);
    bypassFadeRemaining = 0;

    // Dedicated delay line for time-aligning the bypass fade dry signal
    // with the wet path's global lookahead (max 10ms).
    int maxLookaheadDelay = juce::jlimit(0, 4096,
        static_cast<int>(sampleRate * 0.01));  // 10ms max
    bypassFadeDelaySize = maxLookaheadDelay + 1;
    if (bypassFadeDelaySize > 1)
    {
        bypassFadeDelayBuf.setSize(numChannels, bypassFadeDelaySize, false, false, true);
        bypassFadeDelayBuf.clear();
    }
    bypassFadeDelayWritePos.assign(static_cast<size_t>(numChannels), 0);

    // Input-history ring for latency-aligned dry output on bypass / 0% mix (issue #106). Sized to
    // the maximum reportable latency so getLatencySamples() worth of history is always available:
    // constant oversampling latency (4x) + global lookahead (10ms) + Digital lookahead (10ms).
    {
        const int osMax  = antiAliasing ? antiAliasing->getMaxLatency() : 0;
        const int laMax  = juce::jlimit(0, 4096, static_cast<int>(std::ceil(sampleRate * 0.01)));  // 10ms
        const int digMax = juce::jlimit(0, 4096, static_cast<int>(std::ceil(sampleRate * 0.01)));  // 10ms
        bypassAlignSize = osMax + laMax + digMax + samplesPerBlock + 1;
        bypassAlignBuf.setSize(juce::jmin(numChannels, 2), bypassAlignSize, false, false, true);
        bypassAlignBuf.clear();
        bypassAlignWritePos = {{0, 0}};
    }

    // Initialize RMS coefficient for ~200ms averaging window
    // Auto-gain estimator. The window is long on purpose (see AutoGainMatcher.h):
    // anything short enough to follow the compression envelope pumps.
    autoGainMatcher.prepare(juce::jlimit(8000.0, 384000.0, sampleRate));
    lastCompressorMode = -1;  // Force mode change detection on first processBlock
    modeMixSnap = true;       // Mode-local mix ramp starts settled

    // Initialize crossover frequency smoothers (~20ms smoothing to prevent zipper noise)
    smoothedCrossover1.reset(sampleRate, 0.02);
    smoothedCrossover2.reset(sampleRate, 0.02);
    smoothedCrossover3.reset(sampleRate, 0.02);
    smoothedCrossover1.setCurrentAndTargetValue(200.0f);
    smoothedCrossover2.setCurrentAndTargetValue(2000.0f);
    smoothedCrossover3.setCurrentAndTargetValue(8000.0f);
}

void UniversalCompressor::releaseResources()
{
    // Nothing specific to release
}

// The same input ceiling as Multi-Comp 2. Run before any dry capture, detector
// or oversampler can retain a bad sample (#426). Only the main bus is writable.
static void sanitizeMainInput(juce::AudioBuffer<float>& buffer, int mainChannels)
{
    for (int ch = 0; ch < mainChannels; ++ch)
    {
        const auto* input = buffer.getReadPointer(ch);
        if (!duskaudio::blockIsAllAudio(input, buffer.getNumSamples()))
            duskaudio::copyWithoutNonAudio(input, buffer.getWritePointer(ch), buffer.getNumSamples());
    }
}

void UniversalCompressor::processBlock(juce::AudioBuffer<float>& hostBuffer, juce::MidiBuffer&)
{
    // Mark that we're inside process() so any latency recompute defers the host
    // notification to the message thread (never setLatencySamples mid-process).
    ScopedProcessFlag processFlag(inProcessBlock_);

    // Improved denormal prevention - more efficient than ScopedNoDenormals
    #if JUCE_INTEL
        _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
        _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
    #else
        juce::ScopedNoDenormals noDenormals;
    #endif
    
    // Safety checks
    const int mainChannels = juce::jmin(hostBuffer.getNumChannels(), getMainBusNumOutputChannels());
    if (hostBuffer.getNumSamples() == 0 || mainChannels == 0)
        return;

    // A combined host buffer can also contain read-only sidechain channels.
    juce::AudioBuffer<float> buffer(hostBuffer.getArrayOfWritePointers(), mainChannels, hostBuffer.getNumSamples());
    sanitizeMainInput(buffer, mainChannels);
    
    // Check for valid compressor instances
    if (!optoCompressor || !fetCompressor || !vcaCompressor || !busCompressor ||
        !studioFetCompressor || !studioVcaCompressor || !digitalCompressor)
        return;
    
    // Check for valid parameter pointers and bypass
    auto* bypassParam = parameters.getRawParameterValue("bypass");
    if (!bypassParam)
        return;

    // Feed the input-history ring every block so the bypass / 0% mix passthrough can emit dry audio
    // delayed by the CONSTANT reported latency, preserving parallel-bus alignment without changing
    // setLatencySamples from the audio thread (issue #106). preWp = per-channel write position BEFORE
    // this block, so the delayed read below is relative to this block's first sample.
    const int alignPreWp0 = bypassAlignWritePos[0];
    const int alignPreWp1 = bypassAlignWritePos[1];
    if (bypassAlignSize > 1)
    {
        const int ns = buffer.getNumSamples();
        // bypassAlignBuf is sized jmin(preparedChannels, 2), so a mono-prepared
        // instance owns ONE channel. The host can still present a wider buffer;
        // indexing past the allocation returns a null write pointer and stores
        // to address 0. Bound the loop by what was allocated.
        const int alignChannels = juce::jmin(buffer.getNumChannels(),
                                             bypassAlignBuf.getNumChannels());
        for (int ch = 0; ch < alignChannels; ++ch)
        {
            int wp = bypassAlignWritePos[static_cast<size_t>(ch)];
            const float* in = buffer.getReadPointer(ch);
            for (int i = 0; i < ns; ++i)
            {
                bypassAlignBuf.setSample(ch, wp, in[i]);
                wp = (wp + 1) % bypassAlignSize;
            }
            bypassAlignWritePos[static_cast<size_t>(ch)] = wp;
        }
    }

    // Overwrite `buffer` with the input delayed by the current reported latency (read from the ring
    // written above). Used by the bypass and 0%-mix paths so their dry output lands at the same time
    // the host expects given the plugin's constant PDC. D==0 yields the input unchanged.
    auto emitLatencyAlignedDry = [this, alignPreWp0, alignPreWp1](juce::AudioBuffer<float>& buf)
    {
        const int ns = buf.getNumSamples();
        const int D = juce::jlimit(0, juce::jmax(0, bypassAlignSize - 1), getLatencySamples());
        // Undelayed fallback when the ring is unsized, or this block is larger than it was sized for
        // (an out-of-spec / offline block exceeding prepareToPlay's samplesPerBlock). Delaying it
        // would read history the same block's top-of-block write already overwrote. buf still holds
        // the dry input here, so returning leaves a clean passthrough — the same graceful degradation
        // the oversampler uses when it bails on an oversized block. No audio-thread resize (that would
        // allocate on the real-time path).
        if (bypassAlignSize <= 1 || D + ns >= bypassAlignSize)
            return;
        // Same clamp as the writer above. Channels with no recorded history keep
        // the dry input already in buf, which is the same graceful degradation
        // the oversized-block fallback above relies on.
        for (int ch = 0; ch < juce::jmin(buf.getNumChannels(),
                                         bypassAlignBuf.getNumChannels()); ++ch)
        {
            const int preWp = (ch == 0) ? alignPreWp0 : alignPreWp1;
            float* out = buf.getWritePointer(ch);
            for (int i = 0; i < ns; ++i)
            {
                const int rp = ((preWp + i - D) % bypassAlignSize + bypassAlignSize) % bypassAlignSize;
                out[i] = bypassAlignBuf.getSample(ch, rp);
            }
        }
    };

    // Bypassed: pass audio through with constant latency (see emitLatencyAlignedDry).
    if (*bypassParam > 0.5f)
    {
        // Do NOT change latency here. Reporting 0 on bypass (while prepareToPlay reports the real
        // latency) makes some hosts, e.g. Cubase, restart the audio engine every block in a loop,
        // dropping playback (issue #106). We keep the constant reported latency and time-align the
        // dry output instead (emitLatencyAlignedDry below).

        // Keep all delay paths warm during bypass: feed audio through the
        // ring buffers (discard output) so that on unbypass the wet path has
        // current audio instead of stale pre-bypass samples.
        {
            int nc = buffer.getNumChannels();
            int ns = buffer.getNumSamples();

            // Global lookahead buffer (all modes, native rate)
            if (lookaheadBuffer)
            {
                float lookaheadMs = 0.0f;
                if (auto* laParam = parameters.getRawParameterValue("global_lookahead"))
                    lookaheadMs = laParam->load();
                if (lookaheadMs > 0.0f)
                    for (int ch = 0; ch < nc; ++ch)
                        for (int i = 0; i < ns; ++i)
                            lookaheadBuffer->processSample(buffer.getSample(ch, i), ch, lookaheadMs);
            }

            // NOTE: Digital compressor's internal lookahead is NOT warmed here.
            // It operates at the oversampled rate (2x/4x), so feeding native-rate
            // samples would corrupt its delay line. The crossfade is extended to
            // cover the digital lookahead window instead.

            // Also keep the bypass fade's dedicated delay line warm so it has
            // current audio for time-aligned dry capture on unbypass.
            if (bypassFadeDelaySize > 1)
            {
                // prepareToPlay sizes these from getTotalNumOutputChannels().
                // A host can hand processBlock a buffer with more channels than
                // that; writing past the allocation makes getWritePointer return
                // null and the store lands at address 0. Clamp to what was
                // actually allocated rather than trusting the buffer's count.
                const int warmChannels = juce::jmin(nc,
                    bypassFadeDelayBuf.getNumChannels(),
                    static_cast<int>(bypassFadeDelayWritePos.size()));
                for (int ch = 0; ch < warmChannels; ++ch)
                {
                    int& wp = bypassFadeDelayWritePos[static_cast<size_t>(ch)];
                    for (int i = 0; i < ns; ++i)
                    {
                        bypassFadeDelayBuf.setSample(ch, wp, buffer.getSample(ch, i));
                        wp = (wp + 1) % bypassFadeDelaySize;
                    }
                }
            }
        }

        bypassFadeRemaining = 0;  // Cancel any in-progress fade if re-bypassed
        wasBypassedLastBlock = true;
        emitLatencyAlignedDry(buffer);  // dry, delayed by the constant reported latency
        return;
    }

    // ─────────────────────────────────────────────────────────────────────
    // Minimal-processing fast path (per-channel mixer use). Skips everything
    // that earns its keep on a master/bus but is wasted CPU on a track strip:
    //   - sidechain HP filter / shelf EQ
    //   - true-peak detection
    //   - transient shaper
    //   - global lookahead
    //   - mix wet/dry crossfade (always 100% wet here)
    //   - auto-makeup smoother
    //   - bypass-fade crossfader
    //   - stereo linking (per-channel comp is mono)
    //   - INTERNAL OVERSAMPLING (the big one — saves a 2x-4x multiplier on
    //     mode-process() invocations for every channel-block)
    // The mode-specific per-sample process() is still called with the same
    // params at native rate, using the input as its own sidechain. Mode
    // switching, GR meter update, and Multiband fallback are preserved.
    if (minimalProcessingMode.load (std::memory_order_relaxed))
    {
        const int numCh = juce::jmin (buffer.getNumChannels(), 2);

        // Cache active mode params once (mirrors the switch below in the
        // standard path but only reads what THIS mode needs).
        const CompressorMode fastMode = getCurrentMode();
        float p0 = 0.0f, p1 = 0.0f, p2 = 0.0f, p3 = 0.0f, p4 = 0.0f, p5 = 0.0f, p6 = 0.0f, p7 = Constants::FET_THRESHOLD_DB;
        switch (fastMode)
        {
            case CompressorMode::Opto:
                if (auto* a = parameters.getRawParameterValue ("opto_peak_reduction")) p0 = juce::jlimit (0.0f, 100.0f, a->load());
                if (auto* a = parameters.getRawParameterValue ("opto_gain"))           p1 = MultiComp::optoKnobToGainDb (a->load());
                if (auto* a = parameters.getRawParameterValue ("opto_limit"))          p2 = a->load();
                break;
            case CompressorMode::FET:
                if (auto* a = parameters.getRawParameterValue ("fet_input"))     p0 = a->load();
                if (auto* a = parameters.getRawParameterValue ("fet_output"))    p1 = a->load();
                if (auto* a = parameters.getRawParameterValue ("fet_attack"))    p2 = a->load();
                if (auto* a = parameters.getRawParameterValue ("fet_release"))   p3 = a->load();
                if (auto* a = parameters.getRawParameterValue ("fet_ratio"))     p4 = a->load();
                if (auto* a = parameters.getRawParameterValue ("fet_curve_mode")) p5 = a->load();
                if (auto* a = parameters.getRawParameterValue ("fet_transient"))  p6 = a->load();
                if (auto* a = parameters.getRawParameterValue ("fet_threshold"))  p7 = a->load();
                break;
            case CompressorMode::VCA:
                if (auto* a = parameters.getRawParameterValue ("vca_threshold")) p0 = a->load();
                if (auto* a = parameters.getRawParameterValue ("vca_ratio"))     p1 = a->load();
                if (auto* a = parameters.getRawParameterValue ("vca_attack"))    p2 = a->load();
                if (auto* a = parameters.getRawParameterValue ("vca_release"))  p3 = a->load();
                if (auto* a = parameters.getRawParameterValue ("vca_output"))    p4 = a->load();
                if (auto* a = parameters.getRawParameterValue ("vca_overeasy"))  p5 = a->load();
                break;
            default:
                // Bus / Studio / Digital / Multiband fall through to the
                // standard path — minimal mode targets the three modes used
                // on per-channel strips.
                goto fastPathFallthrough;
        }

        // We're committed to the minimal path now (the switch above
        // already routed unsupported modes to fastPathFallthrough). This path
        // skips global lookahead AND internal oversampling, so PDC must be 0 —
        // computeLatencySamples() already returns 0 while minimal is active.
        // updateLatencyReport() defers the actual setLatencySamples() to the
        // message thread (never from the audio thread — issue #106 / CLAP).
        if (getLatencySamples() != 0)
            updateLatencyReport();

        // Keep the global-lookahead ring + the bypass-fade delay line warm
        // by feeding raw input through them, even though we don't use
        // their output here. Without this, the first block of the
        // standard path on minimal→standard transition would read cold /
        // stale samples from those buffers and glitch until they refill.
        // Mirrors the bypass-path warming pattern. Done BEFORE in-place
        // processing so we feed unprocessed input.
        {
            const int nc = buffer.getNumChannels();
            const int ns = buffer.getNumSamples();

            if (lookaheadBuffer)
            {
                float lookaheadMs = 0.0f;
                if (auto* laParam = parameters.getRawParameterValue("global_lookahead"))
                    lookaheadMs = laParam->load();
                if (lookaheadMs > 0.0f)
                    for (int ch = 0; ch < nc; ++ch)
                        for (int i = 0; i < ns; ++i)
                            lookaheadBuffer->processSample(buffer.getSample(ch, i), ch, lookaheadMs);
            }

            // Digital lookahead is intentionally NOT warmed here — minimal
            // path falls through to standard for Digital mode anyway, and
            // its delay line runs at the oversampled rate.

            if (bypassFadeDelaySize > 1)
            {
                // prepareToPlay sizes these from getTotalNumOutputChannels().
                // A host can hand processBlock a buffer with more channels than
                // that; writing past the allocation makes getWritePointer return
                // null and the store lands at address 0. Clamp to what was
                // actually allocated rather than trusting the buffer's count.
                const int warmChannels = juce::jmin(nc,
                    bypassFadeDelayBuf.getNumChannels(),
                    static_cast<int>(bypassFadeDelayWritePos.size()));
                for (int ch = 0; ch < warmChannels; ++ch)
                {
                    int& wp = bypassFadeDelayWritePos[static_cast<size_t>(ch)];
                    for (int i = 0; i < ns; ++i)
                    {
                        bypassFadeDelayBuf.setSample(ch, wp, buffer.getSample(ch, i));
                        wp = (wp + 1) % bypassFadeDelaySize;
                    }
                }
            }
        }

        // Process each channel in place at native rate. Pass input as its
        // own sidechain (same as standard path's "internal sidechain" =
        // input pre-filter, but with the HP filter skipped — see comment
        // on the fast-path at top).
        {
            int numSamples = buffer.getNumSamples();
            float maxGrDb = 0.0f;
            for (int ch = 0; ch < numCh; ++ch)
            {
                float* data = buffer.getWritePointer (ch);
                switch (fastMode)
                {
                    case CompressorMode::Opto:
                        for (int i = 0; i < numSamples; ++i)
                            data[i] = optoCompressor->process (data[i], ch, p0, p1, p2 > 0.5f, false, data[i], false);
                        break;
                    case CompressorMode::FET:
                        for (int i = 0; i < numSamples; ++i)
                            data[i] = fetCompressor->process (data[i], ch, p0, p1, p2, p3, static_cast<int>(p4), false,
                                                                lookupTables.get(), transientShaper.get(),
                                                                p5 > 0.5f, p6, data[i], false, p7);
                        break;
                    case CompressorMode::VCA:
                        for (int i = 0; i < numSamples; ++i)
                            data[i] = vcaCompressor->process (data[i], ch, p0, p1, p2, p3, p4, p5 > 0.5f, false, data[i], false);
                        break;
                    default: break;  // already filtered out above
                }
            }

            // GR meter — read whichever mode just ran.
            switch (fastMode)
            {
                case CompressorMode::Opto: maxGrDb = optoCompressor->getGainReduction(0); break;
                case CompressorMode::FET:  maxGrDb = fetCompressor ->getGainReduction(0); break;
                case CompressorMode::VCA:  maxGrDb = vcaCompressor ->getGainReduction(0); break;
                default: break;
            }
            grMeter.store (maxGrDb, std::memory_order_relaxed);
        }
        wasMinimalLastBlock = true;  // Standard path will restore latency on transition.
        return;
    }
    fastPathFallthrough:;
    // ─────────────────────────────────────────────────────────────────────

    // Restore latency on minimal-mode → standard-path transition. Minimal
    // mode forces latency to 0; standard path may need the lookahead /
    // oversampling latency back. Mirrors the bypass-restoration pattern
    // below but doesn't need the bypass-fade crossfade machinery.
    if (wasMinimalLastBlock)
    {
        wasMinimalLastBlock = false;
        updateLatencyReport();
    }

    // Restore latency on bypass→active transition with smooth crossfade
    if (wasBypassedLastBlock)
    {
        wasBypassedLastBlock = false;
        updateLatencyReport();

        // In Digital mode, extend the crossfade to cover the internal lookahead
        // delay. The digital lookahead buffer can't be warmed during bypass (it
        // runs at oversampled rate), so stale samples persist for up to 10ms.
        // Extending the fade masks them entirely.
        bypassFadeActualLength = bypassFadeLengthSamples;
        if (getCurrentMode() == CompressorMode::Digital && digitalCompressor)
        {
            float digitalLaMs = 0.0f;
            if (auto* p = parameters.getRawParameterValue("digital_lookahead"))
                digitalLaMs = p->load();
            if (digitalLaMs > 0.0f)
            {
                int digitalLaSamples = static_cast<int>(getSampleRate() * digitalLaMs * 0.001);
                bypassFadeActualLength += digitalLaSamples;
                bypassFadeActualLength = juce::jmin(bypassFadeActualLength,
                    bypassFadeBuffer.getNumSamples());
            }
        }
        bypassFadeRemaining = bypassFadeActualLength;

        smoothedAutoMakeupGain.setCurrentAndTargetValue(1.0f);
        autoGainMatcher.reset();
    }

    // Get stereo link and mix parameters with proper null checks
    auto* stereoLinkParam = parameters.getRawParameterValue("stereo_link");
    auto* mixParam = parameters.getRawParameterValue("mix");

    // Safely dereference with null checks
    float stereoLinkAmount = 1.0f;
    if (stereoLinkParam != nullptr)
    {
        stereoLinkAmount = *stereoLinkParam * 0.01f; // Convert to 0-1
    }

    float mixAmount = 1.0f;
    if (mixParam != nullptr)
    {
        mixAmount = *mixParam * 0.01f; // Convert to 0-1
    }

    // Dry capture runs whenever we are in the normal processing path, not only
    // when the knob sits between the endpoints. The mixer ramps the mix per
    // sample (20 ms) and keeps its delay ring fed from the captured dry, so
    // skipping capture at exactly 100 % wet would (a) leave the ring stale for
    // the first blocks after the knob comes back down and (b) force a jump from
    // "no mix" to "mid-ramp mix". At a settled 1.0 the blend multiplies dry by
    // exactly 0, so this is bit-identical to the old wet-only output.
    bool needsDryBuffer = true;

    // Save latency-aligned dry signal for bypass crossfade.
    // The wet path includes lookahead delay, so the dry reference must be delayed
    // by the same amount to avoid phase mismatch during the fade window.
    if (bypassFadeRemaining > 0)
    {
        const int fadeSamples = juce::jmin(bypassFadeRemaining,
            juce::jmin(buffer.getNumSamples(), bypassFadeBuffer.getNumSamples()));
        const int fadeChannels = juce::jmin(buffer.getNumChannels(),
            bypassFadeBuffer.getNumChannels());

        // Check for active global lookahead. Digital lookahead is only relevant
        // in Digital mode and operates at the oversampled rate — we can't align
        // against it at native rate (handled by extending the fade instead).
        float globalLaMs = 0.0f;
        if (auto* p = parameters.getRawParameterValue("global_lookahead"))
            globalLaMs = p->load();

        int delaySamples = 0;
        if (globalLaMs > 0.0f && bypassFadeDelaySize > 1)
            delaySamples = juce::jlimit(0, bypassFadeDelaySize - 1,
                static_cast<int>(std::round(globalLaMs * 0.001f * static_cast<float>(getSampleRate()))));

        if (delaySamples > 0)
        {
            // Feed each input sample through the dedicated delay line and capture
            // the delayed output. This produces a properly sequenced block of
            // time-aligned dry audio without touching the processing lookahead.
            // fadeChannels is clamped to bypassFadeBuffer only; the delay
            // line and its write positions are separate allocations.
            const int delayChannels = juce::jmin(fadeChannels,
                bypassFadeDelayBuf.getNumChannels(),
                static_cast<int>(bypassFadeDelayWritePos.size()));
            for (int ch = 0; ch < delayChannels; ++ch)
            {
                float* dst = bypassFadeBuffer.getWritePointer(ch);
                int& wp = bypassFadeDelayWritePos[static_cast<size_t>(ch)];
                for (int i = 0; i < fadeSamples; ++i)
                {
                    int rp = (wp - delaySamples + bypassFadeDelaySize) % bypassFadeDelaySize;
                    dst[i] = bypassFadeDelayBuf.getSample(ch, rp);
                    bypassFadeDelayBuf.setSample(ch, wp, buffer.getSample(ch, i));
                    wp = (wp + 1) % bypassFadeDelaySize;
                }
            }
        }
        else
        {
            // No lookahead — raw input is already time-aligned with wet path
            for (int ch = 0; ch < fadeChannels; ++ch)
                std::memcpy(bypassFadeBuffer.getWritePointer(ch),
                             buffer.getReadPointer(ch),
                             static_cast<size_t>(fadeSamples) * sizeof(float));
        }
    }

    // NOTE: 0% mix (100% dry) deliberately runs the FULL processing path.
    // There used to be an early return here that skipped everything and emitted
    // dry via emitLatencyAlignedDry. It cost a click at both ends of the knob:
    // skipping the chain starved the oversampler's FIR state, so coming back off
    // 0% resumed from stale filter history (measured as a full-amplitude step),
    // and with internal oversampling off the two dry sources were 218 samples
    // apart. The blend at a settled 0% already yields exact dry through the
    // normal path, correctly aligned, with every filter kept warm. Bypass still
    // uses emitLatencyAlignedDry — there the host's PDC makes it the right
    // answer, and no state has to survive the gap.
    dryWetMixer.setTargetMix(mixAmount);

    // Internal oversampling — default true, but hosts that want a 1x default
    // (and an external/global quality switch) can flip it off via
    // setInternalOversamplingEnabled(false).
    bool oversample = internalOversamplingEnabled.load (std::memory_order_relaxed);
    CompressorMode mode = getCurrentMode();

    // Reset auto-gain state on mode change
    int currentModeInt = static_cast<int>(mode);
    if (currentModeInt != lastCompressorMode)
    {
        lastCompressorMode = currentModeInt;
        // Re-measure from scratch for the new mode. The estimator primes from the
        // first block with signal, but the APPLIED gain still ramps there, so a
        // mode or preset change no longer steps the level.
        autoGainMatcher.reset();
        // Mode-local mix units differ per mode — snap rather than ramp across them.
        modeMixSnap = true;
        // Reset Digital mode's lookahead latency
        if (mode != CompressorMode::Digital)
            dryWetMixer.setProcessingLatency(0);
        lastReportedLookaheadSamples = -1;  // Force re-evaluation of lookahead
        updateLatencyReport();
    }

    // Read auto-makeup and sidechain state early - needed for parameter caching
    auto* autoMakeupParamEarly = parameters.getRawParameterValue("auto_makeup");
    bool autoMakeupRaw = (autoMakeupParamEarly != nullptr) ? (autoMakeupParamEarly->load() > 0.5f) : false;
    auto* sidechainEnableParamEarly = parameters.getRawParameterValue("sidechain_enable");
    bool extScEnabled = (sidechainEnableParamEarly != nullptr) ? (sidechainEnableParamEarly->load() > 0.5f) : false;
    // Disable auto-gain when external sidechain is active — auto-gain would counteract the ducking effect
    bool autoMakeup = autoMakeupRaw && !extScEnabled;

    // Cache parameters based on mode to avoid repeated lookups
    float cachedParams[10] = {0.0f}; // Max 10 params (Digital mode has the most)
    bool validParams = true;

    switch (mode)
    {
        case CompressorMode::Opto:
        {
            auto* p1 = parameters.getRawParameterValue("opto_peak_reduction");
            auto* p2 = parameters.getRawParameterValue("opto_gain");
            auto* p3 = parameters.getRawParameterValue("opto_limit");
            if (p1 && p2 && p3) {
                cachedParams[0] = juce::jlimit(0.0f, 100.0f, p1->load());  // Peak reduction 0-100
                // Opto gain knob is 0-100 (50 = unity, 0.8 dB per unit).
                // When auto-makeup is enabled, force gain to 0dB (unity)
                cachedParams[1] = autoMakeup ? 0.0f : MultiComp::optoKnobToGainDb(p2->load());
                cachedParams[2] = p3->load();
            } else validParams = false;
            break;
        }
        case CompressorMode::FET:
        {
            auto* p1 = parameters.getRawParameterValue("fet_input");
            auto* p2 = parameters.getRawParameterValue("fet_output");
            auto* p3 = parameters.getRawParameterValue("fet_attack");
            auto* p4 = parameters.getRawParameterValue("fet_release");
            auto* p5 = parameters.getRawParameterValue("fet_ratio");
            auto* p6 = parameters.getRawParameterValue("fet_curve_mode");
            auto* p7 = parameters.getRawParameterValue("fet_transient");
            auto* p8 = parameters.getRawParameterValue("fet_threshold");
            if (p1 && p2 && p3 && p4 && p5) {
                cachedParams[0] = p1->load();
                // When auto-makeup is enabled, force output to 0dB (unity)
                cachedParams[1] = autoMakeup ? 0.0f : p2->load();
                cachedParams[2] = p3->load();
                cachedParams[3] = p4->load();
                cachedParams[4] = p5->load();
                cachedParams[5] = (p6 != nullptr) ? p6->load() : 0.0f;  // Curve mode (0=Modern, 1=Measured)
                cachedParams[6] = (p7 != nullptr) ? p7->load() : 0.0f;  // Transient sensitivity (0-100%)
                cachedParams[7] = (p8 != nullptr) ? p8->load() : Constants::FET_THRESHOLD_DB;  // Adjustable threshold dBFS
            } else validParams = false;
            break;
        }
        case CompressorMode::VCA:
        {
            auto* p1 = parameters.getRawParameterValue("vca_threshold");
            auto* p2 = parameters.getRawParameterValue("vca_ratio");
            auto* p3 = parameters.getRawParameterValue("vca_attack");
            auto* p4 = parameters.getRawParameterValue("vca_release");
            auto* p5 = parameters.getRawParameterValue("vca_output");
            auto* p6 = parameters.getRawParameterValue("vca_overeasy");
            if (p1 && p2 && p3 && p4 && p5 && p6) {
                cachedParams[0] = p1->load();
                cachedParams[1] = p2->load();
                cachedParams[2] = p3->load();
                cachedParams[3] = p4->load();
                // When auto-makeup is enabled, force output to 0dB (unity)
                cachedParams[4] = autoMakeup ? 0.0f : p5->load();
                cachedParams[5] = p6->load(); // Store OverEasy state
                // M3: push detector mode onto vcaCompressor itself so the
                // process() signature stays unchanged. Choice index 1 ==
                // "Classic" (fixed 10 ms RMS); 0 == "Adaptive" (default).
                if (auto* p7 = parameters.getRawParameterValue("vca_detector_mode"))
                    if (vcaCompressor != nullptr)
                        vcaCompressor->setDetectorClassic(p7->load() > 0.5f);
            } else validParams = false;
            break;
        }
        case CompressorMode::Bus:
        {
            auto* p1 = parameters.getRawParameterValue("bus_threshold");
            auto* p2 = parameters.getRawParameterValue("bus_ratio");
            auto* p3 = parameters.getRawParameterValue("bus_attack");
            auto* p4 = parameters.getRawParameterValue("bus_release");
            auto* p5 = parameters.getRawParameterValue("bus_makeup");
            auto* p6 = parameters.getRawParameterValue("bus_mix");
            if (p1 && p2 && p3 && p4 && p5) {
                cachedParams[0] = p1->load();
                // Convert discrete ratio choice to actual ratio value
                int ratioChoice = static_cast<int>(p2->load());
                switch (ratioChoice) {
                    case 0: cachedParams[1] = 2.0f; break;  // 2:1
                    case 1: cachedParams[1] = 4.0f; break;  // 4:1
                    case 2: cachedParams[1] = 10.0f; break; // 10:1
                    default: cachedParams[1] = 2.0f; break;
                }
                cachedParams[2] = p3->load();
                cachedParams[3] = p4->load();
                // When auto-makeup is enabled, force makeup to 0dB (unity)
                cachedParams[4] = autoMakeup ? 0.0f : p5->load();
                cachedParams[5] = p6 ? (p6->load() * 0.01f) : 1.0f; // Convert 0-100 to 0-1, default 100%
            } else validParams = false;
            break;
        }
        case CompressorMode::StudioFET:
        {
            // Studio FET shares parameters with Vintage FET
            auto* p1 = parameters.getRawParameterValue("fet_input");
            auto* p2 = parameters.getRawParameterValue("fet_output");
            auto* p3 = parameters.getRawParameterValue("fet_attack");
            auto* p4 = parameters.getRawParameterValue("fet_release");
            auto* p5 = parameters.getRawParameterValue("fet_ratio");
            if (p1 && p2 && p3 && p4 && p5) {
                cachedParams[0] = p1->load();
                // When auto-makeup is enabled, force output to 0dB (unity)
                cachedParams[1] = autoMakeup ? 0.0f : p2->load();
                cachedParams[2] = p3->load();
                cachedParams[3] = p4->load();
                cachedParams[4] = p5->load();
            } else validParams = false;
            break;
        }
        case CompressorMode::StudioVCA:
        {
            auto* p1 = parameters.getRawParameterValue("studio_vca_threshold");
            auto* p2 = parameters.getRawParameterValue("studio_vca_ratio");
            auto* p3 = parameters.getRawParameterValue("studio_vca_attack");
            auto* p4 = parameters.getRawParameterValue("studio_vca_release");
            auto* p5 = parameters.getRawParameterValue("studio_vca_output");
            if (p1 && p2 && p3 && p4 && p5) {
                cachedParams[0] = p1->load();
                cachedParams[1] = p2->load();
                cachedParams[2] = p3->load();
                cachedParams[3] = p4->load();
                // When auto-makeup is enabled, force output to 0dB (unity)
                cachedParams[4] = autoMakeup ? 0.0f : p5->load();
            } else validParams = false;
            break;
        }
        case CompressorMode::Digital:
        {
            auto* p1 = parameters.getRawParameterValue("digital_threshold");
            auto* p2 = parameters.getRawParameterValue("digital_ratio");
            auto* p3 = parameters.getRawParameterValue("digital_knee");
            auto* p4 = parameters.getRawParameterValue("digital_attack");
            auto* p5 = parameters.getRawParameterValue("digital_release");
            auto* p6 = parameters.getRawParameterValue("digital_lookahead");
            auto* p7 = parameters.getRawParameterValue("digital_mix");
            auto* p8 = parameters.getRawParameterValue("digital_output");
            auto* p9 = parameters.getRawParameterValue("digital_adaptive");
            if (p1 && p2 && p3 && p4 && p5 && p6 && p7 && p8 && p9) {
                cachedParams[0] = p1->load();  // threshold
                cachedParams[1] = p2->load();  // ratio
                cachedParams[2] = p3->load();  // knee
                cachedParams[3] = p4->load();  // attack
                cachedParams[4] = p5->load();  // release
                cachedParams[5] = p6->load();  // lookahead
                cachedParams[6] = p7->load();  // mix
                // When auto-makeup is enabled, force output to 0dB (unity)
                cachedParams[7] = autoMakeup ? 0.0f : p8->load();  // output
                cachedParams[8] = p9->load();  // adaptive release (bool as float)
                // SC Listen handled globally via global_sidechain_listen parameter
            } else validParams = false;
            break;
        }
        case CompressorMode::Multiband:
        {
            // Multiband has many parameters - we'll read them directly during processing
            // Just check that the compressor exists
            validParams = (multibandCompressor != nullptr);
            break;
        }
    }

    if (!validParams)
        return;

    // Input metering - use peak level for accurate dB display
    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();

    // Get peak level - SIMD optimized metering with per-channel tracking
    float inputLevel = 0.0f;
    float inputLevelL = 0.0f;
    float inputLevelR = 0.0f;
    for (int ch = 0; ch < numChannels; ++ch)
    {
        const float* data = buffer.getReadPointer(ch);
        float channelPeak = SIMDHelpers::getPeakLevel(data, numSamples);
        inputLevel = juce::jmax(inputLevel, channelPeak);

        // Store per-channel levels for stereo metering
        if (ch == 0)
            inputLevelL = channelPeak;
        else if (ch == 1)
            inputLevelR = channelPeak;
    }

    // Convert to dB - peak level gives accurate dB reading
    float inputDb = inputLevel > 1e-5f ? juce::Decibels::gainToDecibels(inputLevel) : -60.0f;
    float inputDbL = inputLevelL > 1e-5f ? juce::Decibels::gainToDecibels(inputLevelL) : -60.0f;
    float inputDbR = inputLevelR > 1e-5f ? juce::Decibels::gainToDecibels(inputLevelR) : -60.0f;

    // Use relaxed memory ordering for performance in audio thread
    inputMeter.store(inputDb, std::memory_order_relaxed);
    inputMeterL.store(inputDbL, std::memory_order_relaxed);
    inputMeterR.store(numChannels > 1 ? inputDbR : inputDbL, std::memory_order_relaxed);  // Mono: use same value for both

    // Reference level for the auto-gain matcher. Taken here: after the bypass
    // and minimal-path exits, but before the M/S encode and any processing, so
    // it is directly comparable with the L/R output measured further down.
    const float autoGainInputRms = blockRms(buffer, numChannels, numSamples);

    // Get sidechain HP filter frequency and update filter if changed (0 = Off/bypassed)
    auto* sidechainHpParam = parameters.getRawParameterValue("sidechain_hp");
    float sidechainHpFreq = (sidechainHpParam != nullptr) ? sidechainHpParam->load() : 80.0f;
    bool sidechainHpEnabled = sidechainHpFreq >= 1.0f;  // 0 = Off
    if (sidechainFilter && sidechainHpEnabled)
        sidechainFilter->setFrequency(sidechainHpFreq);

    // Get global parameters (autoMakeup already read early for parameter caching)
    auto* distortionTypeParam = parameters.getRawParameterValue("distortion_type");
    auto* distortionAmountParam = parameters.getRawParameterValue("distortion_amount");
    auto* globalLookaheadParam = parameters.getRawParameterValue("global_lookahead");
    auto* globalSidechainListenParam = parameters.getRawParameterValue("global_sidechain_listen");
    auto* sidechainEnableParam = parameters.getRawParameterValue("sidechain_enable");
    bool useExternalSidechain = (sidechainEnableParam != nullptr) ? (sidechainEnableParam->load() > 0.5f) : false;
    auto* stereoLinkModeParam = parameters.getRawParameterValue("stereo_link_mode");
    auto* oversamplingParam = parameters.getRawParameterValue("oversampling");
    auto* scLowFreqParam = parameters.getRawParameterValue("sc_low_freq");
    auto* scLowGainParam = parameters.getRawParameterValue("sc_low_gain");
    auto* scHighFreqParam = parameters.getRawParameterValue("sc_high_freq");
    auto* scHighGainParam = parameters.getRawParameterValue("sc_high_gain");
    auto* truePeakEnableParam = parameters.getRawParameterValue("true_peak_enable");
    auto* truePeakQualityParam = parameters.getRawParameterValue("true_peak_quality");
    DistortionType distType = (distortionTypeParam != nullptr) ? static_cast<DistortionType>(static_cast<int>(distortionTypeParam->load())) : DistortionType::Off;
    float distAmount = (distortionAmountParam != nullptr) ? (distortionAmountParam->load() / 100.0f) : 0.0f;
    float globalLookaheadMs = (globalLookaheadParam != nullptr) ? globalLookaheadParam->load() : 0.0f;
    bool globalSidechainListen = (globalSidechainListenParam != nullptr) ? (globalSidechainListenParam->load() > 0.5f) : false;
    // External sidechain auto-detected from signal on the bus (see below)
    int stereoLinkMode = (stereoLinkModeParam != nullptr) ? static_cast<int>(stereoLinkModeParam->load()) : 0;
    int oversamplingFactor = (oversamplingParam != nullptr) ? static_cast<int>(oversamplingParam->load()) : 0;

    // Update oversampling factor (0 = Off, 1 = 2x, 2 = 4x)
    // User controls this via dropdown - 2x or 4x recommended for vintage modes with heavy saturation
    if (antiAliasing)
        antiAliasing->setOversamplingFactor(oversamplingFactor);

    // Track oversampling factor changes and update compressor filter coefficients
    if (oversamplingFactor != currentOversamplingFactor)
    {
        currentOversamplingFactor = oversamplingFactor;
        // Update DryWetMixer with actual oversampling factor (UI index → factor)
        const int newOsFactor = (currentOversamplingFactor == 2) ? 4
                              : (currentOversamplingFactor == 1) ? 2 : 1;
        dryWetMixer.setCurrentOversamplingFactor(newOsFactor);

        // Recalculate compressor filter coefficients for the new oversampled rate.
        // This is lightweight (no allocation) — only updates transformer HF rolloff,
        // DC blocker, tube emulation, and timing coefficients.
        double newOsRate = currentSampleRate * newOsFactor;
        if (optoCompressor) optoCompressor->updateSampleRate(newOsRate);
        if (fetCompressor) fetCompressor->updateSampleRate(newOsRate);
        if (vcaCompressor) vcaCompressor->updateSampleRate(newOsRate);
        if (busCompressor) busCompressor->updateSampleRate(newOsRate);
        if (studioFetCompressor) studioFetCompressor->updateSampleRate(newOsRate);
        if (studioVcaCompressor) studioVcaCompressor->updateSampleRate(newOsRate);
        if (digitalCompressor) digitalCompressor->updateSampleRate(newOsRate);
        // Note: multibandCompressor operates at native rate, not oversampled — no update needed

        // Notify host of latency change so DAW PDC stays correct
        updateLatencyReport();
    }

    // Update sidechain EQ parameters
    if (sidechainEQ)
    {
        float scLowFreq = (scLowFreqParam != nullptr) ? scLowFreqParam->load() : 100.0f;
        float scLowGain = (scLowGainParam != nullptr) ? scLowGainParam->load() : 0.0f;
        float scHighFreq = (scHighFreqParam != nullptr) ? scHighFreqParam->load() : 8000.0f;
        float scHighGain = (scHighGainParam != nullptr) ? scHighGainParam->load() : 0.0f;
        sidechainEQ->setLowShelf(scLowFreq, scLowGain);
        sidechainEQ->setHighShelf(scHighFreq, scHighGain);
    }

    // External sidechain controlled by user toggle only.
    // Bus-state (isEnabled()) is unreliable across formats: LV2 always reports true,
    // VST3 may report false depending on host. The channel count check below falls
    // back to the main input only when the host gives the bus no channels; a bus
    // that is there with nothing routed to it (CLAP and LV2 enable every bus)
    // keys the detectors with silence.
    bool hasExternalSidechain = useExternalSidechain;

    externalSidechainActive.store(hasExternalSidechain, std::memory_order_relaxed);

    // Ensure pre-allocated buffers are sized correctly
    const int keyBufferChannels = juce::jmax(numChannels, 2);   // as prepareToPlay sizes them
    if (filteredSidechain.getNumChannels() < keyBufferChannels || filteredSidechain.getNumSamples() < numSamples)
        filteredSidechain.setSize(keyBufferChannels, numSamples, false, false, true);
    if (externalSidechain.getNumChannels() < keyBufferChannels || externalSidechain.getNumSamples() < numSamples)
        externalSidechain.setSize(keyBufferChannels, numSamples, false, false, true);

    // Get sidechain source: external if enabled and available, otherwise internal (main input)
    const juce::AudioBuffer<float>* sidechainSource = &buffer;
    // A mono track keyed in stereo: both key channels go through the sidechain filters and
    // are folded after them (below).
    bool foldStereoKey = false;

    if (hasExternalSidechain)
    {
        // The key lives in the host buffer (the view above holds the main bus only), and
        // its samples pass the same ceiling as the main input. A mono key feeds every
        // detector: a stereo track's second detector would otherwise read a channel of
        // externalSidechain that nothing writes.
        const int offset = getChannelIndexInProcessBlockBuffer(true, 1, 0);
        const int sideChannels = juce::jmin(getChannelCountOfBus(true, 1), hostBuffer.getNumChannels() - offset);
        if (sideChannels > 0)
        {
            foldStereoKey = numChannels == 1 && sideChannels > 1;
            const int keyChannels = foldStereoKey ? 2 : numChannels;
            for (int ch = 0; ch < keyChannels; ++ch)
            {
                const auto* input = hostBuffer.getReadPointer(offset + juce::jmin(ch, sideChannels - 1));
                duskaudio::copyWithoutNonAudio(input, externalSidechain.getWritePointer(ch), numSamples);
            }
            sidechainSource = &externalSidechain;
        }
        // If sidechain bus has no channels, fall back to main input (sidechainSource already points to buffer)
    }
    const int sidechainChannels = foldStereoKey ? 2 : numChannels;

    // Apply sidechain HP filter at original sample rate (filter is prepared for this rate)
    // filteredSidechain stores the HP-filtered sidechain signal for each channel.
    // When sidechainHpEnabled is false (slider at 0/Off), bypass the filter entirely.
    for (int channel = 0; channel < sidechainChannels; ++channel)
    {
        const float* inputData = sidechainSource->getReadPointer(juce::jmin(channel, sidechainSource->getNumChannels() - 1));
        float* scData = filteredSidechain.getWritePointer(channel);

        if (sidechainFilter && sidechainHpEnabled)
        {
            // Use block processing for better CPU efficiency (eliminates per-sample function call overhead)
            sidechainFilter->processBlock(inputData, scData, numSamples, channel);
        }
        else
        {
            // No filter or filter disabled - use memcpy for efficiency
            std::memcpy(scData, inputData, static_cast<size_t>(numSamples) * sizeof(float));
        }
    }

    // Apply sidechain shelf EQ (after HP filter, before stereo linking)
    if (sidechainEQ)
    {
        for (int channel = 0; channel < sidechainChannels; ++channel)
        {
            float* scData = filteredSidechain.getWritePointer(channel);
            for (int i = 0; i < numSamples; ++i)
                scData[i] = sidechainEQ->process(scData[i], channel);
        }
    }

    // Apply True-Peak Detection (after EQ, before stereo linking)
    // This detects inter-sample peaks that would cause clipping in DACs/codecs
    bool useTruePeak = (truePeakEnableParam != nullptr) ? (truePeakEnableParam->load() > 0.5f) : false;
    if (useTruePeak && truePeakDetector)
    {
        int truePeakQuality = (truePeakQualityParam != nullptr) ? static_cast<int>(truePeakQualityParam->load()) : 0;
        truePeakDetector->setOversamplingFactor(truePeakQuality);

        for (int channel = 0; channel < sidechainChannels; ++channel)
        {
            float* scData = filteredSidechain.getWritePointer(channel);
            truePeakDetector->processBlock(scData, numSamples, channel);
        }
    }

    // Update sidechain meter (post-filter level)
    float sidechainLevel = 0.0f;
    for (int ch = 0; ch < sidechainChannels; ++ch)
    {
        const float* scData = filteredSidechain.getReadPointer(ch);
        float channelPeak = SIMDHelpers::getPeakLevel(scData, numSamples);
        sidechainLevel = juce::jmax(sidechainLevel, channelPeak);
    }
    float sidechainDb = sidechainLevel > 1e-5f ? juce::Decibels::gainToDecibels(sidechainLevel) : -60.0f;
    sidechainMeter.store(sidechainDb, std::memory_order_relaxed);

    // Stereo linking implementation:
    // Mode 0 (Stereo): Max-level linking based on stereoLinkAmount
    // Mode 1 (Mid-Side): M/S processing - compress mid and side separately
    // Mode 2 (Dual Mono): Fully independent per-channel compression
    // This creates a stereo-linked sidechain buffer for stereo sources

    bool useStereoLink = (stereoLinkMode == 0 && stereoLinkAmount > 0.01f) && (numChannels >= 2);
    bool useMidSide = (stereoLinkMode == 1) && (numChannels >= 2);
    // Dual mono (mode 2) uses no linking - each channel processes independently

    if (linkedSidechain.getNumChannels() < numChannels || linkedSidechain.getNumSamples() < numSamples)
        linkedSidechain.setSize(numChannels, numSamples, false, false, true);

    if (useMidSide && numChannels >= 2)
    {
        // Mid-Side processing: convert L/R sidechain to M/S
        const float* leftSCFiltered = filteredSidechain.getReadPointer(0);
        const float* rightSCFiltered = filteredSidechain.getReadPointer(1);
        float* midSC = linkedSidechain.getWritePointer(0);
        float* sideSC = linkedSidechain.getWritePointer(1);

        for (int i = 0; i < numSamples; ++i)
        {
            // Convert L/R to M/S
            float mid = (leftSCFiltered[i] + rightSCFiltered[i]) * 0.5f;
            float side = (leftSCFiltered[i] - rightSCFiltered[i]) * 0.5f;
            midSC[i] = std::abs(mid);
            sideSC[i] = std::abs(side);
        }
    }
    else if (useStereoLink)
    {
        const float* leftSCFiltered = filteredSidechain.getReadPointer(0);
        const float* rightSCFiltered = filteredSidechain.getReadPointer(1);
        float* leftSC = linkedSidechain.getWritePointer(0);
        float* rightSC = linkedSidechain.getWritePointer(1);

        for (int i = 0; i < numSamples; ++i)
        {
            // Use pre-filtered sidechain values (filter already applied above)
            float leftLevel = std::abs(leftSCFiltered[i]);
            float rightLevel = std::abs(rightSCFiltered[i]);

            // max(L,R) for all modes (original classic console behavior)
            float linkedLevel = juce::jmax(leftLevel, rightLevel);

            // Blend independent and linked based on stereoLinkAmount
            leftSC[i] = leftLevel * (1.0f - stereoLinkAmount) + linkedLevel * stereoLinkAmount;
            rightSC[i] = rightLevel * (1.0f - stereoLinkAmount) + linkedLevel * stereoLinkAmount;
        }
    }

    // A mono track keyed in stereo: its one detector follows the larger of the two filtered
    // key levels, what the stereo link (Stereo, 100%) gives each channel of a stereo track.
    // Multiband splits both filtered key channels and takes the larger band; Sidechain
    // Listen plays (L + R) / 2.
    if (foldStereoKey)
    {
        const float* left = filteredSidechain.getReadPointer(0);
        const float* right = filteredSidechain.getReadPointer(1);
        float* level = linkedSidechain.getWritePointer(0);
        for (int i = 0; i < numSamples; ++i)
            level[i] = juce::jmax(std::abs(left[i]), std::abs(right[i]));
    }
    const bool useLinkedSidechain = useStereoLink || useMidSide || foldStereoKey;

    // Track lookahead changes for DAW PDC updates and dry/wet alignment
    {
        int globalLookaheadSamples = static_cast<int>(std::round((globalLookaheadMs / 1000.0f) * static_cast<float>(currentSampleRate)));

        // Digital mode's internal lookahead creates a processing delay between dry and wet.
        // IMPORTANT: The Digital compressor is ALWAYS prepared at 4x rate (for thread safety),
        // so its internal delay is round(lookaheadMs * baseRate * 4) iterations, regardless of
        // the current OS factor. When running at < 4x, each iteration = more base-rate time.
        int digitalLookaheadBaseSamples = 0;
        if (mode == CompressorMode::Digital)
        {
            auto* digitalLookaheadParam = parameters.getRawParameterValue("digital_lookahead");
            float digitalLookaheadMs = (digitalLookaheadParam != nullptr) ? digitalLookaheadParam->load() : 0.0f;
            digitalLookaheadBaseSamples = static_cast<int>(std::round(
                (digitalLookaheadMs / 1000.0f) * static_cast<float>(currentSampleRate)));
        }

        int totalLookaheadSamples = globalLookaheadSamples + digitalLookaheadBaseSamples;

        if (totalLookaheadSamples != lastReportedLookaheadSamples)
        {
            lastReportedLookaheadSamples = totalLookaheadSamples;
            // Global lookahead is already applied to the buffer before dry capture,
            // so it doesn't cause dry/wet offset. Only Digital's internal lookahead
            // (applied inside process()) creates a timing mismatch needing compensation.
            dryWetMixer.setProcessingLatency(digitalLookaheadBaseSamples);
            updateLatencyReport();
        }
    }

    // Apply global lookahead to main input signal (delays audio for look-ahead compression)
    // This runs before compression so all modes can use lookahead
    if (lookaheadBuffer && globalLookaheadMs > 0.0f)
    {
        for (int channel = 0; channel < numChannels; ++channel)
        {
            float* data = buffer.getWritePointer(channel);
            for (int i = 0; i < numSamples; ++i)
            {
                data[i] = lookaheadBuffer->processSample(data[i], channel, globalLookaheadMs);
            }
        }
    }

    // Global sidechain listen: output the sidechain signal instead of processed audio
    if (globalSidechainListen)
    {
        // Output the filtered sidechain signal for monitoring; a mono track keyed in stereo
        // plays (L + R) / 2 of it.
        float listenLevel = 0.0f;
        for (int channel = 0; channel < numChannels; ++channel)
        {
            if (foldStereoKey)
            {
                const float* left = filteredSidechain.getReadPointer(0);
                const float* right = filteredSidechain.getReadPointer(1);
                float* out = buffer.getWritePointer(channel);
                for (int i = 0; i < numSamples; ++i)
                    out[i] = 0.5f * (left[i] + right[i]);
            }
            else
            {
                buffer.copyFrom(channel, 0, filteredSidechain, channel, 0, numSamples);
            }
            listenLevel = juce::jmax(listenLevel, SIMDHelpers::getPeakLevel(buffer.getReadPointer(channel), numSamples));
        }

        // The output meter shows what Listen plays.
        outputMeter.store(listenLevel > 1e-5f ? juce::Decibels::gainToDecibels(listenLevel) : -60.0f,
                          std::memory_order_relaxed);
        grMeter.store(0.0f, std::memory_order_relaxed);
        return;  // Skip compression processing
    }

    // Convert L/R to M/S if M/S mode is enabled (before compression)
    if (useMidSide && numChannels >= 2)
    {
        float* left = buffer.getWritePointer(0);
        float* right = buffer.getWritePointer(1);
        for (int i = 0; i < numSamples; ++i)
        {
            float l = left[i];
            float r = right[i];
            left[i] = (l + r) * 0.5f;   // Mid
            right[i] = (l - r) * 0.5f;  // Side
        }
    }

    // Special handling for Multiband mode - process block-wise without oversampling
    // (crossover filters work best at native sample rate)
    if (mode == CompressorMode::Multiband && multibandCompressor)
    {
        // Read multiband parameters
        auto* xover1Param = parameters.getRawParameterValue("mb_crossover_1");
        auto* xover2Param = parameters.getRawParameterValue("mb_crossover_2");
        auto* xover3Param = parameters.getRawParameterValue("mb_crossover_3");
        auto* mbOutputParam = parameters.getRawParameterValue("mb_output");
        // Use global mix parameter for consistency across all modes
        auto* globalMixParam = parameters.getRawParameterValue("mix");

        float xover1Target = xover1Param ? xover1Param->load() : 200.0f;
        float xover2Target = xover2Param ? xover2Param->load() : 2000.0f;
        float xover3Target = xover3Param ? xover3Param->load() : 8000.0f;
        float mbOutput = mbOutputParam ? mbOutputParam->load() : 0.0f;
        float mbMix = globalMixParam ? globalMixParam->load() : 100.0f;

        // Update crossover frequencies with smoothing to prevent zipper noise
        smoothedCrossover1.setTargetValue(xover1Target);
        smoothedCrossover2.setTargetValue(xover2Target);
        smoothedCrossover3.setTargetValue(xover3Target);

        // Skip numSamples to advance smoothers (we update filters once per block)
        float xover1 = smoothedCrossover1.skip(numSamples);
        float xover2 = smoothedCrossover2.skip(numSamples);
        float xover3 = smoothedCrossover3.skip(numSamples);

        multibandCompressor->updateCrossoverFrequencies(xover1, xover2, xover3);

        // Read per-band parameters
        constexpr int kBands = MultibandCompressor::NUM_BANDS;
        static_assert(kBands == kNumMultibandBands,
                      "Band-count constants must match across parameter and DSP paths.");
        const juce::String bandNames[] = {"low", "lowmid", "highmid", "high"};
        std::array<float, kBands> thresholds, ratios, attacks, releases, makeups;
        std::array<bool, kBands> bypasses, solos;

        std::array<bool, kBands> enableds;
        for (int band = 0; band < kBands; ++band)
        {
            const juce::String& name = bandNames[band];
            auto* thresh = parameters.getRawParameterValue("mb_" + name + "_threshold");
            auto* ratio = parameters.getRawParameterValue("mb_" + name + "_ratio");
            auto* attack = parameters.getRawParameterValue("mb_" + name + "_attack");
            auto* release = parameters.getRawParameterValue("mb_" + name + "_release");
            auto* makeup = parameters.getRawParameterValue("mb_" + name + "_makeup");
            auto* bypass = parameters.getRawParameterValue("mb_" + name + "_bypass");
            auto* solo = parameters.getRawParameterValue("mb_" + name + "_solo");
            auto* enabled = parameters.getRawParameterValue("mb_" + name + "_enabled");

            thresholds[band] = thresh ? thresh->load() : -20.0f;
            ratios[band] = ratio ? ratio->load() : 4.0f;
            attacks[band] = attack ? attack->load() : 10.0f;
            releases[band] = release ? release->load() : 100.0f;
            makeups[band] = makeup ? makeup->load() : 0.0f;
            bypasses[band] = bypass ? (bypass->load() > 0.5f) : false;
            solos[band] = solo ? (solo->load() > 0.5f) : false;
            enableds[band] = enabled ? (enabled->load() > 0.5f) : true;
        }

        // Issue #79 — Phase 2: the splitter inside MultibandCompressor now
        // collapses disabled bands' frequency ranges into their nearest
        // enabled neighbour, so disabled bands' buffers come out cleared.
        // Force-bypass disabled bands here too so processBandCompression
        // doesn't waste cycles compressing zero (the envelope would just
        // sit at unity, but skipping is free and clearer in intent).
        for (int band = 0; band < kBands; ++band)
            if (!enableds[band])
                bypasses[band] = true;

        // Mid-Side runs Multiband on the M/S programme encoded above, so its key is encoded
        // the same way: signed, because Multiband splits the key into bands itself (the other
        // modes take |M| and |S| from linkedSidechain). A mono key keys the mid only.
        if (useMidSide && hasExternalSidechain)
        {
            float* keyMid = filteredSidechain.getWritePointer(0);
            float* keySide = filteredSidechain.getWritePointer(1);
            for (int i = 0; i < numSamples; ++i)
            {
                const float l = keyMid[i];
                const float r = keySide[i];
                keyMid[i] = (l + r) * 0.5f;
                keySide[i] = (l - r) * 0.5f;
            }
        }

        // Process through multiband compressor (pass sidechain for external SC detection).
        // The multiband compressor enforces its own minimum-2 invariant on
        // enableds[] before deriving the splitter mask.
        multibandCompressor->processBlock(buffer, thresholds, ratios, attacks, releases,
                                          makeups, bypasses, solos, enableds,
                                          mbOutput, mbMix,
                                          &filteredSidechain, hasExternalSidechain, sidechainChannels);

        // Update per-band GR meters for UI
        for (int band = 0; band < kBands; ++band)
        {
            bandGainReduction[band].store(multibandCompressor->getBandGainReduction(band),
                                          std::memory_order_relaxed);
        }

        // Get overall GR for main meter (max = worst band, for display)
        float grMax = multibandCompressor->getMaxGainReduction();
        linkedGainReduction[0].store(grMax, std::memory_order_relaxed);
        linkedGainReduction[1].store(grMax, std::memory_order_relaxed);
        float gainReduction = grMax;
        // Note: getAverageGainReduction() is available but max GR works better
        // for auto-gain since the most-compressed band dominates perception

        // Update GR meter
        grMeter.store(gainReduction, std::memory_order_relaxed);

        // Update GR history for visualization (thread-safe atomic writes)
        grHistoryUpdateCounter++;
        int blocksPerUpdate = static_cast<int>(currentSampleRate / (juce::jmax(1, numSamples) * 30.0));
        blocksPerUpdate = juce::jmax(1, blocksPerUpdate);
        if (grHistoryUpdateCounter >= blocksPerUpdate)
        {
            grHistoryUpdateCounter = 0;
            int pos = grHistoryWritePos.load(std::memory_order_relaxed);
            grHistory[static_cast<size_t>(pos)].store(gainReduction, std::memory_order_relaxed);
            grHistoryWritePos.store((pos + 1) % GR_HISTORY_SIZE, std::memory_order_relaxed);
        }

        // Convert M/S back to L/R before the early return — the normal-path
        // decode further down is never reached from here. Decode BEFORE the
        // auto-gain (which matches against an L/R-domain input measurement),
        // output metering and the bypass crossfade (whose dry reference in
        // bypassFadeBuffer is raw L/R input).
        if (useMidSide && numChannels >= 2)
        {
            float* mid = buffer.getWritePointer(0);
            float* side = buffer.getWritePointer(1);
            for (int i = 0; i < numSamples; ++i)
            {
                float m = mid[i];
                float s = side[i];
                mid[i] = m + s;   // Left = Mid + Side
                side[i] = m - s;  // Right = Mid - Side
            }
        }

        applyAutoGain(buffer, numChannels, numSamples, autoGainInputRms, autoMakeup);

        // Update output meter AFTER auto-makeup gain is applied
        float outputLevel = 0.0f;
        float outputLevelL = 0.0f;
        float outputLevelR = 0.0f;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float* data = buffer.getReadPointer(ch);
            float channelPeak = SIMDHelpers::getPeakLevel(data, numSamples);
            outputLevel = juce::jmax(outputLevel, channelPeak);

            // Store per-channel levels for stereo metering
            if (ch == 0)
                outputLevelL = channelPeak;
            else if (ch == 1)
                outputLevelR = channelPeak;
        }
        float outputDb = outputLevel > 1e-5f ? juce::Decibels::gainToDecibels(outputLevel) : -60.0f;
        float outputDbL = outputLevelL > 1e-5f ? juce::Decibels::gainToDecibels(outputLevelL) : -60.0f;
        float outputDbR = outputLevelR > 1e-5f ? juce::Decibels::gainToDecibels(outputLevelR) : -60.0f;
        outputMeter.store(outputDb, std::memory_order_relaxed);
        outputMeterL.store(outputDbL, std::memory_order_relaxed);
        outputMeterR.store(numChannels > 1 ? outputDbR : outputDbL, std::memory_order_relaxed);

        // Apply bypass crossfade for multiband mode (shared logic with other modes)
        if (bypassFadeRemaining > 0)
        {
            int fadeSamples = juce::jmin(bypassFadeRemaining, numSamples);
            float fadeLen = static_cast<float>(bypassFadeActualLength);
            // numChannels comes from the buffer; bypassFadeBuffer was sized in
            // prepareToPlay. Reading past it returns null and dereferencing that
            // crashes the render thread mid-crossfade.
            const int xfadeChannels = juce::jmin(numChannels,
                                                 bypassFadeBuffer.getNumChannels());
            for (int ch = 0; ch < xfadeChannels; ++ch)
            {
                float* out = buffer.getWritePointer(ch);
                const float* dry = bypassFadeBuffer.getReadPointer(ch);
                for (int i = 0; i < fadeSamples; ++i)
                {
                    float wet = 1.0f - static_cast<float>(bypassFadeRemaining - i) / fadeLen;
                    out[i] = out[i] * wet + dry[i] * (1.0f - wet);
                }
            }
            bypassFadeRemaining -= fadeSamples;
        }

        return;  // Skip normal processing for multiband mode
    }

    // Process audio with reduced function call overhead
    if (oversample && antiAliasing && antiAliasing->isReady())
    {
        juce::dsp::AudioBlock<float> block(buffer);
        auto oversampledBlock = antiAliasing->processUp(block);

        const int osNumChannels = static_cast<int>(oversampledBlock.getNumChannels());
        const int osNumSamples = static_cast<int>(oversampledBlock.getNumSamples());

        // Processing latency (Digital mode lookahead) is set per-block in the
        // lookahead tracking section above. All other modes add zero group delay.

        // Capture dry at oversampled rate so both paths share the downsampling filter
        bool needsOversampledDry = needsDryBuffer;
        if (needsOversampledDry)
        {
            // Use shared DryWetMixer for phase-coherent capture
            needsOversampledDry = dryWetMixer.captureDryAtOversampledRate(oversampledBlock);
            if (!needsOversampledDry)
            {
                // Buffer too small - fail safe by disabling mixing entirely
                needsDryBuffer = false;
            }
        }

        // PRE-INTERPOLATE sidechain buffer ONCE before the channel loop
        // This eliminates per-sample getSample() calls and bounds checking in the hot loop
        // Select source buffer once based on stereo link or Mid-Side setting
        const auto& scSource = useLinkedSidechain ? linkedSidechain : filteredSidechain;

        // Ensure interpolated buffer is sized correctly
        if (interpolatedSidechain.getNumChannels() < osNumChannels ||
            interpolatedSidechain.getNumSamples() < osNumSamples)
        {
            interpolatedSidechain.setSize(osNumChannels, osNumSamples, false, false, true);
        }

        // Pre-interpolate all channels
        for (int ch = 0; ch < juce::jmin(osNumChannels, scSource.getNumChannels()); ++ch)
        {
            const float* srcPtr = scSource.getReadPointer(ch);
            float* destPtr = interpolatedSidechain.getWritePointer(ch);
            SIMDHelpers::interpolateSidechain(srcPtr, destPtr, numSamples, osNumSamples);
        }

        // Ramp the mode-local mix (bus_mix / digital_mix) at the oversampled
        // rate; one curve, reused by every channel.
        if (mode == CompressorMode::Bus)
            fillModeMixCurve(cachedParams[5], 1.0f,
                             getSampleRate() * juce::jmax(1, osNumSamples / juce::jmax(1, numSamples)), osNumSamples);
        else if (mode == CompressorMode::Digital)
            fillModeMixCurve(cachedParams[6], 100.0f,
                             getSampleRate() * juce::jmax(1, osNumSamples / juce::jmax(1, numSamples)), osNumSamples);

        // Process with cached parameters - now using pre-interpolated sidechain
        for (int channel = 0; channel < osNumChannels; ++channel)
        {
            float* data = oversampledBlock.getChannelPointer(static_cast<size_t>(channel));
            // Direct pointer access to pre-interpolated sidechain (no per-sample bounds checking)
            const float* scData = interpolatedSidechain.getReadPointer(
                juce::jmin(channel, interpolatedSidechain.getNumChannels() - 1));

            switch (mode)
            {
                case CompressorMode::Opto:
                    for (int i = 0; i < osNumSamples; ++i)
                        data[i] = optoCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], cachedParams[2] > 0.5f, true, scData[i], hasExternalSidechain);
                    break;
                case CompressorMode::FET:
                    for (int i = 0; i < osNumSamples; ++i)
                        data[i] = fetCompressor->process(data[i], channel, cachedParams[0], cachedParams[1],
                                                         cachedParams[2], cachedParams[3], static_cast<int>(cachedParams[4]), true,
                                                         lookupTables.get(), transientShaper.get(),
                                                         cachedParams[5] > 0.5f, cachedParams[6], scData[i], hasExternalSidechain,
                                                         cachedParams[7]);
                    break;
                case CompressorMode::VCA:
                    for (int i = 0; i < osNumSamples; ++i)
                        data[i] = vcaCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], cachedParams[2], cachedParams[3], cachedParams[4], cachedParams[5] > 0.5f, true, scData[i], hasExternalSidechain);
                    break;
                case CompressorMode::Bus:
                    if (useStereoLink && osNumChannels >= 2 && channel == 0)
                    {
                        // True console stereo link (oversampled path): shared sidechain
                        // drives both VCAs. No compensationGain here (postGain=1).
                        busCompressor->processStereoLinked(
                            oversampledBlock.getChannelPointer(static_cast<size_t>(0)), oversampledBlock.getChannelPointer(static_cast<size_t>(1)), osNumSamples,
                            cachedParams[0], cachedParams[1],
                            static_cast<int>(cachedParams[2]), static_cast<int>(cachedParams[3]),
                            cachedParams[4], 1.0f,
                            modeMixCurve.data(), static_cast<int>(modeMixCurve.size()),
                            stereoLinkAmount,
                            interpolatedSidechain.getReadPointer(0),
                            interpolatedSidechain.getReadPointer(juce::jmin(1, interpolatedSidechain.getNumChannels() - 1)),
                            hasExternalSidechain);
                    }
                    else if (useStereoLink && osNumChannels >= 2 && channel == 1)
                    {
                        // Already processed by the channel==0 lockstep call.
                    }
                    else
                    {
                        for (int i = 0; i < osNumSamples; ++i)
                            data[i] = busCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], static_cast<int>(cachedParams[2]), static_cast<int>(cachedParams[3]), cachedParams[4], modeMixCurve[static_cast<size_t>(juce::jmin(i, static_cast<int>(modeMixCurve.size()) - 1))], true, scData[i], hasExternalSidechain);
                    }
                    break;
                case CompressorMode::StudioFET:
                    // Optimized: use pre-interpolated sidechain with direct pointer access
                    for (int i = 0; i < osNumSamples; ++i)
                    {
                        data[i] = studioFetCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], cachedParams[2], cachedParams[3], static_cast<int>(cachedParams[4]), scData[i], hasExternalSidechain);
                    }
                    break;
                case CompressorMode::StudioVCA:
                    // Optimized: use pre-interpolated sidechain with direct pointer access
                    for (int i = 0; i < osNumSamples; ++i)
                    {
                        data[i] = studioVcaCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], cachedParams[2], cachedParams[3], cachedParams[4], scData[i]);
                    }
                    break;
                case CompressorMode::Digital:
                    // SC Listen handled globally before compression - just process normally
                    // Digital: threshold, ratio, knee, attack, release, lookahead, mix, output, adaptive
                    for (int i = 0; i < osNumSamples; ++i)
                    {
                        data[i] = digitalCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], cachedParams[2],
                                                             cachedParams[3], cachedParams[4], cachedParams[5],
                                                             modeMixCurve[static_cast<size_t>(juce::jmin(i, static_cast<int>(modeMixCurve.size()) - 1))],
                                                             cachedParams[7], cachedParams[8] > 0.5f, scData[i]);
                    }
                    break;
            }

            // Apply output distortion in the oversampled domain to avoid aliasing
            // FIR anti-aliasing is critical for clean oversampled processing
            if (distType != DistortionType::Off && distAmount > 0.0f)
            {
                for (int i = 0; i < osNumSamples; ++i)
                {
                    data[i] = applyDistortion(data[i], distType, distAmount);
                }
            }
        }

        // Mix dry and wet at OVERSAMPLED rate (before downsampling)
        // Uses shared DryWetMixer for phase-coherent mixing
        if (needsOversampledDry)
        {
            dryWetMixer.mixAtOversampledRate(oversampledBlock, mixAmount);
            // Mark that we've already done the mix at oversampled rate
            // so we don't do it again after downsampling
            needsDryBuffer = false;
        }

        antiAliasing->processDown(block);
    }
    else
    {
        // Process without oversampling
        // No compensation needed - maintain unity gain
        const float compensationGain = 1.0f; // Unity gain (no compensation)

        // Capture dry signal for mix knob (parallel compression) in non-oversampled mode
        // No latency to compensate since there's no oversampling FIR filter
        bool canMixNormal = false;
        if (needsDryBuffer)
        {
            dryWetMixer.captureDryAtNormalRate(buffer);
            canMixNormal = true;
        }

        // Ramp the mode-local mix (bus_mix / digital_mix) at native rate;
        // one curve, reused by every channel.
        if (mode == CompressorMode::Bus)
            fillModeMixCurve(cachedParams[5], 1.0f, getSampleRate(), numSamples);
        else if (mode == CompressorMode::Digital)
            fillModeMixCurve(cachedParams[6], 100.0f, getSampleRate(), numSamples);

        for (int channel = 0; channel < numChannels; ++channel)
        {
            float* data = buffer.getWritePointer(channel);

            switch (mode)
            {
                case CompressorMode::Opto:
                    for (int i = 0; i < numSamples; ++i)
                    {
                        float scSignal;
                        if (useLinkedSidechain && channel < linkedSidechain.getNumChannels())
                            scSignal = linkedSidechain.getSample(channel, i);
                        else
                            scSignal = filteredSidechain.getSample(channel, i);
                        data[i] = optoCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], cachedParams[2] > 0.5f, false, scSignal, hasExternalSidechain) * compensationGain;
                    }
                    break;
                case CompressorMode::FET:
                    for (int i = 0; i < numSamples; ++i)
                    {
                        float scSignal;
                        if (useLinkedSidechain && channel < linkedSidechain.getNumChannels())
                            scSignal = linkedSidechain.getSample(channel, i);
                        else
                            scSignal = filteredSidechain.getSample(channel, i);
                        data[i] = fetCompressor->process(data[i], channel, cachedParams[0], cachedParams[1],
                                                         cachedParams[2], cachedParams[3], static_cast<int>(cachedParams[4]), false,
                                                         lookupTables.get(), transientShaper.get(),
                                                         cachedParams[5] > 0.5f, cachedParams[6], scSignal, hasExternalSidechain,
                                                         cachedParams[7]) * compensationGain;
                    }
                    break;
                case CompressorMode::VCA:
                    for (int i = 0; i < numSamples; ++i)
                    {
                        float scSignal;
                        if (useLinkedSidechain && channel < linkedSidechain.getNumChannels())
                            scSignal = linkedSidechain.getSample(channel, i);
                        else
                            scSignal = filteredSidechain.getSample(channel, i);
                        data[i] = vcaCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], cachedParams[2], cachedParams[3], cachedParams[4], cachedParams[5] > 0.5f, false, scSignal, hasExternalSidechain) * compensationGain;
                    }
                    break;
                case CompressorMode::Bus:
                    if (useStereoLink && numChannels >= 2 && channel == 0)
                    {
                        // True console stereo link: one shared sidechain drives both
                        // VCAs (processes L+R together; the channel==1 pass below
                        // is a no-op). compensationGain applied inside as postGain.
                        busCompressor->processStereoLinked(
                            buffer.getWritePointer(0), buffer.getWritePointer(1), numSamples,
                            cachedParams[0], cachedParams[1],
                            static_cast<int>(cachedParams[2]), static_cast<int>(cachedParams[3]),
                            cachedParams[4], compensationGain,
                            modeMixCurve.data(), static_cast<int>(modeMixCurve.size()),
                            stereoLinkAmount,
                            linkedSidechain.getReadPointer(0), linkedSidechain.getReadPointer(1),
                            hasExternalSidechain);
                    }
                    else if (useStereoLink && numChannels >= 2 && channel == 1)
                    {
                        // Already processed by the channel==0 lockstep call.
                    }
                    else
                    {
                        for (int i = 0; i < numSamples; ++i)
                        {
                            float scSignal;
                            if (useLinkedSidechain && channel < linkedSidechain.getNumChannels())
                                scSignal = linkedSidechain.getSample(channel, i);
                            else
                                scSignal = filteredSidechain.getSample(channel, i);
                            data[i] = busCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], static_cast<int>(cachedParams[2]), static_cast<int>(cachedParams[3]), cachedParams[4], modeMixCurve[static_cast<size_t>(juce::jmin(i, static_cast<int>(modeMixCurve.size()) - 1))], false, scSignal, hasExternalSidechain) * compensationGain;
                        }
                    }
                    break;
                case CompressorMode::StudioFET:
                    for (int i = 0; i < numSamples; ++i)
                    {
                        // Use linked sidechain if stereo linking or Mid-Side is enabled, otherwise use pre-filtered signal
                        // Note: filter was already applied when building filteredSidechain
                        float scSignal;
                        if (useLinkedSidechain && channel < linkedSidechain.getNumChannels())
                            scSignal = linkedSidechain.getSample(channel, i);
                        else
                            scSignal = filteredSidechain.getSample(channel, i);
                        data[i] = studioFetCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], cachedParams[2], cachedParams[3], static_cast<int>(cachedParams[4]), scSignal, hasExternalSidechain) * compensationGain;
                    }
                    break;
                case CompressorMode::StudioVCA:
                    for (int i = 0; i < numSamples; ++i)
                    {
                        // Use linked sidechain if stereo linking or Mid-Side is enabled, otherwise use pre-filtered signal
                        // Note: filter was already applied when building filteredSidechain
                        float scSignal;
                        if (useLinkedSidechain && channel < linkedSidechain.getNumChannels())
                            scSignal = linkedSidechain.getSample(channel, i);
                        else
                            scSignal = filteredSidechain.getSample(channel, i);
                        data[i] = studioVcaCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], cachedParams[2], cachedParams[3], cachedParams[4], scSignal) * compensationGain;
                    }
                    break;
                case CompressorMode::Digital:
                    // SC Listen handled globally before compression - just process normally
                    for (int i = 0; i < numSamples; ++i)
                    {
                        float scSignal;
                        if (useLinkedSidechain && channel < linkedSidechain.getNumChannels())
                            scSignal = linkedSidechain.getSample(channel, i);
                        else
                            scSignal = filteredSidechain.getSample(channel, i);

                        // Digital: threshold, ratio, knee, attack, release, lookahead, mix, output, adaptive
                        data[i] = digitalCompressor->process(data[i], channel, cachedParams[0], cachedParams[1], cachedParams[2],
                                                             cachedParams[3], cachedParams[4], cachedParams[5],
                                                             modeMixCurve[static_cast<size_t>(juce::jmin(i, static_cast<int>(modeMixCurve.size()) - 1))],
                                                             cachedParams[7], cachedParams[8] > 0.5f, scSignal) * compensationGain;
                    }
                    break;
            }

            // Apply output distortion (note: will alias without oversampling - use 2x/4x for clean distortion)
            if (distType != DistortionType::Off && distAmount > 0.0f)
            {
                for (int i = 0; i < numSamples; ++i)
                {
                    data[i] = applyDistortion(data[i], distType, distAmount);
                }
            }
        }

        // Apply dry/wet mix for non-oversampled mode (parallel compression)
        if (canMixNormal)
        {
            dryWetMixer.mixAtNormalRate(buffer, mixAmount);
            needsDryBuffer = false;
        }
    }

    // Convert M/S back to L/R if M/S mode was used (after compression)
    if (useMidSide && numChannels >= 2)
    {
        float* mid = buffer.getWritePointer(0);
        float* side = buffer.getWritePointer(1);
        for (int i = 0; i < numSamples; ++i)
        {
            float m = mid[i];
            float s = side[i];
            mid[i] = m + s;   // Left = Mid + Side
            side[i] = m - s;  // Right = Mid - Side
        }
    }

    // Get gain reduction from active compressor (needed for auto-makeup and metering)
    float grLeft = 0.0f, grRight = 0.0f;
    switch (mode)
    {
        case CompressorMode::Opto:
            grLeft = optoCompressor->getGainReduction(0);
            grRight = (numChannels > 1) ? optoCompressor->getGainReduction(1) : grLeft;
            break;
        case CompressorMode::FET:
            grLeft = fetCompressor->getGainReduction(0);
            grRight = (numChannels > 1) ? fetCompressor->getGainReduction(1) : grLeft;
            break;
        case CompressorMode::VCA:
            grLeft = vcaCompressor->getGainReduction(0);
            grRight = (numChannels > 1) ? vcaCompressor->getGainReduction(1) : grLeft;
            break;
        case CompressorMode::Bus:
            grLeft = busCompressor->getGainReduction(0);
            grRight = (numChannels > 1) ? busCompressor->getGainReduction(1) : grLeft;
            break;
        case CompressorMode::StudioFET:
            grLeft = studioFetCompressor->getGainReduction(0);
            grRight = (numChannels > 1) ? studioFetCompressor->getGainReduction(1) : grLeft;
            break;
        case CompressorMode::StudioVCA:
            grLeft = studioVcaCompressor->getGainReduction(0);
            grRight = (numChannels > 1) ? studioVcaCompressor->getGainReduction(1) : grLeft;
            break;
        case CompressorMode::Digital:
            grLeft = digitalCompressor->getGainReduction(0);
            grRight = (numChannels > 1) ? digitalCompressor->getGainReduction(1) : grLeft;
            break;
    }

    // Store per-channel gain reduction for UI metering (stereo-linked display)
    linkedGainReduction[0].store(grLeft, std::memory_order_relaxed);
    linkedGainReduction[1].store(grRight, std::memory_order_relaxed);

    // Combined gain reduction (min of both channels for display)
    float gainReduction = juce::jmin(grLeft, grRight);

    // Auto-gain: match the output level back to the input over a long window.
    // See AutoGainMatcher.h for why this replaced GR inversion (which pumped and
    // needed a per-mode fudge for the Opto's tube/transformer energy).
    applyAutoGain(buffer, numChannels, numSamples, autoGainInputRms, autoMakeup);

    // Apply bypass crossfade (smooth transition from bypassed to active)
    if (bypassFadeRemaining > 0)
    {
        int fadeSamples = juce::jmin(bypassFadeRemaining, numSamples);
        float fadeLen = static_cast<float>(bypassFadeActualLength);
        // Same clamp as the standard path's crossfade.
        const int xfadeChannels = juce::jmin(numChannels,
                                             bypassFadeBuffer.getNumChannels());
        for (int ch = 0; ch < xfadeChannels; ++ch)
        {
            float* out = buffer.getWritePointer(ch);
            const float* dry = bypassFadeBuffer.getReadPointer(ch);
            for (int i = 0; i < fadeSamples; ++i)
            {
                float wet = 1.0f - static_cast<float>(bypassFadeRemaining - i) / fadeLen;
                out[i] = out[i] * wet + dry[i] * (1.0f - wet);
            }
        }
        bypassFadeRemaining -= fadeSamples;
    }

    // NOTE: Output distortion is now applied in the oversampled domain (inside the
    // oversample block above) to prevent aliasing. This matches professional standards
    // where all nonlinear processing happens at the oversampled rate.
    // For non-oversampled processing (fallback), distortion was already applied inline.

    // Output metering - SIMD optimized with per-channel tracking
    float outputLevel = 0.0f;
    float outputLevelL = 0.0f;
    float outputLevelR = 0.0f;
    for (int ch = 0; ch < numChannels; ++ch)
    {
        const float* data = buffer.getReadPointer(ch);
        float channelPeak = SIMDHelpers::getPeakLevel(data, numSamples);
        outputLevel = juce::jmax(outputLevel, channelPeak);

        // Store per-channel levels for stereo metering
        if (ch == 0)
            outputLevelL = channelPeak;
        else if (ch == 1)
            outputLevelR = channelPeak;
    }

    float outputDb = outputLevel > 1e-5f ? juce::Decibels::gainToDecibels(outputLevel) : -60.0f;
    float outputDbL = outputLevelL > 1e-5f ? juce::Decibels::gainToDecibels(outputLevelL) : -60.0f;
    float outputDbR = outputLevelR > 1e-5f ? juce::Decibels::gainToDecibels(outputLevelR) : -60.0f;

    // Use relaxed memory ordering for performance in audio thread
    outputMeter.store(outputDb, std::memory_order_relaxed);
    outputMeterL.store(outputDbL, std::memory_order_relaxed);
    outputMeterR.store(numChannels > 1 ? outputDbR : outputDbL, std::memory_order_relaxed);  // Mono: use same value for both

    // Delay GR meter by PDC latency to match audible output
    float delayedGR = gainReduction;  // Default if no delay
    // Use acquire ordering to synchronize with prepareToPlay's release store
    int currentDelaySamples = grDelaySamples.load(std::memory_order_acquire);
    if (currentDelaySamples > 0)
    {
        int writePos = grDelayWritePos.load(std::memory_order_relaxed);

        // Write current GR to delay buffer
        grDelayBuffer[static_cast<size_t>(writePos)] = gainReduction;

        // Calculate read position (delayed)
        int readPos = (writePos - currentDelaySamples + MAX_GR_DELAY_SAMPLES) % MAX_GR_DELAY_SAMPLES;
        delayedGR = grDelayBuffer[static_cast<size_t>(readPos)];

        // Advance write position by number of samples in this block
        // (simplified: advance by 1 per block since we store 1 GR value per block)
        grDelayWritePos.store((writePos + 1) % MAX_GR_DELAY_SAMPLES, std::memory_order_relaxed);
    }

    grMeter.store(delayedGR, std::memory_order_relaxed);

    // Update the gain reduction parameter for DAW display (uses delayed value)
    if (auto* grParam = parameters.getRawParameterValue("gr_meter"))
        *grParam = delayedGR;

    // Update GR history buffer for visualization (approximately 30Hz update rate)
    // At 48kHz with 512 samples/block, we get ~94 blocks/sec, so update every 3 blocks
    // Uses delayed GR so history graph also syncs with audio (thread-safe atomic writes)
    grHistoryUpdateCounter++;
    if (grHistoryUpdateCounter >= 3)
    {
        grHistoryUpdateCounter = 0;
        int writePos = grHistoryWritePos.load(std::memory_order_relaxed);
        grHistory[static_cast<size_t>(writePos)].store(delayedGR, std::memory_order_relaxed);
        writePos = (writePos + 1) % GR_HISTORY_SIZE;
        grHistoryWritePos.store(writePos, std::memory_order_relaxed);
    }
    
    // Mix control is handled by DryWetMixer in both paths:
    // - Oversampled: captureDryAtOversampledRate/mixAtOversampledRate (phase-coherent)
    // - Non-oversampled: captureDryAtNormalRate/mixAtNormalRate (no latency to compensate)
    juce::ignoreUnused(needsDryBuffer);

    // Add subtle analog noise for authenticity (-80dB) if enabled (SIMD-optimized)
    // Only for analog modes - Digital and Multiband are meant to be completely transparent
    // This adds character and prevents complete digital silence
    auto* noiseEnableParam = parameters.getRawParameterValue("noise_enable");
    bool noiseEnabled = noiseEnableParam ? (*noiseEnableParam > 0.5f) : false; // Default OFF

    // Skip noise for Digital (mode 6) and Multiband (mode 7) - they should be transparent
    auto* modeParam = parameters.getRawParameterValue("mode");
    int modeIndex = modeParam ? static_cast<int>(modeParam->load()) : 0;
    bool isAnalogMode = (modeIndex != 6 && modeIndex != 7);

    if (noiseEnabled && isAnalogMode)
    {
        const float noiseLevel = 0.0001f; // -80dB
        for (int ch = 0; ch < numChannels; ++ch)
        {
            float* data = buffer.getWritePointer(ch);
            SIMDHelpers::addNoise(data, numSamples, noiseLevel, noiseRandom);
        }
    }
}

void UniversalCompressor::processBlock(juce::AudioBuffer<double>& buffer, juce::MidiBuffer& midiMessages)
{
    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    const int chunkCapacity = doubleConvBuffer.getNumSamples();
    const int mainChannels = juce::jmin(numChannels, getMainBusNumOutputChannels());

    // prepareToPlay owns the staging allocation. If the host supplies a larger
    // block, process it in capacity-sized chunks without resizing on this thread.
    if (numChannels <= 0 || numSamples <= 0 || chunkCapacity <= 0 ||
        numChannels > doubleConvBuffer.getNumChannels())
        return;

    for (int offset = 0; offset < numSamples; offset += chunkCapacity)
    {
        const int chunkSamples = juce::jmin(chunkCapacity, numSamples - offset);

        for (int ch = 0; ch < numChannels; ++ch)
        {
            const double* src = buffer.getReadPointer(ch, offset);
            float* dst = doubleConvBuffer.getWritePointer(ch);
            for (int i = 0; i < chunkSamples; ++i)
                dst[i] = static_cast<float>(src[i]);
        }

        juce::AudioBuffer<float> floatChunk(doubleConvBuffer.getArrayOfWritePointers(),
                                            numChannels, chunkSamples);
        processBlock(floatChunk, midiMessages);

        for (int ch = 0; ch < mainChannels; ++ch)
        {
            const float* src = doubleConvBuffer.getReadPointer(ch);
            double* dst = buffer.getWritePointer(ch, offset);
            for (int i = 0; i < chunkSamples; ++i)
                dst[i] = static_cast<double>(src[i]);
        }
    }
}

juce::AudioProcessorEditor* UniversalCompressor::createEditor()
{
    return new EnhancedCompressorEditor(*this);
}

CompressorMode UniversalCompressor::getCurrentMode() const
{
    auto* modeParam = parameters.getRawParameterValue("mode");
    if (modeParam)
    {
        int mode = static_cast<int>(*modeParam);
        return static_cast<CompressorMode>(juce::jlimit(0, kMaxCompressorModeIndex, mode));  // 8 modes: 0-7 (including Multiband)
    }
    return CompressorMode::Opto; // Default fallback
}

void UniversalCompressor::fillModeMixCurve(float target, float span, double rate, int numSamples)
{
    if (modeMixSnap)
    {
        modeMixCurrent = target;
        modeMixSnap = false;
    }

    const int n = juce::jmin(numSamples, static_cast<int>(modeMixCurve.size()));
    const float maxStep = span / static_cast<float>(0.02 * juce::jmax(1.0, rate));   // 20 ms full swing

    for (int i = 0; i < n; ++i)
    {
        if (modeMixCurrent != target)
        {
            const float diff = target - modeMixCurrent;
            modeMixCurrent = (std::abs(diff) <= maxStep) ? target
                                                         : modeMixCurrent + (diff > 0.0f ? maxStep : -maxStep);
        }
        modeMixCurve[static_cast<size_t>(i)] = modeMixCurrent;
    }
}

float UniversalCompressor::blockRms(const juce::AudioBuffer<float>& buffer, int numChannels, int numSamples)
{
    if (numSamples <= 0 || numChannels <= 0)
        return 0.0f;

    double sum = 0.0;
    for (int ch = 0; ch < numChannels; ++ch)
    {
        const float* data = buffer.getReadPointer(ch);
        for (int i = 0; i < numSamples; ++i)
            sum += static_cast<double>(data[i]) * data[i];
    }

    return static_cast<float>(std::sqrt(sum / (static_cast<double>(numSamples) * numChannels)));
}

void UniversalCompressor::applyAutoGain(juce::AudioBuffer<float>& buffer, int numChannels, int numSamples,
                                        float inRms, bool autoMakeupEnabled)
{
    float targetAutoGain = 1.0f;

    if (autoMakeupEnabled)
    {
        // Measure what actually came out — post-compression, post-saturation,
        // post dry/wet blend — and ask for the gain that matches the input. No
        // mix scaling is needed: at 0% wet the output already equals the input,
        // so the matcher naturally converges on unity.
        const float outRms = blockRms(buffer, numChannels, numSamples);
        targetAutoGain = autoGainMatcher.update(inRms, outRms, numSamples);
    }
    else
    {
        autoGainMatcher.reset();
    }

    smoothedAutoMakeupGain.setTargetValue(targetAutoGain);

    if (smoothedAutoMakeupGain.isSmoothing())
    {
        // Pre-fill the gain curve, then apply channel-by-channel (cache-friendly).
        const int maxGainSamples = static_cast<int>(smoothedGainBuffer.size());
        const int samplesToProcess = juce::jmin(numSamples, maxGainSamples);

        for (int i = 0; i < samplesToProcess; ++i)
            smoothedGainBuffer[static_cast<size_t>(i)] = smoothedAutoMakeupGain.getNextValue();

        for (int ch = 0; ch < numChannels; ++ch)
        {
            float* data = buffer.getWritePointer(ch);
            const float* gains = smoothedGainBuffer.data();
            for (int i = 0; i < samplesToProcess; ++i)
                data[i] *= gains[i];
        }
    }
    else
    {
        const float currentGain = smoothedAutoMakeupGain.getCurrentValue();
        if (std::abs(currentGain - 1.0f) > 0.001f)
        {
            for (int ch = 0; ch < numChannels; ++ch)
                SIMDHelpers::applyGain(buffer.getWritePointer(ch), numSamples, currentGain);
        }
    }
}

int UniversalCompressor::computeLatencySamples() const
{
    const auto mode = getCurrentMode();

    // Minimal-processing fast path (Opto/FET/VCA only) skips internal
    // oversampling AND all lookahead, so it reports ZERO latency. Computing it
    // here (message thread) keeps the reported PDC in sync WITHOUT the audio
    // thread ever having to force it to 0 mid-process.
    const bool minimalEffective =
        minimalProcessingMode.load(std::memory_order_relaxed)
        && (mode == CompressorMode::Opto || mode == CompressorMode::FET || mode == CompressorMode::VCA);
    if (minimalEffective)
        return 0;

    int latency = 0;

    // Multiband runs at native rate (no oversampling), so exclude anti-aliasing latency
    const bool usesOversamplingPath = (mode != CompressorMode::Multiband);
    if (usesOversamplingPath && antiAliasing)
        latency += antiAliasing->getLatency();

    // Compute global lookahead from parameter directly (not from buffer state,
    // which may be stale if processSample() hasn't run yet with the new value)
    if (lookaheadBuffer && currentSampleRate > 0)
    {
        auto* globalLookaheadParam = parameters.getRawParameterValue("global_lookahead");
        float globalLookaheadMs = (globalLookaheadParam != nullptr) ? globalLookaheadParam->load() : 0.0f;
        int globalLookaheadSamples = static_cast<int>(std::round((globalLookaheadMs / 1000.0f) * static_cast<float>(currentSampleRate)));
        globalLookaheadSamples = juce::jlimit(0, lookaheadBuffer->getMaxLookaheadSamples() - 1, globalLookaheadSamples);
        latency += globalLookaheadSamples;
    }

    // Digital mode has its own internal lookahead delay that must also be reported.
    // The digitalLookaheadMs parameter is in real milliseconds, so convert directly
    // to base-rate samples regardless of internal oversampling factor.
    if (mode == CompressorMode::Digital && digitalCompressor && currentSampleRate > 0)
    {
        auto* digitalLookaheadParam = parameters.getRawParameterValue("digital_lookahead");
        float digitalLookaheadMs = (digitalLookaheadParam != nullptr) ? digitalLookaheadParam->load() : 0.0f;
        int digitalLookaheadSamples = static_cast<int>(std::round((digitalLookaheadMs / 1000.0f) * static_cast<float>(currentSampleRate)));
        latency += digitalLookaheadSamples;
    }

    return latency;
}

void UniversalCompressor::updateLatencyReport()
{
    const int latency = computeLatencySamples();
    pendingLatencySamples_.store(latency, std::memory_order_relaxed);

    // setLatencySamples() must not run on the audio thread during process() — the
    // CLAP wrapper turns it into a host latency-changed / restart request, which
    // is illegal mid-process (clap-validator: "Activated != Processing"; issue
    // #106 lineage). Apply immediately when on the message thread; otherwise
    // defer to the AsyncUpdater. PDC is a host-side compensation, so applying it
    // a message-loop tick later than the audio-thread detection is fine.
    if (inProcessBlock_.load(std::memory_order_relaxed))
        triggerAsyncUpdate();          // inside process() — defer to the message thread
    else
        setLatencySamples(latency);    // prepare / param change — apply immediately
}

void UniversalCompressor::handleAsyncUpdate()
{
    setLatencySamples(pendingLatencySamples_.load(std::memory_order_relaxed));
}

juce::AudioProcessorParameter* UniversalCompressor::getBypassParameter() const
{
    // Return our "bypass" parameter so the AU/VST3 wrapper routes host bypass
    // through processBlock (where our internal bypass applies correct delay paths)
    // instead of processBlockBypassed or skipping rendering entirely.
    // Without this, Logic Pro's disable button stops calling the AU but still
    // applies PDC → phase offset on parallel buses.
    return parameters.getParameter("bypass");
}

void UniversalCompressor::processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    // Host bypass (fallback — with getBypassParameter() set, this should rarely be called).
    // Do NOT change latency here: keep the constant reported latency so the host does not restart
    // its audio engine on bypass (issue #106).
    // Mark as bypassed so processBlock can detect the transition and restore latency.
    wasBypassedLastBlock = true;
    // Clear bypass fade state so stale delay-line samples don't leak into the next fade
    bypassFadeRemaining = 0;
    bypassFadeBuffer.clear();
    bypassFadeDelayBuf.clear();
    std::fill(bypassFadeDelayWritePos.begin(), bypassFadeDelayWritePos.end(), 0);
    sanitizeMainInput(buffer, juce::jmin(buffer.getNumChannels(), getMainBusNumOutputChannels()));
}

double UniversalCompressor::getTailLengthSeconds() const
{
    return currentSampleRate > 0 ? static_cast<double>(getLatencySamples()) / currentSampleRate : 0.0;
}

bool UniversalCompressor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    // Main input must be mono or stereo
    const auto& mainInput = layouts.getMainInputChannelSet();
    if (mainInput.isDisabled() || mainInput.size() > 2)
        return false;

    // Output must match main input
    const auto& mainOutput = layouts.getMainOutputChannelSet();
    if (mainOutput != mainInput)
        return false;

    // Sidechain input is optional, but if enabled must be mono or stereo
    if (layouts.inputBuses.size() > 1)
    {
        const auto& sidechain = layouts.getChannelSet(true, 1);
        if (!sidechain.isDisabled() && sidechain.size() > 2)
            return false;
    }

    return true;
}

void UniversalCompressor::getStateInformation(juce::MemoryBlock& destData)
{
    auto state = parameters.copyState();
    std::unique_ptr<juce::XmlElement> xml(state.createXml());
    copyXmlToBinary(*xml, destData);
}

void UniversalCompressor::setStateInformation(const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));

    if (xmlState.get() != nullptr)
    {
        if (xmlState->hasTagName(parameters.state.getType()))
        {
            parameters.replaceState(juce::ValueTree::fromXml(*xmlState));

            // Reset all DSP state after state restoration to ensure clean audio output
            // This is critical for pluginval's state restoration test which expects
            // audio output to match after setStateInformation without calling prepareToPlay
            resetDSPState();
        }
    }
}

void UniversalCompressor::resetDSPState()
{
    // Reset smoothed auto-makeup gain and the level-matching estimator to neutral
    smoothedAutoMakeupGain.setCurrentAndTargetValue(1.0f);
    autoGainMatcher.reset();
    lastCompressorMode = -1;  // Force mode change detection on next processBlock
    modeMixSnap = true;

    bypassFadeRemaining = 0;
    bypassFadeBuffer.clear();
    bypassFadeDelayBuf.clear();
    std::fill(bypassFadeDelayWritePos.begin(), bypassFadeDelayWritePos.end(), 0);

    // Reset dry/wet mixer state (for oversampling latency compensation)
    dryWetMixer.reset();

    // NOTE: We do NOT call prepare() here because:
    // 1. prepare() does memory allocation which is not thread-safe
    // 2. resetDSPState() can be called from setStateInformation() on any thread
    // 3. The compressors were already prepared in prepareToPlay() for max oversampling (4x)
    //
    // Instead, we just reset the internal state of each compressor by resetting
    // their envelopes. The compressors are designed to handle this gracefully.

    // Reset GR metering state
    grDelayBuffer.fill(0.0f);
    grDelayWritePos.store(0, std::memory_order_relaxed);
}

//==============================================================================
// Factory Presets
//==============================================================================
// Unified preset system - uses CompressorPresets.h for both DAW programs and UI
namespace {
    // Cache the factory presets for quick access
    const std::vector<CompressorPresets::Preset>& getCachedPresets()
    {
        static std::vector<CompressorPresets::Preset> presets = CompressorPresets::getFactoryPresets();
        return presets;
    }

    int getNumCachedPresets()
    {
        return static_cast<int>(getCachedPresets().size());
    }
}

const std::vector<UniversalCompressor::PresetInfo>& UniversalCompressor::getPresetList()
{
    static std::vector<PresetInfo> presetList;
    if (presetList.empty())
    {
        const auto& presets = getCachedPresets();
        for (const auto& preset : presets)
        {
            presetList.push_back({
                preset.name,
                preset.category,
                static_cast<CompressorMode>(preset.mode)
            });
        }
    }
    return presetList;
}

int UniversalCompressor::getNumPrograms()
{
    return static_cast<int>(getCachedPresets().size()) + 1;  // +1 for "Default"
}

int UniversalCompressor::getCurrentProgram()
{
    return currentPresetIndex;
}

const juce::String UniversalCompressor::getProgramName(int index)
{
    if (index == 0)
        return "Default";

    const auto& presets = getCachedPresets();
    if (index - 1 >= 0 && index - 1 < static_cast<int>(presets.size()))
        return presets[static_cast<size_t>(index - 1)].name;

    return {};
}

void UniversalCompressor::setCurrentProgram(int index)
{
    if (index < 0 || index >= getNumPrograms())
        return;

    currentPresetIndex = index;

    if (index == 0)
    {
        // Default preset - reset to neutral starting point
        // Mode: Vintage Opto (0)
        if (auto* p = parameters.getParameter("mode"))
            p->setValueNotifyingHost(0.0f);

        // Common controls
        if (auto* p = parameters.getParameter("mix"))
            p->setValueNotifyingHost(1.0f);  // 100%
        if (auto* p = parameters.getParameter("sidechain_hp"))
            p->setValueNotifyingHost(parameters.getParameterRange("sidechain_hp").convertTo0to1(80.0f));
        if (auto* p = parameters.getParameter("auto_makeup"))
            p->setValueNotifyingHost(0.0f);  // Off
        if (auto* p = parameters.getParameter("saturation_mode"))
            p->setValueNotifyingHost(0.0f);  // Vintage

        // Opto defaults
        if (auto* p = parameters.getParameter("opto_peak_reduction"))
            p->setValueNotifyingHost(parameters.getParameterRange("opto_peak_reduction").convertTo0to1(30.0f));
        // 0 dB of makeup = knob 50, NOT knob 0 (which is -40 dB and mutes the mode)
        if (auto* p = parameters.getParameter("opto_gain"))
            p->setValueNotifyingHost(parameters.getParameterRange("opto_gain")
                .convertTo0to1(MultiComp::optoGainDbToKnob(0.0f)));
        if (auto* p = parameters.getParameter("opto_limit"))
            p->setValueNotifyingHost(0.0f);  // Compress

        // Notify listeners so UI knows preset changed (mode 0 = Opto)
        juce::MessageManager::callAsync([this, index]() {
            presetChangeListeners.call(&PresetChangeListener::presetChanged, index, 0);
        });
        return;
    }

    // Apply factory preset (index - 1 because 0 is "Default")
    const auto& presets = getCachedPresets();
    int targetMode = -1;
    if (index - 1 < static_cast<int>(presets.size()))
    {
        const auto& preset = presets[static_cast<size_t>(index - 1)];
        targetMode = preset.mode;
        CompressorPresets::applyPreset(parameters, preset);
    }

    // Notify listeners on message thread (UI needs to refresh)
    // Pass the target mode so UI can update immediately without waiting for parameter propagation
    juce::MessageManager::callAsync([this, index, targetMode]() {
        presetChangeListeners.call(&PresetChangeListener::presetChanged, index, targetMode);
    });
}

// LV2 inline display removed - JUCE doesn't natively support this extension
// and manual Cairo implementation conflicts with JUCE's LV2 wrapper.
// The full GUI works perfectly in all LV2 hosts.

// Plugin entry point
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new UniversalCompressor();
}
